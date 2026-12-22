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

#include "store.hpp"

#include <obs-module.h>
#include <util/bmem.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

namespace spm {

QString configFile(const char *name)
{
	char *path = obs_module_config_path(name);
	const QString out = path ? QString::fromUtf8(path) : QString();
	bfree(path);
	if (!out.isEmpty())
		QDir().mkpath(QFileInfo(out).absolutePath());
	return out;
}

namespace {

QJsonObject readJson(const char *name)
{
	QFile file(configFile(name));
	if (!file.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(file.readAll()).object();
}

// QSaveFile escribe aparte y renombra: un cierre de OBS a medio guardar no deja el archivo roto
void writeJson(const char *name, const QJsonObject &obj)
{
	QSaveFile file(configFile(name));
	if (!file.open(QIODevice::WriteOnly))
		return;
	file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
	file.commit();
}

QJsonObject toObject(const QHash<QString, QString> &hash)
{
	QJsonObject obj;
	for (auto it = hash.constBegin(); it != hash.constEnd(); ++it)
		obj.insert(it.key(), it.value());
	return obj;
}

QHash<QString, QString> toHash(const QJsonObject &obj)
{
	QHash<QString, QString> hash;
	for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
		const QString v = it.value().toString().trimmed();
		if (!v.isEmpty())
			hash.insert(it.key(), v);
	}
	return hash;
}

} // namespace

Settings Settings::load()
{
	const QJsonObject obj = readJson("settings.json");
	Settings s;
	s.dailyCheck = obj.value(QStringLiteral("dailyCheck")).toBool(true);
	s.githubToken = obj.value(QStringLiteral("githubToken")).toString().trimmed();
	s.channel = toHash(obj.value(QStringLiteral("channel")).toObject());
	for (const QJsonValue v : obj.value(QStringLiteral("ignored")).toArray())
		s.ignored.insert(v.toString());
	for (const QJsonValue v : obj.value(QStringLiteral("dismissedNew")).toArray())
		s.dismissedNew.insert(v.toString());
	for (const QJsonValue v : obj.value(QStringLiteral("storeOnlyNew")).toArray())
		s.storeOnlyNew.insert(v.toString());
	s.forceDirect = obj.value(QStringLiteral("forceDirect")).toBool(false);
	return s;
}

void Settings::save() const
{
	QJsonArray ign;
	QStringList sorted(ignored.cbegin(), ignored.cend());
	sorted.sort(Qt::CaseInsensitive);
	for (const QString &m : sorted)
		ign.append(m);
	QJsonObject obj;
	obj.insert(QStringLiteral("dailyCheck"), dailyCheck);
	obj.insert(QStringLiteral("githubToken"), githubToken);
	obj.insert(QStringLiteral("channel"), toObject(channel));
	obj.insert(QStringLiteral("ignored"), ign);
	QJsonArray dismissed;
	QStringList ids(dismissedNew.cbegin(), dismissedNew.cend());
	ids.sort();
	for (const QString &id : ids)
		dismissed.append(id);
	obj.insert(QStringLiteral("dismissedNew"), dismissed);
	QJsonArray store;
	QStringList storeIds(storeOnlyNew.cbegin(), storeOnlyNew.cend());
	storeIds.sort();
	for (const QString &id : storeIds)
		store.append(id);
	obj.insert(QStringLiteral("storeOnlyNew"), store);
	obj.insert(QStringLiteral("forceDirect"), forceDirect);
	writeJson("settings.json", obj);
}

QJsonObject indexCatalog(const QJsonObject &catalog)
{
	auto channel = [](const QJsonValue &v) {
		const QJsonObject c = v.toObject();
		QJsonObject out;
		if (c.value(QStringLiteral("version")).toString().isEmpty())
			return out;
		out.insert(QStringLiteral("version"), c.value(QStringLiteral("version")));
		out.insert(QStringLiteral("from"), c.value(QStringLiteral("from")));
		return out;
	};
	QJsonObject byModule;
	const QJsonObject plugins = catalog.value(QStringLiteral("plugins")).toObject();
	for (auto it = plugins.constBegin(); it != plugins.constEnd(); ++it) {
		const QJsonObject p = it.value().toObject();
		const QJsonArray modules = p.value(QStringLiteral("modules")).toArray();
		if (modules.isEmpty())
			continue;
		QJsonObject e;
		e.insert(QStringLiteral("key"), it.key());
		e.insert(QStringLiteral("name"), p.value(QStringLiteral("name")));
		e.insert(QStringLiteral("repo"), p.value(QStringLiteral("repo")).toString());
		e.insert(QStringLiteral("forum"), p.value(QStringLiteral("forum")).toString());
		e.insert(QStringLiteral("curated"), p.value(QStringLiteral("curated")).toBool());
		// "31.1.1" -> 31: lo que se compara es la versión mayor de OBS
		const int minObs = p.value(QStringLiteral("minObs")).toString().section(QLatin1Char('.'), 0, 0).toInt();
		if (minObs > 0)
			e.insert(QStringLiteral("minObs"), minObs);
		const QJsonObject stable = channel(p.value(QStringLiteral("stable")));
		const QJsonObject beta = channel(p.value(QStringLiteral("beta")));
		if (!stable.isEmpty())
			e.insert(QStringLiteral("stable"), stable);
		if (!beta.isEmpty())
			e.insert(QStringLiteral("beta"), beta);
		for (const QJsonValue m : modules) {
			const QString module = m.toString().toLower();
			if (module.isEmpty())
				continue;
			const QJsonObject prev = byModule.value(module).toObject();
			if (!prev.isEmpty() && (prev.value(QStringLiteral("curated")).toBool() ||
						!e.value(QStringLiteral("curated")).toBool()))
				continue;
			byModule.insert(module, e);
		}
	}
	return byModule;
}

Sources Sources::load()
{
	Sources s;
	s.byModule = toHash(readJson("sources.json"));
	char *path = obs_module_file("catalog.json");
	QFile file(path ? QString::fromUtf8(path) : QString());
	bfree(path);
	if (file.open(QIODevice::ReadOnly)) {
		const QJsonObject all = QJsonDocument::fromJson(file.readAll()).object();
		s.bundled = indexCatalog(all);
		s.bundledGenerated =
			QDateTime::fromString(all.value(QStringLiteral("generated")).toString(), Qt::ISODate);
	}
	return s;
}

void Sources::save() const
{
	writeJson("sources.json", toObject(byModule));
}

Cache Cache::load()
{
	const QJsonObject obj = readJson("cache.json");
	Cache c;
	const QJsonObject urls = obj.value(QStringLiteral("urls")).toObject();
	for (auto it = urls.constBegin(); it != urls.constEnd(); ++it) {
		const QJsonObject e = it.value().toObject();
		Entry entry;
		entry.etag = e.value(QStringLiteral("etag")).toString();
		entry.fetched = QDateTime::fromString(e.value(QStringLiteral("fetched")).toString(), Qt::ISODate);
		entry.data = e.value(QStringLiteral("data")).toObject();
		c.byUrl.insert(it.key(), entry);
	}
	c.results = obj.value(QStringLiteral("results")).toObject();
	c.discovered = obj.value(QStringLiteral("discovered")).toArray();
	c.lastCheck = QDateTime::fromString(obj.value(QStringLiteral("lastCheck")).toString(), Qt::ISODate);
	c.githubRemaining = obj.value(QStringLiteral("githubRemaining")).toInt(-1);
	c.githubReset = QDateTime::fromString(obj.value(QStringLiteral("githubReset")).toString(), Qt::ISODate);
	c.catalogState = obj.value(QStringLiteral("catalogState")).toObject();
	return c;
}

void Cache::save() const
{
	QJsonObject urls;
	for (auto it = byUrl.constBegin(); it != byUrl.constEnd(); ++it) {
		QJsonObject e;
		e.insert(QStringLiteral("etag"), it->etag);
		e.insert(QStringLiteral("fetched"), it->fetched.toString(Qt::ISODate));
		e.insert(QStringLiteral("data"), it->data);
		urls.insert(it.key(), e);
	}
	QJsonObject obj;
	obj.insert(QStringLiteral("urls"), urls);
	obj.insert(QStringLiteral("results"), results);
	obj.insert(QStringLiteral("discovered"), discovered);
	obj.insert(QStringLiteral("lastCheck"), lastCheck.toString(Qt::ISODate));
	if (githubReset.isValid()) {
		obj.insert(QStringLiteral("githubRemaining"), githubRemaining);
		obj.insert(QStringLiteral("githubReset"), githubReset.toString(Qt::ISODate));
	}
	if (!catalogState.isEmpty())
		obj.insert(QStringLiteral("catalogState"), catalogState);
	writeJson("cache.json", obj);
}

} // namespace spm
