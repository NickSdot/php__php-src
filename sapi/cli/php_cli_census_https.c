/*
   +----------------------------------------------------------------------+
   | Copyright © The PHP Group and Contributors.                          |
   +----------------------------------------------------------------------+
   | This source file is subject to the Modified BSD License that is      |
   | bundled with this package in the file LICENSE, and is available      |
   | through the World Wide Web at <https://www.php.net/license/>.        |
   +----------------------------------------------------------------------+
   | SPDX-License-Identifier: BSD-3-Clause                                |
   +----------------------------------------------------------------------+
*/

#include "php.h"
#include "php_cli_census.h"
#include <curl/curl.h>
#include <strings.h>

typedef struct {
	const census_upload_request *request;
	size_t offset;
} census_https_body;

typedef struct {
	unsigned char *bytes;
	size_t used;
} census_https_response;

static size_t census_https_read(char *buffer, size_t size, size_t count, void *opaque)
{
	census_https_body *body = opaque;
	const census_upload_request *request = body->request;
	if (size != 1) {
		return CURL_READFUNC_ABORT;
	}
	const void *data;
	size_t remaining;
	if (body->offset < request->prefix_length) {
		data = request->prefix + body->offset;
		remaining = request->prefix_length - body->offset;
	} else if (request->report) {
		const size_t offset = body->offset - request->prefix_length;
		data = ZSTR_VAL(request->report) + offset;
		remaining = ZSTR_LEN(request->report) - offset;
	} else {
		return 0;
	}
	const size_t length = MIN(count, remaining);
	memcpy(buffer, data, length);
	body->offset += length;
	return length;
}

static size_t census_https_write(char *buffer, size_t size, size_t count, void *opaque)
{
	census_https_response *response = opaque;
	if (size != 1 || count > CENSUS_REPLY_LENGTH - response->used) {
		return 0;
	}
	memcpy(response->bytes + response->used, buffer, count);
	response->used += count;
	return count;
}

static bool census_https_exchange(const census_upload_request *request, unsigned char reply[CENSUS_REPLY_LENGTH])
{
	/* libcurl can log TLS secrets when this environment variable is set. */
	if (getenv("SSLKEYLOGFILE") || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
		return false;
	}
	CURL *curl = NULL;
	struct curl_slist *headers = NULL;
	bool accepted = false;
	const curl_version_info_data *version = curl_version_info(CURLVERSION_NOW);
	if (!version || !(version->features & CURL_VERSION_SSL) || !(version->features & CURL_VERSION_ASYNCHDNS)) {
		goto done;
	}
	curl = curl_easy_init();
	headers = curl_slist_append(NULL, "Content-Type: application/octet-stream");
	if (!curl || !headers) {
		goto done;
	}
	struct curl_slist *complete = curl_slist_append(headers, "Expect:");
	if (!complete) {
		goto done;
	}
	headers = complete;

	census_https_body body = {.request = request};
	census_https_response response = {.bytes = reply};
	const curl_off_t length = (curl_off_t) (request->prefix_length + (request->report ? ZSTR_LEN(request->report) : 0));
	long status = 0;
	char *content_type = NULL;
	accepted = curl_easy_setopt(curl, CURLOPT_URL, PHP_CENSUS_HTTPS_ENDPOINT) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https") == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_PROXY, "") == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_NETRC, (long) CURL_NETRC_IGNORED) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_SSLVERSION, (long) CURL_SSLVERSION_TLSv1_2) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) == CURLE_OK
#ifdef PHP_CENSUS_HTTPS_CA_FILE
		&& curl_easy_setopt(curl, CURLOPT_CAINFO, PHP_CENSUS_HTTPS_CA_FILE) == CURLE_OK
#endif
		&& curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 2000L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_POST, 1L) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, length) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_READFUNCTION, census_https_read) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_READDATA, &body) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, census_https_write) == CURLE_OK
		&& curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response) == CURLE_OK
		&& curl_easy_perform(curl) == CURLE_OK
		&& curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK && status == 200
		&& curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type) == CURLE_OK
		&& content_type && strcasecmp(content_type, "application/octet-stream") == 0
		&& response.used == CENSUS_REPLY_LENGTH;

done:
	curl_easy_cleanup(curl);
	curl_slist_free_all(headers);
	curl_global_cleanup();
	return accepted;
}

const census_remote_transport php_cli_census_https = {
	.endpoint = PHP_CENSUS_HTTPS_ENDPOINT,
	.exchange = census_https_exchange,
};
