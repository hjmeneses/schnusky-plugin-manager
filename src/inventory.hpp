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

#include <QString>
#include <QStringList>
#include <QVector>

namespace spm {

// Dónde está instalado el módulo (SPEC.md, sección 5)
enum class Origin {
	Core,         // módulo del núcleo de OBS
	New,          // plugins\<m>\<m>.dll (formato de OBS 33)
	Legacy,       // plugins\<m>\bin\64bit\<m>.dll
	ProgramFiles, // obs-plugins\64bit de la instalación de OBS, sin ser del núcleo
	Other,        // cualquier otra ruta (Linux, macOS, rutas agregadas a mano)
};

enum class LoadState {
	Loaded,
	Disabled,  // desactivado en el administrador de OBS
	Failed,    // OBS lo intentó y falló (log o lista de deshabilitados)
	NotLoaded, // está en disco pero OBS no lo cargó (sin motivo en el log)
};

// De dónde salió la versión instalada (SPEC.md, sección 6)
enum class VersionSource {
	None,
	Core,     // núcleo: es la versión de OBS
	Manifest, // data/manifest.json
	Log,      // línea del log actual
	FileInfo, // VERSIONINFO de la DLL
};

struct Plugin {
	QString module;      // nombre del archivo sin extensión, como lo usa OBS
	QString displayName; // display_name del manifest, o el nombre que da el módulo
	QString binaryPath;
	QString dataPath;
	Origin origin = Origin::Other;
	LoadState state = LoadState::Loaded;
	QString version;
	VersionSource versionSource = VersionSource::None;
	bool hasManifest = false;
	QString repository; // urls.repository del manifest (para el hito 2)
	QString failReason; // línea del log cuando falló
};

// Problemas de instalación (SPEC.md, sección 8)
enum class ProblemKind {
	Duplicate,    // misma DLL en dos lugares; paths[0] la que OBS salta, paths[1] la que carga
	Legacy,       // DLL en plugins\<m>\bin\64bit
	ProgramFiles, // plugin de terceros en obs-plugins\64bit
	StrayFolder,  // carpeta en plugins\ que no tiene la DLL de ningún módulo
	OrphanDll,    // DLL o carpeta en obs-plugins\64bit que ningún plugin usa (solo en la ventana, se busca aparte)
	FailedToLoad, // detail = causa
	NoHardware,   // codificador de OBS para una GPU que el equipo no tiene (enc-amf sin AMD); solo aviso
	NoManifest,   // solo aviso
};

struct Problem {
	ProblemKind kind;
	QString module;
	QStringList paths;
	QString detail;
};

struct Inventory {
	QVector<Plugin> plugins;
	QVector<Problem> problems;
	QString logPath; // log que se leyó, vacío si no se encontró
	QString obsVersion;
	QString obsPluginsDir;   // obs-plugins\64bit de la instalación de OBS (Windows)
	QStringList pluginRoots; // carpetas plugins\ del formato nuevo (ProgramData, %APPDATA%)
};

// Junta todo; solo lectura y sin red. Se llama en el hilo de la UI al abrir el diálogo.
Inventory collect();

} // namespace spm
