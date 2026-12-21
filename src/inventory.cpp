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

#include "inventory.hpp"

#include <obs-module.h>
#include <util/bmem.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

#include <algorithm>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace spm {

namespace {

#ifdef _WIN32
const QString kLibSuffix = QStringLiteral(".dll");
#elif defined(__APPLE__)
const QString kLibSuffix = QStringLiteral(".plugin");
#else
const QString kLibSuffix = QStringLiteral(".so");
#endif

// Solo letras y números, en minúsculas: "3D Effect 2" y "3d-effect-2" quedan iguales
QString normalize(const QString &s)
{
	QString out;
	out.reserve(s.size());
	for (const QChar c : s) {
		if (c.isLetterOrNumber())
			out += c.toLower();
	}
	return out;
}

QString moduleFromFile(QString file)
{
	file = QFileInfo(file).fileName();
	if (file.endsWith(kLibSuffix, Qt::CaseInsensitive))
		file.chop(kLibSuffix.size());
	return file;
}

QString nativePath(const QString &path)
{
	if (path.isEmpty())
		return path;
	return QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
}

bool samePath(const QString &a, const QString &b)
{
#ifdef _WIN32
	return QDir::cleanPath(a).compare(QDir::cleanPath(b), Qt::CaseInsensitive) == 0;
#else
	return QDir::cleanPath(a) == QDir::cleanPath(b);
#endif
}

bool isUnder(const QString &path, const QString &dir)
{
	if (dir.isEmpty())
		return false;
	const QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath()) + QLatin1Char('/');
	const QString d = QDir::cleanPath(QFileInfo(dir).absoluteFilePath()) + QLatin1Char('/');
#ifdef _WIN32
	return p.startsWith(d, Qt::CaseInsensitive);
#else
	return p.startsWith(d);
#endif
}

// ---------------------------------------------------------------------------
// Log: se lee una sola vez y se indexa (SPEC.md, sección 6)

struct LogIndex {
	QString path;
	QHash<QString, QString> versionByKey; // clave normalizada (etiqueta o módulo) -> versión
	QHash<QString, QString> failed;       // módulo -> línea del log
	QSet<QString> disabled;               // "Skipping module 'x', is disabled"
	QVector<QStringList> skipped;         // {módulo, ruta saltada, ruta cargada}
};

QString latestLogPath()
{
	// plugin_config/schnusky-plugin-manager/ -> ../../logs; también funciona con OBS portátil
	char *cfg = obs_module_config_path("");
	if (!cfg)
		return {};
	QDir dir(QString::fromUtf8(cfg));
	bfree(cfg);
	if (!dir.cdUp() || !dir.cdUp() || !dir.cd(QStringLiteral("logs")))
		return {};
	const QFileInfoList logs = dir.entryInfoList({QStringLiteral("*.txt")}, QDir::Files, QDir::Time);
	return logs.isEmpty() ? QString() : logs.first().absoluteFilePath();
}

LogIndex readLog()
{
	LogIndex idx;
	idx.path = latestLogPath();
	if (idx.path.isEmpty())
		return idx;

	QFile file(idx.path);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return idx;

	static const QRegularExpression timeRe(QStringLiteral("^\\d{2}:\\d{2}:\\d{2}\\.\\d{3}: "));
	static const QRegularExpression localeRe(QStringLiteral("^Failed to load '[^']*' text for module: '([^']+)'"));
	static const QRegularExpression initRe(QStringLiteral("^Failed to initialize module '([^']+)'"));
	static const QRegularExpression notLoadedRe(QStringLiteral("^Module '([^']+)' not loaded"));
	static const QRegularExpression newerRe(QStringLiteral("^Module '([^']+)' compiled with newer libobs"));
	static const QRegularExpression disabledRe(QStringLiteral("^Skipping module '([^']+)', is disabled"));
	static const QRegularExpression skipRe(
		QStringLiteral("^Skipping (?:legacy )?plugin '([^']+)' at '([^']+)', already loaded from '([^']+)'"));
	static const QRegularExpression tagRe(QStringLiteral("^\\[([^\\]]+)\\]"));
	// "version 1.2.3", "Version: 1.2.3", "v1.2.3"; de 2 a 4 números y sufijo de prerelease
	static const QRegularExpression versionRe(
		QStringLiteral("(?:\\bversion\\b[:\\s]*|\\bv)(\\d+(?:\\.\\d+){1,3}(?:-[0-9A-Za-z.]+)?)"),
		QRegularExpression::CaseInsensitiveOption);

	auto remember = [&idx](const QString &key, const QString &version) {
		const QString k = normalize(key);
		if (!k.isEmpty() && !idx.versionByKey.contains(k))
			idx.versionByKey.insert(k, version);
	};

	// El último módulo nombrado por una línea de OBS ("Failed to load 'es-ES' text for module")
	// se usa para las líneas sin etiqueta que le siguen ("ASIO plugin loaded successfully (version 1.0.0)")
	QString lastModule;

	QTextStream in(&file);
	in.setEncoding(QStringConverter::Utf8);
	while (!in.atEnd()) {
		QString line = in.readLine();
		const auto t = timeRe.match(line);
		if (t.hasMatch())
			line = line.mid(t.capturedLength());

		// Después de la lista de módulos ya no hay líneas de carga; lo que sigue son fuentes y filtros
		if (line.trimmed() == QStringLiteral("Loaded Modules:"))
			break;

		QRegularExpressionMatch m;
		if ((m = localeRe.match(line)).hasMatch()) {
			lastModule = moduleFromFile(m.captured(1));
			continue;
		}
		if ((m = initRe.match(line)).hasMatch() || (m = notLoadedRe.match(line)).hasMatch() ||
		    (m = newerRe.match(line)).hasMatch()) {
			idx.failed.insert(moduleFromFile(m.captured(1)), line);
			continue;
		}
		if ((m = disabledRe.match(line)).hasMatch()) {
			idx.disabled.insert(m.captured(1));
			continue;
		}
		if ((m = skipRe.match(line)).hasMatch()) {
			idx.skipped.append({m.captured(1), m.captured(2), m.captured(3)});
			continue;
		}

		const auto v = versionRe.match(line);
		if (!v.hasMatch())
			continue;
		const auto tag = tagRe.match(line);
		if (tag.hasMatch()) {
			QString name = tag.captured(1);
			if (name.endsWith(QLatin1Char(':')))
				name.chop(1);
			remember(name, v.captured(1));
		} else if (!lastModule.isEmpty() && line.contains(QStringLiteral("loaded"), Qt::CaseInsensitive)) {
			remember(lastModule, v.captured(1));
			lastModule.clear();
		}
	}
	return idx;
}

QString logVersion(const LogIndex &idx, const Plugin &p)
{
	QStringList keys{p.module, p.displayName};
	// "obs-backgroundremoval" puede escribir "[backgroundremoval]" y al revés
	for (const QString &prefix : {QStringLiteral("obs-"), QStringLiteral("obs_")}) {
		if (p.module.startsWith(prefix, Qt::CaseInsensitive))
			keys << p.module.mid(prefix.size());
	}
	for (const QString &k : keys) {
		const auto it = idx.versionByKey.constFind(normalize(k));
		if (it != idx.versionByKey.constEnd())
			return it.value();
	}
	return {};
}

// ---------------------------------------------------------------------------
// Manifest (SPEC.md, sección 6.1); lo mismo que lee libobs/obs-module.c

void readManifest(Plugin &p)
{
	if (p.dataPath.isEmpty())
		return;
	QFile file(QDir(p.dataPath).filePath(QStringLiteral("manifest.json")));
	if (!file.open(QIODevice::ReadOnly))
		return;
	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
	if (!doc.isObject())
		return;
	const QJsonObject obj = doc.object();
	p.hasManifest = true;
	const QString name = obj.value(QStringLiteral("display_name")).toString();
	if (!name.isEmpty())
		p.displayName = name;
	const QString version = obj.value(QStringLiteral("version")).toString();
	if (!version.isEmpty()) {
		p.version = version;
		p.versionSource = VersionSource::Manifest;
	}
	p.repository = obj.value(QStringLiteral("urls")).toObject().value(QStringLiteral("repository")).toString();
}

// ---------------------------------------------------------------------------
// VERSIONINFO (SPEC.md, sección 6.3)

#ifdef _WIN32
QString queryVersionString(const QByteArray &block, const wchar_t *lang, const wchar_t *key)
{
	std::wstring sub = std::wstring(L"\\StringFileInfo\\") + lang + L"\\" + key;
	void *value = nullptr;
	UINT len = 0;
	if (!VerQueryValueW(block.constData(), sub.c_str(), &value, &len) || !value || len == 0)
		return {};
	return QString::fromWCharArray(static_cast<const wchar_t *>(value)).trimmed();
}
#endif

// Devuelve la versión del producto si es creíble; vacía si no hay o si es la de OBS
QString fileVersion(const QString &path, const QString &obsVersion)
{
#ifdef _WIN32
	const std::wstring wpath = QDir::toNativeSeparators(path).toStdWString();
	DWORD handle = 0;
	const DWORD size = GetFileVersionInfoSizeW(wpath.c_str(), &handle);
	if (size == 0)
		return {};
	QByteArray block(static_cast<qsizetype>(size), Qt::Uninitialized);
	if (!GetFileVersionInfoW(wpath.c_str(), 0, size, block.data()))
		return {};

	struct Translation {
		WORD language;
		WORD codepage;
	};
	Translation *tr = nullptr;
	UINT trLen = 0;
	if (!VerQueryValueW(block.constData(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&tr), &trLen) ||
	    !tr || trLen < sizeof(Translation))
		return {};
	wchar_t lang[16];
	swprintf(lang, 16, L"%04x%04x", tr->language, tr->codepage);

	const QString product = queryVersionString(block, lang, L"ProductName");
	const QString company = queryVersionString(block, lang, L"CompanyName");
	QString version = queryVersionString(block, lang, L"ProductVersion");
	// .NET deja "1.0.0+<commit>" si el autor no la define (xObsBrowserAutoRefresh 1.2); FileVersion sí es la real
	if (version.isEmpty() || version.contains(QLatin1Char('+')))
		version = queryVersionString(block, lang, L"FileVersion");

	// Compilado dentro del árbol de OBS (jrDockie 1.5 decía "OBS Studio 32.0.1"): no es su versión
	if (product.compare(QStringLiteral("OBS Studio"), Qt::CaseInsensitive) == 0 ||
	    company.compare(QStringLiteral("OBS Project"), Qt::CaseInsensitive) == 0)
		return {};
	if (!obsVersion.isEmpty() && version.startsWith(obsVersion.section(QLatin1Char('-'), 0, 0)))
		return {};
	return version;
#else
	Q_UNUSED(path);
	Q_UNUSED(obsVersion);
	return {};
#endif
}

void resolveVersion(Plugin &p, const LogIndex &log, const QString &obsVersion)
{
	if (p.origin == Origin::Core) {
		p.version = obsVersion;
		p.versionSource = VersionSource::Core;
		return;
	}
	if (p.versionSource == VersionSource::Manifest)
		return;
	if (const QString v = logVersion(log, p); !v.isEmpty()) {
		p.version = v;
		p.versionSource = VersionSource::Log;
		return;
	}
	if (const QString v = fileVersion(p.binaryPath, obsVersion); !v.isEmpty()) {
		p.version = v;
		p.versionSource = VersionSource::FileInfo;
	}
}

// ---------------------------------------------------------------------------
// Rutas de instalación

struct Locations {
	QStringList pluginRoots; // carpetas con una subcarpeta por plugin (ProgramData, %APPDATA%)
	QString obsPluginsDir;   // obs-plugins\64bit de la instalación (núcleo y plugins viejos)
};

Origin originFor(const QString &binary, const QString &module, const Locations &loc)
{
	const QFileInfo fi(binary);
	for (const QString &root : loc.pluginRoots) {
		if (!isUnder(binary, root))
			continue;
		const QString moduleDir = QDir(root).filePath(module);
		if (samePath(fi.absolutePath(), moduleDir))
			return Origin::New;
		if (samePath(fi.absolutePath(), QDir(moduleDir).filePath(QStringLiteral("bin/64bit"))))
			return Origin::Legacy;
	}
	if (!loc.obsPluginsDir.isEmpty() && samePath(fi.absolutePath(), loc.obsPluginsDir))
		return Origin::ProgramFiles;
	return Origin::Other;
}

struct ModuleInfo {
	QString module;
	QString name;
	QString binary;
	QString data;
	bool core;
};

// Módulos de OBS que solo inician con la GPU de su marca
bool hardwareEncoder(const QString &module)
{
	QString m = module.toLower();
	if (m.endsWith(QStringLiteral(".dll")) || m.endsWith(QStringLiteral(".so")))
		m = m.section(QLatin1Char('.'), 0, -2);
	return m == QStringLiteral("enc-amf") || m == QStringLiteral("obs-qsv11") || m == QStringLiteral("obs-nvenc");
}

ModuleInfo describe(obs_module_t *mod)
{
	ModuleInfo info;
	info.module = moduleFromFile(QString::fromUtf8(obs_get_module_file_name(mod)));
	const char *name = obs_get_module_name(mod);
	info.name = name && *name ? QString::fromUtf8(name) : info.module;
	info.binary = nativePath(QString::fromUtf8(obs_get_module_binary_path(mod)));
	const char *data = obs_get_module_data_path(mod);
	info.data = data && *data ? nativePath(QString::fromUtf8(data)) : QString();
	info.core = obs_is_core_module(mod);
	return info;
}

Plugin makePlugin(const ModuleInfo &info, LoadState state, const Locations &loc)
{
	Plugin p;
	p.module = info.module;
	p.displayName = info.name;
	p.binaryPath = info.binary;
	p.dataPath = info.data;
	p.state = state;
	p.origin = info.core ? Origin::Core : originFor(info.binary, info.module, loc);
	return p;
}

} // namespace

Inventory collect()
{
	Inventory inv;
	inv.obsVersion = QString::fromUtf8(obs_get_version_string());

	const LogIndex log = readLog();
	inv.logPath = nativePath(log.path);

	Locations loc;
	QVector<ModuleInfo> loaded;
	obs_enum_modules([](void *param,
			    obs_module_t *mod) { static_cast<QVector<ModuleInfo> *>(param)->append(describe(mod)); },
			 &loaded);
#ifdef _WIN32
	// obs-plugins\64bit, la carpeta vieja de plugins, junto a bin\64bit\obs64.exe. Desde OBS 33 el núcleo vive
	// en core\<módulo>\, así que ya no sirve deducirla de un módulo del núcleo
	const QDir appDir(QCoreApplication::applicationDirPath());
	const QString legacyDir = appDir.absoluteFilePath(QStringLiteral("../../obs-plugins/64bit"));
	if (QFileInfo(legacyDir).isDir())
		loc.obsPluginsDir = QDir::cleanPath(legacyDir);
#else
	for (const ModuleInfo &m : loaded) {
		if (m.core && !m.binary.isEmpty()) {
			loc.obsPluginsDir = QFileInfo(m.binary).absolutePath();
			break;
		}
	}
#endif
#ifdef _WIN32
	for (const char *env : {"ProgramData", "APPDATA"}) {
		const QString base = qEnvironmentVariable(env);
		if (base.isEmpty())
			continue;
		const QString root = QDir(base).filePath(QStringLiteral("obs-studio/plugins"));
		if (QFileInfo(root).isDir())
			loc.pluginRoots << QDir(root).absolutePath();
	}
#endif
	inv.obsPluginsDir = nativePath(loc.obsPluginsDir);
	for (const QString &root : loc.pluginRoots)
		inv.pluginRoots << nativePath(root);

	QSet<QString> known;
	for (const ModuleInfo &m : loaded) {
		inv.plugins.append(makePlugin(m, LoadState::Loaded, loc));
		known.insert(m.module.toLower());
	}

	// Lo que OBS no cargó: lo que dice el log y lo que hay en disco
	auto addUnloaded = [&](const QString &module, const QString &binary) {
		if (known.contains(module.toLower()))
			return;
		known.insert(module.toLower());
		const QByteArray name = module.toUtf8();
		obs_module_t *disabled = obs_get_disabled_module(name.constData());
		LoadState state = LoadState::NotLoaded;
		if (log.failed.contains(module))
			state = LoadState::Failed;
		else if (log.disabled.contains(module))
			state = LoadState::Disabled;

		Plugin p;
		if (disabled) {
			p = makePlugin(describe(disabled), state, loc);
			if (state == LoadState::NotLoaded)
				state = LoadState::Disabled;
			p.state = state;
		} else {
			if (binary.isEmpty())
				return; // solo en el log y sin archivo: nada que mostrar
			ModuleInfo info{module, module, nativePath(binary), QString(), false};
			const QString dir = QFileInfo(binary).absolutePath();
			const QString data = QDir(dir).filePath(QStringLiteral("data"));
			const QString legacyData = QDir(dir).filePath(QStringLiteral("../../data"));
			if (QFileInfo(data).isDir())
				info.data = nativePath(data);
			else if (QFileInfo(legacyData).isDir())
				info.data = nativePath(legacyData);
			p = makePlugin(info, state, loc);
		}
		p.failReason = log.failed.value(module);
		inv.plugins.append(p);
	};

	for (auto it = log.failed.constBegin(); it != log.failed.constEnd(); ++it)
		addUnloaded(it.key(), QString());
	for (const QString &m : log.disabled)
		addUnloaded(m, QString());

	// Recorrido de plugins\ (ProgramData y %APPDATA%)
	for (const QString &root : loc.pluginRoots) {
		const QFileInfoList dirs = QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
		for (const QFileInfo &d : dirs) {
			const QString module = d.fileName();
			const QString rootDll = QDir(d.absoluteFilePath()).filePath(module + kLibSuffix);
			const QString legacyDll =
				QDir(d.absoluteFilePath()).filePath(QStringLiteral("bin/64bit/") + module + kLibSuffix);
			const bool hasRoot = QFileInfo::exists(rootDll);
			const bool hasLegacy = QFileInfo::exists(legacyDll);

			if (!hasRoot && !hasLegacy) {
				// Una DLL con otro nombre (libimage-reaction.dll en image-reaction\): OBS no la carga
				const QStringList dlls =
					QDir(d.absoluteFilePath())
						.entryList({QStringLiteral("*") + kLibSuffix}, QDir::Files);
				inv.problems.append({ProblemKind::StrayFolder,
						     module,
						     {nativePath(d.absoluteFilePath())},
						     dlls.join(QStringLiteral(", "))});
				continue;
			}
			if (hasRoot && hasLegacy) {
				inv.problems.append({ProblemKind::Duplicate,
						     module,
						     {nativePath(legacyDll), nativePath(rootDll)},
						     {}});
			}
			addUnloaded(module, hasRoot ? rootDll : legacyDll);
		}
	}

	// Duplicados que vio OBS entre ubicaciones distintas (ProgramData contra Program Files)
	for (const QStringList &s : log.skipped) {
		const QString skippedPath = nativePath(s[1]);
		const bool already = std::any_of(inv.problems.cbegin(), inv.problems.cend(), [&](const Problem &pr) {
			return pr.kind == ProblemKind::Duplicate && !pr.paths.isEmpty() &&
			       samePath(pr.paths[0], skippedPath);
		});
		if (!already)
			inv.problems.append({ProblemKind::Duplicate, s[0], {skippedPath, nativePath(s[2])}, {}});
	}

	// Un módulo duplicado ya sale como tal; no repetirlo como "legado"
	QSet<QString> duplicated;
	for (const Problem &pr : inv.problems) {
		if (pr.kind == ProblemKind::Duplicate)
			duplicated.insert(pr.module.toLower());
	}

	// Versiones y problemas por plugin
	for (Plugin &p : inv.plugins) {
		readManifest(p);
		resolveVersion(p, log, inv.obsVersion);

		// Los codificadores por hardware de OBS no inician sin su GPU: es normal, no un error
		if (p.state == LoadState::Failed && hardwareEncoder(p.module)) {
			p.origin = Origin::Core;
			inv.problems.append({ProblemKind::NoHardware, p.module, {p.binaryPath}, p.failReason});
			continue;
		}
		if (p.origin == Origin::Core)
			continue;
		if (p.origin == Origin::Legacy && !duplicated.contains(p.module.toLower()))
			inv.problems.append({ProblemKind::Legacy, p.module, {p.binaryPath}, {}});
#ifdef _WIN32
		if (p.origin == Origin::ProgramFiles)
			inv.problems.append({ProblemKind::ProgramFiles, p.module, {p.binaryPath}, {}});
#endif
		if (p.state == LoadState::Failed)
			inv.problems.append({ProblemKind::FailedToLoad, p.module, {p.binaryPath}, p.failReason});
		if (!p.hasManifest)
			inv.problems.append({ProblemKind::NoManifest, p.module, {p.binaryPath}, {}});
	}

	std::sort(inv.plugins.begin(), inv.plugins.end(), [](const Plugin &a, const Plugin &b) {
		const bool ac = a.origin == Origin::Core, bc = b.origin == Origin::Core;
		if (ac != bc)
			return !ac; // núcleo al final
		return a.displayName.compare(b.displayName, Qt::CaseInsensitive) < 0;
	});
	std::stable_sort(inv.problems.begin(), inv.problems.end(),
			 [](const Problem &a, const Problem &b) { return int(a.kind) < int(b.kind); });
	return inv;
}

} // namespace spm
