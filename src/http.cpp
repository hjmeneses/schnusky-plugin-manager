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

#include "http.hpp"

#include <plugin-support.h>

#include <QFile>

#include <curl/curl.h>

namespace spm {

namespace {

QString effectiveUrl(CURL *curl)
{
	char *url = nullptr;
	curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &url);
	return url ? QString::fromUtf8(url) : QString();
}

constexpr size_t kMaxBody = 16 * 1024 * 1024; // una página del foro pesa ~100 KB; esto es solo un tope

size_t onBody(char *data, size_t size, size_t count, void *user)
{
	auto *body = static_cast<QByteArray *>(user);
	const size_t n = size * count;
	if (size_t(body->size()) + n > kMaxBody)
		return 0; // corta la descarga
	body->append(data, qsizetype(n));
	return n;
}

size_t onHeader(char *data, size_t size, size_t count, void *user)
{
	auto *resp = static_cast<HttpResponse *>(user);
	const size_t n = size * count;
	const QByteArray line = QByteArray(data, qsizetype(n)).trimmed();
	const qsizetype colon = line.indexOf(':');
	if (colon > 0) {
		const QByteArray name = line.left(colon).trimmed().toLower();
		const QByteArray value = line.mid(colon + 1).trimmed();
		if (name == "etag")
			resp->etag = QString::fromLatin1(value);
		else if (name == "x-ratelimit-remaining")
			resp->rateRemaining = value.toInt();
		else if (name == "x-ratelimit-reset")
			resp->rateReset = value.toLongLong();
	}
	return n;
}

int onProgress(void *user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	const auto *cancel = static_cast<const std::atomic_bool *>(user);
	return cancel && cancel->load() ? 1 : 0;
}

} // namespace

HttpResponse httpGet(const QString &url, const QList<QPair<QByteArray, QByteArray>> &headers,
		     const std::atomic_bool *cancel)
{
	HttpResponse resp;
	if (!url.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
		resp.error = QStringLiteral("only https is allowed");
		return resp;
	}

	CURL *curl = curl_easy_init();
	if (!curl) {
		resp.error = QStringLiteral("curl_easy_init failed");
		return resp;
	}

	const QByteArray u = url.toUtf8();
	const QByteArray agent = QByteArray("schnusky-plugin-manager/") + PLUGIN_VERSION;
	curl_slist *list = nullptr;
	for (const auto &h : headers)
		list = curl_slist_append(list, (h.first + ": " + h.second).constData());

	char errbuf[CURL_ERROR_SIZE] = {};
	curl_easy_setopt(curl, CURLOPT_URL, u.constData());
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, agent.constData());
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, onHeader);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, onProgress);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
#ifdef _WIN32
	// Los certificados del almacén de Windows, como el resto de OBS
	curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));
#endif

	const CURLcode rc = curl_easy_perform(curl);
	if (rc == CURLE_OK) {
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
		resp.finalUrl = effectiveUrl(curl);
	} else {
		resp.error = QString::fromUtf8(errbuf[0] ? errbuf : curl_easy_strerror(rc));
		resp.body.clear();
	}

	curl_slist_free_all(list);
	curl_easy_cleanup(curl);
	return resp;
}

namespace {

struct DownloadState {
	QFile *file;
	const std::atomic_bool *cancel;
	const std::function<void(qint64, qint64)> *progress;
	qint64 lastReported = -1;
};

size_t onFile(char *data, size_t size, size_t count, void *user)
{
	auto *st = static_cast<DownloadState *>(user);
	const size_t n = size * count;
	return st->file->write(data, qint64(n)) == qint64(n) ? n : 0;
}

int onDownloadProgress(void *user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
{
	auto *st = static_cast<DownloadState *>(user);
	if (st->cancel && st->cancel->load())
		return 1;
	// Avisar cada ~256 KB: suficiente para la barra y sin inundar la cola de eventos de Qt
	if (*st->progress && (now - st->lastReported >= 256 * 1024 || (total > 0 && now == total))) {
		st->lastReported = now;
		(*st->progress)(qint64(now), qint64(total));
	}
	return 0;
}

} // namespace

HttpResponse httpDownload(const QString &url, const QString &path, const std::atomic_bool *cancel,
			  const std::function<void(qint64, qint64)> &progress)
{
	HttpResponse resp;
	if (!url.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
		resp.error = QStringLiteral("only https is allowed");
		return resp;
	}
	QFile file(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		resp.error = file.errorString();
		return resp;
	}
	CURL *curl = curl_easy_init();
	if (!curl) {
		resp.error = QStringLiteral("curl_easy_init failed");
		return resp;
	}

	DownloadState st{&file, cancel, &progress};
	const QByteArray u = url.toUtf8();
	const QByteArray agent = QByteArray("schnusky-plugin-manager/") + PLUGIN_VERSION;
	char errbuf[CURL_ERROR_SIZE] = {};
	curl_easy_setopt(curl, CURLOPT_URL, u.constData());
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, agent.constData());
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onFile);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &st);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, onDownloadProgress);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &st);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
#ifdef _WIN32
	curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, long(CURLSSLOPT_NATIVE_CA));
#endif

	const CURLcode rc = curl_easy_perform(curl);
	if (rc == CURLE_OK) {
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
		resp.finalUrl = effectiveUrl(curl);
	} else {
		resp.error = QString::fromUtf8(errbuf[0] ? errbuf : curl_easy_strerror(rc));
	}
	curl_easy_cleanup(curl);
	file.close();
	if (resp.status != 200)
		QFile::remove(path);
	return resp;
}

} // namespace spm
