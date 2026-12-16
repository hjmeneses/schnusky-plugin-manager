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
#include <QVector>

namespace spm {

// Versión de 1 a 4 números con prerelease opcional (SPEC.md, sección 7).
// "v1.2", "1.2.0.0", "2.0.0-beta.2", "1.0.0+f73d759" (los metadatos se ignoran)
struct Version {
	QVector<int> numbers; // siempre 4, con ceros a la derecha
	QString prerelease;   // vacío en una versión estable

	bool valid() const { return !numbers.isEmpty(); }
	bool isPrerelease() const { return !prerelease.isEmpty(); }

	// Busca la primera versión dentro de un texto ("Tuna v1.9.11", "Version 1.2 loaded.")
	static Version parse(const QString &text);
};

// <0, 0, >0 como strcmp; una versión inválida es menor que cualquier válida
int compare(const Version &a, const Version &b);

inline bool operator<(const Version &a, const Version &b)
{
	return compare(a, b) < 0;
}

} // namespace spm
