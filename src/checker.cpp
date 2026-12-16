/*
Schnusky Plugin Manager
Copyright (C) 2026 hjmeneses

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "checker.hpp"
#include "http.hpp"
#include "version.hpp"

#include <obs-module.h>
#include <plugin-support.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTimeZone>

#include <chrono>

namespace spm {

namespace {

const QString kCatalogUrl = QStringLiteral("https://api.streamup.tips/plugins");
// Los 20 plugins del foro actualizados más recientemente, con su versión en el título (SPEC.md, sección 7)
const QString kForumLatest =
	QStringLiteral("https://obsproject.com/forum/resources/categories/obs-studio-plugins.6/?order=last_update");
constexpr qint64 kTtlSeconds = 24 * 60 * 60;
constexpr qint64 kLatestTtlSeconds = 60 * 60;
constexpr int kGithubReserve = 3; // no gastar las últimas peticiones del cupo
constexpr auto kForumDelay = std::chrono::milliseconds(300);

// "owner/repo" desde "owner/repo", "https://github.com/owner/repo(.git)(/…)"
QString githubRepo(const QString &text)
{
	static const QRegularExpression urlRe(QStringLiteral("github\\.com/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+)"),
					      QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression plainRe(QStringLiteral("^([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+)$"));
	auto m = urlRe.match(text);
	if (!m.hasMatch())
		m = plainRe.match(text.trimmed());
	if (!m.hasMatch())
		return {};
	QString repo = m.captured(2);
	if (repo.endsWith(QStringLiteral(".git"), Qt::CaseInsensitive))
		repo.chop(4);
	return m.captured(1) + QLatin1Char('/') + repo;
}

// Raíz de la página del recurso: https://obsproject.com/forum/resources/<slug>.<id>/
QString forumResource(const QString &text)
{
	static const QRegularExpression re(QStringLiteral("^https://obsproject\\.com/forum/resources/([^/?#]+\\.\\d+)"),
					   QRegularExpression::CaseInsensitiveOption);
	const auto m = re.match(text.trimmed());
	return m.hasMatch()
		       ? QStringLiteral("https://obsproject.com/forum/resources/") + m.captured(1) + QLatin1Char('/')
		       : QString();
}

// --- intérpretes: cuerpo HTTP -> datos que se guardan en la caché

bool parseCatalog(const QByteArray &body, QJsonObject &out)
{
	const QJsonDocument doc = QJsonDocument::fromJson(body);
	QJsonArray list = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("plugins")).toArray();
	if (list.isEmpty())
		return false;
	QJsonObject byModule;
	for (const QJsonValue v : list) {
		const QJsonObject p = v.toObject();
		const QString module = p.value(QStringLiteral("moduleName")).toString();
		if (module.isEmpty())
			continue;
		QJsonObject e;
		e.insert(QStringLiteral("name"), p.value(QStringLiteral("name")).toString());
		e.insert(QStringLiteral("version"), p.value(QStringLiteral("version")).toString());
		e.insert(QStringLiteral("url"), p.value(QStringLiteral("url")).toString());
		e.insert(QStringLiteral("windows"),
			 p.value(QStringLiteral("downloads")).toObject().value(QStringLiteral("windows")).toString());
		byModule.insert(module.toLower(), e);
	}
	out.insert(QStringLiteral("modules"), byModule);
	return true;
}

// Id del recurso en el foro: …/resources/jrdockie-save-and-load-window-and-dock-layouts.1955/ -> "1955"
QString forumId(const QString &url)
{
	static const QRegularExpression re(QStringLiteral("\\.(\\d+)/?$"));
	const auto m = re.match(url);
	return m.hasMatch() ? m.captured(1) : QString();
}

// Lista ordenada por última actualización: id -> versión del título
bool parseForumLatest(const QByteArray &body, QJsonObject &out)
{
	static const QRegularExpression title(QStringLiteral("<div class=\"structItem-title\">(.*?)</div>"),
					      QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression href(QStringLiteral("href=\"/forum/resources/[^\"/]+\\.(\\d+)/\""));
	static const QRegularExpression muted(QStringLiteral("<span class=\"u-muted\">([^<]+)</span>"));
	const QString html = QString::fromUtf8(body);
	QJsonObject resources;
	const QStringList parts = html.split(QStringLiteral("<div class=\"structItem structItem--resource"));
	for (qsizetype i = 1; i < parts.size(); ++i) {
		const auto t = title.match(parts[i]);
		if (!t.hasMatch())
			continue;
		const auto id = href.match(t.captured(1));
		const auto v = muted.match(t.captured(1));
		if (id.hasMatch() && v.hasMatch())
			resources.insert(id.captured(1), v.captured(1).trimmed());
	}
	if (resources.isEmpty())
		return false;
	out.insert(QStringLiteral("resources"), resources);
	return true;
}
QJsonObject release(const QString &version, const QString &url)
{
	QJsonObject r;
	r.insert(QStringLiteral("version"), version);
	r.insert(QStringLiteral("url"), url);
	return r;
}

// La más alta estable y la más alta de cualquier tipo, sin borradores
bool parseReleases(const QByteArray &body, QJsonObject &out)
{
	const QJsonDocument doc = QJsonDocument::fromJson(body);
	if (!doc.isArray())
		return false;
	Version bestStable, bestAny;
	QString stableUrl, anyUrl, stableText, anyText;
	for (const QJsonValue v : doc.array()) {
		const QJsonObject r = v.toObject();
		if (r.value(QStringLiteral("draft")).toBool())
			continue;
		QString text = r.value(QStringLiteral("tag_name")).toString();
		Version ver = Version::parse(text);
		if (!ver.valid()) {
			text = r.value(QStringLiteral("name")).toString();
			ver = Version::parse(text);
		}
		if (!ver.valid())
			continue;
		// El marcador de GitHub manda: una etiqueta "1.2.0" marcada como prerelease sigue siendo beta
		const bool pre = r.value(QStringLiteral("prerelease")).toBool() || ver.isPrerelease();
		const QString url = r.value(QStringLiteral("html_url")).toString();
		// "v1.2" o "Tuna 1.9.12" se muestran desde el primer número
		static const QRegularExpression digit(QStringLiteral("\\d"));
		const QString shown = text.mid(qMax(qsizetype(0), text.indexOf(digit)));
		if (compare(bestAny, ver) < 0) {
			bestAny = ver;
			anyUrl = url;
			anyText = shown;
		}
		if (!pre && compare(bestStable, ver) < 0) {
			bestStable = ver;
			stableUrl = url;
			stableText = shown;
		}
	}
	if (bestStable.valid())
		out.insert(QStringLiteral("stable"), release(stableText, stableUrl));
	if (bestAny.valid())
		out.insert(QStringLiteral("beta"), release(anyText, anyUrl));
	return true;
}

// Título del recurso: <h1 class="p-title-value">jrDockie (…) <span class="u-muted">2.0</span></h1>
bool parseForumPage(const QByteArray &body, QJsonObject &out)
{
	static const QRegularExpression h1(QStringLiteral("<h1 class=\"p-title-value\">(.*?)</h1>"),
					   QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression muted(QStringLiteral("<span class=\"u-muted\">([^<]+)</span>"));
	const auto m = h1.match(QString::fromUtf8(body));
	if (!m.hasMatch())
		return false;
	const auto v = muted.match(m.captured(1));
	if (v.hasMatch())
		out.insert(QStringLiteral("version"), v.captured(1).trimmed());
	return true;
}

// --- descargas con caché

struct Fetch {
	bool ok = false;
	bool stale = false;       // datos viejos de la caché porque la red falló
	bool rateLimited = false; // GitHub sin cupo
	QJsonObject data;
	QString error;
};

class Fetcher {
public:
	Fetcher(Cache &cache, const Settings &settings, bool force, const std::atomic_bool &cancel)
		: cache_(cache),
		  settings_(settings),
		  force_(force),
		  cancel_(cancel)
	{
	}

	int githubRemaining() const { return githubRemaining_; }

	Fetch get(const QString &url, qint64 ttl, bool forceThis, bool (*parse)(const QByteArray &, QJsonObject &))
	{
		Fetch f;
		const QDateTime now = QDateTime::currentDateTimeUtc();
		const auto cached = cache_.byUrl.constFind(url);
		const bool haveCached = cached != cache_.byUrl.constEnd();
		if (haveCached && !force_ && !forceThis && cached->fetched.isValid() &&
		    cached->fetched.secsTo(now) < ttl) {
			f.ok = true;
			f.data = cached->data;
			return f;
		}

		const bool github = url.startsWith(QStringLiteral("https://api.github.com/"));
		const bool forum = url.startsWith(QStringLiteral("https://obsproject.com/"));
		if (github && githubRemaining_ >= 0 && githubRemaining_ <= kGithubReserve) {
			f.rateLimited = true;
			return useStale(f, cached, haveCached);
		}
		if (forum && forumRequests_++ > 0)
			pause();
		if (cancel_)
			return f;

		QList<QPair<QByteArray, QByteArray>> headers;
		if (github) {
			headers.emplaceBack("Accept", "application/vnd.github+json");
			headers.emplaceBack("X-GitHub-Api-Version", "2022-11-28");
			if (!settings_.githubToken.isEmpty())
				headers.emplaceBack("Authorization", "Bearer " + settings_.githubToken.toUtf8());
		}
		if (haveCached && !cached->etag.isEmpty())
			headers.emplaceBack("If-None-Match", cached->etag.toUtf8());

		const HttpResponse r = httpGet(url, headers, &cancel_);
		if (github && r.rateRemaining >= 0) {
			githubRemaining_ = r.rateRemaining;
			cache_.githubRemaining = r.rateRemaining;
			if (r.rateReset > 0)
				cache_.githubReset = QDateTime::fromSecsSinceEpoch(r.rateReset, QTimeZone::UTC);
		}

		if (r.status == 304 && haveCached) {
			Cache::Entry e = *cached;
			e.fetched = now;
			cache_.byUrl.insert(url, e);
			f.ok = true;
			f.data = e.data;
			return f;
		}
		if (r.status == 200) {
			QJsonObject data;
			if (parse(r.body, data)) {
				cache_.byUrl.insert(url, {r.etag, now, data});
				f.ok = true;
				f.data = data;
				return f;
			}
			f.error = QStringLiteral("unexpected response");
		} else if (github && (r.status == 403 || r.status == 429) && r.rateRemaining == 0) {
			f.rateLimited = true;
		} else if (r.status != 0) {
			f.error = QStringLiteral("HTTP %1").arg(r.status);
		} else {
			f.error = r.error;
		}
		return useStale(f, cached, haveCached);
	}

private:
	Fetch useStale(Fetch f, QHash<QString, Cache::Entry>::const_iterator cached, bool haveCached)
	{
		if (haveCached) {
			f.ok = true;
			f.stale = true;
			f.data = cached->data;
		}
		return f;
	}

	// Sin prisa con el foro: es una página por plugin y nadie espera en la UI
	void pause()
	{
		const auto until = std::chrono::steady_clock::now() + kForumDelay;
		while (!cancel_ && std::chrono::steady_clock::now() < until)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}

	Cache &cache_;
	const Settings &settings_;
	bool force_;
	const std::atomic_bool &cancel_;
	int githubRemaining_ = cache_.githubRemainingNow(); // lo de la revisión anterior, mientras valga
	int forumRequests_ = 0;
};

struct Candidate {
	Version version;
	QString text;
	QString url;
	LatestSource source;
};

} // namespace

// --- CheckResult <-> JSON (la caché guarda los últimos resultados para mostrarlos al abrir)

QJsonObject CheckResult::toJson() const
{
	QJsonObject o;
	o.insert(QStringLiteral("status"), int(status));
	o.insert(QStringLiteral("latest"), latest);
	o.insert(QStringLiteral("latestUrl"), latestUrl);
	o.insert(QStringLiteral("source"), int(source));
	o.insert(QStringLiteral("channel"), channel);
	o.insert(QStringLiteral("catalogVersion"), catalogVersion);
	o.insert(QStringLiteral("catalogName"), catalogName);
	o.insert(QStringLiteral("repo"), repo);
	o.insert(QStringLiteral("forumUrl"), forumUrl);
	o.insert(QStringLiteral("note"), note);
	return o;
}

CheckResult CheckResult::fromJson(const QJsonObject &o)
{
	CheckResult r;
	r.status = UpdateStatus(o.value(QStringLiteral("status")).toInt());
	r.latest = o.value(QStringLiteral("latest")).toString();
	r.latestUrl = o.value(QStringLiteral("latestUrl")).toString();
	r.source = LatestSource(o.value(QStringLiteral("source")).toInt());
	r.channel = o.value(QStringLiteral("channel")).toString();
	r.catalogVersion = o.value(QStringLiteral("catalogVersion")).toString();
	r.catalogName = o.value(QStringLiteral("catalogName")).toString();
	r.repo = o.value(QStringLiteral("repo")).toString();
	r.forumUrl = o.value(QStringLiteral("forumUrl")).toString();
	r.note = o.value(QStringLiteral("note")).toString();
	return r;
}

// --- la revisión

CheckOutput runCheck(const QVector<CheckItem> &items, Cache cache, const Settings &settings, const Sources &sources,
		     bool force, const std::atomic_bool &cancel, const std::function<void(int, int)> &onProgress)
{
	CheckOutput out;
	Fetcher fetcher(cache, settings, force, cancel);

	const Fetch catalog = fetcher.get(kCatalogUrl, kTtlSeconds, false, parseCatalog);
	const QJsonObject catalogModules = catalog.data.value(QStringLiteral("modules")).toObject();

	// Lo recién actualizado en el foro sale de una sola página; esos plugins no necesitan abrir la suya
	const Fetch latest = fetcher.get(kForumLatest, kLatestTtlSeconds, false, parseForumLatest);
	const QJsonObject forumLatest = latest.data.value(QStringLiteral("resources")).toObject();

	const int total = int(items.size());
	int done = 0;
	for (const CheckItem &item : items) {
		if (cancel)
			break;
		if (onProgress)
			onProgress(done, total);
		++done;

		CheckResult res;
		if (settings.ignored.contains(item.module)) {
			res.status = UpdateStatus::Ignored;
			out.results.insert(item.module, res);
			continue;
		}

		const Version installed = Version::parse(item.installed);
		res.channel = settings.channel.value(item.module, installed.isPrerelease() ? QStringLiteral("beta")
											   : QStringLiteral("stable"));

		// Fuentes: manifest -> sources.json -> catálogo (SPEC.md, sección 7)
		const QJsonObject cat = catalogModules.value(item.module.toLower()).toObject();
		const QString assigned = sources.byModule.value(item.module);
		QString repo = githubRepo(item.repository);
		bool explicitRepo = !repo.isEmpty();
		if (repo.isEmpty() && !githubRepo(assigned).isEmpty()) {
			repo = githubRepo(assigned);
			explicitRepo = true;
		}
		if (repo.isEmpty()) {
			for (const QString &key : {QStringLiteral("windows"), QStringLiteral("url")}) {
				const QString r = githubRepo(cat.value(key).toString());
				if (!r.isEmpty()) {
					repo = r;
					break;
				}
			}
		}
		QString forum = forumResource(assigned);
		if (forum.isEmpty())
			forum = forumResource(cat.value(QStringLiteral("url")).toString());
		res.repo = repo;
		res.forumUrl = forum;
		res.catalogVersion = cat.value(QStringLiteral("version")).toString();
		res.catalogName = cat.value(QStringLiteral("name")).toString();
		const Version catalogVersion = Version::parse(res.catalogVersion);

		QVector<Candidate> found;
		QStringList errors;
		bool rateLimited = false;

		Version forumVersion;
		if (!forum.isEmpty()) {
			Fetch f;
			QString text = forumLatest.value(forumId(forum)).toString();
			if (text.isEmpty()) {
				f = fetcher.get(forum, kTtlSeconds, false, parseForumPage);
				text = f.data.value(QStringLiteral("version")).toString();
			} else {
				f.ok = true;
			}
			forumVersion = Version::parse(text);
			if (forumVersion.valid())
				found.append({forumVersion, text, forum, LatestSource::Forum});
			else if (!f.ok)
				errors << QStringLiteral("forum: ") + f.error;
		}

		// GitHub: el repo propio o asignado siempre; el del catálogo solo si no hay foro, si se siguen betas,
		// o para confirmar cuando el catálogo va por delante de lo instalado y del foro (cupo de 60 por hora)
		bool useGithub = !repo.isEmpty() &&
				 (explicitRepo || forum.isEmpty() || res.channel == QStringLiteral("beta"));
		if (!repo.isEmpty() && !useGithub && catalogVersion.valid()) {
			const Version known = compare(installed, forumVersion) > 0 ? installed : forumVersion;
			useGithub = compare(catalogVersion, known) > 0;
		}
		if (useGithub && !cancel) {
			const Fetch f = fetcher.get(QStringLiteral("https://api.github.com/repos/") + repo +
							    QStringLiteral("/releases?per_page=20"),
						    kTtlSeconds, false, parseReleases);
			rateLimited = f.rateLimited && !f.ok;
			const QJsonObject rel = f.data.value(res.channel == QStringLiteral("beta")
								     ? QStringLiteral("beta")
								     : QStringLiteral("stable"))
							.toObject();
			const QString text = rel.value(QStringLiteral("version")).toString();
			const Version v = Version::parse(text);
			if (v.valid())
				found.append(
					{v, text, rel.value(QStringLiteral("url")).toString(), LatestSource::GitHub});
			else if (!f.ok && !f.rateLimited)
				errors << QStringLiteral("GitHub: ") + f.error;
		}

		// La más alta de las fuentes confirmadas (GitHub, foro)
		const Candidate *best = nullptr;
		for (const Candidate &c : found) {
			if (!best || compare(best->version, c.version) < 0)
				best = &c;
		}

		// Lo instalado va por delante de la fuente y coincide con el catálogo: dos fuentes que confirman
		// esa versión (tuna 1.9.12 instalado y en el catálogo, foro en 1.9.11)
		if (best && installed.valid() && catalogVersion.valid() && compare(installed, best->version) > 0 &&
		    compare(installed, catalogVersion) == 0) {
			found.append({catalogVersion, res.catalogVersion, cat.value(QStringLiteral("url")).toString(),
				      LatestSource::Catalog});
			best = &found.last();
		}

		if (best) {
			// "v1.9.11" -> "1.9.11", como se muestra lo instalado
			static const QRegularExpression vPrefix(QStringLiteral("^[vV](?=\\d)"));
			res.latest = QString(best->text).remove(vPrefix);
			res.latestUrl = best->url;
			res.source = best->source;
			if (!installed.valid())
				res.status = UpdateStatus::UnknownInstalled;
			else if (compare(installed, best->version) < 0)
				res.status = UpdateStatus::UpdateAvailable;
			else
				res.status = UpdateStatus::UpToDate;
		} else if (catalogVersion.valid()) {
			// Regla de segunda fuente: el catálogo solo no basta para avisar
			res.latest = res.catalogVersion;
			res.latestUrl = cat.value(QStringLiteral("url")).toString();
			res.source = LatestSource::Catalog;
			if (!installed.valid())
				res.status = UpdateStatus::UnknownInstalled;
			else if (compare(installed, catalogVersion) < 0)
				res.status = UpdateStatus::Unconfirmed;
			else
				res.status = UpdateStatus::UpToDate;
		} else if (rateLimited) {
			res.status = UpdateStatus::RateLimited;
		} else if (!errors.isEmpty()) {
			res.status = UpdateStatus::Error;
		} else {
			res.status = UpdateStatus::NoSource;
		}
		res.note = errors.join(QLatin1Char('\n'));
		out.results.insert(item.module, res);
	}
	if (onProgress)
		onProgress(total, total);

	if (!cancel)
		cache.lastCheck = QDateTime::currentDateTimeUtc();
	out.githubRemaining = cache.githubRemainingNow();
	out.cache = cache;
	return out;
}

// --- servicio

namespace {
CheckService *g_service = nullptr;
}

CheckService *CheckService::instance()
{
	if (!g_service)
		g_service = new CheckService();
	return g_service;
}

CheckService::CheckService()
{
	const Cache cache = Cache::load();
	for (auto it = cache.results.constBegin(); it != cache.results.constEnd(); ++it)
		results_.insert(it.key(), CheckResult::fromJson(it.value().toObject()));
	lastCheck_ = cache.lastCheck;
	githubRemaining_ = cache.githubRemainingNow();
}

CheckService::~CheckService()
{
	cancel_ = true;
	if (worker_.joinable())
		worker_.join();
}

QVector<CheckItem> CheckService::itemsFrom(const Inventory &inv)
{
	QVector<CheckItem> items;
	for (const Plugin &p : inv.plugins) {
		if (p.origin == Origin::Core)
			continue;
		items.append({p.module, p.displayName, p.version, p.repository});
	}
	return items;
}

int CheckService::updateCount() const
{
	int n = 0;
	for (const CheckResult &r : results_) {
		if (r.status == UpdateStatus::UpdateAvailable)
			++n;
	}
	return n;
}

bool CheckService::start(const QVector<CheckItem> &items, bool force)
{
	if (running_)
		return false;
	if (worker_.joinable())
		worker_.join();
	running_ = true;
	cancel_ = false;

	Cache cache = Cache::load();
	const Settings settings = Settings::load();
	const Sources sources = Sources::load();

	worker_ = std::thread([this, items, cache, settings, sources, force]() {
		CheckOutput out = runCheck(items, cache, settings, sources, force, cancel_, [this](int done, int total) {
			QMetaObject::invokeMethod(
				this, [this, done, total] { emit progress(done, total); }, Qt::QueuedConnection);
		});
		const bool cancelled = cancel_;
		QMetaObject::invokeMethod(
			this,
			[this, out, cancelled]() mutable {
				if (worker_.joinable())
					worker_.join();
				running_ = false;
				if (!cancelled) {
					// Lo que no se revisó esta vez (plugins que ya no están) se descarta
					results_ = out.results;
					lastCheck_ = out.cache.lastCheck;
					githubRemaining_ = out.githubRemaining;
					QJsonObject saved;
					for (auto it = results_.constBegin(); it != results_.constEnd(); ++it)
						saved.insert(it.key(), it->toJson());
					out.cache.results = saved;
					out.cache.save();
					obs_log(LOG_INFO,
						"check finished: %d plugins, %d updates, GitHub requests left %d (-1: unknown, nothing asked)",
						int(results_.size()), updateCount(), githubRemaining_);
				}
				emit finished();
			},
			Qt::QueuedConnection);
	});
	return true;
}

void CheckService::shutdown()
{
	delete g_service; // el destructor cancela y espera al hilo
	g_service = nullptr;
}

} // namespace spm
