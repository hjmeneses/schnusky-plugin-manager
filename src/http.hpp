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

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

#include <atomic>

namespace spm {

struct HttpResponse {
	long status = 0; // 0 si no hubo respuesta (red, cancelado)
	QByteArray body;
	QString etag;
	int rateRemaining = -1; // x-ratelimit-remaining de GitHub, -1 si no vino
	QString error;
};

// GET por HTTPS (SPEC.md, sección 11: solo HTTPS, solo GETs públicos). Bloquea: se llama desde el hilo
// del chequeo, nunca desde el de la UI. Si cancel pasa a true, la descarga se corta.
HttpResponse httpGet(const QString &url, const QList<QPair<QByteArray, QByteArray>> &headers,
		     const std::atomic_bool *cancel);

} // namespace spm
