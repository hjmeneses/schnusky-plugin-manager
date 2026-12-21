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

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>

namespace spm {

// Archivos en plugin_config/schnusky-plugin-manager/ (SPEC.md, sección 10)

struct Settings {
	bool dailyCheck = true;          // decisión 2 de la SPEC: activado por defecto
	QString githubToken;             // opcional: sube el cupo de GitHub de 60 a 5000 peticiones por hora
	QHash<QString, QString> channel; // módulo -> "beta" o "stable"; sin entrada = según la versión instalada
	QSet<QString> ignored;           // módulos que no se revisan
	QSet<QString> dismissedNew;      // recursos del foro marcados "No me interesa" en la pestaña de nuevos
	QSet<QString> storeOnlyNew;      // recursos del foro cuya descarga lleva a la Microsoft Store

	static Settings load();
	void save() const;
};

// módulo -> fuente: "owner/repo", "https://github.com/owner/repo" o la página del recurso en el foro
struct Sources {
	QHash<QString, QString> byModule;
	// Tabla propia que viene con el plugin (data/sources.json): módulo -> {name, repo, forum}. Va después de
	// lo asignado y antes del catálogo de StreamUP (SPEC.md, sección 7)
	QHash<QString, QJsonObject> bundled;

	static Sources load();
	void save() const;
};

// Respuestas de la red ya interpretadas, por URL, más los últimos resultados por módulo
struct Cache {
	struct Entry {
		QString etag;
		QDateTime fetched;
		QJsonObject data;
	};
	QHash<QString, Entry> byUrl;
	QJsonObject results;   // módulo -> resultado (CheckResult::toJson)
	QJsonArray discovered; // plugins nuevos del foro (NewPlugin::toJson), para mostrarlos al abrir
	QDateTime lastCheck;
	// Cupo de GitHub de la última consulta real: una revisión que sale toda de la caché no lo sabe
	int githubRemaining = -1;
	QDateTime githubReset;

	// El cupo guardado, si todavía vale (-1 si ya se reinició o no se sabe)
	int githubRemainingNow() const
	{
		return githubReset.isValid() && githubReset > QDateTime::currentDateTimeUtc() ? githubRemaining : -1;
	}

	static Cache load();
	void save() const;
};

// Ruta de un archivo de configuración; crea la carpeta si no existe
QString configFile(const char *name);

} // namespace spm
