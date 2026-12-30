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
#include "health-fix.hpp"
#include "http.hpp"
#include "store.hpp"
#include "version.hpp"

#include <obs-module.h>
#include <plugin-support.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QTextStream>
#include <QUrl>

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
	switch (req.binaryPath.isEmpty() ? Origin::Other : req.origin) {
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

// "Advanced Scene Switcher version 1.26.0 (32-bit)" -> "advancedsceneswitcher"
QString plainName(QString s)
{
	s = s.toLower();
	static const QRegularExpression tail(QStringLiteral("\\s+(version\\s+\\S+|v?\\d+(\\.\\d+)+)\\b.*$|\\(.*?\\)"));
	s.remove(tail);
	static const QRegularExpression nonWord(QStringLiteral("[^a-z0-9]"));
	s.remove(nonWord);
	return s;
}

void readUninstallKeys(const QString &root, const QString &prefix, QVector<InstallerRecord> &out)
{
#ifdef _WIN32
	QSettings reg(root, QSettings::Registry64Format);
	for (const QString &name : reg.childGroups()) {
		if (name.trimmed().isEmpty())
			continue; // una clave " " no se puede quitar con seguridad
		reg.beginGroup(name);
		InstallerRecord r;
		r.key = prefix + QLatin1Char('\\') + name;
		r.name = reg.value(QStringLiteral("DisplayName")).toString();
		r.version = reg.value(QStringLiteral("DisplayVersion")).toString();
		r.uninstaller = reg.value(QStringLiteral("UninstallString")).toString().remove(QLatin1Char('"'));
		static const QRegularExpression inno(QStringLiteral("unins\\d+\\.exe$"),
						     QRegularExpression::CaseInsensitiveOption);
		r.kind = reg.value(QStringLiteral("WindowsInstaller")).toInt() == 1 ? QStringLiteral("msi")
			 : inno.match(r.uninstaller).hasMatch()                     ? QStringLiteral("inno")
										    : QStringLiteral("other");
		reg.endGroup();
		if (!r.name.isEmpty())
			out.append(r);
	}
#else
	Q_UNUSED(root);
	Q_UNUSED(prefix);
	Q_UNUSED(out);
#endif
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

// Se puede cancelar a medias: abrir un zip de 500 MB tarda más de un minuto, y OBS espera para cerrar
bool runTar(const QStringList &args, const std::atomic_bool &cancel, QByteArray *out, QString *error)
{
	QProcess p;
	QElapsedTimer elapsed;
	elapsed.start();
	p.start(tarExe(), args);
	bool ok = p.waitForStarted(10000);
	while (ok && !p.waitForFinished(200) && p.state() != QProcess::NotRunning)
		ok = !cancel && elapsed.elapsed() < 10 * 60 * 1000;
	if (!ok) {
		*error = cancel ? QStringLiteral("cancelled") : QStringLiteral("tar: ") + p.errorString();
		p.kill();
		p.waitForFinished(5000); // que suelte los archivos antes de borrarlos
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

// "jrdockie_v2p0.zip" -> 2.0, "obs-composite-blur-1.6.1-OBS33-windows.zip" -> 1.6.1 (el foro no da la versión)
QString versionFromName(const QString &name)
{
	static const QRegularExpression re(QStringLiteral("(?:^|[^a-z0-9])v?(\\d+(?:[.p_]\\d+)+)"),
					   QRegularExpression::CaseInsensitiveOption);
	QString v = re.match(QFileInfo(name).completeBaseName()).captured(1);
	v.replace(QLatin1Char('p'), QLatin1Char('.')).replace(QLatin1Char('P'), QLatin1Char('.'));
	return v.replace(QLatin1Char('_'), QLatin1Char('.'));
}

// Sin manifest.json, OBS 33 muestra el plugin sin nombre ni versión (SPEC.md, sección 6.1). Si el zip no trae
// uno, se hace con el que tenía instalado (autores, URLs, id) y la versión nueva; si no había, uno mínimo
void writeManifest(const UpdateRequest &req, const QString &oldModule, const QString &ready, const QString &version)
{
	const QString path = QDir(ready).filePath(QStringLiteral("data/manifest.json"));
	if (QFileInfo::exists(path))
		return;
	QJsonObject m;
	QFile old(QDir(req.dataPath).filePath(QStringLiteral("manifest.json")));
	if (!req.dataPath.isEmpty() && old.open(QIODevice::ReadOnly))
		m = QJsonDocument::fromJson(old.readAll()).object();
	if (!m.contains(QStringLiteral("display_name")))
		m.insert(QStringLiteral("display_name"), req.displayName.isEmpty() ? req.module : req.displayName);
	if (!m.contains(QStringLiteral("name")) || m.value(QStringLiteral("name")).toString() == oldModule)
		m.insert(QStringLiteral("name"), req.module);
	if (!m.contains(QStringLiteral("id")))
		m.insert(QStringLiteral("id"),
			 req.repo.isEmpty()
				 ? req.module
				 : QStringLiteral("com.github.") +
					   QString(req.repo).replace(QLatin1Char('/'), QLatin1Char('.')).toLower());
	if (!m.contains(QStringLiteral("urls"))) {
		QJsonObject urls;
		if (!req.repo.isEmpty())
			urls.insert(QStringLiteral("repository"), QStringLiteral("https://github.com/") + req.repo);
		if (!req.forumUrl.isEmpty())
			urls.insert(QStringLiteral("website"), req.forumUrl);
		if (!urls.isEmpty())
			m.insert(QStringLiteral("urls"), urls);
	}
	if (!version.isEmpty())
		m.insert(QStringLiteral("version"), version);
	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile out(path);
	if (out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(m).toJson(QJsonDocument::Indented)) >= 0)
		out.commit();
}

// <módulo>.dll de 64 bits en cualquier subcarpeta; vacío si no está
QString findModuleDll(const QString &dir, const QString &module)
{
	QDirIterator it(dir, {module + QStringLiteral(".dll")}, QDir::Files, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		const QString f = it.next();
		if (!f.contains(QStringLiteral("32bit"), Qt::CaseInsensitive))
			return f;
	}
	return {};
}

// Deja el contenido del zip como <módulo>/<módulo>.dll + data/, venga como venga (SPEC.md, sección 9.3)
bool normalize(const QString &extracted, const QString &module, const QString &ready, QString *error)
{
	const QString dll = findModuleDll(extracted, module);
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
	// Formato nuevo: la carpeta de la DLL ya es el plugin. Moverla es inmediato; si algo la tiene abierta (un
	// antivirus), se copia
	QDir().rmdir(ready);
	if (QDir().rename(dllDir, ready))
		return true;
	return copyTree(dllDir, ready, error);
}

// zip, 7z, msi, exe, html o vacío: el foro no siempre dice qué entrega
QString sniff(const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	const QByteArray head = f.read(512);
	if (head.startsWith("PK\x03\x04"))
		return QStringLiteral("zip");
	if (head.startsWith("7z\xBC\xAF\x27\x1C"))
		return QStringLiteral("7z");
	if (head.startsWith("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"))
		return QStringLiteral("msi");
	if (head.startsWith("MZ"))
		return QStringLiteral("exe");
	const QByteArray text = head.trimmed().toLower();
	if (text.startsWith("<!doctype html") || text.startsWith("<html") || text.contains("<head"))
		return QStringLiteral("html");
	return {};
}

QRegularExpressionMatch obsTagIn(const QString &lowerName)
{
	static const QRegularExpression obsTag(QStringLiteral("obs[-_ ]?(\\d{2})(?:-(\\d{2}))?(?!\\d)"));
	return obsTag.match(lowerName);
}

// Un recurso con varios archivos muestra una página para elegir: todos los que sirven, el mejor primero
QVector<AssetFile> rankForumFiles(const QString &page, const UpdateRequest &req, int *newerObs)
{
	// Cada archivo es un <li>: el enlace dice "Download" y el nombre va en el título que le sigue
	static const QRegularExpression link(QStringLiteral(
		"href=\"([^\"]*?/download\\?file=\\d+)\"[\\s\\S]*?class=\"contentRow-title\">([\\s\\S]*?)</h3>"));
	static const QRegularExpression tags(QStringLiteral("<[^>]+>"));
	QVector<QPair<int, AssetFile>> scored;
	for (auto it = link.globalMatch(page); it.hasNext();) {
		const auto m = it.next();
		AssetFile f;
		f.name = QString(m.captured(2)).remove(tags).simplified();
		f.url = QString(m.captured(1)).replace(QStringLiteral("&amp;"), QStringLiteral("&"));
		if (f.url.startsWith(QLatin1Char('/')))
			f.url = QStringLiteral("https://obsproject.com") + f.url;
		const int s = scoreAsset(f.name, obsMajor(), req.module, req.repo);
		if (s > 0)
			scored.append({s, f});
		else if (newerObs && scoreAsset(f.name, 99, req.module, req.repo) > 0)
			*newerObs = qMax(*newerObs, assetObsFrom(f.name));
	}
	std::stable_sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
	QVector<AssetFile> out;
	for (const auto &s : scored)
		out.append(s.second);
	return out;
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

int scoreAsset(const QString &name, int major, const QString &module, const QString &repo, bool preferMsi)
{
	// El nombre del plugin no cuenta para las palabras de abajo: obs-main-view-source no es "source"
	QString n = name.toLower();
	for (const QString &own : {module.toLower(), repo.section(QLatin1Char('/'), 1).toLower()}) {
		if (!own.isEmpty())
			n.replace(own, QStringLiteral("plugin"));
	}
	const bool isMsi = n.endsWith(QStringLiteral(".msi"));
	if (!n.endsWith(QStringLiteral(".zip")) && !n.endsWith(QStringLiteral(".7z")) && !(isMsi && preferMsi))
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
	const auto m = obsTagIn(n);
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
	// Compilado para una marca de tarjeta gráfica (LocalVocal, CleanStream: "-amd", "-nvidia", "-generic"): el
	// genérico corre en cualquier equipo, así que estos solo si no hay otro
	static const QRegularExpression gpu(QStringLiteral("(?:^|[^a-z0-9])(?:amd|nvidia|cuda|rocm)(?:[^a-z0-9]|$)"));
	if (n.contains(gpu))
		score -= 60;
	// Instalado con MSI: se actualiza con su MSI para que Windows quede al día
	if (isMsi)
		score += 1000;
	return score;
}

int assetObsFrom(const QString &name)
{
	const auto m = obsTagIn(name.toLower());
	return m.hasMatch() ? m.captured(1).toInt() : 0;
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
	if (!req.binaryPath.isEmpty() && (req.origin == Origin::Core || req.origin == Origin::Other))
		return QString::fromUtf8(obs_module_text("Update.Cannot.Location"));
	if (req.repo.isEmpty() && req.forumUrl.isEmpty())
		return QString::fromUtf8(obs_module_text("Update.Cannot.NoRepo"));
	// Sin versión pedida solo al importar (instalación nueva): entonces se toma la última
	if (req.version.isEmpty() && !req.binaryPath.isEmpty())
		return QString::fromUtf8(obs_module_text("Update.Cannot.NoVersion"));
	return {};
#endif
}

QVector<InstallerRecord> UpdateService::installerRecords(const UpdateRequest &req)
{
	static QVector<InstallerRecord> all;
	static QDateTime readAt;
	// El registro se lee una vez por minuto: el diálogo lo consulta por fila
	if (!readAt.isValid() || readAt.secsTo(QDateTime::currentDateTime()) > 60) {
		all.clear();
		const QString uninstall = QStringLiteral("Microsoft\\Windows\\CurrentVersion\\Uninstall");
		readUninstallKeys(QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\") + uninstall,
				  QStringLiteral("HKLM\\Software\\") + uninstall, all);
		readUninstallKeys(QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\WOW6432Node\\") + uninstall,
				  QStringLiteral("HKLM\\Software\\WOW6432Node\\") + uninstall, all);
		readUninstallKeys(QStringLiteral("HKEY_CURRENT_USER\\Software\\") + uninstall,
				  QStringLiteral("HKCU\\Software\\") + uninstall, all);
		readAt = QDateTime::currentDateTime();
	}
	// Por nombre: "OBS Background Removal" ~ obs-backgroundremoval, "tuna version 1.9.12" ~ tuna
	QStringList wanted{plainName(req.module), plainName(req.displayName)};
	if (req.module.startsWith(QStringLiteral("obs-")))
		wanted << plainName(req.module.mid(4));
	wanted.removeAll(QString());
	QVector<InstallerRecord> out;
	for (const InstallerRecord &r : all) {
		const QString n = plainName(r.name);
		if (wanted.contains(n) || (n.startsWith(QStringLiteral("obs")) && wanted.contains(n.mid(3))))
			out.append(r);
	}
	return out;
}

void UpdateService::startWorker(std::function<void()> fn)
{
	if (worker_.joinable())
		worker_.join();
	busy_ = true;
	cancel_ = false;
	worker_ = std::thread(std::move(fn));
}

// Los plugins de OBS de 64 bits que trae el archivo: las DLL que exportan obs_module_load, sin repetir
static QStringList pluginModulesIn(const QString &extracted)
{
	QStringList found;
	QDirIterator it(extracted, {QStringLiteral("*.dll")}, QDir::Files, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		const QString f = it.next();
		if (f.contains(QStringLiteral("32bit"), Qt::CaseInsensitive) ||
		    f.contains(QStringLiteral("x86/"), Qt::CaseInsensitive))
			continue;
		if (QFileInfo(f).size() > 256 * 1024 * 1024 || !inspectPluginFile(f).plugin)
			continue;
		const QString stem = QFileInfo(f).completeBaseName();
		bool seen = false;
		for (const QString &s : found)
			seen = seen || s.compare(stem, Qt::CaseInsensitive) == 0;
		if (!seen)
			found << stem;
	}
	return found;
}

// "obs-frame-interleave-filter" y "frame-interleave-filter" -> "frameinterleavefilter"
static QString bareModuleName(const QString &module)
{
	const QString obs = QStringLiteral("obs");
	QString n = plainName(module);
	if (n.startsWith(obs))
		n.remove(0, obs.size());
	if (n.endsWith(obs))
		n.chop(obs.size());
	return n;
}

// El archivo no trae la DLL del plugin instalado: si el autor le cambió el nombre (obs-frame-interleave-filter 0.2.0
// -> frame-interleave-filter 0.3.0), la nueva es la única que se llama igual sin contar "obs" ni los guiones. Si
// ninguna se parece, o si la nueva ya está instalada aparte, error: ni se adivina ni se pisa otro plugin
static QString renamedModule(const QString &extracted, const QString &module, const QSet<QString> &loaded,
			     QString *error)
{
	const QStringList found = pluginModulesIn(extracted);
	if (found.isEmpty()) {
		*error = QString::fromUtf8(obs_module_text("Update.Error.NoPluginDll"));
		return {};
	}
	const QString want = bareModuleName(module);
	QStringList same;
	for (const QString &s : found) {
		if (!want.isEmpty() && bareModuleName(s) == want)
			same << s;
	}
	if (same.size() != 1) {
		*error = QString::fromUtf8(obs_module_text("Update.Error.OtherPlugin"))
				 .arg(module, found.join(QStringLiteral(", ")));
		return {};
	}
	const QString renamed = same.first();
	if (loaded.contains(renamed.toLower()) ||
	    !findModuleDll(QDir(pluginsRoot()).filePath(renamed), renamed).isEmpty()) {
		*error = QString::fromUtf8(obs_module_text("Update.Error.RenamedInstalled")).arg(module, renamed);
		return {};
	}
	return renamed;
}

// Instalación nueva: el módulo es el plugin que trae el archivo. Con varios, el que se parece al nombre del recurso;
// si ninguno se distingue, error (no se adivina)
static QString detectPluginModule(const QString &extracted, const QString &title, QString *error)
{
	const QStringList found = pluginModulesIn(extracted);
	if (found.size() == 1)
		return found.first();
	if (found.isEmpty()) {
		*error = QString::fromUtf8(obs_module_text("Update.Error.NoPluginDll"));
		return {};
	}
	const QString want = plainName(title);
	QStringList close;
	for (const QString &s : found) {
		const QString p = plainName(s);
		if (p == want || p == QStringLiteral("obs") + want || QStringLiteral("obs") + p == want)
			close << s;
	}
	if (close.size() == 1)
		return close.first();
	*error =
		QString::fromUtf8(obs_module_text("Update.Error.SeveralPlugins")).arg(found.join(QStringLiteral(", ")));
	return {};
}

// La descarga del foro acabó en la Microsoft Store (Trackspin): eso se instala desde la Store
static bool microsoftStorePage(const QString &url)
{
	const QUrl u(url);
	const QString host = u.host().toLower();
	return u.scheme() == QStringLiteral("ms-windows-store") || host == QStringLiteral("apps.microsoft.com") ||
	       (host == QStringLiteral("www.microsoft.com") &&
		u.path().contains(QStringLiteral("/store/"), Qt::CaseInsensitive));
}

// "https://github.com/owner/repo/releases/tag/v1" -> "owner/repo"; vacío si no es una página de un repo de GitHub
static QString githubRepoOfPage(const QString &url)
{
	static const QRegularExpression re(QStringLiteral(
		"^https://(?:www\\.)?github\\.com/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+?)(?:\\.git)?(?:[/?#]|$)"));
	const auto m = re.match(url);
	if (!m.hasMatch())
		return {};
	static const QStringList reserved{QStringLiteral("orgs"),     QStringLiteral("users"),
					  QStringLiteral("settings"), QStringLiteral("login"),
					  QStringLiteral("apps"),     QStringLiteral("marketplace")};
	if (reserved.contains(m.captured(1).toLower()))
		return {};
	return m.captured(1) + QLatin1Char('/') + m.captured(2);
}

// Busca en el repo el release de esa versión (vacía: la última estable) y ordena sus archivos para este OBS.
// Fuera de UpdateService: también lo usa una descarga del foro que manda a GitHub (SPEC.md, sección 9c)
static Asset pickGithubAsset(const UpdateRequest &req, const QString &repo, const QString &version, bool preferMsi,
			     const Settings &settings, const std::atomic_bool *cancel, QString *errorOut)
{
	QList<QPair<QByteArray, QByteArray>> headers{{"Accept", "application/vnd.github+json"},
						     {"X-GitHub-Api-Version", "2022-11-28"}};
	if (!settings.githubToken.isEmpty())
		headers.append({"Authorization", "Bearer " + settings.githubToken.toUtf8()});
	const HttpResponse r = httpGet(QStringLiteral("https://api.github.com/repos/") + repo +
					       QStringLiteral("/releases?per_page=30"),
				       headers, cancel);

	Asset best;
	QString error;
	bool onlyInstallers = false;
	QVector<QPair<int, AssetFile>> scored;
	if (r.status != 200) {
		error = r.status ? QStringLiteral("GitHub: HTTP %1").arg(r.status) : r.error;
	} else {
		const Version want = Version::parse(version);
		for (const QJsonValue v : QJsonDocument::fromJson(r.body).array()) {
			const QJsonObject rel = v.toObject();
			if (rel.value(QStringLiteral("draft")).toBool())
				continue;
			QString tag = rel.value(QStringLiteral("tag_name")).toString();
			Version ver = Version::parse(tag);
			if (!ver.valid()) {
				tag = rel.value(QStringLiteral("name")).toString();
				ver = Version::parse(tag);
			}
			// Sin versión pedida (importar): la última estable
			if (version.isEmpty() ? (!ver.valid() || rel.value(QStringLiteral("prerelease")).toBool())
					      : compare(ver, want) != 0)
				continue;
			static const QRegularExpression number(QStringLiteral("\\d+(\\.\\d+)*(-[0-9A-Za-z.-]+)?"));
			best.version = version.isEmpty() ? number.match(tag).captured(0) : version;
			for (const QJsonValue a : rel.value(QStringLiteral("assets")).toArray()) {
				const QJsonObject asset = a.toObject();
				const QString name = asset.value(QStringLiteral("name")).toString();
				const int s = scoreAsset(name, obsMajor(), req.module, repo, preferMsi);
				const QString lower = name.toLower();
				if (lower.endsWith(QStringLiteral(".exe")) || lower.endsWith(QStringLiteral(".msi")))
					onlyInstallers = true;
				if (s <= 0) {
					// Solo para un OBS más nuevo: se dice, no se descarga (SPEC.md, sección 9c)
					if (scoreAsset(name, 99, req.module, repo, preferMsi) > 0)
						best.newerObs = qMax(best.newerObs, assetObsFrom(name));
					continue;
				}
				AssetFile f;
				f.name = name;
				f.url = asset.value(QStringLiteral("browser_download_url")).toString();
				f.size = qint64(asset.value(QStringLiteral("size")).toDouble());
				f.msi = name.endsWith(QStringLiteral(".msi"), Qt::CaseInsensitive);
				const QString digest = asset.value(QStringLiteral("digest")).toString();
				f.sha256 = digest.startsWith(QStringLiteral("sha256:")) ? digest.mid(7) : QString();
				scored.append({s, f});
			}
			break;
		}
		std::stable_sort(scored.begin(), scored.end(),
				 [](const auto &a, const auto &b) { return a.first > b.first; });
		for (qsizetype i = 0; i < scored.size(); ++i) {
			const AssetFile &f = scored[i].second;
			if (i == 0) {
				best.name = f.name;
				best.url = f.url;
				best.size = f.size;
				best.sha256 = f.sha256;
				best.msi = f.msi;
			} else if (best.alternatives.size() < 2) {
				best.alternatives.append(f);
			}
		}
		if (best.url.isEmpty() && best.newerObs)
			error = QString::fromUtf8(obs_module_text("Update.Error.NewerObs"))
					.arg(best.newerObs)
					.arg(obsMajor());
		else if (best.url.isEmpty())
			error = QString::fromUtf8(obs_module_text(onlyInstallers ? "Update.Error.OnlyInstaller"
										 : "Update.Error.NoAsset"));
	}
	*errorOut = error;
	return best;
}

bool UpdateService::resolve(const UpdateRequest &req)
{
	if (busy_)
		return false;
	const Settings settings = Settings::load();
	bool preferMsi = false;
	for (const InstallerRecord &rec : installerRecords(req))
		preferMsi = preferMsi || rec.kind == QStringLiteral("msi");

	// Sin repo de GitHub, o con la versión sacada del foro: el foro. Qué archivo es se sabe al descargarlo
	// (sección 7.4)
	if (req.repo.isEmpty() || (req.viaForum && !req.forumUrl.isEmpty())) {
		Asset forum;
		forum.forum = true;
		forum.version = req.version;
		QString base = req.forumUrl;
		while (base.endsWith(QLatin1Char('/')))
			base.chop(1);
		forum.url = base + QStringLiteral("/download");
		QMetaObject::invokeMethod(
			this, [this, m = req.module, forum] { emit resolved(m, forum); }, Qt::QueuedConnection);
		return true;
	}

	startWorker([this, req, settings, preferMsi]() {
		QString error;
		const Asset best = pickGithubAsset(req, req.repo, req.version, preferMsi, settings, &cancel_, &error);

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
	const Settings settings = Settings::load();
	bool preferMsi = false;
	for (const InstallerRecord &rec : installerRecords(req))
		preferMsi = preferMsi || rec.kind == QStringLiteral("msi");
	// Los módulos cargados se leen aquí, en el hilo de la ventana
	QSet<QString> loaded;
	obs_enum_modules(
		[](void *param, obs_module_t *mod) {
			const QString file = QString::fromUtf8(obs_get_module_file_name(mod));
			static_cast<QSet<QString> *>(param)->insert(QFileInfo(file).completeBaseName().toLower());
		},
		&loaded);
	startWorker([this, req, asset, settings, preferMsi, loaded]() {
		QString dir = QDir(stagingDir()).filePath(req.module);
		QDir(dir).removeRecursively();
		QString downloads = QDir(dir).filePath(QStringLiteral("download"));
		QString extracted = QDir(dir).filePath(QStringLiteral("extract"));
		// El módulo de una instalación nueva se sabe al abrir el archivo; el de una actualización también
		// cambia si el autor renombró la DLL (SPEC.md, sección 9.3)
		QString module = req.module;
		QString ready = QDir(dir).filePath(QStringLiteral("ready/") + module);
		QString archive;
		QString assetName;
		QString kind;
		QString error;
		auto fail = [&](const QString &message) {
			error = message;
			QDir(dir).removeRecursively();
		};
		auto onProgress = [this, req](qint64 done, qint64 total) {
			QMetaObject::invokeMethod(
				this, [this, m = req.module, done, total] { emit progress(m, done, total); },
				Qt::QueuedConnection);
		};
		auto text = [](const char *key) {
			return QString::fromUtf8(obs_module_text(key));
		};

		// El elegido y, si su binario resulta ser para otro OBS, los siguientes del mismo release: hasta 3
		// descargas (SPEC.md, sección 9c)
		QVector<AssetFile> tries{{asset.name, asset.url, asset.size, asset.sha256, asset.msi}};
		tries += asset.alternatives;
		bool forumListed = false;
		bool fromForum = asset.forum;
		bool githubTried = false;
		QString discoveredRepo; // la descarga del foro mandó a este repo de GitHub
		QString discoveredVersion;
		int newerObs = asset.newerObs;
		QStringList rejected;
		for (qsizetype i = 0; i < tries.size() && i < 3 && !cancel_; ++i) {
			const AssetFile f = tries[i];
			QDir(dir).removeRecursively();
			QDir().mkpath(downloads);
			QDir().mkpath(extracted);
			archive = QDir(downloads).filePath(fromForum ? QStringLiteral("download.bin")
								     : QFileInfo(f.name).fileName());
			assetName = f.name;
			error.clear();
			module = req.module;
			ready = QDir(dir).filePath(QStringLiteral("ready/") + module);

			const HttpResponse r = httpDownload(f.url, archive, &cancel_, onProgress);
			kind = f.msi ? QStringLiteral("msi") : QStringLiteral("zip");
			if (!cancel_ && fromForum && microsoftStorePage(r.finalUrl)) {
				error = text("Update.Error.ForumStore");
				break;
			}
			if (!cancel_ && r.status == 200 && fromForum) {
				kind = sniff(archive);
				// El foro manda a una página de GitHub: se resuelve como ese repo, con sus archivos ordenados
				const QString redirected = githubRepoOfPage(r.finalUrl);
				if (kind == QStringLiteral("html") && !redirected.isEmpty() && !githubTried) {
					githubTried = true;
					QString ghError;
					Asset gh = pickGithubAsset(req, redirected, req.version, preferMsi, settings,
								   &cancel_, &ghError);
					// La versión del foro no siempre es la etiqueta del release: entonces la última estable
					if (gh.url.isEmpty() && !req.version.isEmpty() && gh.newerObs == 0 && !cancel_)
						gh = pickGithubAsset(req, redirected, QString(), preferMsi, settings,
								     &cancel_, &ghError);
					newerObs = qMax(newerObs, gh.newerObs);
					obs_log(LOG_INFO, "update for %s: the forum links to github.com/%s (%s)",
						req.module.toUtf8().constData(), redirected.toUtf8().constData(),
						gh.url.isEmpty() ? ghError.toUtf8().constData()
								 : gh.name.toUtf8().constData());
					if (gh.url.isEmpty()) {
						error = ghError;
						break;
					}
					discoveredRepo = redirected;
					discoveredVersion = gh.version;
					fromForum = false;
					tries = {{gh.name, gh.url, gh.size, gh.sha256, gh.msi}};
					tries += gh.alternatives;
					i = -1;
					continue;
				}
				// "Choose file…": se ordenan sus archivos y se empieza otra vez con esa lista
				if (kind == QStringLiteral("html") && !forumListed) {
					forumListed = true;
					QFile page(archive);
					const QVector<AssetFile> files =
						page.open(QIODevice::ReadOnly)
							? rankForumFiles(QString::fromUtf8(page.readAll()), req,
									 &newerObs)
							: QVector<AssetFile>();
					page.close();
					if (!files.isEmpty()) {
						tries = files;
						i = -1;
						continue;
					}
				}
				if (kind == QStringLiteral("html"))
					kind.clear();
				if (assetName.isEmpty())
					assetName = QStringLiteral("%1 (%2)").arg(req.module, kind);
				// msiexec y tar se fijan en la extensión
				if (kind == QStringLiteral("msi") || kind == QStringLiteral("zip") ||
				    kind == QStringLiteral("7z") || kind == QStringLiteral("exe")) {
					const QString named =
						QDir(downloads).filePath(req.module + QLatin1Char('.') + kind);
					QFile::rename(archive, named);
					archive = named;
				}
			}

			if (cancel_) {
				error = QStringLiteral("cancelled");
			} else if (r.status != 200) {
				error = r.status ? QStringLiteral("HTTP %1").arg(r.status) : r.error;
			} else if (!f.sha256.isEmpty() &&
				   sha256Of(archive).compare(f.sha256, Qt::CaseInsensitive) != 0) {
				error = text("Update.Error.Checksum");
			} else if (kind == QStringLiteral("exe") && !req.detectModule) {
				// Una actualización no corre instaladores; un plugin nuevo sí, a la vista (SPEC.md, 9c)
				error = text("Update.Error.ForumInstaller");
			} else if (kind != QStringLiteral("zip") && kind != QStringLiteral("7z") &&
				   kind != QStringLiteral("msi") && kind != QStringLiteral("exe")) {
				error = text("Update.Error.ForumNoFile");
			} else if (kind != QStringLiteral("msi") && kind != QStringLiteral("exe")) {
				QByteArray listing;
				if (runTar({QStringLiteral("-tf"), archive}, cancel_, &listing, &error)) {
					for (const QByteArray &line : listing.split('\n')) {
						const QString entry = QString::fromUtf8(line).trimmed();
						if (!entry.isEmpty() && !safeEntry(entry)) {
							error = text("Update.Error.UnsafeArchive") + entry;
							break;
						}
					}
					if (error.isEmpty())
						runTar({QStringLiteral("-xf"), archive, QStringLiteral("-C"),
							extracted},
						       cancel_, nullptr, &error);
					if (error.isEmpty() && req.detectModule)
						module = detectPluginModule(extracted, req.displayName, &error);
					else if (error.isEmpty() && findModuleDll(extracted, module).isEmpty())
						module = renamedModule(extracted, req.module, loaded, &error);
					ready = QDir(dir).filePath(QStringLiteral("ready/") + module);
					if (error.isEmpty())
						normalize(extracted, module, ready, &error);
				}
			}
			if (!error.isEmpty())
				break; // descarga o archivo roto: otro archivo no lo arregla

			// Un MSI o un .exe no se pueden revisar por dentro antes de instalarlos: cuentan su nombre y el foro
			if (kind == QStringLiteral("msi") || kind == QStringLiteral("exe"))
				break;
			const PluginBinary bin =
				inspectPluginFile(QDir(ready).filePath(module + QStringLiteral(".dll")));
			const QString problem = pluginBinaryProblem(bin, obs_get_version());
			if (problem.isEmpty()) {
				obs_log(LOG_INFO, "update for %s: %s is built for OBS %s%s",
					req.module.toUtf8().constData(), assetName.toUtf8().constData(),
					bin.apiVersion ? bin.apiText().toUtf8().constData() : "(unknown)",
					bin.qt6 ? " with Qt6" : "");
				break;
			}
			if (problem == QStringLiteral("newer-obs")) {
				newerObs = qMax(newerObs, bin.apiMajor());
				error = text("Update.Error.BuiltForObs")
						.arg(assetName)
						.arg(bin.apiMajor())
						.arg(obsMajor());
			} else {
				error = text("Update.Error.BuiltForQt5").arg(assetName);
			}
			obs_log(LOG_WARNING, "update for %s: %s", req.module.toUtf8().constData(),
				error.toUtf8().constData());
			rejected << error;
		}
		if (!error.isEmpty() && rejected.size() > 1)
			error = rejected.join(QLatin1Char('\n'));
		if (!error.isEmpty() && !rejected.isEmpty() && newerObs > obsMajor())
			error += QLatin1Char('\n') + text("Update.Error.NewerObs").arg(newerObs).arg(obsMajor());
		if (!error.isEmpty())
			fail(error);

		const bool msi = kind == QStringLiteral("msi");
		const bool exe = kind == QStringLiteral("exe");
		// Instalación nueva con MSI o .exe: no se abre por dentro; el nombre del recurso del foro hace de módulo
		if (error.isEmpty() && req.detectModule && (msi || exe)) {
			static const QRegularExpression slug(QStringLiteral("/resources/([^/.]+)\\.\\d+"));
			module = slug.match(req.forumUrl).captured(1);
			if (module.isEmpty())
				fail(text("Update.Error.NoPluginDll"));
		}
		// Un plugin renombrado se queda en la carpeta de staging del nombre viejo, que es el de su fila hasta
		// que se aplique: ahí se ve como pendiente y se puede cancelar
		const bool renamed = !req.detectModule && module != req.module;
		// La carpeta de staging se llamaba con la clave provisional: pasa a llamarse como el módulo
		if (error.isEmpty() && req.detectModule && module != req.module) {
			const QString finalDir = QDir(stagingDir()).filePath(module);
			if (QFileInfo::exists(QDir(finalDir).filePath(QStringLiteral("job.txt")))) {
				fail(text("Update.Error.AlreadyPending").arg(module));
			} else {
				QDir(finalDir).removeRecursively();
				if (!QDir().rename(dir, finalDir)) {
					fail(QStringLiteral("cannot rename %1").arg(native(dir)));
				} else {
					auto moved = [&](QString &path) {
						path = finalDir + path.mid(dir.size());
					};
					moved(downloads);
					moved(extracted);
					moved(ready);
					moved(archive);
					dir = finalDir;
				}
			}
		}

		// Windows enseña el nombre del archivo al pedir permiso: que diga de qué plugin es, no forum-1234.exe
		if (error.isEmpty() && exe) {
			const QString named = QDir(downloads).filePath(module + QStringLiteral("-installer.exe"));
			if (QFile::rename(archive, named))
				archive = named;
		}

		if (error.isEmpty()) {
			const QString version = !discoveredVersion.isEmpty() ? discoveredVersion
						: !req.version.isEmpty()     ? req.version
						: !asset.version.isEmpty()   ? asset.version
									     : versionFromName(assetName);
			// Con el repo al que mandó el foro, el manifest lo nombra y las revisiones van directo a GitHub
			UpdateRequest described = req;
			described.module = module;
			if (described.repo.isEmpty())
				described.repo = discoveredRepo;
			if (!msi && !exe)
				writeManifest(described, req.module, ready, version);
			QList<QPair<QString, QString>> job{
				{QStringLiteral("type"), msi   ? QStringLiteral("msi")
							 : exe ? QStringLiteral("installer")
							       : QStringLiteral("update")},
				{QStringLiteral("module"), module},
				{QStringLiteral("name"), req.displayName},
				{QStringLiteral("version"), version},
				{QStringLiteral("oldVersion"), req.installedVersion},
				{QStringLiteral("asset"), assetName},
				{msi   ? QStringLiteral("msi")
				 : exe ? QStringLiteral("installer")
				       : QStringLiteral("ready"),
				 native(msi || exe ? archive : ready)},
				{QStringLiteral("target"), native(QDir(pluginsRoot()).filePath(module))},
			};
			// Lo que se quita es lo instalado, con el nombre viejo si cambió: con las dos copias, OBS
			// cargaría el plugin dos veces
			const UpdateRequest &current = renamed ? req : described;
			for (const QString &p : currentInstallPaths(current))
				job.append({QStringLiteral("remove"), p});
			// Restos sin DLL en la carpeta del nombre nuevo: al respaldo también
			const QString target = QDir(pluginsRoot()).filePath(module);
			if (renamed && QFileInfo(target).isDir())
				job.append({QStringLiteral("remove"), native(target)});
			// Instaladores viejos de este plugin: su registro deja de valer (sección 9.5)
			if (!exe)
				appendInstallerCleanup(current, job, msi);
			if (writeJob(renamed ? req.module : module, job, &error)) {
				QDir(extracted).removeRecursively();
				if (!msi &&
				    !exe) // solo queda ready/ y job.txt; el MSI o el .exe se quedan en download/
					QDir(downloads).removeRecursively();
			} else {
				fail(error);
			}
		}

		QMetaObject::invokeMethod(
			this,
			[this, module = req.module, installed = module, error, renamed,
			 source = !discoveredRepo.isEmpty() ? QStringLiteral("https://github.com/") + discoveredRepo
				  : req.detectModule        ? req.forumUrl
							    : QString()] {
				if (worker_.joinable())
					worker_.join();
				busy_ = false;
				if (error.isEmpty()) {
					// Queda como su fuente si no tenía una asignada (SPEC.md, sección 9c): el repo al que
					// mandó el foro, o la página del foro de una instalación nueva
					if (!source.isEmpty()) {
						Sources sources = Sources::load();
						if (!sources.byModule.contains(installed)) {
							sources.byModule.insert(installed, source);
							sources.save();
						}
					}
					// Lo que el usuario eligió para el plugin sigue con su nombre nuevo
					if (renamed) {
						Sources sources = Sources::load();
						if (sources.byModule.contains(module) &&
						    !sources.byModule.contains(installed)) {
							sources.byModule.insert(installed,
										sources.byModule.value(module));
							sources.save();
						}
						Settings s = Settings::load();
						if (s.channel.contains(module) && !s.channel.contains(installed)) {
							s.channel.insert(installed, s.channel.value(module));
							s.save();
						}
					}
					preparedAs_.insert(module, renamed ? module : installed);
					obs_log(LOG_INFO, "update for %s prepared as %s; applied when OBS closes",
						module.toUtf8().constData(), installed.toUtf8().constData());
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

QString UpdateService::pendingRename(const QString &module) const
{
	const QString target = readJob(module).value(QStringLiteral("module"));
	return target.compare(module, Qt::CaseInsensitive) == 0 ? QString() : target;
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

void UpdateService::appendInstallerCleanup(const UpdateRequest &req, QList<QPair<QString, QString>> &job, bool msi)
{
	for (const InstallerRecord &rec : installerRecords(req)) {
		if (rec.kind == QStringLiteral("msi")) {
			if (!msi) // un MSI reemplazado por zip se desinstala primero
				job.append({QStringLiteral("msiuninstall"), rec.key.section(QLatin1Char('\\'), -1)});
			continue;
		}
		job.append({QStringLiteral("unregister"), rec.key});
		// unins###.exe/.dat de Inno en la carpeta de OBS: solo el de esta entrada
		if (rec.kind == QStringLiteral("inno") &&
		    rec.uninstaller.contains(QStringLiteral("obs-studio"), Qt::CaseInsensitive)) {
			const QFileInfo exe(rec.uninstaller);
			for (const QString &ext : {QStringLiteral(".exe"), QStringLiteral(".dat")}) {
				const QString p = QDir(exe.absolutePath()).filePath(exe.completeBaseName() + ext);
				if (QFileInfo::exists(p))
					job.append({QStringLiteral("remove"), native(p)});
			}
		}
	}
}

bool UpdateService::writeJobFile(const QString &module, const QList<QPair<QString, QString>> &fields, QString *error)
{
	return writeJob(module, fields, error);
}

QString UpdateService::pluginsRootDir()
{
	return native(pluginsRoot());
}

QString UpdateService::pendingType(const QString &module) const
{
	return readJob(module).value(QStringLiteral("type"));
}

QString UpdateService::backupFix(const Backup &backup)
{
	QFile f(QDir(backup.dir).filePath(QStringLiteral("fix.txt")));
	if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
		return {};
	return QString::fromUtf8(f.readLine()).trimmed();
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
	// Un respaldo de limpieza (copia duplicada, carpeta suelta) se devuelve junto a lo que hay, sin quitarlo
	if (backupFix(backup) != QStringLiteral("clean")) {
		for (const QString &p : currentInstallPaths(current))
			job.append({QStringLiteral("remove"), p});
	}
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
