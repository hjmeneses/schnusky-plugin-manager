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

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>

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

// Lo que hay en obs-plugins\64bit además de los plugins: DLL de apoyo y carpetas. Qué plugin usa qué se
// sabe buscando el nombre dentro de su DLL (tabla de importaciones, LoadLibrary, rutas armadas a mano), y
// lo mismo dentro de cada DLL de apoyo encontrada
struct ProgramFilesScan {
	QString dir;
	QHash<QString, QString> entries;    // nombre en minúsculas -> nombre real
	QHash<QString, QStringList> uses;   // módulo en minúsculas -> lo que usa (minúsculas, sin repetir)
	QHash<QString, int> users;          // entrada -> cuántos plugins de Program Files la usan
	QHash<QString, QStringList> direct; // archivo -> nombres que contiene (caché)
	QStringList names;                  // claves de entries

	QStringList directOf(const QString &file)
	{
		const auto it = direct.constFind(file);
		if (it != direct.constEnd())
			return *it;
		QStringList found;
		QFile f(file);
		if (f.open(QIODevice::ReadOnly)) {
			const qint64 size = f.size();
			if (uchar *mem = f.map(0, size)) {
				found = referencedNames(QByteArray::fromRawData(reinterpret_cast<const char *>(mem),
										qsizetype(size)),
							names);
				f.unmap(mem);
			} else {
				found = referencedNames(f.readAll(), names);
			}
		}
		direct.insert(file, found);
		return found;
	}

	void build(const Inventory &inv)
	{
		dir = inv.obsPluginsDir;
		if (dir.isEmpty())
			return;
		QSet<QString> modules;
		for (const Plugin &p : inv.plugins) {
			if (p.origin == Origin::ProgramFiles)
				modules.insert(p.module.toLower());
		}
		const QFileInfoList list = QDir(dir).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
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
				continue;
			}
			// Solo DLL de apoyo: el .pdb va con su DLL y lo demás no lo carga nadie
			if (fi.suffix().compare(QStringLiteral("dll"), Qt::CaseInsensitive) != 0 ||
			    modules.contains(fi.completeBaseName().toLower()))
				continue;
			entries.insert(lower, fi.fileName());
		}
		names = entries.keys();

		for (const QString &m : modules) {
			QStringList all;
			QStringList queue{QDir(dir).filePath(m + QStringLiteral(".dll"))};
			while (!queue.isEmpty()) {
				const QString file = queue.takeFirst();
				for (const QString &name : directOf(file)) {
					if (all.contains(name))
						continue;
					all << name;
					if (name.endsWith(QStringLiteral(".dll")))
						queue << QDir(dir).filePath(entries.value(name));
				}
			}
			uses.insert(m, all);
			for (const QString &name : all)
				users[name] += 1;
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

	// Lo que usa: si es solo suyo se mueve; si lo usa otro plugin de Program Files, se copia y se queda
	for (const QString &name : scan.uses.value(p.module.toLower())) {
		const QString real = scan.entries.value(name);
		const QString path = QDir(scan.dir).filePath(real);
		QStringList files{path};
		if (real.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive)) {
			const QString depPdb =
				QDir(scan.dir).filePath(QFileInfo(real).completeBaseName() + QStringLiteral(".pdb"));
			if (QFileInfo::exists(depPdb))
				files << depPdb;
		}
		const bool shared = scan.users.value(name) > 1;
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
	       kind == ProblemKind::StrayFolder;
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

QVector<FixPlan> planFixes(const QVector<Problem> &problems, const Inventory &inv)
{
	QVector<FixPlan> plans;
	ProgramFilesScan scan;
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

} // namespace spm
