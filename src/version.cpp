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

#include "version.hpp"

#include <QRegularExpression>
#include <QStringList>

namespace spm {

Version Version::parse(const QString &text)
{
	static const QRegularExpression re(
		QStringLiteral("(?<![\\d.])v?(\\d+(?:\\.\\d+){0,3})(?:-([0-9A-Za-z][0-9A-Za-z.-]*))?"),
		QRegularExpression::CaseInsensitiveOption);
	// Una fecha no es una versión: "Multiple RTMP outputs" pone "2020-05-17" en el foro
	static const QRegularExpression date(QStringLiteral("\\b\\d{4}-\\d{2}-\\d{2}\\b"));
	Version v;
	if (date.match(text).hasMatch())
		return v;
	const auto m = re.match(text);
	if (!m.hasMatch())
		return v;
	const QStringList parts = m.captured(1).split(QLatin1Char('.'));
	for (const QString &p : parts)
		v.numbers.append(p.toInt());
	while (v.numbers.size() < 4)
		v.numbers.append(0);
	v.prerelease = m.captured(2);
	// "1.0.0-HEAD-7ecac98" (tuna) no es una prerelease: es la descripción de git del build
	if (v.prerelease.startsWith(QStringLiteral("HEAD"), Qt::CaseInsensitive))
		v.prerelease.clear();
	return v;
}

namespace {

// Identificadores de prerelease como semver: números por valor, texto por orden, numéricos antes que texto
int comparePrerelease(const QString &a, const QString &b)
{
	const QStringList pa = a.split(QLatin1Char('.'));
	const QStringList pb = b.split(QLatin1Char('.'));
	for (qsizetype i = 0; i < qMin(pa.size(), pb.size()); ++i) {
		bool na = false, nb = false;
		const int ia = pa[i].toInt(&na);
		const int ib = pb[i].toInt(&nb);
		if (na && nb) {
			if (ia != ib)
				return ia < ib ? -1 : 1;
		} else if (na != nb) {
			return na ? -1 : 1;
		} else if (const int c = pa[i].compare(pb[i], Qt::CaseInsensitive); c != 0) {
			return c < 0 ? -1 : 1;
		}
	}
	if (pa.size() == pb.size())
		return 0;
	return pa.size() < pb.size() ? -1 : 1;
}

} // namespace

int compare(const Version &a, const Version &b)
{
	if (!a.valid() || !b.valid())
		return int(a.valid()) - int(b.valid());
	for (int i = 0; i < 4; ++i) {
		if (a.numbers[i] != b.numbers[i])
			return a.numbers[i] < b.numbers[i] ? -1 : 1;
	}
	if (a.isPrerelease() != b.isPrerelease())
		return a.isPrerelease() ? -1 : 1; // 2.0.0-beta.2 < 2.0.0
	if (!a.isPrerelease())
		return 0;
	return comparePrerelease(a.prerelease, b.prerelease);
}

} // namespace spm
