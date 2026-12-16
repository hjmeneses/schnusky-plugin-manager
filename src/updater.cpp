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

#include "updater.hpp"
#include "http.hpp"
#include "store.hpp"
#include "version.hpp"

#include <obs-module.h>
#include <plugin-support.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

namespace spm {

namespace {

UpdateService *g_updates = nullptr;

QString configDir()
{
	return QFileInfo(configFile("settings.json")).absolutePath();
}

QString stagingDir()
{
	return QDir(configDir()).filePath(QStringLiteral("staging"));
}

QString backupsDir()
{
	return QDir(configDir()).filePath(QStringLiteral("backups"));
}

QString resultPath()
{
	return QDir(configDir()).filePath(QStringLiteral("apply-result.txt"));
}

QString native(const QString &path)
{
	return QDir::toNativeSeparators(QDir::cleanPath(path));
}

// Carpeta de plugins del formato nuevo (SPEC.md, sección 9.3): ahí queda todo lo que se instala
QString pluginsRoot()
{
#ifdef _WIN32
	return QDir(qEnvironmentVariable("ProgramData")).filePath(QStringLiteral("obs-studio/plugins"));
#else
	return {};
#endif
}

int obsMajor()
{
	return int(obs_get_version() >> 24);
}

// Lo que hay que quitar de la instalación actual; nunca algo fuera de las carpetas de plugins
QStringList currentInstallPaths(const UpdateRequest &req)
{
	QStringList paths;
	const QFileInfo bin(req.binaryPath);
	switch (req.origin) {
	case Origin::New:
		paths << bin.absolutePath();
		break;
	case Origin::Legacy:
		paths << QDir(bin.absolutePath()).absoluteFilePath(QStringLiteral("../.."));
		break;
	case Origin::ProgramFiles: {
		paths << bin.absoluteFilePath();
		const QString pdb = QDir(bin.absolutePath()).filePath(req.module + QStringLiteral(".pdb"));
		if (QFileInfo::exists(pdb))
			paths << pdb;
		// data\obs-plugins\<módulo>: solo si la carpeta se llama como el módulo
		const QFileInfo data(req.dataPath);
		if (data.isDir() && data.fileName().compare(req.module, Qt::CaseInsensitive) == 0)
			paths << data.absoluteFilePath();
		break;
	}
	case Origin::Core:
	case Origin::Other:
		break;
	}
	const QString target = QDir(pluginsRoot()).filePath(req.module);
	bool hasTarget = false;
	for (QString &p : paths) {
		p = native(p);
		hasTarget = hasTarget || p.compare(native(target), Qt::CaseInsensitive) == 0;
	}
	if (!hasTarget && QFileInfo(target).isDir())
		paths << native(target);
	return paths;
}

bool writeJob(const QString &module, const QList<QPair<QString, QString>> &fields, QString *error)
{
	const QString dir = QDir(stagingDir()).filePath(module);
	QDir().mkpath(dir);
	QSaveFile file(QDir(dir).filePath(QStringLiteral("job.txt")));
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
		if (error)
			*error = file.errorString();
		return false;
	}
	QByteArray text;
	for (const auto &f : fields)
		text += f.first.toUtf8() + '=' + f.second.toUtf8() + '\n';
	file.write(text);
	if (!file.commit()) {
		if (error)
			*error = file.errorString();
		return false;
	}
	return true;
}

QMap<QString, QString> readJob(const QString &module)
{
	QMap<QString, QString> kv;
	QFile file(QDir(QDir(stagingDir()).filePath(module)).filePath(QStringLiteral("job.txt")));
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return kv;
	while (!file.atEnd()) {
		const QString line = QString::fromUtf8(file.readLine()).trimmed();
		const qsizetype eq = line.indexOf(QLatin1Char('='));
		if (eq > 0 && !kv.contains(line.left(eq)))
			kv.insert(line.left(eq), line.mid(eq + 1));
	}
	return kv;
}

bool copyTree(const QString &from, const QString &to, QString *error)
{
	QDir().mkpath(to);
	QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		const QString src = it.next();
		const QString dst = QDir(to).filePath(QDir(from).relativeFilePath(src));
		QDir().mkpath(QFileInfo(dst).absolutePath());
		QFile::remove(dst);
		if (!QFile::copy(src, dst)) {
			if (error)
				*error = QStringLiteral("copy failed: ") + src;
			return false;
		}
	}
	return true;
}

QString tarExe()
{
#ifdef _WIN32
	// El de Windows (bsdtar): lee zip y 7z. No el tar de GNU que pueda haber en el PATH
	return QDir(qEnvironmentVariable("SystemRoot")).filePath(QStringLiteral("System32/tar.exe"));
#else
	return QStringLiteral("tar");
#endif
}

bool runTar(const QStringList &args, QByteArray *out, QString *error)
{
	QProcess p;
	p.start(tarExe(), args);
	if (!p.waitForStarted(10000) || !p.waitForFinished(10 * 60 * 1000)) {
		*error = QStringLiteral("tar: ") + p.errorString();
		p.kill();
		return false;
	}
	if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
		*error = QStringLiteral("tar: ") + QString::fromLocal8Bit(p.readAllStandardError()).trimmed();
		return false;
	}
	if (out)
		*out = p.readAllStandardOutput();
	return true;
}

// Una entrada de zip que se sale de la carpeta (ruta absoluta, unidad, "..") se rechaza (SPEC.md, sección 9.2)
bool safeEntry(const QString &entry)
{
	const QString e = QString(entry).replace(QLatin1Char('\\'), QLatin1Char('/'));
	if (e.startsWith(QLatin1Char('/')) || e.contains(QLatin1Char(':')))
		return false;
	for (const QString &part : e.split(QLatin1Char('/'))) {
		if (part == QStringLiteral(".."))
			return false;
	}
	return true;
}

// Deja el contenido del zip como <módulo>/<módulo>.dll + data/, venga como venga (SPEC.md, sección 9.3)
bool normalize(const QString &extracted, const QString &module, const QString &ready, QString *error)
{
	QString dll;
	QDirIterator it(extracted, {module + QStringLiteral(".dll")}, QDir::Files, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		const QString f = it.next();
		if (f.contains(QStringLiteral("32bit"), Qt::CaseInsensitive))
			continue;
		dll = f;
		break;
	}
	if (dll.isEmpty()) {
		*error = QStringLiteral("the archive has no %1.dll").arg(module);
		return false;
	}

	const QString dllDir = QFileInfo(dll).absolutePath();
	const QString rel = QDir(extracted).relativeFilePath(dllDir).toLower();
	QDir().mkpath(ready);

	auto copyFilesOf = [&](const QString &dir) {
		const QFileInfoList files = QDir(dir).entryInfoList(QDir::Files | QDir::Hidden);
		for (const QFileInfo &f : files) {
			if (!QFile::copy(f.absoluteFilePath(), QDir(ready).filePath(f.fileName()))) {
				*error = QStringLiteral("copy failed: ") + f.absoluteFilePath();
				return false;
			}
		}
		return true;
	};

	if (rel.endsWith(QStringLiteral("obs-plugins/64bit"))) {
		// Estilo Program Files: obs-plugins/64bit/<m>.dll + data/obs-plugins/<m>/
		const QString root = QDir(dllDir).absoluteFilePath(QStringLiteral("../.."));
		const QString data = QDir(root).filePath(QStringLiteral("data/obs-plugins/") + module);
		if (!copyFilesOf(dllDir))
			return false;
		return !QFileInfo(data).isDir() || copyTree(data, QDir(ready).filePath(QStringLiteral("data")), error);
	}
	if (rel.endsWith(QStringLiteral("bin/64bit"))) {
		// Legado: <m>/bin/64bit/<m>.dll + <m>/data/
		const QString root = QDir(dllDir).absoluteFilePath(QStringLiteral("../.."));
		const QString data = QDir(root).filePath(QStringLiteral("data"));
		if (!copyFilesOf(dllDir))
			return false;
		return !QFileInfo(data).isDir() || copyTree(data, QDir(ready).filePath(QStringLiteral("data")), error);
	}
	// Formato nuevo: la carpeta de la DLL ya es el plugin
	return copyTree(dllDir, ready, error);
}

QString sha256Of(const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	QCryptographicHash hash(QCryptographicHash::Sha256);
	hash.addData(&f);
	return QString::fromLatin1(hash.result().toHex());
}

} // namespace

int scoreAsset(const QString &name, int major, const QString &module, const QString &repo)
{
	// El nombre del plugin no cuenta para las palabras de abajo: obs-main-view-source no es "source"
	QString n = name.toLower();
	for (const QString &own : {module.toLower(), repo.section(QLatin1Char('/'), 1).toLower()}) {
		if (!own.isEmpty())
			n.replace(own, QStringLiteral("plugin"));
	}
	if (!n.endsWith(QStringLiteral(".zip")) && !n.endsWith(QStringLiteral(".7z")))
		return -1;
	for (const char *bad : {"source", "debug", "dbgsym", "symbols", "macos", "osx", "linux", "ubuntu", "arm64",
				"aarch64", "32bit", "win32", "installer"}) {
		if (n.contains(QLatin1String(bad)))
			return -1;
	}
	// En centenas: lo de abajo (la versión de OBS para la que se compiló) solo desempata
	int score = 100;
	if (n.contains(QStringLiteral("windows")) || n.contains(QStringLiteral("win64")) ||
	    n.contains(QStringLiteral("-win")) || n.contains(QStringLiteral("_win")))
		score += 400;
	if (n.contains(QStringLiteral("x64")))
		score += 100;
	// "obs28", "obs30-32": compilado para esas versiones de OBS
	static const QRegularExpression obsTag(QStringLiteral("obs(\\d{2})(?:-(\\d{2}))?"));
	const auto m = obsTag.match(n);
	if (m.hasMatch()) {
		const int from = m.captured(1).toInt();
		const int to = m.captured(2).isEmpty() ? from : m.captured(2).toInt();
		if (from > major)
			return -1;
		// El que cubre esta versión de OBS gana; si ninguno, el más nuevo de los anteriores (obs32 antes que obs28)
		score += major <= to ? 300 : -200 + to;
	}
	// "legacy" (formato viejo de carpetas) y "portable" (para OBS portátil) sirven, pero solo si no hay otro
	if (n.contains(QStringLiteral("legacy")))
		score -= 150;
	if (n.contains(QStringLiteral("portable")))
		score -= 50;
	return score;
}

UpdateService *UpdateService::instance()
{
	if (!g_updates)
		g_updates = new UpdateService();
	return g_updates;
}

void UpdateService::shutdown()
{
	delete g_updates;
	g_updates = nullptr;
}

UpdateService::~UpdateService()
{
	cancel_ = true;
	if (worker_.joinable())
		worker_.join();
}

QString UpdateService::cannotUpdate(const UpdateRequest &req)
{
#ifndef _WIN32
	Q_UNUSED(req);
	return QString::fromUtf8(obs_module_text("Update.Cannot.Platform"));
#else
	if (req.origin == Origin::Core || req.origin == Origin::Other)
		return QString::fromUtf8(obs_module_text("Update.Cannot.Location"));
	if (req.repo.isEmpty())
		return QString::fromUtf8(obs_module_text("Update.Cannot.NoRepo"));
	if (req.version.isEmpty())
		return QString::fromUtf8(obs_module_text("Update.Cannot.NoVersion"));
	return {};
#endif
}

void UpdateService::startWorker(std::function<void()> fn)
{
	if (worker_.joinable())
		worker_.join();
	busy_ = true;
	cancel_ = false;
	worker_ = std::thread(std::move(fn));
}

bool UpdateService::resolve(const UpdateRequest &req)
{
	if (busy_)
		return false;
	const Settings settings = Settings::load();
	startWorker([this, req, settings]() {
		QList<QPair<QByteArray, QByteArray>> headers{{"Accept", "application/vnd.github+json"},
							     {"X-GitHub-Api-Version", "2022-11-28"}};
		if (!settings.githubToken.isEmpty())
			headers.append({"Authorization", "Bearer " + settings.githubToken.toUtf8()});
		const HttpResponse r = httpGet(QStringLiteral("https://api.github.com/repos/") + req.repo +
						       QStringLiteral("/releases?per_page=30"),
					       headers, &cancel_);

		Asset best;
		QString error;
		int bestScore = 0;
		bool onlyInstallers = false;
		if (r.status != 200) {
			error = r.status ? QStringLiteral("GitHub: HTTP %1").arg(r.status) : r.error;
		} else {
			const Version want = Version::parse(req.version);
			for (const QJsonValue v : QJsonDocument::fromJson(r.body).array()) {
				const QJsonObject rel = v.toObject();
				if (rel.value(QStringLiteral("draft")).toBool())
					continue;
				Version ver = Version::parse(rel.value(QStringLiteral("tag_name")).toString());
				if (!ver.valid())
					ver = Version::parse(rel.value(QStringLiteral("name")).toString());
				if (compare(ver, want) != 0)
					continue;
				for (const QJsonValue a : rel.value(QStringLiteral("assets")).toArray()) {
					const QJsonObject asset = a.toObject();
					const QString name = asset.value(QStringLiteral("name")).toString();
					const int s = scoreAsset(name, obsMajor(), req.module, req.repo);
					const QString lower = name.toLower();
					if (lower.endsWith(QStringLiteral(".exe")) ||
					    lower.endsWith(QStringLiteral(".msi")))
						onlyInstallers = true;
					if (s > bestScore) {
						bestScore = s;
						best.name = name;
						best.url =
							asset.value(QStringLiteral("browser_download_url")).toString();
						best.size = qint64(asset.value(QStringLiteral("size")).toDouble());
						QString digest = asset.value(QStringLiteral("digest")).toString();
						best.sha256 = digest.startsWith(QStringLiteral("sha256:"))
								      ? digest.mid(7)
								      : QString();
					}
				}
				break;
			}
			if (best.url.isEmpty())
				error = QString::fromUtf8(obs_module_text(onlyInstallers ? "Update.Error.OnlyInstaller"
											 : "Update.Error.NoAsset"));
		}

		QMetaObject::invokeMethod(
			this,
			[this, module = req.module, best, error] {
				if (worker_.joinable())
					worker_.join();
				busy_ = false;
				if (error.isEmpty())
					emit resolved(module, best);
				else {
					obs_log(LOG_WARNING, "update for %s: %s", module.toUtf8().constData(),
						error.toUtf8().constData());
					emit failed(module, error);
				}
			},
			Qt::QueuedConnection);
	});
	return true;
}

bool UpdateService::prepare(const UpdateRequest &req, const Asset &asset)
{
	if (busy_)
		return false;
	startWorker([this, req, asset]() {
		const QString dir = QDir(stagingDir()).filePath(req.module);
		QDir(dir).removeRecursively();
		const QString downloads = QDir(dir).filePath(QStringLiteral("download"));
		const QString extracted = QDir(dir).filePath(QStringLiteral("extract"));
		const QString ready = QDir(dir).filePath(QStringLiteral("ready/") + req.module);
		QDir().mkpath(downloads);
		QDir().mkpath(extracted);
		const QString archive = QDir(downloads).filePath(QFileInfo(asset.name).fileName());

		QString error;
		auto fail = [&](const QString &message) {
			error = message;
			QDir(dir).removeRecursively();
		};

		const HttpResponse r =
			httpDownload(asset.url, archive, &cancel_, [this, req](qint64 done, qint64 total) {
				QMetaObject::invokeMethod(
					this, [this, m = req.module, done, total] { emit progress(m, done, total); },
					Qt::QueuedConnection);
			});
		if (cancel_) {
			fail(QStringLiteral("cancelled"));
		} else if (r.status != 200) {
			fail(r.status ? QStringLiteral("HTTP %1").arg(r.status) : r.error);
		} else if (!asset.sha256.isEmpty() &&
			   sha256Of(archive).compare(asset.sha256, Qt::CaseInsensitive) != 0) {
			fail(QString::fromUtf8(obs_module_text("Update.Error.Checksum")));
		} else {
			QByteArray listing;
			if (!runTar({QStringLiteral("-tf"), archive}, &listing, &error)) {
				fail(error);
			} else {
				bool safe = true;
				for (const QByteArray &line : listing.split('\n')) {
					const QString entry = QString::fromUtf8(line).trimmed();
					if (!entry.isEmpty() && !safeEntry(entry)) {
						safe = false;
						fail(QString::fromUtf8(obs_module_text("Update.Error.UnsafeArchive")) +
						     entry);
						break;
					}
				}
				if (safe && !runTar({QStringLiteral("-xf"), archive, QStringLiteral("-C"), extracted},
						    nullptr, &error))
					fail(error);
				else if (safe && !normalize(extracted, req.module, ready, &error))
					fail(error);
			}
		}

		if (error.isEmpty()) {
			QList<QPair<QString, QString>> job{
				{QStringLiteral("type"), QStringLiteral("update")},
				{QStringLiteral("module"), req.module},
				{QStringLiteral("name"), req.displayName},
				{QStringLiteral("version"), req.version},
				{QStringLiteral("oldVersion"), req.installedVersion},
				{QStringLiteral("asset"), asset.name},
				{QStringLiteral("ready"), native(ready)},
				{QStringLiteral("target"), native(QDir(pluginsRoot()).filePath(req.module))},
			};
			for (const QString &p : currentInstallPaths(req))
				job.append({QStringLiteral("remove"), p});
			if (writeJob(req.module, job, &error)) {
				// Solo queda ready/ y job.txt
				QDir(downloads).removeRecursively();
				QDir(extracted).removeRecursively();
			} else {
				fail(error);
			}
		}

		QMetaObject::invokeMethod(
			this,
			[this, module = req.module, error] {
				if (worker_.joinable())
					worker_.join();
				busy_ = false;
				if (error.isEmpty()) {
					obs_log(LOG_INFO, "update for %s prepared; applied when OBS closes",
						module.toUtf8().constData());
					emit prepared(module);
				} else {
					obs_log(LOG_WARNING, "update for %s failed: %s", module.toUtf8().constData(),
						error.toUtf8().constData());
					emit failed(module, error);
				}
			},
			Qt::QueuedConnection);
	});
	return true;
}

QStringList UpdateService::pendingModules() const
{
	QStringList out;
	const QFileInfoList dirs = QDir(stagingDir()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
	for (const QFileInfo &d : dirs) {
		if (QFileInfo::exists(QDir(d.absoluteFilePath()).filePath(QStringLiteral("job.txt"))))
			out << d.fileName();
	}
	return out;
}

QString UpdateService::pendingVersion(const QString &module) const
{
	return readJob(module).value(QStringLiteral("version"));
}

void UpdateService::cancelPending(const QString &module)
{
	QDir(QDir(stagingDir()).filePath(module)).removeRecursively();
}

QVector<Backup> UpdateService::backups(const QString &module) const
{
	QVector<Backup> out;
	const QFileInfoList dirs =
		QDir(QDir(backupsDir()).filePath(module)).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
	for (const QFileInfo &d : dirs) {
		QFile v(QDir(d.absoluteFilePath()).filePath(QStringLiteral("version.txt")));
		if (!v.open(QIODevice::ReadOnly | QIODevice::Text))
			continue;
		out.append({d.absoluteFilePath(), QString::fromUtf8(v.readLine()).trimmed(),
			    d.birthTime().isValid() ? d.birthTime() : d.lastModified()});
	}
	return out;
}

bool UpdateService::scheduleRollback(const UpdateRequest &current, const Backup &backup, QString *error)
{
	QList<QPair<QString, QString>> job{
		{QStringLiteral("type"), QStringLiteral("rollback")},
		{QStringLiteral("module"), current.module},
		{QStringLiteral("name"), current.displayName},
		{QStringLiteral("version"), backup.version},
		{QStringLiteral("oldVersion"), current.installedVersion},
		{QStringLiteral("backup"), native(backup.dir)},
		{QStringLiteral("target"), native(QDir(pluginsRoot()).filePath(current.module))},
	};
	for (const QString &p : currentInstallPaths(current))
		job.append({QStringLiteral("remove"), p});
	return writeJob(current.module, job, error);
}

void UpdateService::launchApplierIfPending()
{
#ifdef _WIN32
	if (instance()->pendingModules().isEmpty())
		return;
	// Se copia a staging/apply: el aplicador no puede correr desde la carpeta que tal vez reemplaza
	const QString own =
		QFileInfo(QString::fromUtf8(obs_get_module_binary_path(obs_current_module()))).absolutePath();
	const QString src = QDir(own).filePath(QStringLiteral("schnusky-pm-apply.exe"));
	const QString runDir = QDir(stagingDir()).filePath(QStringLiteral("apply"));
	QDir().mkpath(runDir);
	const QString exe = QDir(runDir).filePath(QStringLiteral("schnusky-pm-apply.exe"));
	QFile::remove(exe);
	if (!QFile::copy(src, exe)) {
		obs_log(LOG_WARNING, "cannot copy the applier from %s", src.toUtf8().constData());
		return;
	}
	const QStringList args{QStringLiteral("--staging"),  native(stagingDir()),
			       QStringLiteral("--backups"),  native(backupsDir()),
			       QStringLiteral("--result"),   native(resultPath()),
			       QStringLiteral("--wait-pid"), QString::number(QCoreApplication::applicationPid())};
	const bool ok = QProcess::startDetached(exe, args);
	obs_log(ok ? LOG_INFO : LOG_WARNING, "applier %s for %d pending change(s)", ok ? "started" : "failed to start",
		int(instance()->pendingModules().size()));
#endif
}

QVector<ApplyResult> UpdateService::lastResults()
{
	QVector<ApplyResult> out;
	QFile file(resultPath());
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return out;
	while (!file.atEnd()) {
		const QStringList f = QString::fromUtf8(file.readLine()).trimmed().split(QLatin1Char('\t'));
		if (f.size() < 6)
			continue;
		ApplyResult r;
		r.when = QDateTime::fromString(f[0], Qt::ISODate);
		r.ok = f[1] == QStringLiteral("ok");
		r.type = f[2];
		r.module = f[3];
		r.version = f[4];
		r.message = f[5];
		out.append(r);
	}
	return out;
}

void UpdateService::markResultsSeen()
{
	const QString seen = QDir(configDir()).filePath(QStringLiteral("apply-result.seen.txt"));
	QFile::remove(seen);
	QFile::rename(resultPath(), seen);
}

} // namespace spm
