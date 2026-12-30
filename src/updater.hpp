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

#pragma once

#include "inventory.hpp"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <thread>

namespace spm {

// Hito 3a (SPEC.md, sección 9): actualizar desde un zip de GitHub Releases. Se descarga y se prepara con
// OBS abierto; schnusky-pm-apply.exe lo aplica al cerrar OBS, con respaldo y vuelta atrás.

// Otro archivo del mismo release, por si el elegido resulta ser para otra versión de OBS (SPEC.md, sección 9c)
struct AssetFile {
	QString name;
	QString url;
	qint64 size = 0;
	QString sha256;
	bool msi = false;
};

struct Asset {
	QString name;
	QString url;
	qint64 size = 0;
	QString sha256;  // vacío si el release no lo publica
	QString version; // la del release elegido (al importar se pide "la última")
	bool msi = false;
	bool forum = false;              // del foro de OBS: el nombre y el tipo se saben al descargar
	QVector<AssetFile> alternatives; // los siguientes por puntaje; se prueban si el binario no sirve
	int newerObs = 0; // el release trae un archivo solo para este OBS (mayor que el que corre); 0 si no
};

// Para qué OBS dice el nombre que es: "obs30" -> 30, "obs28-32" -> 28; 0 si no lo dice
int assetObsFrom(const QString &name);

// Una entrada de "Aplicaciones instaladas" que corresponde a un plugin (instalador Inno, MSI u otro)
struct InstallerRecord {
	QString key;  // HKLM\...\Uninstall\<nombre>, para el aplicador
	QString name; // DisplayName
	QString version;
	QString kind; // inno, msi u other
	QString uninstaller;
};

struct UpdateRequest {
	QString module;
	QString displayName;
	QString repo;    // owner/repo
	QString version; // la que se va a instalar
	QString installedVersion;
	QString binaryPath;
	QString dataPath;
	Origin origin = Origin::Other;
	QString forumUrl; // página del recurso en el foro, si no hay repo de GitHub
	// Instalación nueva desde la pestaña de nuevos: module es una clave provisional ("forum-<id>") y el nombre
	// real sale de la DLL que exporta obs_module_load (SPEC.md, sección 9c)
	bool detectModule = false;
	// La versión salió del foro: se baja de ahí aunque haya repo (el release de GitHub puede no existir o venir
	// sin archivos, como exeldro/obs-gradient-source 0.3.3). repo se sigue usando para elegir el archivo del zip
	bool viaForum = false;
};

struct Backup {
	QString dir;
	QString version;
	QDateTime created;
};

struct ApplyResult {
	bool ok = false;
	QString type; // update o rollback
	QString module;
	QString version;
	QString message;
	QDateTime when;
};

class UpdateService : public QObject {
	Q_OBJECT

public:
	static UpdateService *instance();
	static void shutdown();

	// Si el plugin se puede actualizar desde aquí; si no, el motivo para mostrarlo
	static QString cannotUpdate(const UpdateRequest &req);
	// Instaladores registrados en Windows para este plugin (SPEC.md, sección 9.5)
	static QVector<InstallerRecord> installerRecords(const UpdateRequest &req);
	// Agrega al trabajo quitar el registro de esos instaladores (y msiexec /x si msi es false)
	static void appendInstallerCleanup(const UpdateRequest &req, QList<QPair<QString, QString>> &job, bool msi);
	// Para los arreglos de salud (hito 4): mismo staging y mismo aplicador
	static bool writeJobFile(const QString &module, const QList<QPair<QString, QString>> &fields, QString *error);
	static QString pluginsRootDir();
	// fix.txt del respaldo: "clean" o "move" si lo hizo un arreglo de salud
	static QString backupFix(const Backup &backup);

	// Busca el asset (en un hilo); luego resolved() o failed()
	bool resolve(const UpdateRequest &req);
	// Descarga, verifica y prepara (en un hilo); luego prepared() o failed()
	bool prepare(const UpdateRequest &req, const Asset &asset);
	bool busy() const { return busy_; }

	QStringList pendingModules() const;
	QString pendingVersion(const QString &module) const;
	QString pendingType(const QString &module) const; // update, msi, installer, rollback, move, clean
	// Si lo pendiente deja el plugin con otro nombre de módulo (el autor renombró la DLL), cuál; vacío si no
	QString pendingRename(const QString &module) const;
	// Una instalación nueva se prepara con una clave provisional: el módulo con que quedó (o la misma clave)
	QString preparedModule(const QString &key) const { return preparedAs_.value(key, key); }
	void cancelPending(const QString &module);

	QVector<Backup> backups(const QString &module) const;
	bool scheduleRollback(const UpdateRequest &current, const Backup &backup, QString *error);

	// Al cerrar OBS: lanza el aplicador si hay algo pendiente
	static void launchApplierIfPending();

	// Lo que hizo el aplicador la última vez; markSeen() deja de mostrarlo
	static QVector<ApplyResult> lastResults();
	static void markResultsSeen();

signals:
	void resolved(const QString &module, const spm::Asset &asset);
	void progress(const QString &module, qint64 done, qint64 total);
	void prepared(const QString &module);
	void failed(const QString &module, const QString &message);

private:
	UpdateService() = default;
	~UpdateService() override;
	void startWorker(std::function<void()> fn);

	std::thread worker_;
	std::atomic_bool cancel_{false};
	bool busy_ = false;
	QHash<QString, QString> preparedAs_;
};

// Elige el zip de Windows x64 de un release (expuesto para probarlo aparte)
int scoreAsset(const QString &name, int obsMajor, const QString &module, const QString &repo, bool preferMsi = false);

} // namespace spm
