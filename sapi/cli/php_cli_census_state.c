/*
   +----------------------------------------------------------------------+
   | Copyright © The PHP Group and Contributors.                          |
   +----------------------------------------------------------------------+
   | This source file is subject to the Modified BSD License that is      |
   | bundled with this package in the file LICENSE, and is available      |
   | through the World Wide Web at <https://www.php.net/license/>.        |
   |                                                                      |
   | SPDX-License-Identifier: BSD-3-Clause                                |
   +----------------------------------------------------------------------+
*/

#include "php.h"
#include "php_cli_census.h"
#include "ext/hash/php_hash.h"
#include "ext/hash/php_hash_sha.h"
#include "ext/json/php_json.h"
#include "ext/random/php_random_csprng.h"
#include "zend_smart_str.h"

#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
	CENSUS_MISSING = -2,
	CENSUS_DIGEST_LENGTH = 32,
};

typedef enum {
	CENSUS_MODE_LOCAL,
	CENSUS_MODE_ON,
	CENSUS_MODE_OFF,
} census_mode;

typedef enum {
	CENSUS_COMMAND_RUN,
	CENSUS_COMMAND_EXPORT,
	CENSUS_COMMAND_STATUS,
	CENSUS_COMMAND_BUILD_RULES,
	CENSUS_COMMAND_SET_MODE,
} census_command;

static const char *const census_modes[] = {"local", "on", "off"};
static const char *const census_snapshots[] = {"snapshot-0.json", "snapshot-1.json"};
static const char census_period_prefix[] = "{\"period\":\"";

typedef struct {
	const census_remote_transport *remote;
	char consent[sizeof("on-") + CENSUS_ID_LENGTH];
	char receipt[sizeof("receipt-") + CENSUS_ID_LENGTH];
} census_destination;

static void census_sha256_hex(const char *domain, const void *data, size_t length,
		char hex[2 * CENSUS_DIGEST_LENGTH + 1])
{
	static const char digits[] = "0123456789abcdef";
	unsigned char digest[CENSUS_DIGEST_LENGTH];
	PHP_SHA256_CTX sha;
	PHP_SHA256Init(&sha);
	PHP_SHA256Update(&sha, (const unsigned char *) domain, strlen(domain) + 1);
	PHP_SHA256Update(&sha, data, length);
	PHP_SHA256Final(digest, &sha);
	for (size_t i = 0; i < sizeof(digest); i++) {
		hex[2 * i] = digits[digest[i] >> 4];
		hex[2 * i + 1] = digits[digest[i] & 0xf];
	}
	hex[2 * sizeof(digest)] = '\0';
	ZEND_SECURE_ZERO(&sha, sizeof(sha));
}

static void census_set_destination(census_destination *destination, const census_remote_transport *remote)
{
	destination->remote = remote;
	if (remote) {
		memcpy(destination->consent, "on-", sizeof("on-") - 1);
		census_sha256_hex("PHP Census upload endpoint v1", remote->endpoint, strlen(remote->endpoint),
			destination->consent + sizeof("on-") - 1);
		snprintf(destination->receipt, sizeof(destination->receipt), "receipt-%s",
			destination->consent + sizeof("on-") - 1);
	} else {
		memcpy(destination->consent, "on", sizeof("on"));
		memcpy(destination->receipt, "receipt", sizeof("receipt"));
	}
}

static bool census_target_key(const char *path, char key[2 * CENSUS_DIGEST_LENGTH + 1])
{
	smart_str logical = {0};
	char cwd[MAXPATHLEN];
	if (*path != '/' && !getcwd(cwd, sizeof(cwd))) {
		return false;
	}
	const char *parts[] = {*path == '/' ? "" : cwd, path};
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		for (const char *start = parts[i]; *start;) {
			if (*start == '/') {
				start++;
				continue;
			}
			const char *end = strchr(start, '/');
			const size_t length = end ? (size_t) (end - start) : strlen(start);
			/* Keep '..': its meaning can depend on a preceding symlink. */
			if (!(length == 1 && *start == '.')) {
				smart_str_appendc(&logical, '/');
				smart_str_appendl(&logical, start, length);
			}
			start += length;
		}
	}
	if (!logical.s) {
		smart_str_appendc(&logical, '/');
	}
	census_sha256_hex("PHP Census logical target v1", ZSTR_VAL(logical.s), ZSTR_LEN(logical.s), key);
	smart_str_free(&logical);
	return true;
}

static int census_state_child(int parent, const char *name, bool create, bool private)
{
	const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
	int child = openat(parent, name, flags);
	if (child == -1 && errno == ENOENT) {
		if (!create) {
			return CENSUS_MISSING;
		}
		if (mkdirat(parent, name, 0700) == -1 && errno != EEXIST) {
			return -1;
		}
		child = openat(parent, name, flags);
		if (child != -1 && fsync(parent) == -1) {
			close(child);
			return -1;
		}
	}
	if (child != -1 && private) {
		struct stat info;
		if (fstat(child, &info) == -1 || info.st_uid != geteuid() || (info.st_mode & 077)) {
			close(child);
			return -1;
		}
	}
	return child;
}

static int census_open_home(void)
{
	const char *home = getenv("HOME");
	if (home && home[0] == '/') {
		return open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	}
	struct passwd account, *result = NULL;
	char buffer[16384];
	if (getpwuid_r(geteuid(), &account, buffer, sizeof(buffer), &result) != 0
			|| !result || account.pw_dir[0] != '/') {
		return -1;
	}
	return open(account.pw_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

#ifndef __APPLE__
/* An absolute XDG_STATE_HOME can contain several as yet uncreated directories. */
static int census_open_xdg_state(const char *path, bool create)
{
	int directory = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	zend_string *components = zend_string_init(path, strlen(path), false);
	char *context = NULL;
	for (char *name = strtok_r(ZSTR_VAL(components), "/", &context); directory >= 0 && name;
			name = strtok_r(NULL, "/", &context)) {
		int child = census_state_child(directory, name, create, false);
		close(directory);
		directory = child;
	}
	zend_string_release(components);
	return directory;
}
#endif

static int census_open_state_base(bool create)
{
#ifdef __APPLE__
	static const char *const home_state[] = {"Library", "Application Support"};
#else
	static const char *const home_state[] = {".local", "state"};
	const char *xdg = getenv("XDG_STATE_HOME");
	if (xdg && xdg[0] == '/') {
		return census_open_xdg_state(xdg, create);
	}
#endif
	int directory = census_open_home();
	for (size_t i = 0; directory >= 0 && i < sizeof(home_state) / sizeof(home_state[0]); i++) {
		int child = census_state_child(directory, home_state[i], create, false);
		close(directory);
		directory = child;
	}
	return directory;
}

static int census_open_state_root(bool create)
{
	int directory = census_open_state_base(create);
	if (directory < 0) {
		return directory;
	}
	int census = census_state_child(directory, "php-census", create, true);
	close(directory);
	return census;
}

static int census_open_private(int directory, const char *name, int flags, size_t limit, size_t *length)
{
	const int safe_flags = O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
	int file = openat(directory, name, flags | safe_flags, 0600);
	if (file == -1 && (flags & O_EXCL) && (errno == EEXIST || errno == ENOENT)) {
		/* A concurrent creator may win while the initial lookup is in progress. */
		file = openat(directory, name, (flags & ~(O_CREAT | O_EXCL)) | safe_flags);
	}
	if (file == -1) {
		return errno == ENOENT ? CENSUS_MISSING : -1;
	}
	struct stat info;
	if (fstat(file, &info) == -1 || !S_ISREG(info.st_mode) || info.st_uid != geteuid()
			|| (info.st_mode & 077) || info.st_nlink != 1 || (uintmax_t) info.st_size > limit) {
		close(file);
		return -1;
	}
	*length = (size_t) info.st_size;
	return file;
}

static bool census_read_exact(int file, void *data, size_t length)
{
	char *bytes = data;
	while (length) {
		ssize_t read_bytes = read(file, bytes, length);
		if (read_bytes <= 0) {
			if (read_bytes < 0 && errno == EINTR) {
				continue;
			}
			return false;
		}
		length -= read_bytes;
		bytes += read_bytes;
	}
	return true;
}

static bool census_write_exact(int file, const void *data, size_t length)
{
	const char *bytes = data;
	while (length) {
		ssize_t written = write(file, bytes, length);
		if (written <= 0) {
			if (written < 0 && errno == EINTR) {
				continue;
			}
			return false;
		}
		length -= written;
		bytes += written;
	}
	return true;
}

/* The target lock protects the temporary name as well as the committed files. */
static bool census_replace(int directory, const char *name, const void *data, size_t length)
{
	const char *temporary = ".pending";
	if (unlinkat(directory, temporary, 0) == -1 && errno != ENOENT) {
		return false;
	}
	int file = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (file == -1) {
		return false;
	}
	bool ready = census_write_exact(file, data, length) && fsync(file) == 0;
	if (close(file) == -1) {
		ready = false;
	}
	if (ready && renameat(directory, temporary, directory, name) == 0) {
		return fsync(directory) == 0;
	}
	unlinkat(directory, temporary, 0);
	return false;
}

static bool census_lock(int lock)
{
	while (flock(lock, LOCK_EX) == -1) {
		if (errno != EINTR) {
			return false;
		}
	}
	return true;
}

static int census_lock_target(int directory)
{
	size_t length;
	int lock = census_open_private(directory, "lock", O_RDWR | O_CREAT | O_EXCL, 0, &length);
	if (lock < 0) {
		return -1;
	}
	if (!census_lock(lock)) {
		close(lock);
		return -1;
	}
	return lock;
}

static bool census_read_mode(int directory, const census_destination *destination, census_mode *mode)
{
	char value[sizeof(destination->consent)];
	size_t length;
	int file = census_open_private(directory, "consent", O_RDONLY, sizeof(value) - 1, &length);
	if (file < 0) {
		*mode = CENSUS_MODE_LOCAL;
		return file == CENSUS_MISSING;
	}
	bool read_value = census_read_exact(file, value, length);
	close(file);
	if (!read_value) {
		return false;
	}
	value[length] = '\0';
	if (length != strlen(value)) {
		return false;
	}
	if (length == sizeof(value) - 1 && memcmp(value, "on-", sizeof("on-") - 1) == 0
			&& php_cli_census_valid_id(value + sizeof("on-") - 1)) {
		*mode = strcmp(value, destination->consent) == 0 ? CENSUS_MODE_ON : CENSUS_MODE_LOCAL;
		return true;
	}
	for (size_t i = 0; i < sizeof(census_modes) / sizeof(census_modes[0]); i++) {
		if (strcmp(value, census_modes[i]) == 0) {
			*mode = i == CENSUS_MODE_ON && destination->remote ? CENSUS_MODE_LOCAL : i;
			return true;
		}
	}
	return false;
}

static bool census_read_token(int directory, unsigned char token[CENSUS_TOKEN_LENGTH], bool create)
{
	size_t length;
	int file = census_open_private(directory, "token", O_RDONLY, CENSUS_TOKEN_LENGTH, &length);
	if (file >= 0) {
		bool valid = length == CENSUS_TOKEN_LENGTH && census_read_exact(file, token, CENSUS_TOKEN_LENGTH);
		close(file);
		return valid;
	}
	return create && file == CENSUS_MISSING && php_random_bytes_silent(token, CENSUS_TOKEN_LENGTH) == SUCCESS
		&& census_replace(directory, "token", token, CENSUS_TOKEN_LENGTH);
}

static void census_dedup_id(const unsigned char token[CENSUS_TOKEN_LENGTH], char id[CENSUS_ID_LENGTH + 1])
{
	census_sha256_hex("PHP Census deduplication id v1", token, CENSUS_TOKEN_LENGTH, id);
}

static bool census_format_period(char period[CENSUS_PERIOD_LENGTH + 1], int year, int month)
{
	return year >= 1 && year <= 9999 && month >= 1 && month <= 12
		&& snprintf(period, CENSUS_PERIOD_LENGTH + 1, "%04d-%02d", year, month) == CENSUS_PERIOD_LENGTH;
}

static bool census_current_period(char period[CENSUS_PERIOD_LENGTH + 1])
{
	time_t now = time(NULL);
	struct tm utc;
	return now != (time_t) -1 && gmtime_r(&now, &utc)
		&& census_format_period(period, utc.tm_year + 1900, utc.tm_mon + 1);
}

bool php_cli_census_valid_period(const char *period)
{
	for (size_t i = 0; i < CENSUS_PERIOD_LENGTH; i++) {
		if (i == 4 ? period[i] != '-' : period[i] < '0' || period[i] > '9') {
			return false;
		}
	}
	return memcmp(period, "0000", 4) != 0
		&& memcmp(period + 5, "01", 2) >= 0 && memcmp(period + 5, "12", 2) <= 0;
}

bool php_cli_census_valid_id(const char *id)
{
	for (size_t i = 0; i < CENSUS_ID_LENGTH; i++) {
		if ((id[i] < '0' || id[i] > '9') && (id[i] < 'a' || id[i] > 'f')) {
			return false;
		}
	}
	return true;
}

static bool census_read_receipt(int directory, const census_destination *destination, census_upload_slot *receipt)
{
	size_t size;
	char bytes[CENSUS_PERIOD_LENGTH + CENSUS_ID_LENGTH];
	int file = census_open_private(directory, destination->receipt, O_RDONLY, sizeof(bytes), &size);
	if (file < 0) {
		return file == CENSUS_MISSING;
	}
	bool read = size == sizeof(bytes) && census_read_exact(file, bytes, sizeof(bytes));
	close(file);
	if (!read || !php_cli_census_valid_period(bytes) || !php_cli_census_valid_id(bytes + CENSUS_PERIOD_LENGTH)) {
		return false;
	}
	memcpy(receipt->period, bytes, CENSUS_PERIOD_LENGTH);
	receipt->period[CENSUS_PERIOD_LENGTH] = '\0';
	memcpy(receipt->id, bytes + CENSUS_PERIOD_LENGTH, CENSUS_ID_LENGTH);
	receipt->id[CENSUS_ID_LENGTH] = '\0';
	return true;
}

static bool census_save_receipt(int directory, const census_destination *destination, const census_upload_slot *receipt)
{
	char bytes[CENSUS_PERIOD_LENGTH + CENSUS_ID_LENGTH];
	memcpy(bytes, receipt->period, CENSUS_PERIOD_LENGTH);
	memcpy(bytes + CENSUS_PERIOD_LENGTH, receipt->id, CENSUS_ID_LENGTH);
	return census_replace(directory, destination->receipt, bytes, sizeof(bytes));
}

static bool census_snapshot_period(int directory, const char *name, char period[CENSUS_PERIOD_LENGTH + 1])
{
	char header[sizeof(census_period_prefix) - 1 + CENSUS_PERIOD_LENGTH + 2];
	size_t length;
	int file = census_open_private(directory, name, O_RDONLY, CENSUS_MAX_SNAPSHOT_BYTES, &length);
	if (file < 0) {
		*period = '\0';
		return file == CENSUS_MISSING;
	}
	bool read_header = length >= sizeof(header) && census_read_exact(file, header, sizeof(header));
	close(file);
	const size_t prefix_length = sizeof(census_period_prefix) - 1;
	if (!read_header || memcmp(header, census_period_prefix, prefix_length) != 0
			|| !php_cli_census_valid_period(header + prefix_length)
			|| memcmp(header + sizeof(header) - 2, "\",", 2) != 0) {
		return false;
	}
	memcpy(period, header + prefix_length, CENSUS_PERIOD_LENGTH);
	period[CENSUS_PERIOD_LENGTH] = '\0';
	return true;
}

static bool census_snapshot_coverage(int directory, const char *name, zval *coverage)
{
	size_t length;
	int file = census_open_private(directory, name, O_RDONLY, CENSUS_MAX_SNAPSHOT_BYTES, &length);
	if (file < 0) {
		return false;
	}
	zend_string *json = zend_string_alloc(length, false);
	bool read_snapshot = census_read_exact(file, ZSTR_VAL(json), length);
	close(file);
	ZSTR_VAL(json)[length] = '\0';
	zval report;
	zend_result decoded = read_snapshot
		? php_json_decode_ex(&report, ZSTR_VAL(json), length, PHP_JSON_OBJECT_AS_ARRAY, 32) : FAILURE;
	zend_string_release(json);
	if (decoded == FAILURE) {
		return false;
	}
	zval *field = Z_TYPE(report) == IS_ARRAY ? zend_hash_str_find(Z_ARRVAL(report), ZEND_STRL("coverage")) : NULL;
	bool valid = field && Z_TYPE_P(field) == IS_ARRAY;
	if (valid) {
		ZVAL_COPY(coverage, field);
	}
	zval_ptr_dtor(&report);
	return valid;
}

static zend_string *census_encode_snapshot(zval *report)
{
	smart_str json = {0};
	if (php_json_encode(&json, report, 0) != SUCCESS || ZSTR_LEN(json.s) > CENSUS_MAX_SNAPSHOT_BYTES) {
		smart_str_free(&json);
		return NULL;
	}
	return smart_str_extract(&json);
}

static bool census_save_snapshot(int directory, const char *name, zval *report)
{
	zend_string *json = census_encode_snapshot(report);
	if (!json) {
		return false;
	}
	bool saved = census_replace(directory, name, ZSTR_VAL(json), ZSTR_LEN(json));
	zend_string_release(json);
	return saved;
}

static bool census_local_periods(int directory, char periods[2][CENSUS_PERIOD_LENGTH + 1])
{
	return directory < 0 || (census_snapshot_period(directory, census_snapshots[0], periods[0])
		&& census_snapshot_period(directory, census_snapshots[1], periods[1]));
}

static bool census_consent_unchanged(int directory, int consent)
{
	struct stat before, after;
	return fstat(consent, &before) == 0 && fstatat(directory, "consent", &after, AT_SYMLINK_NOFOLLOW) == 0
		&& before.st_dev == after.st_dev && before.st_ino == after.st_ino;
}

static int census_upload_unavailable(void)
{
	fputs("Census submission is unavailable. The next invocation can retry.\n", stderr);
	return 0;
}

static int census_state_error(void)
{
	fputs("Census could not read or update private state.\n", stderr);
	return 1;
}

static int census_submit(int root, int directory, const census_destination *destination, const char *dedup_id,
		const census_upload_slot *lease, const zend_string *json)
{
	census_upload_slot receipt = {0};
	char periods[2][CENSUS_PERIOD_LENGTH + 1] = {{0}};
	if (!census_read_receipt(directory, destination, &receipt) || !census_local_periods(directory, periods)) {
		return census_state_error();
	}
	if (strcmp(receipt.period, lease->period) >= 0) {
		return 0;
	}
	const size_t latest = strcmp(periods[0], periods[1]) < 0 ? 1 : 0;
	const int compare = strcmp(periods[latest], lease->period);
	if (compare <= 0 && !census_replace(directory, census_snapshots[compare == 0 ? latest : 1 - latest],
			ZSTR_VAL(json), ZSTR_LEN(json))) {
		return census_state_error();
	}

	unsigned char token[CENSUS_TOKEN_LENGTH];
	if (!census_read_token(directory, token, false)) {
		ZEND_SECURE_ZERO(token, sizeof(token));
		return census_state_error();
	}
	char current_id[CENSUS_ID_LENGTH + 1];
	census_dedup_id(token, current_id);
	if (strcmp(dedup_id, current_id) != 0) {
		ZEND_SECURE_ZERO(token, sizeof(token));
		return 0;
	}
	census_upload_status status = php_cli_census_exchange(root, destination->remote, token, dedup_id, lease, json, &receipt);
	ZEND_SECURE_ZERO(token, sizeof(token));
	if (status == CENSUS_UPLOAD_ACCEPTED && strcmp(receipt.period, lease->period) >= 0) {
		return census_save_receipt(directory, destination, &receipt) ? 0 : census_state_error();
	}
	return status == CENSUS_UPLOAD_RETRY ? 0 : census_upload_unavailable();
}

static int census_upload(int root, int directory, int lock, const char *path,
		const census_destination *destination, const census_upload_slot *previous)
{
	if (!php_cli_census_receiver_available(root, destination->remote)) {
		return census_upload_unavailable();
	}

	unsigned char token[CENSUS_TOKEN_LENGTH];
	if (!census_read_token(directory, token, true)) {
		ZEND_SECURE_ZERO(token, sizeof(token));
		return census_state_error();
	}
	char dedup_id[CENSUS_ID_LENGTH + 1];
	census_dedup_id(token, dedup_id);
	census_upload_slot lease;
	census_upload_status status = php_cli_census_exchange(root, destination->remote, token, dedup_id, NULL, NULL, &lease);
	ZEND_SECURE_ZERO(token, sizeof(token));
	if (status == CENSUS_UPLOAD_UNAVAILABLE) {
		return census_upload_unavailable();
	}
	if (status == CENSUS_UPLOAD_RETRY) {
		return 0;
	}
	if (status == CENSUS_UPLOAD_ACCEPTED) {
		return strcmp(lease.period, previous->period) <= 0 || census_save_receipt(directory, destination, &lease)
			? 0 : census_state_error();
	}

	/* Keep the consent inode open so a local/off/on transition invalidates this lease locally. */
	size_t ignored;
	int consent = census_open_private(directory, "consent", O_RDONLY, sizeof(destination->consent) - 1, &ignored);
	if (consent < 0) {
		return census_state_error();
	}
	if (flock(lock, LOCK_UN) == -1) {
		close(consent);
		return census_state_error();
	}
	zval report;
	if (!php_cli_census_collect(path, lease.period, dedup_id, &report)) {
		close(consent);
		return 0;
	}
	zend_string *json = census_encode_snapshot(&report);
	zval_ptr_dtor(&report);
	if (!json) {
		close(consent);
		return census_upload_unavailable();
	}
	if (!census_lock(lock)) {
		zend_string_release(json);
		close(consent);
		return census_state_error();
	}
	const bool consent_unchanged = census_consent_unchanged(directory, consent);
	close(consent);
	int result = consent_unchanged ? census_submit(root, directory, destination, dedup_id, &lease, json) : 0;
	zend_string_release(json);
	return result;
}

static bool census_write_status(census_mode mode, const char *now, const char *last,
		const char *accepted, bool upload_available, const census_remote_transport *remote, zval *coverage)
{
	zval status;
	array_init(&status);
	add_assoc_string(&status, "mode", census_modes[mode]);
	if (*last) {
		add_assoc_string(&status, "last_local_period", last);
	} else {
		add_assoc_null(&status, "last_local_period");
	}
	if (*accepted) {
		add_assoc_string(&status, "last_accepted_period", accepted);
	} else {
		add_assoc_null(&status, "last_accepted_period");
	}
	add_assoc_zval(&status, "coverage", coverage);
	const char *last_due = mode == CENSUS_MODE_ON ? accepted : last;
	if (mode == CENSUS_MODE_OFF) {
		add_assoc_null(&status, "next_due_period");
	} else if (strcmp(last_due, now) >= 0) {
		char next[CENSUS_PERIOD_LENGTH + 1];
		int year = atoi(last_due), month = atoi(last_due + 5);
		if (census_format_period(next, year + (month == 12), month % 12 + 1)) {
			add_assoc_string(&status, "next_due_period", next);
		} else {
			add_assoc_null(&status, "next_due_period");
		}
	} else {
		add_assoc_string(&status, "next_due_period", now);
	}
	add_assoc_bool(&status, "upload_available", upload_available);
	if (remote) {
		add_assoc_string(&status, "upload_endpoint", remote->endpoint);
	}
	return php_cli_census_write_json(&status);
}

static int census_state_workflow(int root, int directory, int lock, census_command command,
		census_mode requested, const char *path, const census_destination *destination)
{
	census_mode mode = CENSUS_MODE_LOCAL;
	if (directory >= 0 && !census_read_mode(directory, destination, &mode)) {
		return census_state_error();
	}
	if (command == CENSUS_COMMAND_SET_MODE) {
		const char *value = requested == CENSUS_MODE_ON ? destination->consent : census_modes[requested];
		/* Explicit local mode also revokes any consent scoped to a different receiver. */
		if ((requested != mode || requested == CENSUS_MODE_LOCAL)
				&& !census_replace(directory, "consent", value, strlen(value))) {
			return census_state_error();
		}
		if (requested != CENSUS_MODE_ON) {
			return 0;
		}
		mode = requested;
	}

	if (command != CENSUS_COMMAND_STATUS && mode == CENSUS_MODE_OFF) {
		return 0;
	}

	char now[CENSUS_PERIOD_LENGTH + 1];
	if (!census_current_period(now)) {
		fputs("Census could not determine the current UTC month.\n", stderr);
		return 1;
	}
	census_upload_slot receipt = {0};
	if ((mode == CENSUS_MODE_ON || command == CENSUS_COMMAND_STATUS) && directory >= 0
			&& !census_read_receipt(directory, destination, &receipt)) {
		return census_state_error();
	}
	if (command != CENSUS_COMMAND_STATUS && mode == CENSUS_MODE_ON) {
		return strcmp(receipt.period, now) >= 0 ? 0 : census_upload(root, directory, lock, path, destination, &receipt);
	}
	char periods[2][CENSUS_PERIOD_LENGTH + 1] = {{0}};
	if (!census_local_periods(directory, periods)) {
		return census_state_error();
	}
	const size_t latest = strcmp(periods[0], periods[1]) < 0 ? 1 : 0;
	const char *last = periods[latest];
	if (command == CENSUS_COMMAND_STATUS) {
		zval coverage;
		ZVAL_NULL(&coverage);
		if (*last && !census_snapshot_coverage(directory, census_snapshots[latest], &coverage)) {
			return census_state_error();
		}
		return census_write_status(mode, now, last, receipt.period,
			php_cli_census_receiver_available(root, destination->remote), destination->remote, &coverage)
			? 0 : 1;
	}
	if (strcmp(last, now) >= 0) {
		return 0;
	}

	unsigned char token[CENSUS_TOKEN_LENGTH];
	char dedup_id[CENSUS_ID_LENGTH + 1];
	bool has_token = census_read_token(directory, token, true);
	if (has_token) {
		census_dedup_id(token, dedup_id);
	}
	ZEND_SECURE_ZERO(token, sizeof(token));
	if (!has_token) {
		return census_state_error();
	}
	zval report;
	if (!php_cli_census_collect(path, now, dedup_id, &report)) {
		return 1;
	}
	bool saved = census_save_snapshot(directory, census_snapshots[1 - latest], &report);
	zval_ptr_dtor(&report);
	return saved ? 0 : census_state_error();
}

int php_cli_census_workflow(int argc, char *const argv[], const census_remote_transport *remote)
{
	census_command command = CENSUS_COMMAND_RUN;
	census_mode requested = CENSUS_MODE_LOCAL;
	int first = 0;
	if (argc) {
		if (!strcmp(argv[0], "export")) {
			command = CENSUS_COMMAND_EXPORT;
		} else if (!strcmp(argv[0], "status")) {
			command = CENSUS_COMMAND_STATUS;
		} else if (!strcmp(argv[0], "--build-rules")) {
			command = CENSUS_COMMAND_BUILD_RULES;
		} else {
			for (size_t i = 0; i < sizeof(census_modes) / sizeof(census_modes[0]); i++) {
				if (!strcmp(argv[0], census_modes[i])) {
					command = CENSUS_COMMAND_SET_MODE;
					requested = i;
					break;
				}
			}
		}
		first = command != CENSUS_COMMAND_RUN;
	}
	if (command == CENSUS_COMMAND_BUILD_RULES) {
		if (argc != 1) {
			goto usage;
		}
		zval rules;
		php_cli_census_api_rules(&rules);
		php_cli_census_report_rules(&rules);
		php_cli_census_composer_rules(&rules);
		return php_cli_census_write_json(&rules) ? 0 : 1;
	}

	if (first < argc && !strcmp(argv[first], "--")) {
		first++;
	} else if (first < argc && argv[first][0] == '-') {
		goto usage;
	}
	if (argc - first > 1 || (first < argc && argv[first][0] == '\0')) {
		goto usage;
	}

	const char *path = first < argc ? argv[first] : ".";
	if (command == CENSUS_COMMAND_EXPORT) {
		zval report;
		return php_cli_census_collect(path, NULL, NULL, &report) && php_cli_census_write_json(&report) ? 0 : 1;
	}

	char key[2 * CENSUS_DIGEST_LENGTH + 1];
	if (!census_target_key(path, key)) {
		fputs("Census could not establish a logical target.\n", stderr);
		return 1;
	}
	census_destination destination;
	census_set_destination(&destination, remote);
	const bool create = command != CENSUS_COMMAND_STATUS;
	int root = census_open_state_root(create);
	int directory = root < 0 ? root : census_state_child(root, key, create, true);
	if (directory == CENSUS_MISSING && command == CENSUS_COMMAND_STATUS) {
		int result = census_state_workflow(root, directory, -1, command, requested, path, &destination);
		if (root >= 0) {
			close(root);
		}
		return result;
	}
	if (directory < 0) {
		if (root >= 0) {
			close(root);
		}
		fputs("Census could not open private state.\n", stderr);
		return 1;
	}
	int lock = census_lock_target(directory);
	if (lock < 0) {
		close(directory);
		close(root);
		fputs("Census could not lock private state.\n", stderr);
		return 1;
	}
	int result = census_state_workflow(root, directory, lock, command, requested, path, &destination);
	close(lock);
	close(directory);
	close(root);
	return result;

usage:
	fputs("Usage: php --census [export|status|local|on|off] [--] [path]\n", stderr);
	return 1;
}
