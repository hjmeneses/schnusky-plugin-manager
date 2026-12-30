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
	// No leer el catálogo propio: revisar cada plugin en GitHub y el foro, como antes de H6. Sirve para probar
	// el respaldo, que es el camino que menos se usa (SPEC del catálogo, sección 9.5)
	bool forceDirect = false;

	static Settings load();
	void save() const;
};

// Catálogo propio (hjmeneses/schnusky-plugin-catalog, v1/catalog.json) indexado por módulo en minúsculas:
// {key, name, repo, forum, minObs, stable: {version, from}, beta: {…}}. Solo entran las entradas con módulo
// conocido; si dos declaran el mismo, gana la corregida a mano (curated)
QJsonObject indexCatalog(const QJsonObject &catalog);

// módulo -> fuente: "owner/repo", "https://github.com/owner/repo" o la página del recurso en el foro
struct Sources {
	QHash<QString, QString> byModule;
	// Copia del catálogo propio que viene con el plugin (data/catalog.json, la baja el CI al compilar), ya
	// indexada (indexCatalog). Mapa para el modo directo y referencia contra la que se compara el catálogo de
	// la red: un repo o página del foro distinto pide confirmación antes de instalar (SPEC del catálogo, 9.8)
	QJsonObject bundled;
	QDateTime bundledGenerated;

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
	QJsonArray discovered; // plugins nuevos o actualizados del foro (NewPlugin::toJson), para mostrarlos al abrir
	QDateTime lastCheck;
	// Cupo de GitHub de la última consulta real: una revisión que sale toda de la caché no lo sabe
	int githubRemaining = -1;
	QDateTime githubReset;
	// Cómo salió el catálogo propio en la última revisión: {live, generated, retire, error}
	QJsonObject catalogState;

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
