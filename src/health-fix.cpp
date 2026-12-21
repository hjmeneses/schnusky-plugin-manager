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

#include "health-fix.hpp"
#include "updater.hpp"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QCoreApplication>
#include <QDirIterator>
#include <QLocale>
#include <QPointer>
#include <QSet>

#include <atomic>
#include <mutex>
#include <thread>

namespace spm {

namespace {

QString native(const QString &path)
{
	return QDir::toNativeSeparators(QDir::cleanPath(path));
}

bool samePath(const QString &a, const QString &b)
{
	return QDir::cleanPath(a).compare(QDir::cleanPath(b), Qt::CaseInsensitive) == 0;
}

bool isUnder(const QString &path, const QString &dir)
{
	if (dir.isEmpty())
		return false;
	const QString p = QDir::cleanPath(QFileInfo(path).absoluteFilePath()) + QLatin1Char('/');
	const QString d = QDir::cleanPath(QFileInfo(dir).absoluteFilePath()) + QLatin1Char('/');
	return p.startsWith(d, Qt::CaseInsensitive);
}

const Plugin *pluginOf(const Inventory &inv, const QString &module)
{
	for (const Plugin &p : inv.plugins) {
		if (p.module.compare(module, Qt::CaseInsensitive) == 0)
			return &p;
	}
	return nullptr;
}

// Lo que hay en obs-plugins\64bit además de los plugins: DLL de apoyo y carpetas. Qué usa cada plugin se sabe
// de dos formas, en cadena desde su DLL:
//   - la tabla de importaciones (normales y diferidas): exacta, Windows no carga el plugin sin ellas
//   - el nombre como texto (LoadLibrary con un nombre armado, rutas a una carpeta): solo "posiblemente"
// Cuentan todos los plugins, estén donde estén: uno de ProgramData también puede depender de algo de aquí
struct ProgramFilesScan {
	struct Refs {
		QStringList imports; // DLL importadas (minúsculas)
		QStringList text;    // entradas nombradas como texto (minúsculas)
		bool module = false; // exporta obs_module_load: es un plugin
	};

	QString dir;
	QHash<QString, QString> entries;           // nombre en minúsculas -> nombre real
	QHash<QString, QString> inFolder;          // DLL dentro de una carpeta-entrada -> la carpeta
	QHash<QString, QHash<QString, bool>> uses; // módulo en minúsculas -> entrada -> ¿importada en cadena?
	QHash<QString, int> users;                 // entrada -> cuántos plugins la usan
	QHash<QString, Refs> cache;                // archivo -> lo que contiene
	QStringList names;                         // lo que se busca como texto: claves de entries y sus alias
	QHash<QString, QString> alias;             // turbojpeg -> turbojpeg.dll: LoadLibrary sin extensión
	const std::atomic<bool> *stop = nullptr;

	bool stopped() const { return stop && stop->load(); }

	void setNames()
	{
		alias.clear();
		for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
			if (!it.key().endsWith(QStringLiteral(".dll")))
				continue;
			const QString stem = it.key().chopped(4);
			if (!stem.isEmpty() && !entries.contains(stem))
				alias.insert(stem, it.key());
		}
		names = entries.keys() + alias.keys();
	}

	Refs refsOf(const QString &file)
	{
		const QString key = QDir::cleanPath(file).toLower();
		const auto it = cache.constFind(key);
		if (it != cache.constEnd())
			return *it;
		Refs r;
		QFile f(file);
		if (f.open(QIODevice::ReadOnly)) {
			const qint64 size = f.size();
			uchar *mem = f.map(0, size);
			const QByteArray data =
				mem ? QByteArray::fromRawData(reinterpret_cast<const char *>(mem), qsizetype(size))
				    : f.readAll();
			r.imports = importedDlls(data);
			r.text = referencedNames(data, names);
			r.module = data.contains("obs_module_load");
			if (mem)
				f.unmap(mem);
		}
		cache.insert(key, r);
		return r;
	}

	void build(const Inventory &inv)
	{
		dir = inv.obsPluginsDir;
		if (dir.isEmpty())
			return;
		QSet<QString> modules;
		QList<QPair<QString, QString>> roots; // módulo en minúsculas, DLL
		for (const Plugin &p : inv.plugins) {
			modules.insert(p.module.toLower());
			if (!p.binaryPath.isEmpty() && QFileInfo::exists(p.binaryPath))
				roots.append({p.module.toLower(), p.binaryPath});
		}
		const QFileInfoList list = QDir(dir).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
		QList<QFileInfo> folders;
		for (const QFileInfo &fi : list) {
			const QString lower = fi.fileName().toLower();
			if (fi.isDir()) {
				// Una carpeta con su propia <nombre>.dll, o que se llama como un plugin, es un plugin puesto
				// ahí por error (obs-composite-blur\ completo), no algo que use otro
				if (modules.contains(lower) ||
				    QFileInfo::exists(QDir(fi.absoluteFilePath())
							      .filePath(fi.fileName() + QStringLiteral(".dll"))))
					continue;
				entries.insert(lower, fi.fileName());
				folders.append(fi);
				continue;
			}
			// Solo DLL de apoyo: el .pdb va con su DLL y lo demás no lo carga nadie
			if (fi.suffix().compare(QStringLiteral("dll"), Qt::CaseInsensitive) != 0 ||
			    modules.contains(fi.completeBaseName().toLower()))
				continue;
			entries.insert(lower, fi.fileName());
		}
		setNames();

		// Un plugin que OBS no lista (no cargó y no está en el log) también es un plugin, no una DLL de apoyo
		for (const QString &name : names) {
			if (!name.endsWith(QStringLiteral(".dll")))
				continue;
			const QString file = QDir(dir).filePath(entries.value(name));
			if (refsOf(file).module) {
				entries.remove(name);
				roots.append({QFileInfo(file).completeBaseName().toLower(), file});
			}
		}
		setNames();
		cache.clear(); // los textos se buscaron con la lista vieja
		for (const QFileInfo &folder : folders) {
			QDirIterator it(folder.absoluteFilePath(), {QStringLiteral("*.dll")}, QDir::Files,
					QDirIterator::Subdirectories);
			while (it.hasNext()) {
				const QString inner = QFileInfo(it.next()).fileName().toLower();
				if (!entries.contains(inner))
					inFolder.insert(inner, folder.fileName().toLower());
			}
		}

		for (const auto &root : roots) {
			if (stopped())
				return;
			QHash<QString, bool> &got = uses[root.first];
			QList<QPair<QString, bool>> queue{{root.second, true}};
			auto mark = [&](const QString &name, bool strong) {
				const auto it = got.constFind(name);
				if (it != got.constEnd() && (*it || !strong))
					return; // ya estaba, igual o más fuerte
				got.insert(name, strong);
				if (name.endsWith(QStringLiteral(".dll")))
					queue.append({QDir(dir).filePath(entries.value(name)), strong});
			};
			while (!queue.isEmpty()) {
				const auto [file, strong] = queue.takeFirst();
				const Refs r = refsOf(file);
				for (const QString &imp : r.imports) {
					if (entries.contains(imp))
						mark(imp, strong);
					else if (inFolder.contains(imp))
						mark(inFolder.value(imp), strong);
				}
				for (const QString &found : r.text) {
					const QString name = alias.value(found, found);
					if (entries.contains(name) && !r.imports.contains(name))
						mark(name, false);
				}
			}
		}
		for (auto it = uses.constBegin(); it != uses.constEnd(); ++it) {
			for (auto n = it->constBegin(); n != it->constEnd(); ++n)
				users[n.key()] += 1;
		}
	}
};
FixPlan basePlan(const Problem &pr, const Inventory &inv)
{
	FixPlan plan;
	plan.problem = pr;
	plan.module = pr.module;
	const Plugin *p = pluginOf(inv, pr.module);
	plan.name = p ? p->displayName : pr.module;
	plan.version = p ? p->version : QString();
	if (UpdateService::instance()->pendingModules().contains(pr.module, Qt::CaseInsensitive))
		plan.error = FixError::Pending;
	return plan;
}

UpdateRequest requestFor(const Plugin &p)
{
	UpdateRequest req;
	req.module = p.module;
	req.displayName = p.displayName;
	req.installedVersion = p.version;
	req.binaryPath = p.binaryPath;
	req.dataPath = p.dataPath;
	req.origin = p.origin;
	return req;
}

// plugins\<m>\bin\64bit\<m>.dll -> plugins\<m>\<m>.dll; lo demás de plugins\<m>\ (data\…) se queda igual
void planLegacy(FixPlan &plan, const Plugin &p)
{
	const QDir bin = QFileInfo(p.binaryPath).absoluteDir();
	const QString folder = native(QDir(bin.absolutePath()).absoluteFilePath(QStringLiteral("../..")));
	plan.type = QStringLiteral("move");
	plan.target = folder;
	for (const QFileInfo &fi : bin.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
		plan.copies.append({native(fi.absoluteFilePath()), fi.fileName()});
	for (const QFileInfo &fi :
	     QDir(folder).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
		if (fi.fileName().compare(QStringLiteral("bin"), Qt::CaseInsensitive) != 0)
			plan.copies.append({native(fi.absoluteFilePath()), fi.fileName()});
	}
	plan.removes << folder;
	plan.moved << QStringLiteral("bin\\64bit\\") + QFileInfo(p.binaryPath).fileName();
	const QVector<InstallerRecord> recs = UpdateService::installerRecords(requestFor(p));
	if (!recs.isEmpty())
		plan.installerNote = recs.first().name;
}

void planProgramFiles(FixPlan &plan, const Plugin &p, ProgramFilesScan &scan)
{
	const UpdateRequest req = requestFor(p);
	for (const InstallerRecord &rec : UpdateService::installerRecords(req)) {
		if (rec.kind == QStringLiteral("msi")) {
			// Moverlo a escondidas de su MSI: una reparación lo volvería a poner
			plan.error = FixError::Msi;
			return;
		}
	}
	plan.type = QStringLiteral("move");
	plan.target = native(QDir(UpdateService::pluginsRootDir()).filePath(p.module));
	plan.admin = true;

	const QFileInfo dll(p.binaryPath);
	auto moveFile = [&plan](const QString &path, const QString &rel) {
		plan.copies.append({native(path), rel});
		plan.removes << native(path);
		plan.moved << rel;
	};
	moveFile(dll.absoluteFilePath(), dll.fileName());
	const QString pdb = QDir(dll.absolutePath()).filePath(p.module + QStringLiteral(".pdb"));
	if (QFileInfo::exists(pdb))
		moveFile(pdb, QFileInfo(pdb).fileName());

	// Lo que usa: se mueve si es solo suyo y lo importa (en cadena). Se copia y se queda si lo usa otro plugin,
	// o si una DLL solo aparece como texto: puede ser una coincidencia ("density") y no se quita a ciegas
	const QHash<QString, bool> uses = scan.uses.value(p.module.toLower());
	for (auto use = uses.constBegin(); use != uses.constEnd(); ++use) {
		const QString &name = use.key();
		const QString real = scan.entries.value(name);
		const QString path = QDir(scan.dir).filePath(real);
		QStringList files{path};
		if (real.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive)) {
			const QString depPdb =
				QDir(scan.dir).filePath(QFileInfo(real).completeBaseName() + QStringLiteral(".pdb"));
			if (QFileInfo::exists(depPdb))
				files << depPdb;
		}
		const bool isDll = real.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive);
		const bool shared = scan.users.value(name) > 1 || (isDll && !use.value());
		for (const QString &f : files) {
			plan.copies.append({native(f), QFileInfo(f).fileName()});
			if (!shared)
				plan.removes << native(f);
		}
		(shared ? plan.shared : plan.moved) << real;
	}

	// data\obs-plugins\<m>\ -> plugins\<m>\data\ (solo si se llama como el módulo: no es de otro)
	const QFileInfo data(p.dataPath);
	if (data.isDir() && data.fileName().compare(p.module, Qt::CaseInsensitive) == 0) {
		plan.copies.append({native(data.absoluteFilePath()), QStringLiteral("data")});
		plan.removes << native(data.absoluteFilePath());
		plan.moved << QStringLiteral("data");
	}
	// Una carpeta que ya estuviera en el destino se respalda y se reemplaza
	if (QFileInfo(plan.target).isDir())
		plan.removes << plan.target;

	// Su instalador (Inno u otro) deja de describir lo que hay: fuera su registro, respaldado
	UpdateService::appendInstallerCleanup(req, plan.installerJob, true);
	for (const InstallerRecord &rec : UpdateService::installerRecords(req))
		plan.installers << rec.name;
}

// paths[0] es la copia que OBS salta, paths[1] la que carga
void planDuplicate(FixPlan &plan, const Inventory &inv)
{
	const QString skipped = plan.problem.paths.value(0);
	const QString loaded = plan.problem.paths.value(1);
	plan.type = QStringLiteral("clean");
	plan.version = QStringLiteral("duplicate");
	if (!QFileInfo::exists(skipped)) {
		plan.error = FixError::Missing;
		plan.errorDetail = skipped;
		return;
	}
	for (const QString &root : inv.pluginRoots) {
		if (!isUnder(skipped, root))
			continue;
		const QString rel = QDir(root).relativeFilePath(skipped);
		const QString folder = native(QDir(root).filePath(rel.section(QLatin1Char('/'), 0, 0)));
		plan.target = folder;
		if (isUnder(loaded, folder)) {
			// Las dos en la misma carpeta: sobra bin\ (OBS carga la de la raíz)
			const QString bin = native(QDir(folder).filePath(QStringLiteral("bin")));
			plan.removes << bin;
			plan.moved << QStringLiteral("bin\\");
		} else {
			plan.removes << folder;
			plan.moved << folder;
		}
		return;
	}
	if (!inv.obsPluginsDir.isEmpty() && samePath(QFileInfo(skipped).absolutePath(), inv.obsPluginsDir)) {
		plan.target = native(QFileInfo(loaded).absolutePath());
		plan.admin = true;
		plan.removes << native(skipped);
		plan.moved << QFileInfo(skipped).fileName();
		const QString pdb = QDir(inv.obsPluginsDir).filePath(plan.module + QStringLiteral(".pdb"));
		if (QFileInfo::exists(pdb)) {
			plan.removes << native(pdb);
			plan.moved << QFileInfo(pdb).fileName();
		}
		// Su data\obs-plugins\<m>\ también sobra, si la copia que carga OBS no la usa
		const QString data =
			native(QDir(inv.obsPluginsDir)
				       .absoluteFilePath(QStringLiteral("../../data/obs-plugins/") + plan.module));
		const Plugin *p = pluginOf(inv, plan.module);
		if (QFileInfo(data).isDir() && !(p && samePath(p->dataPath, data))) {
			plan.removes << data;
			plan.moved << QStringLiteral("data\\obs-plugins\\") + plan.module;
		}
		return;
	}
	plan.error = FixError::NotSupported;
	plan.errorDetail = skipped;
}

} // namespace

bool fixable(ProblemKind kind)
{
#ifdef _WIN32
	return kind == ProblemKind::Duplicate || kind == ProblemKind::Legacy || kind == ProblemKind::ProgramFiles ||
	       kind == ProblemKind::StrayFolder || kind == ProblemKind::OrphanDll;
#else
	Q_UNUSED(kind);
	return false;
#endif
}

QStringList referencedNames(const QByteArray &data, const QStringList &candidates)
{
	QSet<QByteArray> wanted;
	qsizetype minLen = 1 << 20, maxLen = 0;
	for (const QString &c : candidates) {
		const QByteArray b = c.toLower().toUtf8();
		wanted.insert(b);
		minLen = qMin(minLen, b.size());
		maxLen = qMax(maxLen, b.size());
	}
	QStringList found;
	if (wanted.isEmpty())
		return found;

	auto isTokenChar = [](uchar c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
		       c == '_' || c == '-' || c == '+';
	};
	QByteArray token;
	token.reserve(maxLen + 1);
	auto flush = [&] {
		if (token.size() >= minLen && token.size() <= maxLen) {
			const QByteArray lower = token.toLower();
			if (wanted.contains(lower)) {
				const QString name = QString::fromUtf8(lower);
				if (!found.contains(name))
					found << name;
			}
		}
		token.clear();
	};
	auto push = [&](uchar c) {
		if (token.size() <= maxLen) // más largo que cualquier nombre: ya no puede ser uno
			token.append(char(c));
	};

	const auto *d = reinterpret_cast<const uchar *>(data.constData());
	const qsizetype n = data.size();
	// ASCII y UTF-8
	for (qsizetype i = 0; i < n; ++i) {
		if (isTokenChar(d[i]))
			push(d[i]);
		else
			flush();
	}
	flush();
	// UTF-16LE (LoadLibraryW, rutas de Qt): en posiciones pares y en impares
	for (qsizetype start = 0; start < 2; ++start) {
		for (qsizetype i = start; i + 1 < n; i += 2) {
			if (d[i + 1] == 0 && isTokenChar(d[i]))
				push(d[i]);
			else
				flush();
		}
		flush();
	}
	return found;
}

QVector<FixPlan> planFixes(const QVector<Problem> &problems, const Inventory &inv, const std::atomic<bool> *stop)
{
	QVector<FixPlan> plans;
	ProgramFilesScan scan;
	scan.stop = stop;
	bool scanned = false;
	for (const Problem &pr : problems) {
		FixPlan plan = basePlan(pr, inv);
		if (!fixable(pr.kind)) {
			plan.error = FixError::NotSupported;
		} else if (plan.error == FixError::None) {
			const Plugin *p = pluginOf(inv, pr.module);
			switch (pr.kind) {
			case ProblemKind::Legacy:
				if (p)
					planLegacy(plan, *p);
				else
					plan.error = FixError::Missing;
				break;
			case ProblemKind::ProgramFiles:
				if (!p) {
					plan.error = FixError::Missing;
					break;
				}
				if (!scanned) {
					scan.build(inv);
					scanned = true;
				}
				planProgramFiles(plan, *p, scan);
				break;
			case ProblemKind::Duplicate:
				planDuplicate(plan, inv);
				break;
			case ProblemKind::StrayFolder:
				plan.type = QStringLiteral("clean");
				plan.version = QStringLiteral("stray");
				plan.target = native(pr.paths.value(0));
				plan.removes << plan.target;
				plan.moved << plan.target;
				plan.strayDlls = pr.detail;
				break;
			case ProblemKind::OrphanDll: {
				// Se quita con su .pdb; queda en los respaldos (sin plugin dueño: se devuelve desde el rescate)
				const QString path = native(pr.paths.value(0));
				plan.type = QStringLiteral("clean");
				plan.version = QStringLiteral("orphan");
				plan.target = native(inv.obsPluginsDir);
				plan.admin = true;
				if (!QFileInfo::exists(path)) {
					plan.error = FixError::Missing;
					plan.errorDetail = path;
					break;
				}
				plan.removes << path;
				plan.moved << QFileInfo(path).fileName();
				const QFileInfo fi(path);
				if (fi.isFile()) {
					const QString pdb = fi.absoluteDir().filePath(fi.completeBaseName() +
										      QStringLiteral(".pdb"));
					if (QFileInfo::exists(pdb)) {
						plan.removes << native(pdb);
						plan.moved << QFileInfo(pdb).fileName();
					}
				}
				break;
			}
			default:
				plan.error = FixError::NotSupported;
				break;
			}
			if (plan.error == FixError::None) {
				for (const auto &c : plan.copies) {
					if (!QFileInfo::exists(c.first)) {
						plan.error = FixError::Missing;
						plan.errorDetail = c.first;
						break;
					}
				}
			}
		}
		plans.append(plan);
	}
	return plans;
}

bool scheduleFix(const FixPlan &plan, QString *error)
{
	if (plan.error != FixError::None || plan.type.isEmpty() || plan.target.isEmpty()) {
		if (error)
			*error = QStringLiteral("nothing to fix");
		return false;
	}
	QList<QPair<QString, QString>> job{
		{QStringLiteral("type"), plan.type},
		{QStringLiteral("fix"), plan.type},
		{QStringLiteral("module"), plan.module},
		{QStringLiteral("name"), plan.name},
		{QStringLiteral("version"), plan.version},
		{QStringLiteral("oldVersion"), plan.version.isEmpty() ? QStringLiteral("unknown") : plan.version},
		{QStringLiteral("target"), plan.target},
	};
	for (const auto &c : plan.copies)
		job.append({QStringLiteral("copy"), c.first + QLatin1Char('|') + c.second});
	for (const QString &r : plan.removes)
		job.append({QStringLiteral("remove"), r});
	job.append(plan.installerJob);
	return UpdateService::writeJobFile(plan.module, job, error);
}

namespace {
// Lectura de un PE en memoria, sin cargarlo: cabeceras, secciones y directorios
class PeView {
public:
	explicit PeView(const QByteArray &data) : d(reinterpret_cast<const uchar *>(data.constData())), n(data.size())
	{
		if (n < 0x40 || d[0] != 'M' || d[1] != 'Z')
			return;
		const qsizetype pe = u32(0x3C);
		if (pe <= 0 || pe + 24 > n || u32(pe) != 0x00004550) // "PE\0\0"
			return;
		const quint32 sections = u16(pe + 6);
		const qsizetype optSize = u16(pe + 20);
		const qsizetype opt = pe + 24;
		const quint32 magic = u16(opt);
		if (magic != 0x10B && magic != 0x20B)
			return;
		dirs = opt + (magic == 0x20B ? 112 : 96);
		dirCount = u32(opt + (magic == 0x20B ? 108 : 92));
		for (quint32 i = 0; i < sections && i < 96; ++i) {
			const qsizetype s = opt + optSize + qsizetype(i) * 40;
			if (s + 40 > n)
				break;
			secs.append({u32(s + 12), qMax(u32(s + 8), u32(s + 16)), u32(s + 20)});
		}
		ok = true;
	}

	bool ok = false;

	quint32 u16(qsizetype o) const { return o >= 0 && o + 2 <= n ? quint32(d[o] | d[o + 1] << 8) : 0; }
	quint32 u32(qsizetype o) const
	{
		return o >= 0 && o + 4 <= n ? quint32(d[o]) | quint32(d[o + 1]) << 8 | quint32(d[o + 2]) << 16 |
						      quint32(d[o + 3]) << 24
					    : 0;
	}
	uchar byte(qsizetype o) const { return o >= 0 && o < n ? d[o] : 0; }
	qsizetype size() const { return n; }

	qsizetype offset(quint32 rva) const
	{
		for (const Section &s : secs) {
			if (rva >= s.va && rva < s.va + s.size) {
				const qsizetype o = qsizetype(rva - s.va) + s.raw;
				return o < n ? o : -1;
			}
		}
		return -1;
	}
	// RVA del directorio i (0 exportaciones, 1 importaciones, 13 diferidas); 0 si no hay
	quint32 dir(quint32 i) const { return ok && dirCount > i ? u32(dirs + qsizetype(i) * 8) : 0; }
	QString name(quint32 rva) const
	{
		const qsizetype o = offset(rva);
		if (o < 0)
			return QString();
		qsizetype e = o;
		while (e < n && d[e] != 0 && e - o < 260)
			++e;
		return QString::fromLatin1(reinterpret_cast<const char *>(d + o), e - o);
	}
	// RVA de una función exportada por nombre; 0 si no está
	quint32 exportRva(const QString &wanted) const
	{
		const qsizetype e = offset(dir(0));
		if (e < 0)
			return 0;
		const quint32 count = qMin(u32(e + 24), quint32(65536));
		const qsizetype funcs = offset(u32(e + 28));
		const qsizetype names = offset(u32(e + 32));
		const qsizetype ords = offset(u32(e + 36));
		if (funcs < 0 || names < 0 || ords < 0)
			return 0;
		for (quint32 i = 0; i < count; ++i) {
			if (name(u32(names + qsizetype(i) * 4)) == wanted)
				return u32(funcs + qsizetype(u16(ords + qsizetype(i) * 2)) * 4);
		}
		return 0;
	}

private:
	struct Section {
		quint32 va, size, raw;
	};
	const uchar *d;
	qsizetype n;
	qsizetype dirs = 0;
	quint32 dirCount = 0;
	QVector<Section> secs;
};
} // namespace

QStringList importedDlls(const QByteArray &data)
{
	QStringList out;
	const PeView pe(data);
	if (!pe.ok)
		return out;
	const qsizetype n = pe.size();
	auto add = [&](const QString &dll) {
		const QString lower = dll.toLower();
		if (!lower.isEmpty() && !out.contains(lower))
			out << lower;
	};
	// Importaciones normales (directorio 1): descriptores de 20 bytes, el nombre en +12
	if (pe.dir(1)) {
		qsizetype o = pe.offset(pe.dir(1));
		for (int i = 0; o >= 0 && o + 20 <= n && i < 4096; ++i, o += 20) {
			const quint32 nameRva = pe.u32(o + 12);
			if (!nameRva)
				break;
			add(pe.name(nameRva));
		}
	}
	// Diferidas (directorio 13): descriptores de 32 bytes, el nombre en +4
	if (pe.dir(13)) {
		qsizetype o = pe.offset(pe.dir(13));
		for (int i = 0; o >= 0 && o + 32 <= n && i < 4096; ++i, o += 32) {
			const quint32 nameRva = pe.u32(o + 4);
			if (!nameRva)
				break;
			add(pe.name(nameRva));
		}
	}
	return out;
}

PluginBinary inspectPluginBinary(const QByteArray &data)
{
	PluginBinary out;
	const PeView pe(data);
	if (!pe.ok)
		return out;
	out.pe = true;
	out.plugin = pe.exportRva(QStringLiteral("obs_module_load")) != 0;
	// obs_module_ver() devuelve LIBOBS_API_VER: en MSVC "mov eax, imm32; ret", a veces tras un "jmp rel32" del
	// enlazado incremental
	quint32 rva = pe.exportRva(QStringLiteral("obs_module_ver"));
	for (int hop = 0; rva && hop < 2; ++hop) {
		const qsizetype o = pe.offset(rva);
		if (o < 0)
			break;
		if (pe.byte(o) == 0xE9) {
			rva = rva + 5 + pe.u32(o + 1);
			continue;
		}
		if (pe.byte(o) == 0xB8 && pe.byte(o + 5) == 0xC3)
			out.apiVersion = pe.u32(o + 1);
		break;
	}
	for (const QString &dll : importedDlls(data)) {
		if (dll.startsWith(QStringLiteral("qt5")))
			out.qt5 = true;
		else if (dll.startsWith(QStringLiteral("qt6")))
			out.qt6 = true;
	}
	return out;
}

PluginBinary inspectPluginFile(const QString &path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly) || file.size() <= 0)
		return {};
	if (uchar *p = file.map(0, file.size())) {
		const PluginBinary bin = inspectPluginBinary(
			QByteArray::fromRawData(reinterpret_cast<const char *>(p), int(file.size())));
		file.unmap(p);
		return bin;
	}
	return inspectPluginBinary(file.readAll());
}

QString pluginBinaryProblem(const PluginBinary &bin, quint32 obsVersion)
{
	const int obsMajor = int(obsVersion >> 24);
	if (bin.apiVersion && int(bin.apiVersion >> 24) > obsMajor)
		return QStringLiteral("newer-obs");
	if (bin.qt5 && obsMajor >= 28)
		return QStringLiteral("qt5");
	return {};
}

namespace {
std::mutex orphanMutex;
std::thread orphanWorker;
std::atomic<bool> orphanStop{false};

QVector<Problem> findOrphans(const Inventory &inv)
{
	ProgramFilesScan scan;
	scan.stop = &orphanStop;
	scan.build(inv);
	QVector<Problem> out;
	if (scan.stopped())
		return out;
	QStringList orphans;
	for (auto it = scan.entries.constBegin(); it != scan.entries.constEnd(); ++it) {
		if (scan.users.value(it.key()) == 0)
			orphans << it.value();
	}
	orphans.sort(Qt::CaseInsensitive);
	for (const QString &real : orphans) {
		const QString path = native(QDir(scan.dir).filePath(real));
		qint64 bytes = 0;
		if (QFileInfo(path).isDir()) {
			QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
			while (it.hasNext())
				bytes += QFileInfo(it.next()).size();
		} else {
			bytes = QFileInfo(path).size();
		}
		out.append({ProblemKind::OrphanDll, real, {path}, QLocale().formattedDataSize(bytes)});
	}
	return out;
}
} // namespace

void findOrphansAsync(const Inventory &inv, QObject *receiver, std::function<void(QVector<Problem>)> done)
{
#ifdef _WIN32
	std::lock_guard<std::mutex> lock(orphanMutex);
	if (orphanWorker.joinable()) {
		orphanStop = true;
		orphanWorker.join();
	}
	orphanStop = false;
	QPointer<QObject> guard(receiver);
	orphanWorker = std::thread([inv, guard, done = std::move(done)]() {
		const uint64_t start = os_gettime_ns();
		QVector<Problem> found = findOrphans(inv);
		if (orphanStop)
			return;
		QStringList list;
		for (const Problem &p : found)
			list << p.module + QStringLiteral(" (") + p.detail + QLatin1Char(')');
		obs_log(LOG_INFO, "orphan scan: %d in %.1f s%s%s", int(found.size()),
			double(os_gettime_ns() - start) / 1e9, found.isEmpty() ? "" : ": ",
			list.join(QStringLiteral(", ")).toUtf8().constData());
		QMetaObject::invokeMethod(
			QCoreApplication::instance(),
			[guard, done, found = std::move(found)]() {
				if (guard && !orphanStop)
					done(found);
			},
			Qt::QueuedConnection);
	});
#else
	Q_UNUSED(inv);
	Q_UNUSED(receiver);
	Q_UNUSED(done);
#endif
}

namespace {
std::thread planWorker; // bajo orphanMutex
std::atomic<bool> planStop{false};
} // namespace

void planFixesAsync(const QVector<Problem> &problems, const Inventory &inv, QObject *receiver,
		    std::function<void(QVector<FixPlan>)> done)
{
	std::lock_guard<std::mutex> lock(orphanMutex);
	if (planWorker.joinable())
		planWorker.join(); // el anterior ya entregó o está por entregar: el diálogo no pide dos a la vez
	planStop = false;
	QPointer<QObject> guard(receiver);
	planWorker = std::thread([problems, inv, guard, done = std::move(done)]() {
		QVector<FixPlan> plans = planFixes(problems, inv, &planStop);
		if (planStop)
			return;
		QMetaObject::invokeMethod(
			QCoreApplication::instance(),
			[guard, done, plans = std::move(plans)]() {
				if (guard && !planStop)
					done(plans);
			},
			Qt::QueuedConnection);
	});
}

void stopOrphanScan()
{
	std::lock_guard<std::mutex> lock(orphanMutex);
	orphanStop = true;
	planStop = true;
	if (orphanWorker.joinable())
		orphanWorker.join();
	if (planWorker.joinable())
		planWorker.join();
}

} // namespace spm
