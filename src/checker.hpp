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
#include "store.hpp"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <thread>

namespace spm {

enum class UpdateStatus {
	NotChecked,
	UpToDate,
	UpdateAvailable,
	Unconfirmed,      // solo el catálogo dice que hay algo más nuevo (SPEC.md, regla de segunda fuente)
	UnknownInstalled, // hay última versión pero no se sabe la instalada
	NoSource,
	RateLimited, // GitHub sin cupo; se reintenta en la próxima revisión
	Error,
	Ignored,
	NeedsNewerObs, // lo nuevo es solo para un OBS más nuevo que el que corre: se muestra, no se instala
};

enum class LatestSource { None, GitHub, Forum, Catalog };

struct CheckResult {
	UpdateStatus status = UpdateStatus::NotChecked;
	QString latest;
	QString latestUrl; // página del release o del recurso
	LatestSource source = LatestSource::None;
	QString channel; // "stable" o "beta"
	QString catalogVersion;
	QString catalogName; // nombre legible del catálogo, para módulos sin nombre propio
	QString repo;        // owner/repo si se conoce
	QString forumUrl;    // página del recurso si se conoce
	QString note;        // error o detalle para el tooltip
	// Una versión más nueva que latest que pide un OBS más nuevo (SPEC.md, sección 9c); vacío si no hay
	QString newerVersion;
	int newerObs = 0;
	// La fuente (repo o página del foro) que da el catálogo de la red no es la de la copia incluida en el
	// plugin: aquí va la de la copia, y antes de instalar se pide confirmación mostrando las dos (SPEC del
	// catálogo, sección 9.8). Vacío si no cambió
	QString sourceBefore;

	QJsonObject toJson() const;
	static CheckResult fromJson(const QJsonObject &obj);
};

struct CheckItem {
	QString module;
	QString displayName;
	QString installed;
	QString repository; // urls.repository del manifest
};

// Un plugin publicado hace poco en el foro (SPEC.md, sección 9c). Si sirve en este equipo y si ya está
// instalado lo decide el diálogo, que conoce el inventario
struct NewPlugin {
	QString id; // número del recurso en el foro
	QString url;
	QString title;
	QString version;
	QString author;
	QString tagline;
	QDateTime published;
	QDateTime updated;
	bool fresh = true;   // publicado hace menos de 30 días; si no, lo reciente es una actualización
	QStringList modules; // del catálogo, para saber si ya está instalado
	int downloads = 0;   // -1: el foro no lo dice (los que se bajan de otra página)
	// De la página del recurso; vacíos si no se pudo leer
	QString platforms; // "Windows, Mac OS X, Linux"
	QString bits;      // "64-bit"
	QString minObs;    // "31.1.0"
	QString source;    // Source Code URL

	QJsonObject toJson() const;
	static NewPlugin fromJson(const QJsonObject &obj);
};

struct CheckOutput {
	QVector<NewPlugin> discovered;
	QHash<QString, CheckResult> results;
	Cache cache;
	int githubRemaining = -1;
	QJsonObject catalogState; // ver Cache::catalogState
};

// Corre en un hilo propio; avisa en el hilo de la UI (SPEC.md, sección 7)
class CheckService : public QObject {
	Q_OBJECT

public:
	static CheckService *instance();

	// Lista para revisar a partir del inventario: sin núcleo
	static QVector<CheckItem> itemsFrom(const Inventory &inv);

	// force: ignora la caché de 24 h (los ETag se siguen usando)
	bool start(const QVector<CheckItem> &items, bool force);
	bool running() const { return running_; }
	static void shutdown(); // cancela, espera al hilo y libera; al descargar el módulo

	const QHash<QString, CheckResult> &results() const { return results_; }
	const QVector<NewPlugin> &discovered() const { return discovered_; }
	QDateTime lastCheck() const { return lastCheck_; }
	int githubRemaining() const { return githubRemaining_; }
	// Catálogo propio en la última revisión: {live, generated, bundled, retire, error, forced}
	const QJsonObject &catalogState() const { return catalogState_; }
	int updateCount() const;

signals:
	void progress(int done, int total);
	void finished();

private:
	CheckService();
	~CheckService() override;

	std::thread worker_;
	std::atomic_bool cancel_{false};
	bool running_ = false;
	QHash<QString, CheckResult> results_;
	QVector<NewPlugin> discovered_;
	QDateTime lastCheck_;
	int githubRemaining_ = -1;
	QJsonObject catalogState_;
};

// Una revisión completa, sin tocar Qt fuera de tipos de datos; se prueba sola
CheckOutput runCheck(const QVector<CheckItem> &items, Cache cache, const Settings &settings, const Sources &sources,
		     bool force, const std::atomic_bool &cancel, const std::function<void(int, int)> &onProgress);

} // namespace spm
