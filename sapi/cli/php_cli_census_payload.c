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

enum {
	CENSUS_PAYLOAD_MAX_BYTES = 64 * 1024,
	CENSUS_PAYLOAD_MAX_NODES = 1024,
	CENSUS_PAYLOAD_MAX_DEPTH = 32,
};

typedef struct {
	const char *cursor;
	const char *end;
	size_t nodes_left;
	bool uppercase_s;
} census_payload;

static bool census_payload_byte(census_payload *payload, char byte)
{
	if (payload->cursor == payload->end || *payload->cursor != byte) {
		return false;
	}
	payload->cursor++;
	return true;
}

static bool census_payload_literal(census_payload *payload, const char *text, size_t length)
{
	if ((size_t) (payload->end - payload->cursor) < length || memcmp(payload->cursor, text, length) != 0) {
		return false;
	}
	payload->cursor += length;
	return true;
}

static bool census_payload_digit(char byte)
{
	return byte >= '0' && byte <= '9';
}

static bool census_payload_hex(char byte)
{
	return census_payload_digit(byte) || (byte >= 'a' && byte <= 'f') || (byte >= 'A' && byte <= 'F');
}

static bool census_payload_digits(census_payload *payload)
{
	const char *start = payload->cursor;
	while (payload->cursor != payload->end && census_payload_digit(*payload->cursor)) {
		payload->cursor++;
	}
	return payload->cursor != start;
}

static bool census_payload_size(census_payload *payload, size_t *value, size_t limit)
{
	const char *start = payload->cursor;
	size_t number = 0;
	while (payload->cursor != payload->end && census_payload_digit(*payload->cursor)) {
		const size_t digit = *payload->cursor - '0';
		if (digit > limit || number > (limit - digit) / 10) {
			return false;
		}
		number = number * 10 + digit;
		payload->cursor++;
	}
	*value = number;
	return payload->cursor != start;
}

static void census_payload_sign(census_payload *payload)
{
	if (!census_payload_byte(payload, '-')) {
		census_payload_byte(payload, '+');
	}
}

static bool census_payload_double(census_payload *payload)
{
	if (census_payload_literal(payload, ZEND_STRL("NAN;")) || census_payload_literal(payload, ZEND_STRL("INF;"))
			|| census_payload_literal(payload, ZEND_STRL("-INF;"))) {
		return true;
	}
	census_payload_sign(payload);
	bool digits = census_payload_digits(payload);
	if (census_payload_byte(payload, '.')) {
		digits |= census_payload_digits(payload);
	}
	if (!digits) {
		return false;
	}
	if (census_payload_byte(payload, 'e') || census_payload_byte(payload, 'E')) {
		census_payload_sign(payload);
		if (!census_payload_digits(payload)) {
			return false;
		}
	}
	return census_payload_byte(payload, ';');
}

static bool census_payload_skip(census_payload *payload, size_t length)
{
	if (length > (size_t) (payload->end - payload->cursor)) {
		return false;
	}
	payload->cursor += length;
	return true;
}

static bool census_payload_quoted(census_payload *payload, size_t *length, bool escaped)
{
	if (!census_payload_size(payload, length, CENSUS_PAYLOAD_MAX_BYTES)
			|| !census_payload_literal(payload, ZEND_STRL(":\""))) {
		return false;
	}
	if (!escaped) {
		return census_payload_skip(payload, *length) && census_payload_byte(payload, '"');
	}
	for (size_t i = 0; i < *length; i++) {
		if (payload->cursor == payload->end) {
			return false;
		}
		if (*payload->cursor++ == '\\') {
			if (payload->end - payload->cursor < 2 || !census_payload_hex(payload->cursor[0])
					|| !census_payload_hex(payload->cursor[1])) {
				return false;
			}
			payload->cursor += 2;
		}
	}
	return census_payload_byte(payload, '"');
}

static bool census_payload_value(census_payload *payload, unsigned int depth, bool key);

static bool census_payload_pairs(census_payload *payload, unsigned int depth)
{
	size_t pairs;
	if (!census_payload_size(payload, &pairs, payload->nodes_left / 2)
			|| !census_payload_literal(payload, ZEND_STRL(":{"))) {
		return false;
	}
	for (size_t i = 0; i < pairs; i++) {
		if (!census_payload_value(payload, depth + 1, true) || !census_payload_value(payload, depth + 1, false)) {
			return false;
		}
	}
	return census_payload_byte(payload, '}');
}

static bool census_payload_value(census_payload *payload, unsigned int depth, bool key)
{
	if (!payload->nodes_left || depth > CENSUS_PAYLOAD_MAX_DEPTH || payload->cursor == payload->end) {
		return false;
	}
	payload->nodes_left--;
	const char tag = *payload->cursor++;
	if (key && tag != 'i' && tag != 's' && tag != 'S') {
		return false;
	}
	if (tag == 'N') {
		return census_payload_byte(payload, ';');
	}
	if (!census_payload_byte(payload, ':')) {
		return false;
	}
	size_t length;
	switch (tag) {
		case 'b':
			return census_payload_literal(payload, ZEND_STRL("0;")) || census_payload_literal(payload, ZEND_STRL("1;"));
		case 'i':
			census_payload_sign(payload);
			return census_payload_digits(payload) && census_payload_byte(payload, ';');
		case 'd':
			return census_payload_double(payload);
		case 'S':
			payload->uppercase_s = true;
			ZEND_FALLTHROUGH;
		case 's':
			return census_payload_quoted(payload, &length, tag == 'S') && census_payload_byte(payload, ';');
		case 'a':
			return census_payload_pairs(payload, depth);
		case 'O':
			return census_payload_quoted(payload, &length, false) && length != 0 && census_payload_byte(payload, ':')
				&& census_payload_pairs(payload, depth);
		case 'C':
			/* A custom serialization body is an opaque byte string in the outer grammar. */
			return census_payload_quoted(payload, &length, false) && length != 0 && census_payload_byte(payload, ':')
				&& census_payload_size(payload, &length, CENSUS_PAYLOAD_MAX_BYTES)
				&& census_payload_literal(payload, ZEND_STRL(":{")) && census_payload_skip(payload, length)
				&& census_payload_byte(payload, '}');
		case 'E': {
			if (!census_payload_quoted(payload, &length, false) || length < 3) {
				return false;
			}
			const char *start = payload->cursor - length - 1;
			const char *separator = memchr(start, ':', length);
			return separator && separator != start && separator + 1 < payload->cursor - 1
				&& census_payload_byte(payload, ';');
		}
		case 'r':
		case 'R':
			return census_payload_size(payload, &length, SIZE_MAX) && length != 0 && census_payload_byte(payload, ';');
		default:
			return false;
	}
}

census_serialized_status php_cli_census_serialized_payload(const zend_string *input)
{
	if (!input || ZSTR_LEN(input) > CENSUS_PAYLOAD_MAX_BYTES) {
		return CENSUS_SERIALIZED_UNKNOWN;
	}
	census_payload payload = {
		.cursor = ZSTR_VAL(input), .end = ZSTR_VAL(input) + ZSTR_LEN(input), .nodes_left = CENSUS_PAYLOAD_MAX_NODES,
	};
	if (!census_payload_value(&payload, 0, false) || payload.cursor != payload.end) {
		return CENSUS_SERIALIZED_UNKNOWN;
	}
	return payload.uppercase_s ? CENSUS_SERIALIZED_UPPERCASE_S : CENSUS_SERIALIZED_NO_UPPERCASE_S;
}
