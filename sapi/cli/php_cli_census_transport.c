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
#include "ext/random/php_random_csprng.h"
#include "zend_hrtime.h"

#if defined(__APPLE__) || defined(__linux__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum {
	CENSUS_PROTOCOL = 1,
	CENSUS_PREFLIGHT = 1,
	CENSUS_SUBMIT = 2,
	CENSUS_REPLY_LENGTH = 1 + CENSUS_PERIOD_LENGTH + CENSUS_ID_LENGTH + 1,
	CENSUS_MAX_LEASE_SECONDS = 90,
	CENSUS_TIMEOUT_SECONDS = 2,
};

static const char census_receiver_socket[] = "receiver.sock";

static bool census_receiver_address(int root, struct sockaddr_un *address)
{
	struct stat info;
	if (root < 0 || fstatat(root, census_receiver_socket, &info, AT_SYMLINK_NOFOLLOW) == -1
			|| !S_ISSOCK(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 077)) {
		return false;
	}
	address->sun_family = AF_UNIX;
#ifdef __APPLE__
	char directory[MAXPATHLEN];
	if (fcntl(root, F_GETPATH, directory) == -1) {
		return false;
	}
	const int length = snprintf(address->sun_path, sizeof(address->sun_path), "%s/%s",
		directory, census_receiver_socket);
#else
	const int length = snprintf(address->sun_path, sizeof(address->sun_path), "/proc/self/fd/%d/%s",
		root, census_receiver_socket);
#endif
	return length > 0 && (size_t) length < sizeof(address->sun_path);
}

bool php_cli_census_receiver_available(int root)
{
	struct sockaddr_un address = {0};
	return census_receiver_address(root, &address);
}

static bool census_wait_socket(int fd, short events, zend_hrtime_t deadline)
{
	for (;;) {
		const zend_hrtime_t now = zend_hrtime();
		if (now >= deadline) {
			return false;
		}
		const int milliseconds = (int) ((deadline - now + 999999) / 1000000);
		struct pollfd poll_fd = {.fd = fd, .events = events};
		const int ready = poll(&poll_fd, 1, milliseconds);
		if (ready >= 0 || errno != EINTR) {
			return ready > 0 && (poll_fd.revents & events);
		}
	}
}

static bool census_receiver_peer(int fd)
{
#ifdef __APPLE__
	uid_t uid;
	gid_t gid;
	return getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
#else
	struct ucred peer;
	socklen_t length = sizeof(peer);
	return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0
		&& length == sizeof(peer) && peer.uid == geteuid();
#endif
}

static bool census_connect(int fd, const struct sockaddr_un *address, zend_hrtime_t deadline)
{
	if (connect(fd, (const struct sockaddr *) address, sizeof(*address)) == -1) {
		if ((errno != EINPROGRESS && errno != EINTR) || !census_wait_socket(fd, POLLOUT, deadline)) {
			return false;
		}
		int error;
		socklen_t length = sizeof(error);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == -1 || error) {
			return false;
		}
	}
	return census_receiver_peer(fd);
}

static bool census_socket_write(int fd, const void *data, size_t length, zend_hrtime_t deadline)
{
	const char *bytes = data;
#ifdef MSG_NOSIGNAL
	const int flags = MSG_NOSIGNAL;
#else
	const int flags = 0;
#endif
	while (length && census_wait_socket(fd, POLLOUT, deadline)) {
		const ssize_t sent = send(fd, bytes, length, flags);
		if (sent <= 0) {
			if (sent < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
				continue;
			}
			return false;
		}
		bytes += sent;
		length -= sent;
	}
	return length == 0;
}

static bool census_socket_read(int fd, void *data, size_t length, zend_hrtime_t deadline)
{
	char *bytes = data;
	while (length && census_wait_socket(fd, POLLIN, deadline)) {
		const ssize_t received = recv(fd, bytes, length, 0);
		if (received <= 0) {
			if (received < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
				continue;
			}
			return false;
		}
		bytes += received;
		length -= received;
	}
	return length == 0;
}

static census_upload_status census_decode_reply(const unsigned char bytes[CENSUS_REPLY_LENGTH],
		census_upload_slot *reply, bool submitted)
{
	const unsigned char status = bytes[0];
	const unsigned char delay = bytes[CENSUS_REPLY_LENGTH - 1];
	if (status < CENSUS_UPLOAD_LEASE || status > CENSUS_UPLOAD_RETRY
			|| (submitted && status == CENSUS_UPLOAD_LEASE)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	memcpy(reply->period, bytes + 1, CENSUS_PERIOD_LENGTH);
	reply->period[CENSUS_PERIOD_LENGTH] = '\0';
	if (!php_cli_census_valid_period(reply->period)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	memcpy(reply->id, bytes + 1 + CENSUS_PERIOD_LENGTH, CENSUS_ID_LENGTH);
	reply->id[CENSUS_ID_LENGTH] = '\0';
	if (status == CENSUS_UPLOAD_RETRY) {
		for (size_t i = 0; i < CENSUS_ID_LENGTH; i++) {
			if (reply->id[i]) {
				return CENSUS_UPLOAD_UNAVAILABLE;
			}
		}
	} else if (!php_cli_census_valid_id(reply->id)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	if (status == CENSUS_UPLOAD_ACCEPTED ? delay != 0 : delay == 0 || delay > CENSUS_MAX_LEASE_SECONDS) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	return status;
}

static census_upload_status census_exchange_once(int root, const unsigned char token[CENSUS_TOKEN_LENGTH],
		const char *dedup_id, const census_upload_slot *lease, const zend_string *report, census_upload_slot *reply)
{
	struct sockaddr_un address = {0};
	if (!census_receiver_address(root, &address)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd == -1) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	census_upload_status status = CENSUS_UPLOAD_UNAVAILABLE;
	const zend_hrtime_t deadline = zend_hrtime() + CENSUS_TIMEOUT_SECONDS * (zend_hrtime_t) ZEND_NANO_IN_SEC;
#ifdef SO_NOSIGPIPE
	const int no_sigpipe = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) == -1) {
		close(fd);
		return status;
	}
#endif
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) != -1 && fcntl(fd, F_SETFL, O_NONBLOCK) != -1
			&& census_connect(fd, &address, deadline)) {
		const unsigned char header[] = {CENSUS_PROTOCOL, lease ? CENSUS_SUBMIT : CENSUS_PREFLIGHT};
		bool sent = census_socket_write(fd, header, sizeof(header), deadline)
			&& census_socket_write(fd, token, CENSUS_TOKEN_LENGTH, deadline)
			&& census_socket_write(fd, dedup_id, CENSUS_ID_LENGTH, deadline);
		if (sent && lease) {
			const uint32_t length = htonl((uint32_t) ZSTR_LEN(report));
			sent = census_socket_write(fd, lease->id, CENSUS_ID_LENGTH, deadline)
				&& census_socket_write(fd, &length, sizeof(length), deadline)
				&& census_socket_write(fd, ZSTR_VAL(report), ZSTR_LEN(report), deadline);
		}
		unsigned char response[CENSUS_REPLY_LENGTH];
		if (sent && census_socket_read(fd, response, sizeof(response), deadline)) {
			status = census_decode_reply(response, reply, lease != NULL);
		}
	}
	close(fd);
	return status;
}

census_upload_status php_cli_census_exchange(int root, const unsigned char token[CENSUS_TOKEN_LENGTH],
		const char *dedup_id, const census_upload_slot *lease, const zend_string *report, census_upload_slot *reply)
{
	if (lease && (!report || ZSTR_LEN(report) == 0 || ZSTR_LEN(report) > CENSUS_MAX_SNAPSHOT_BYTES)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	census_upload_status status = census_exchange_once(root, token, dedup_id, lease, report, reply);
	if (status == CENSUS_UPLOAD_UNAVAILABLE && php_cli_census_receiver_available(root)) {
		unsigned char random = 0;
		if (php_random_bytes_silent(&random, sizeof(random)) == SUCCESS) {
			const struct timespec delay = {.tv_nsec = (25 + random % 100) * 1000000L};
			nanosleep(&delay, NULL);
		}
		status = census_exchange_once(root, token, dedup_id, lease, report, reply);
	}
	return status;
}
#else
bool php_cli_census_receiver_available(int root)
{
	return false;
}

census_upload_status php_cli_census_exchange(int root, const unsigned char token[CENSUS_TOKEN_LENGTH],
		const char *dedup_id, const census_upload_slot *lease, const zend_string *report, census_upload_slot *reply)
{
	return CENSUS_UPLOAD_UNAVAILABLE;
}
#endif
