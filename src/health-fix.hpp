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

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>

class QObject;

namespace spm {

// Hito 4 (SPEC.md, sección 8): arreglos de salud. Se preparan como un trabajo más en staging y los aplica
// schnusky-pm-apply.exe al cerrar OBS, con respaldo y vuelta atrás, igual que una actualización.
//   move:  legado -> formato nuevo; Program Files -> ProgramData con sus dependencias
//   clean: quitar una copia duplicada o una carpeta suelta (queda en el respaldo)

enum class FixError { None, Pending, Msi, Missing, NotSupported };

struct FixPlan {
	Problem problem;
	QString module; // nombre del trabajo y de la carpeta de respaldos
	QString name;   // para mostrar
	QString type;   // move o clean
	QString target;
	QString version;                       // versión actual, para el respaldo
	QList<QPair<QString, QString>> copies; // origen absoluto, destino relativo a target
	QStringList removes;
	QStringList moved;      // nombres que se mueven (para la confirmación)
	QStringList shared;     // dependencias que se copian y se quedan: las usan otros plugins de Program Files
	QStringList installers; // registros de instalador que se quitan (respaldados)
	QList<QPair<QString, QString>> installerJob; // líneas unregister/remove de esos instaladores
	QString installerNote; // legado instalado por un instalador: lo volvería a poner en formato viejo
	QString strayDlls;     // carpeta suelta con una DLL de otro nombre
	bool admin = false;    // toca Program Files: Windows pedirá permiso
	FixError error = FixError::None;
	QString errorDetail;
};

bool fixable(ProblemKind kind);

// DLL y carpetas de obs-plugins\64bit que ningún plugin importa (tabla PE, en cadena) ni nombra como texto.
// Lee cientos de MB: corre en su propio hilo y entrega el resultado a receiver en el hilo de Qt. Sin
// resultado si receiver ya no existe o si se llamó a stopOrphanScan.
void findOrphansAsync(const Inventory &inv, QObject *receiver, std::function<void(QVector<Problem>)> done);
void stopOrphanScan(); // al cerrar OBS y al descargar el plugin (también detiene planFixesAsync)

// Varios a la vez: Program Files se lee una sola vez para saber qué usa cada plugin
QVector<FixPlan> planFixes(const QVector<Problem> &problems, const Inventory &inv,
			   const std::atomic<bool> *stop = nullptr);
// Lo mismo en su propio hilo (Program Files pesa cientos de MB: en el hilo de Qt congelaba OBS). done corre en
// el hilo de Qt, y no corre si receiver ya no existe o si se detuvo
void planFixesAsync(const QVector<Problem> &problems, const Inventory &inv, QObject *receiver,
		    std::function<void(QVector<FixPlan>)> done);

bool scheduleFix(const FixPlan &plan, QString *error);

// Expuesto para probarlo aparte: nombres (en minúsculas) de candidates que aparecen como palabra en data,
// en ASCII o UTF-16LE. Una palabra es una racha de letras, números y . _ - +
QStringList referencedNames(const QByteArray &data, const QStringList &candidates);

// Expuesto para probarlo aparte: DLL que un PE importa (normales y diferidas), en minúsculas. Vacío si no
// es un PE válido
QStringList importedDlls(const QByteArray &data);

// Para qué OBS se compiló un plugin, leído del binario sin cargarlo (SPEC.md, sección 9c)
struct PluginBinary {
	bool pe = false;
	bool plugin = false;    // exporta obs_module_load
	quint32 apiVersion = 0; // LIBOBS_API_VER de obs_module_ver(); 0 si no se pudo leer
	bool qt5 = false;
	bool qt6 = false;
	int apiMajor() const { return int(apiVersion >> 24); }
	QString apiText() const
	{
		return apiVersion ? QStringLiteral("%1.%2.%3")
					    .arg(apiVersion >> 24)
					    .arg((apiVersion >> 16) & 0xff)
					    .arg(apiVersion & 0xffff)
				  : QString();
	}
};
PluginBinary inspectPluginBinary(const QByteArray &data);
// Lo mismo desde un archivo, mapeado en memoria (no se copia a RAM); vacío si no se puede abrir
PluginBinary inspectPluginFile(const QString &path);
// Vacío si sirve para esa versión de OBS; si no, "newer-obs" (compilado para un OBS más nuevo) o "qt5"
// (de antes de OBS 28). Más viejo no es problema
QString pluginBinaryProblem(const PluginBinary &bin, quint32 obsVersion);

} // namespace spm
