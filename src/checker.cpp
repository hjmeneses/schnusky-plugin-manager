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
#include "updater.hpp"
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
// Catálogo propio: la Action de hjmeneses/schnusky-plugin-catalog lo publica cada 6 h (H6)
const QString kOwnCatalog =
	QStringLiteral("https://raw.githubusercontent.com/hjmeneses/schnusky-plugin-catalog/data/v1/catalog.json");
constexpr qint64 kOwnCatalogTtl = 60 * 60;     // con ETag: casi siempre un 304
constexpr qint64 kCatalogAlive = 48 * 60 * 60; // más viejo que esto: modo directo (SPEC del catálogo, 9.3)
// Los plugins del foro por última actualización, 20 por página: la versión de los más recientes (SPEC.md,
// sección 7) y la pestaña de nuevos (sección 9c), porque lo recién publicado también sale aquí
const QString kForumLatest = QStringLiteral("https://obsproject.com/forum/plugins/?order=last_update");
constexpr qint64 kNewDays = 30;
constexpr int kNewPages = 3; // el último mes cabe en 1 o 2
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

// Lo que la pestaña de nuevos necesita de los plugins actualizados hace poco, por id del foro: así no hay que
// abrir la página de cada uno
QJsonObject recentInCatalog(const QJsonObject &doc, const QDateTime &generated)
{
	const QString since = generated.addDays(-kNewDays - 10).date().toString(Qt::ISODate);
	const QJsonObject plugins = doc.value(QStringLiteral("plugins")).toObject();
	QJsonObject out;
	for (auto it = plugins.constBegin(); it != plugins.constEnd(); ++it) {
		const QJsonObject p = it.value().toObject();
		if (!it.key().startsWith(QStringLiteral("forum:")) ||
		    p.value(QStringLiteral("updated")).toString() < since)
			continue;
		QStringList platforms;
		for (const QJsonValue v : p.value(QStringLiteral("platforms")).toArray())
			platforms << v.toString();
		QJsonObject e;
		e.insert(QStringLiteral("platforms"), platforms.join(QStringLiteral(", ")));
		e.insert(QStringLiteral("minObsText"), p.value(QStringLiteral("minObsText")).toString());
		e.insert(QStringLiteral("repo"), p.value(QStringLiteral("repo")).toString());
		e.insert(QStringLiteral("modules"), p.value(QStringLiteral("modules")).toArray());
		out.insert(it.key().mid(6), e);
	}
	return out;
}

// Catálogo propio, formato 1.x (un 2.x es otro archivo, v2/: este cliente no lo entiende). Se guarda ya
// indexado por módulo, sin los demás campos: el archivo entero pesa ~600 KB
bool parseOwnCatalog(const QByteArray &body, QJsonObject &out)
{
	const QJsonObject doc = QJsonDocument::fromJson(body).object();
	if (!doc.value(QStringLiteral("schema")).toString().startsWith(QStringLiteral("1.")))
		return false;
	const QString generated = doc.value(QStringLiteral("generated")).toString();
	const QDateTime when = QDateTime::fromString(generated, Qt::ISODate);
	if (!when.isValid())
		return false;
	out.insert(QStringLiteral("generated"), generated);
	out.insert(QStringLiteral("recent"), recentInCatalog(doc, when));
	out.insert(QStringLiteral("retire"), doc.value(QStringLiteral("retire")));
	out.insert(QStringLiteral("modules"), indexCatalog(doc));
	return true;
}

// Id del recurso en el foro: …/resources/jrdockie-save-and-load-window-and-dock-layouts.1955/ -> "1955"
QString forumId(const QString &url)
{
	static const QRegularExpression re(QStringLiteral("\\.(\\d+)/?$"));
	const auto m = re.match(url);
	return m.hasMatch() ? m.captured(1) : QString();
}

QJsonObject release(const QString &version, const QString &url)
{
	QJsonObject r;
	r.insert(QStringLiteral("version"), version);
	r.insert(QStringLiteral("url"), url);
	return r;
}

int currentObsMajor()
{
	return int(obs_get_version() >> 24);
}

// Desde qué OBS sirve un release, por los nombres de sus archivos de Windows: 0 si alguno no lo dice (o no hay
// ninguno), si no el menor "obsNN" (SPEC.md, sección 9c)
int releaseMinObs(const QJsonObject &rel)
{
	int minObs = 0;
	bool any = false;
	for (const QJsonValue a : rel.value(QStringLiteral("assets")).toArray()) {
		const QString name = a.toObject().value(QStringLiteral("name")).toString();
		if (scoreAsset(name, 99, QString(), QString(), true) <= 0)
			continue;
		const int from = assetObsFrom(name);
		if (from == 0)
			return 0;
		minObs = any ? qMin(minObs, from) : from;
		any = true;
	}
	return minObs;
}

// La más alta estable y la más alta de cualquier tipo, sin borradores. Si la más alta pide un OBS más nuevo que
// el que corre, también la más alta que sí sirve ("stableCompat", "betaCompat")
bool parseReleases(const QByteArray &body, QJsonObject &out)
{
	const QJsonDocument doc = QJsonDocument::fromJson(body);
	if (!doc.isArray())
		return false;
	const int major = currentObsMajor();
	Version bestStable, bestAny, compatStable, compatAny;
	QString stableUrl, anyUrl, stableText, anyText;
	int stableObs = 0, anyObs = 0;
	QJsonObject compatStableRel, compatAnyRel;
	for (const QJsonValue v : doc.array()) {
		const QJsonObject r = v.toObject();
		// Sin archivos no es una versión publicada, solo una etiqueta con notas (exeldro publica los binarios
		// en el foro): no cuenta, y la versión sale del foro
		if (r.value(QStringLiteral("draft")).toBool() || r.value(QStringLiteral("assets")).toArray().isEmpty())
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
		const int minObs = releaseMinObs(r);
		if (compare(bestAny, ver) < 0) {
			bestAny = ver;
			anyUrl = url;
			anyText = shown;
			anyObs = minObs;
		}
		if (!pre && compare(bestStable, ver) < 0) {
			bestStable = ver;
			stableUrl = url;
			stableText = shown;
			stableObs = minObs;
		}
		if (minObs <= major) {
			if (compare(compatAny, ver) < 0) {
				compatAny = ver;
				compatAnyRel = release(shown, url);
			}
			if (!pre && compare(compatStable, ver) < 0) {
				compatStable = ver;
				compatStableRel = release(shown, url);
			}
		}
	}
	auto withObs = [](QJsonObject rel, int minObs) {
		if (minObs > 0)
			rel.insert(QStringLiteral("minObs"), minObs);
		return rel;
	};
	if (bestStable.valid())
		out.insert(QStringLiteral("stable"), withObs(release(stableText, stableUrl), stableObs));
	if (bestAny.valid())
		out.insert(QStringLiteral("beta"), withObs(release(anyText, anyUrl), anyObs));
	if (stableObs > major && compatStable.valid())
		out.insert(QStringLiteral("stableCompat"), compatStableRel);
	if (anyObs > major && compatAny.valid())
		out.insert(QStringLiteral("betaCompat"), compatAnyRel);
	// Calculado para este OBS: con otro, se vuelve a pedir
	out.insert(QStringLiteral("forObs"), major);
	return true;
}

// Título del recurso: <h1 class="p-title-value">jrDockie (…) <span class="u-muted">2.0</span></h1>
bool parseForumPage(const QByteArray &body, QJsonObject &out)
{
	static const QRegularExpression h1(QStringLiteral("<h1 class=\"p-title-value\">(.*?)</h1>"),
					   QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression muted(QStringLiteral("<span class=\"u-muted\">([^<]+)</span>"));
	// <dl><dt>Minimum OBS Studio Version</dt><dd>31.1.0</dd></dl>
	static const QRegularExpression minObs(
		QStringLiteral("<dt>\\s*Minimum OBS Studio Version\\s*</dt>\\s*<dd>\\s*(\\d+)(?:\\.\\d+)*\\s*</dd>"));
	const QString html = QString::fromUtf8(body);
	const auto m = h1.match(html);
	if (!m.hasMatch())
		return false;
	const auto v = muted.match(m.captured(1));
	if (v.hasMatch())
		out.insert(QStringLiteral("version"), v.captured(1).trimmed());
	const auto o = minObs.match(html);
	if (o.hasMatch())
		out.insert(QStringLiteral("minObs"), o.captured(1).toInt());
	// Los demás datos del recurso, para la pestaña de nuevos (SPEC.md, sección 9c)
	static const QRegularExpression pair(QStringLiteral("<dt>\\s*([^<]+?)\\s*</dt>\\s*<dd>(.*?)</dd>"),
					     QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression tags(QStringLiteral("<[^>]+>"));
	static const QHash<QString, QString> wanted{
		{QStringLiteral("Supported Platforms"), QStringLiteral("platforms")},
		{QStringLiteral("Supported Bit Versions"), QStringLiteral("bits")},
		{QStringLiteral("Minimum OBS Studio Version"), QStringLiteral("minObsText")},
		{QStringLiteral("Source Code URL"), QStringLiteral("source")}};
	for (auto it = pair.globalMatch(html); it.hasNext();) {
		const auto p = it.next();
		const QString key = wanted.value(p.captured(1).simplified());
		if (!key.isEmpty() && !out.contains(key))
			out.insert(key, QString(p.captured(2))
						.remove(tags)
						.simplified()
						.replace(QStringLiteral("&amp;"), QStringLiteral("&")));
	}
	out.insert(QStringLiteral("forObs"), 1); // la página ya trae minObs (ver Fetcher::get)
	return true;
}

// Lista del foro: un structItem por recurso, con autor, fechas, frase y descargas
bool parseForumList(const QByteArray &body, QJsonObject &out)
{
	static const QRegularExpression title(
		QStringLiteral(
			// Algunos traen antes una etiqueta de prefijo (<a href="/forum/plugins/?prefix_id=..."
			// class="labelLink">Semi-free</a>): se salta lo que haya dentro del div hasta el enlace del recurso
			"<div class=\"structItem-title\">(?:(?!</div>).)*?<a href=\"(/forum/resources/[^\"/]+\\.(\\d+)/)\"[^>]*>"
			"(.*?)</a>(?:\\s*<span class=\"u-muted\">([^<]*)</span>)?"),
		QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression author(QStringLiteral("data-author=\"([^\"]*)\""));
	static const QRegularExpression started(QStringLiteral("structItem-startDate.*?datetime=\"([^\"]+)\""),
						QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression updated(
		QStringLiteral("structItem-metaItem--lastUpdate.*?datetime=\"([^\"]+)\""),
		QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression tagline(QStringLiteral("<div class=\"structItem-resourceTagLine\">(.*?)</div>"),
						QRegularExpression::DotMatchesEverythingOption);
	static const QRegularExpression downloads(
		QStringLiteral("structItem-metaItem--downloads\">\\s*<dt>[^<]*</dt>\\s*<dd>([\\d,.\\s]+)</dd>"));
	static const QRegularExpression tags(QStringLiteral("<[^>]+>"));
	auto plain = [](QString s) {
		s.remove(tags);
		return s.replace(QStringLiteral("&amp;"), QStringLiteral("&"))
			.replace(QStringLiteral("&quot;"), QStringLiteral("\""))
			.replace(QStringLiteral("&#039;"), QStringLiteral("'"))
			.replace(QStringLiteral("&lt;"), QStringLiteral("<"))
			.replace(QStringLiteral("&gt;"), QStringLiteral(">"))
			.simplified();
	};
	QJsonArray items;
	const QStringList parts =
		QString::fromUtf8(body).split(QStringLiteral("<div class=\"structItem structItem--resource"));
	for (qsizetype i = 1; i < parts.size(); ++i) {
		const QString &part = parts[i];
		const auto t = title.match(part);
		if (!t.hasMatch())
			continue;
		QJsonObject o;
		o.insert(QStringLiteral("id"), t.captured(2));
		o.insert(QStringLiteral("url"), QStringLiteral("https://obsproject.com") + t.captured(1));
		o.insert(QStringLiteral("title"), plain(t.captured(3)));
		o.insert(QStringLiteral("version"), plain(t.captured(4)));
		o.insert(QStringLiteral("author"), plain(author.match(part).captured(1)));
		o.insert(QStringLiteral("published"), started.match(part).captured(1));
		o.insert(QStringLiteral("updated"), updated.match(part).captured(1));
		o.insert(QStringLiteral("tagline"), plain(tagline.match(part).captured(1)));
		QString dl = downloads.match(part).captured(1);
		dl.remove(QRegularExpression(QStringLiteral("[^\\d]")));
		o.insert(QStringLiteral("downloads"), dl.isEmpty() ? -1 : dl.toInt());
		items.append(o);
	}
	if (items.isEmpty())
		return false;
	out.insert(QStringLiteral("items"), items);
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
		bool haveCached = cached != cache_.byUrl.constEnd();
		// Lo guardado por una versión anterior (sin minObs) o para otro OBS se pide entero, sin ETag: un 304
		// devolvería los datos viejos
		if (haveCached && (parse == parseReleases || parse == parseForumPage)) {
			const int forObs = cached->data.value(QStringLiteral("forObs")).toInt();
			if (parse == parseReleases ? forObs != currentObsMajor() : forObs == 0)
				haveCached = false;
		}
		// Hasta la 0.3.2 de esta lista solo se guardaban las versiones
		if (haveCached && parse == parseForumList && !cached->data.contains(QStringLiteral("items")))
			haveCached = false;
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
	int minObs = 0; // desde qué OBS sirve; 0 si no se sabe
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
	if (!newerVersion.isEmpty()) {
		o.insert(QStringLiteral("newerVersion"), newerVersion);
		o.insert(QStringLiteral("newerObs"), newerObs);
	}
	if (!sourceBefore.isEmpty())
		o.insert(QStringLiteral("sourceBefore"), sourceBefore);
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
	r.newerVersion = o.value(QStringLiteral("newerVersion")).toString();
	r.newerObs = o.value(QStringLiteral("newerObs")).toInt();
	r.sourceBefore = o.value(QStringLiteral("sourceBefore")).toString();
	return r;
}

QJsonObject NewPlugin::toJson() const
{
	QJsonObject o;
	o.insert(QStringLiteral("id"), id);
	o.insert(QStringLiteral("url"), url);
	o.insert(QStringLiteral("title"), title);
	o.insert(QStringLiteral("version"), version);
	o.insert(QStringLiteral("author"), author);
	o.insert(QStringLiteral("tagline"), tagline);
	o.insert(QStringLiteral("published"), published.toString(Qt::ISODate));
	o.insert(QStringLiteral("updated"), updated.toString(Qt::ISODate));
	o.insert(QStringLiteral("fresh"), fresh);
	o.insert(QStringLiteral("modules"), QJsonArray::fromStringList(modules));
	o.insert(QStringLiteral("downloads"), downloads);
	o.insert(QStringLiteral("platforms"), platforms);
	o.insert(QStringLiteral("bits"), bits);
	o.insert(QStringLiteral("minObs"), minObs);
	o.insert(QStringLiteral("source"), source);
	return o;
}

NewPlugin NewPlugin::fromJson(const QJsonObject &o)
{
	NewPlugin n;
	n.id = o.value(QStringLiteral("id")).toString();
	n.url = o.value(QStringLiteral("url")).toString();
	n.title = o.value(QStringLiteral("title")).toString();
	n.version = o.value(QStringLiteral("version")).toString();
	n.author = o.value(QStringLiteral("author")).toString();
	n.tagline = o.value(QStringLiteral("tagline")).toString();
	n.published = QDateTime::fromString(o.value(QStringLiteral("published")).toString(), Qt::ISODate);
	n.updated = QDateTime::fromString(o.value(QStringLiteral("updated")).toString(), Qt::ISODate);
	if (!n.updated.isValid())
		n.updated = n.published;
	n.fresh = o.value(QStringLiteral("fresh")).toBool(true);
	for (const QJsonValue m : o.value(QStringLiteral("modules")).toArray())
		n.modules << m.toString();
	n.downloads = o.value(QStringLiteral("downloads")).toInt();
	n.platforms = o.value(QStringLiteral("platforms")).toString();
	n.bits = o.value(QStringLiteral("bits")).toString();
	n.minObs = o.value(QStringLiteral("minObs")).toString();
	n.source = o.value(QStringLiteral("source")).toString();
	return n;
}

// --- la revisión

CheckOutput runCheck(const QVector<CheckItem> &items, Cache cache, const Settings &settings, const Sources &sources,
		     bool force, const std::atomic_bool &cancel, const std::function<void(int, int)> &onProgress)
{
	CheckOutput out;
	Fetcher fetcher(cache, settings, force, cancel);
	const QDateTime now = QDateTime::currentDateTimeUtc();
	const int obsNow = currentObsMajor();

	// Catálogo propio (H6). Vivo: se pudo leer (o hay copia guardada) y tiene menos de 48 h. Si no, modo
	// directo como antes, con el último catálogo bueno (o la copia incluida) como mapa módulo -> fuente
	Fetch ownFetch;
	if (!settings.forceDirect)
		ownFetch = fetcher.get(kOwnCatalog, kOwnCatalogTtl, false, parseOwnCatalog);
	const QDateTime generated =
		QDateTime::fromString(ownFetch.data.value(QStringLiteral("generated")).toString(), Qt::ISODate);
	const bool live = ownFetch.ok && generated.isValid() && generated.secsTo(now) < kCatalogAlive;
	const QJsonObject map = ownFetch.ok ? ownFetch.data.value(QStringLiteral("modules")).toObject()
					    : sources.bundled;
	QJsonObject state;
	state.insert(QStringLiteral("live"), live);
	state.insert(QStringLiteral("forced"), settings.forceDirect);
	state.insert(QStringLiteral("generated"),
		     (ownFetch.ok ? generated : sources.bundledGenerated).toString(Qt::ISODate));
	state.insert(QStringLiteral("bundled"), !ownFetch.ok); // la fecha es de la copia incluida en el plugin
	state.insert(QStringLiteral("retire"), ownFetch.data.value(QStringLiteral("retire")));
	if (!settings.forceDirect && !ownFetch.ok)
		state.insert(QStringLiteral("error"), ownFetch.error);
	out.catalogState = state;

	// Con el catálogo vivo, StreamUP solo hace falta para lo que el catálogo no conoce
	bool needStreamUp = !live;
	for (const CheckItem &item : items)
		needStreamUp = needStreamUp ||
			       (!map.contains(item.module.toLower()) && githubRepo(item.repository).isEmpty() &&
				sources.byModule.value(item.module).isEmpty());
	Fetch catalog;
	if (needStreamUp)
		catalog = fetcher.get(kCatalogUrl, kTtlSeconds, false, parseCatalog);
	const QJsonObject catalogModules = catalog.data.value(QStringLiteral("modules")).toObject();

	// Lo recién actualizado en el foro sale de una sola página; esos plugins no necesitan abrir la suya. Con el
	// catálogo vivo no hace falta: él ya lee la lista entera cada 6 h
	Fetch latest;
	if (!live)
		latest = fetcher.get(kForumLatest, kLatestTtlSeconds, false, parseForumList);
	QJsonObject forumLatest; // id -> versión
	for (const QJsonValue v : latest.data.value(QStringLiteral("items")).toArray()) {
		const QString version = v.toObject().value(QStringLiteral("version")).toString();
		if (!version.isEmpty())
			forumLatest.insert(v.toObject().value(QStringLiteral("id")).toString(), version);
	}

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

		// Fuentes: manifest -> sources.json del usuario -> catálogo propio -> StreamUP (SPEC.md, sección 7)
		const QJsonObject cat = catalogModules.value(item.module.toLower()).toObject();
		const QString assigned = sources.byModule.value(item.module);
		const QJsonObject own = map.value(item.module.toLower()).toObject();
		QString repo = githubRepo(item.repository);
		bool explicitRepo = !repo.isEmpty();
		if (repo.isEmpty() && !githubRepo(assigned).isEmpty()) {
			repo = githubRepo(assigned);
			explicitRepo = true;
		}
		const QString ownRepo = githubRepo(own.value(QStringLiteral("repo")).toString());
		const bool repoFromCatalog = repo.isEmpty() && !ownRepo.isEmpty();
		if (repo.isEmpty())
			repo = ownRepo;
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
		const bool forumFromCatalog = forum.isEmpty() &&
					      !own.value(QStringLiteral("forum")).toString().isEmpty();
		if (forum.isEmpty())
			forum = forumResource(own.value(QStringLiteral("forum")).toString());
		if (forum.isEmpty())
			forum = forumResource(cat.value(QStringLiteral("url")).toString());
		res.repo = repo;
		res.forumUrl = forum;
		res.catalogVersion = cat.value(QStringLiteral("version")).toString();
		res.catalogName = own.value(QStringLiteral("name")).toString();
		if (res.catalogName.isEmpty())
			res.catalogName = cat.value(QStringLiteral("name")).toString();
		const Version catalogVersion = Version::parse(res.catalogVersion);

		// La fuente que vino del catálogo de la red contra la de la copia incluida: si cambió, se instala solo
		// con confirmación (un token robado o una edición de la rama data no manda a nadie a otro binario)
		if (ownFetch.ok) {
			const QJsonObject before = sources.bundled.value(item.module.toLower()).toObject();
			const QString beforeRepo = githubRepo(before.value(QStringLiteral("repo")).toString());
			const QString beforeForum =
				forumId(forumResource(before.value(QStringLiteral("forum")).toString()));
			const bool repoChanged = repoFromCatalog && !beforeRepo.isEmpty() &&
						 beforeRepo.compare(repo, Qt::CaseInsensitive) != 0;
			const bool forumChanged = forumFromCatalog && !beforeForum.isEmpty() &&
						  beforeForum != forumId(forum);
			if (repoChanged || forumChanged) {
				QStringList was;
				if (!beforeRepo.isEmpty())
					was << QStringLiteral("https://github.com/") + beforeRepo;
				if (!before.value(QStringLiteral("forum")).toString().isEmpty())
					was << before.value(QStringLiteral("forum")).toString();
				res.sourceBefore = was.join(QLatin1Char('\n'));
			}
		}

		// Catálogo vivo con este módulo: la versión sale de ahí, sin pedir nada más. Ya la confirmó la Action en
		// GitHub o el foro ("from"), así que cuenta como esa fuente para la regla de segunda fuente. Se revisa
		// directo si el usuario o el manifest dan otro repo, o si lo último pide un OBS más nuevo (hay que buscar
		// en GitHub el release que sí sirve aquí)
		const QString channelKey = res.channel == QStringLiteral("beta") && own.contains(QStringLiteral("beta"))
						   ? QStringLiteral("beta")
						   : QStringLiteral("stable");
		const QJsonObject fromCatalog = own.value(channelKey).toObject();
		const Version ownVersion = Version::parse(fromCatalog.value(QStringLiteral("version")).toString());
		const bool sameRepo = !explicitRepo || ownRepo.compare(repo, Qt::CaseInsensitive) == 0;
		if (live && ownVersion.valid() && sameRepo && own.value(QStringLiteral("minObs")).toInt() <= obsNow) {
			const bool github =
				fromCatalog.value(QStringLiteral("from")).toArray().contains(QStringLiteral("github"));
			static const QRegularExpression vPrefix(QStringLiteral("^[vV](?=\\d)"));
			res.latest = fromCatalog.value(QStringLiteral("version")).toString().remove(vPrefix);
			res.source = github ? LatestSource::GitHub : LatestSource::Forum;
			res.latestUrl = github && !repo.isEmpty() ? QStringLiteral("https://github.com/") + repo +
									    QStringLiteral("/releases")
								  : forum;
			if (!installed.valid())
				res.status = UpdateStatus::UnknownInstalled;
			else if (compare(installed, ownVersion) < 0)
				res.status = UpdateStatus::UpdateAvailable;
			else
				res.status = UpdateStatus::UpToDate;
			out.results.insert(item.module, res);
			continue;
		}

		QVector<Candidate> found;
		found.reserve(8); // best y newer apuntan adentro: que agregar el del catálogo no lo mueva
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
			// Si sería una actualización, desde qué OBS sirve: lo dice la página del recurso (caché de 24 h)
			if (forumVersion.valid() && installed.valid() && compare(installed, forumVersion) < 0 &&
			    !f.data.contains(QStringLiteral("forObs")) && !cancel)
				f = fetcher.get(forum, kTtlSeconds, false, parseForumPage);
			if (forumVersion.valid()) {
				Candidate c{forumVersion, text, forum, LatestSource::Forum};
				c.minObs = f.data.value(QStringLiteral("minObs")).toInt();
				found.append(c);
			} else if (!f.ok) {
				errors << QStringLiteral("forum: ") + f.error;
			}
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
			if (v.valid()) {
				Candidate c{v, text, rel.value(QStringLiteral("url")).toString(), LatestSource::GitHub};
				c.minObs = rel.value(QStringLiteral("minObs")).toInt();
				found.append(c);
				// La más alta que sí sirve en este OBS, si la de arriba no
				const QJsonObject compat = f.data.value(res.channel == QStringLiteral("beta")
										? QStringLiteral("betaCompat")
										: QStringLiteral("stableCompat"))
								   .toObject();
				const QString ctext = compat.value(QStringLiteral("version")).toString();
				const Version cv = Version::parse(ctext);
				if (cv.valid())
					found.append({cv, ctext, compat.value(QStringLiteral("url")).toString(),
						      LatestSource::GitHub});
			} else if (!f.ok && !f.rateLimited) {
				errors << QStringLiteral("GitHub: ") + f.error;
			}
		}

		// La más alta de las fuentes confirmadas (GitHub, foro) que sirve en este OBS. Una más alta que pide un
		// OBS más nuevo se anota aparte: se muestra, no se instala (SPEC.md, sección 9c)
		const Candidate *best = nullptr;
		const Candidate *newer = nullptr;
		for (const Candidate &c : found) {
			const Candidate *&slot = c.minObs > obsNow ? newer : best;
			if (!slot || compare(slot->version, c.version) < 0)
				slot = &c;
		}
		// La misma versión en otra fuente que no pide más (GitHub con un archivo sin "obsNN", foro con un
		// mínimo viejo) gana: no es más nueva de verdad
		if (newer && best && compare(newer->version, best->version) <= 0)
			newer = nullptr;
		if (newer && installed.valid() && compare(installed, newer->version) >= 0)
			newer = nullptr; // ya la tiene
		if (newer) {
			static const QRegularExpression vPrefix(QStringLiteral("^[vV](?=\\d)"));
			res.newerVersion = QString(newer->text).remove(vPrefix);
			res.newerObs = newer->minObs;
		}
		const bool onlyNewer = newer &&
				       (!best || (installed.valid() && compare(installed, best->version) >= 0 &&
						  compare(installed, newer->version) < 0));

		// Lo instalado va por delante de la fuente y coincide con el catálogo: dos fuentes que confirman
		// esa versión (tuna 1.9.12 instalado y en el catálogo, foro en 1.9.11)
		if (best && installed.valid() && catalogVersion.valid() && compare(installed, best->version) > 0 &&
		    compare(installed, catalogVersion) == 0) {
			found.append({catalogVersion, res.catalogVersion, cat.value(QStringLiteral("url")).toString(),
				      LatestSource::Catalog});
			best = &found.last();
		}

		if (onlyNewer) {
			// Nada nuevo que sirva aquí: lo nuevo pide actualizar OBS
			res.latest = res.newerVersion;
			res.latestUrl = newer->url;
			res.source = newer->source;
			res.status = installed.valid() ? UpdateStatus::NeedsNewerObs : UpdateStatus::UnknownInstalled;
		} else if (best) {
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
	// Lo publicado o actualizado en el último mes, en el orden del foro (SPEC.md, sección 9c). Plataformas, OBS
	// mínimo y repo salen del catálogo; si no los trae, o el plugin es recién publicado, de la página del
	// recurso. Todo con caché de 24 h
	const QDateTime since = now.addDays(-kNewDays);
	const QJsonObject recent = ownFetch.data.value(QStringLiteral("recent")).toObject();
	QSet<QString> seen; // un plugin puede pasar de una página a la otra entre las dos lecturas
	bool older = false;
	for (int page = 1; page <= kNewPages && !older && !cancel; ++page) {
		const Fetch list = page == 1 && latest.ok
					   ? latest
					   : fetcher.get(page == 1
								 ? kForumLatest
								 : kForumLatest + QStringLiteral("&page=%1").arg(page),
							 kTtlSeconds, false, parseForumList);
		const QJsonArray found = list.data.value(QStringLiteral("items")).toArray();
		older = found.isEmpty();
		for (const QJsonValue v : found) {
			if (cancel)
				break;
			NewPlugin n = NewPlugin::fromJson(v.toObject());
			if (!n.updated.isValid() || seen.contains(n.id))
				continue;
			if (n.updated < since) {
				older = true;
				break;
			}
			seen.insert(n.id);
			n.fresh = n.published.isValid() && n.published >= since;
			const QJsonObject known = recent.value(n.id).toObject();
			const QString repo = known.value(QStringLiteral("repo")).toString();
			for (const QJsonValue m : known.value(QStringLiteral("modules")).toArray())
				n.modules << m.toString();
			if (n.fresh || repo.isEmpty()) {
				const Fetch resource = fetcher.get(n.url, kTtlSeconds, false, parseForumPage);
				n.platforms = resource.data.value(QStringLiteral("platforms")).toString();
				n.bits = resource.data.value(QStringLiteral("bits")).toString();
				n.minObs = resource.data.value(QStringLiteral("minObsText")).toString();
				n.source = resource.data.value(QStringLiteral("source")).toString();
			} else {
				n.platforms = known.value(QStringLiteral("platforms")).toString();
				n.minObs = known.value(QStringLiteral("minObsText")).toString();
				n.source = QStringLiteral("https://github.com/") + repo;
			}
			out.discovered.append(n);
		}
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
	for (const QJsonValue v : cache.discovered)
		discovered_.append(NewPlugin::fromJson(v.toObject()));
	lastCheck_ = cache.lastCheck;
	githubRemaining_ = cache.githubRemainingNow();
	catalogState_ = cache.catalogState;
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
					discovered_ = out.discovered;
					QJsonArray found;
					for (const NewPlugin &n : discovered_)
						found.append(n.toJson());
					out.cache.discovered = found;
					lastCheck_ = out.cache.lastCheck;
					githubRemaining_ = out.githubRemaining;
					catalogState_ = out.catalogState;
					out.cache.catalogState = out.catalogState;
					QJsonObject saved;
					for (auto it = results_.constBegin(); it != results_.constEnd(); ++it)
						saved.insert(it.key(), it->toJson());
					out.cache.results = saved;
					out.cache.save();
					obs_log(LOG_INFO,
						"check finished: %d plugins, %d updates, GitHub requests left %d (-1: unknown, nothing asked), catalog %s (%s)",
						int(results_.size()), updateCount(), githubRemaining_,
						catalogState_.value(QStringLiteral("live")).toBool() ? "live"
												     : "direct mode",
						catalogState_.value(QStringLiteral("generated"))
							.toString()
							.toUtf8()
							.constData());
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
