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
#include <time.h>

#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

enum {
	CENSUS_PROTOCOL = 1,
	CENSUS_PREFLIGHT = 1,
	CENSUS_SUBMIT = 2,
	CENSUS_MAX_LEASE_SECONDS = 90,
	CENSUS_TIMEOUT_SECONDS = 2,
};

#if defined(__APPLE__) || defined(__linux__)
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

static bool census_socket_exchange(int root, const census_upload_request *request,
		unsigned char response[CENSUS_REPLY_LENGTH])
{
	struct sockaddr_un address = {0};
	if (!census_receiver_address(root, &address)) {
		return false;
	}
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd == -1) {
		return false;
	}
	const zend_hrtime_t deadline = zend_hrtime() + CENSUS_TIMEOUT_SECONDS * (zend_hrtime_t) ZEND_NANO_IN_SEC;
#ifdef SO_NOSIGPIPE
	const int no_sigpipe = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) == -1) {
		close(fd);
		return false;
	}
#endif
	bool exchanged = fcntl(fd, F_SETFD, FD_CLOEXEC) != -1 && fcntl(fd, F_SETFL, O_NONBLOCK) != -1
		&& census_connect(fd, &address, deadline)
		&& census_socket_write(fd, request->prefix, request->prefix_length, deadline)
		&& (!request->report || census_socket_write(fd, ZSTR_VAL(request->report), ZSTR_LEN(request->report), deadline))
		&& census_socket_read(fd, response, CENSUS_REPLY_LENGTH, deadline);
	close(fd);
	return exchanged;
}
#endif

bool php_cli_census_receiver_available(int root, const census_remote_transport *remote)
{
	if (remote) {
		return true;
	}
#if defined(__APPLE__) || defined(__linux__)
	struct sockaddr_un address = {0};
	return census_receiver_address(root, &address);
#else
	return false;
#endif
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

static census_upload_status census_exchange_once(int root, const census_remote_transport *remote,
		const census_upload_request *request, census_upload_slot *reply)
{
	unsigned char response[CENSUS_REPLY_LENGTH];
	bool received = false;
	if (remote) {
		received = remote->exchange(request, response);
	}
#if defined(__APPLE__) || defined(__linux__)
	else {
		received = census_socket_exchange(root, request, response);
	}
#endif
	return received ? census_decode_reply(response, reply, request->report != NULL) : CENSUS_UPLOAD_UNAVAILABLE;
}

census_upload_status php_cli_census_exchange(int root, const census_remote_transport *remote,
		const unsigned char token[CENSUS_TOKEN_LENGTH], const char *dedup_id, const census_upload_slot *lease,
		const zend_string *report, census_upload_slot *reply)
{
	if (lease && (!report || ZSTR_LEN(report) == 0 || ZSTR_LEN(report) > CENSUS_MAX_SNAPSHOT_BYTES)) {
		return CENSUS_UPLOAD_UNAVAILABLE;
	}
	census_upload_request request = {
		.prefix = {CENSUS_PROTOCOL, lease ? CENSUS_SUBMIT : CENSUS_PREFLIGHT},
		.prefix_length = CENSUS_REQUEST_HEADER_LENGTH,
	};
	memcpy(request.prefix + 2, token, CENSUS_TOKEN_LENGTH);
	memcpy(request.prefix + 2 + CENSUS_TOKEN_LENGTH, dedup_id, CENSUS_ID_LENGTH);
	if (lease) {
		memcpy(request.prefix + request.prefix_length, lease->id, CENSUS_ID_LENGTH);
		request.prefix_length += CENSUS_ID_LENGTH;
		const uint32_t length = (uint32_t) ZSTR_LEN(report);
		request.prefix[request.prefix_length++] = (unsigned char) (length >> 24);
		request.prefix[request.prefix_length++] = (unsigned char) (length >> 16);
		request.prefix[request.prefix_length++] = (unsigned char) (length >> 8);
		request.prefix[request.prefix_length++] = (unsigned char) length;
		request.report = report;
	}
	census_upload_status status = census_exchange_once(root, remote, &request, reply);
	if (status == CENSUS_UPLOAD_UNAVAILABLE && php_cli_census_receiver_available(root, remote)) {
		unsigned char random = 0;
		if (php_random_bytes_silent(&random, sizeof(random)) == SUCCESS) {
			const struct timespec delay = {.tv_nsec = (25 + random % 100) * 1000000L};
			nanosleep(&delay, NULL);
		}
		status = census_exchange_once(root, remote, &request, reply);
	}
	ZEND_SECURE_ZERO(request.prefix, sizeof(request.prefix));
	return status;
}
