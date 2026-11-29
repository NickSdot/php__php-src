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
#include "zend_ini.h"
#include "zend_operators.h"

#ifdef HAVE_UODBC
# include "ext/odbc/php_odbc.h"
# include "ext/odbc/php_odbc_includes.h"
#endif
#ifdef HAVE_LDAP
# include <ldap.h>
#endif

typedef enum {
	CENSUS_INI_BOOLEAN,
	CENSUS_INI_DISPLAY_ERRORS,
	CENSUS_INI_DESTINATION,
	CENSUS_INI_MEMORY_LIMIT,
	CENSUS_INI_SECONDS,
	CENSUS_INI_PRESENCE,
	CENSUS_INI_SESSION_LENGTH,
	CENSUS_INI_SESSION_BITS,
	CENSUS_INI_ERROR_LEVEL,
	CENSUS_INI_ERROR_REPORTING,
	CENSUS_INI_DISABLED_CLASSES,
	CENSUS_INI_DISABLED_FUNCTIONS,
	CENSUS_INI_JIT,
} census_ini_kind;

enum {
	CENSUS_INI_UNSET,
	CENSUS_INI_SYSLOG,
	CENSUS_INI_STDERR,
	CENSUS_INI_FILE,
	CENSUS_INI_OTHER,
};

static const char *const census_ini_destinations[] = {
	[CENSUS_INI_UNSET] = "not_configured",
	[CENSUS_INI_SYSLOG] = "syslog",
	[CENSUS_INI_STDERR] = "stderr",
	[CENSUS_INI_FILE] = "file",
	[CENSUS_INI_OTHER] = "other",
};

static const struct {
	zend_long size;
	const char *label;
} census_ini_sizes[] = {
	{-1, "-1"},
	{128 * 1024 * 1024, "128M"},
	{256 * 1024 * 1024, "256M"},
	{512 * 1024 * 1024, "512M"},
	{1024 * 1024 * 1024, "1G"},
};
static const zend_long census_ini_durations[] = {0, 30, 60, 120, 300};
static const char census_ini_configured[] = "configured";
static const char *const census_ini_jit_modes[] = {"disable", "off", "tracing", "function", "other"};

static const struct {
	zend_long value;
	const char *name;
} census_ini_error_levels[] = {
#define CENSUS_ERROR_LEVEL(level) {level, #level}
	CENSUS_ERROR_LEVEL(E_ERROR), CENSUS_ERROR_LEVEL(E_WARNING), CENSUS_ERROR_LEVEL(E_PARSE),
	CENSUS_ERROR_LEVEL(E_NOTICE), CENSUS_ERROR_LEVEL(E_CORE_ERROR), CENSUS_ERROR_LEVEL(E_CORE_WARNING),
	CENSUS_ERROR_LEVEL(E_COMPILE_ERROR), CENSUS_ERROR_LEVEL(E_COMPILE_WARNING), CENSUS_ERROR_LEVEL(E_USER_ERROR),
	CENSUS_ERROR_LEVEL(E_USER_WARNING), CENSUS_ERROR_LEVEL(E_USER_NOTICE), CENSUS_ERROR_LEVEL(E_STRICT),
	CENSUS_ERROR_LEVEL(E_RECOVERABLE_ERROR), CENSUS_ERROR_LEVEL(E_DEPRECATED), CENSUS_ERROR_LEVEL(E_USER_DEPRECATED),
	CENSUS_ERROR_LEVEL(E_ALL),
#undef CENSUS_ERROR_LEVEL
};

enum {
	CENSUS_INI_MIN_SESSION_LENGTH = 22,
	CENSUS_INI_MAX_SESSION_LENGTH = 256,
	CENSUS_INI_MIN_SESSION_BITS = 4,
	CENSUS_INI_MAX_SESSION_BITS = 6,
	CENSUS_INI_HISTORICAL_E_ALL = E_ALL | E_STRICT,
	CENSUS_INI_MAX_KNOWN_SYMBOLS = 256,
};

static const struct {
	const char *name;
	census_ini_kind kind;
} census_ini_rules[] = {
	{"auto_prepend_file", CENSUS_INI_PRESENCE},
	{"disable_classes", CENSUS_INI_DISABLED_CLASSES},
	{"disable_functions", CENSUS_INI_DISABLED_FUNCTIONS},
	{"display_errors", CENSUS_INI_DISPLAY_ERRORS},
	{"error_log", CENSUS_INI_DESTINATION},
	{"error_reporting", CENSUS_INI_ERROR_REPORTING},
	{"include_path", CENSUS_INI_PRESENCE},
	{"intl.error_level", CENSUS_INI_ERROR_LEVEL},
	{"max_execution_time", CENSUS_INI_SECONDS},
	{"memory_limit", CENSUS_INI_MEMORY_LIMIT},
	{"open_basedir", CENSUS_INI_PRESENCE},
	{"opcache.enable", CENSUS_INI_BOOLEAN},
	{"opcache.enable_cli", CENSUS_INI_BOOLEAN},
	{"opcache.jit", CENSUS_INI_JIT},
	{"register_argc_argv", CENSUS_INI_BOOLEAN},
	{"report_memleaks", CENSUS_INI_BOOLEAN},
	{"session.save_path", CENSUS_INI_PRESENCE},
	{"session.sid_bits_per_character", CENSUS_INI_SESSION_BITS},
	{"session.sid_length", CENSUS_INI_SESSION_LENGTH},
};

typedef struct {
	zval observations[sizeof(census_ini_rules) / sizeof(census_ini_rules[0])];
	census_extension_set configured_extensions;
	size_t unrecognized;
	bool scoped_section;
} census_ini_facts;

static bool census_ini_matches(const zend_string *value, const char *const *choices, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (zend_string_equals_cstr_ci(value, choices[i], strlen(choices[i]))) {
			return true;
		}
	}
	return false;
}

static void census_ini_boolean(zval *result, const zend_string *input)
{
	static const char *const true_values[] = {"1", "on", "yes", "true"};
	static const char *const false_values[] = {"", "0", "off", "no", "false", "none", "null"};
	if (census_ini_matches(input, true_values, sizeof(true_values) / sizeof(true_values[0]))) {
		ZVAL_TRUE(result);
	} else if (census_ini_matches(input, false_values, sizeof(false_values) / sizeof(false_values[0]))) {
		ZVAL_FALSE(result);
	}
}

static void census_ini_size(zval *result, const zend_string *input)
{
	zend_string *error = NULL;
	zend_long bytes = zend_ini_parse_quantity(input, &error);
	if (error) {
		zend_string_release(error);
		return;
	}
	for (size_t i = 0; i < sizeof(census_ini_sizes) / sizeof(census_ini_sizes[0]); i++) {
		if (bytes == census_ini_sizes[i].size) {
			ZVAL_STRING(result, census_ini_sizes[i].label);
			return;
		}
	}
	ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_OTHER]);
}

static void census_ini_duration(zval *result, const zend_string *input)
{
	zend_long seconds;
	if (is_numeric_string(ZSTR_VAL(input), ZSTR_LEN(input), &seconds, NULL, false) != IS_LONG) {
		return;
	}
	for (size_t i = 0; i < sizeof(census_ini_durations) / sizeof(census_ini_durations[0]); i++) {
		if (seconds == census_ini_durations[i]) {
			ZVAL_LONG(result, seconds);
			return;
		}
	}
	ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_OTHER]);
}

static void census_ini_integer(zval *result, const zend_string *input, zend_long min, zend_long max)
{
	zend_long value;
	if (is_numeric_string(ZSTR_VAL(input), ZSTR_LEN(input), &value, NULL, false) == IS_LONG
			&& value >= min && value <= max) {
		ZVAL_LONG(result, value);
	}
}

static void census_ini_error_level(zval *result, const zend_string *input)
{
	zend_long value;
	const bool numeric = is_numeric_string(ZSTR_VAL(input), ZSTR_LEN(input), &value, NULL, false) == IS_LONG;
	if (numeric && (value == 0 || value == CENSUS_INI_HISTORICAL_E_ALL)) {
		ZVAL_LONG(result, value);
		return;
	}
	for (size_t i = 0; i < sizeof(census_ini_error_levels) / sizeof(census_ini_error_levels[0]); i++) {
		const char *name = census_ini_error_levels[i].name;
		if (numeric ? value == census_ini_error_levels[i].value : zend_string_equals_cstr(input, name, strlen(name))) {
			ZVAL_LONG(result, census_ini_error_levels[i].value);
			return;
		}
	}
}

typedef enum {
	CENSUS_REPORT_ERRORS_NONE,
	CENSUS_REPORT_ERRORS_FATAL,
	CENSUS_REPORT_ERRORS_ALL,
	CENSUS_REPORT_ERRORS_WITHOUT_DEPRECATED,
	CENSUS_REPORT_ERROR_MODES,
} census_ini_reporting_mode;

static void census_ini_reporting_modes(zval *result, census_ini_reporting_mode mode)
{
	array_init(result);
	if (mode == CENSUS_REPORT_ERRORS_FATAL) {
		add_next_index_string(result, "E_ERROR");
	} else if (mode == CENSUS_REPORT_ERRORS_ALL || mode == CENSUS_REPORT_ERRORS_WITHOUT_DEPRECATED) {
		add_next_index_string(result, "E_ALL");
		if (mode == CENSUS_REPORT_ERRORS_WITHOUT_DEPRECATED) {
			add_next_index_string(result, "E_DEPRECATED");
		}
	}
}

static bool census_ini_reporting_excludes_deprecated(const char *expression)
{
	if (strncmp(expression, ZEND_STRL("E_ALL")) != 0) {
		return false;
	}
	expression += sizeof("E_ALL") - 1;
	expression += strspn(expression, " \t");
	if (*expression != '&') {
		return false;
	}
	expression++;
	expression += strspn(expression, " \t");
	if (*expression != '~') {
		return false;
	}
	expression++;
	expression += strspn(expression, " \t");
	return strcmp(expression, "E_DEPRECATED") == 0;
}

static void census_ini_error_reporting(zval *result, const zend_string *input)
{
	zend_long value;
	const bool numeric = is_numeric_string(ZSTR_VAL(input), ZSTR_LEN(input), &value, NULL, false) == IS_LONG;
	if (numeric && value == 0) {
		census_ini_reporting_modes(result, CENSUS_REPORT_ERRORS_NONE);
	} else if (numeric ? value == E_ERROR : zend_string_equals_literal(input, "E_ERROR")) {
		census_ini_reporting_modes(result, CENSUS_REPORT_ERRORS_FATAL);
	} else if (numeric ? (value == E_ALL || value == CENSUS_INI_HISTORICAL_E_ALL)
			: zend_string_equals_literal(input, "E_ALL")) {
		census_ini_reporting_modes(result, CENSUS_REPORT_ERRORS_ALL);
	} else if (numeric ? (value == (E_ALL & ~E_DEPRECATED) || value == (CENSUS_INI_HISTORICAL_E_ALL & ~E_DEPRECATED))
			: census_ini_reporting_excludes_deprecated(ZSTR_VAL(input))) {
		census_ini_reporting_modes(result, CENSUS_REPORT_ERRORS_WITHOUT_DEPRECATED);
	}
}

static bool census_ini_list_separator(char c)
{
	return c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int census_ini_symbol_order(Bucket *a, Bucket *b)
{
	return zend_binary_strcmp(ZSTR_VAL(a->key), ZSTR_LEN(a->key), ZSTR_VAL(b->key), ZSTR_LEN(b->key));
}

static void census_ini_disabled(zval *result, const zend_string *input, bool classes)
{
	const char *bytes = ZSTR_VAL(input);
	const size_t length = ZSTR_LEN(input);
	HashTable names;
	zend_hash_init(&names, 0, NULL, NULL, false);
	size_t other = 0;
	for (size_t offset = 0; offset < length;) {
		const size_t start = offset;
		while (offset < length && !census_ini_list_separator(bytes[offset])) {
			offset++;
		}
		const size_t size = offset - start;
		if (offset < length) {
			offset++;
		}
		if (!size) {
			continue;
		}
		zend_string *name = NULL;
		if (size <= 255 && classes) {
			const zend_class_entry *ce = php_cli_census_class(bytes + start, size);
			name = ce ? ce->name : NULL;
		} else if (size <= 255) {
			const zend_internal_function *function = php_cli_census_signature(bytes + start, size);
			name = function && zend_string_equals_cstr(function->function_name, bytes + start, size)
				? function->function_name : NULL;
		}
		if (name && zend_hash_exists(&names, name)) {
			continue;
		}
		if (name && zend_hash_num_elements(&names) < CENSUS_INI_MAX_KNOWN_SYMBOLS) {
			zend_hash_add_empty_element(&names, name);
		} else {
			other++;
		}
	}
	array_init(result);
	zval known;
	array_init_size(&known, zend_hash_num_elements(&names));
	zend_hash_sort(&names, census_ini_symbol_order, false);
	zend_string *name;
	ZEND_HASH_FOREACH_STR_KEY(&names, name) {
		add_next_index_str(&known, zend_string_copy(name));
	} ZEND_HASH_FOREACH_END();
	zend_hash_destroy(&names);
	add_assoc_zval(result, "known", &known);
	add_assoc_string(result, "other_count", php_cli_census_bucket(other));
}

static void census_ini_value(zval *result, census_ini_kind kind, const zend_string *input)
{
	ZVAL_NULL(result);
	/* Raw mode leaves configuration substitutions untouched. */
	if (strstr(ZSTR_VAL(input), "${")) {
		return;
	}
	switch (kind) {
		case CENSUS_INI_DISPLAY_ERRORS:
			if (zend_string_equals_literal_ci(input, "stderr")) {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_STDERR]);
				break;
			}
			ZEND_FALLTHROUGH;
		case CENSUS_INI_BOOLEAN:
			census_ini_boolean(result, input);
			break;
		case CENSUS_INI_DESTINATION:
			if (ZSTR_LEN(input) == 0) {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_UNSET]);
			} else if (zend_string_equals_literal(input, "syslog")) {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_SYSLOG]);
			} else if (zend_string_equals_literal(input, "/dev/stderr")) {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_STDERR]);
			} else if (strstr(ZSTR_VAL(input), "://")) {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_OTHER]);
			} else {
				ZVAL_STRING(result, census_ini_destinations[CENSUS_INI_FILE]);
			}
			break;
		case CENSUS_INI_MEMORY_LIMIT:
			census_ini_size(result, input);
			break;
		case CENSUS_INI_SECONDS:
			census_ini_duration(result, input);
			break;
		case CENSUS_INI_PRESENCE:
			ZVAL_STRING(result, ZSTR_LEN(input) ? census_ini_configured : census_ini_destinations[CENSUS_INI_UNSET]);
			break;
		case CENSUS_INI_SESSION_LENGTH:
			census_ini_integer(result, input, CENSUS_INI_MIN_SESSION_LENGTH, CENSUS_INI_MAX_SESSION_LENGTH);
			break;
		case CENSUS_INI_SESSION_BITS:
			census_ini_integer(result, input, CENSUS_INI_MIN_SESSION_BITS, CENSUS_INI_MAX_SESSION_BITS);
			break;
		case CENSUS_INI_ERROR_LEVEL:
			census_ini_error_level(result, input);
			break;
		case CENSUS_INI_ERROR_REPORTING:
			census_ini_error_reporting(result, input);
			break;
		case CENSUS_INI_DISABLED_CLASSES:
		case CENSUS_INI_DISABLED_FUNCTIONS:
			census_ini_disabled(result, input, kind == CENSUS_INI_DISABLED_CLASSES);
			break;
		case CENSUS_INI_JIT: {
			const char *selected = census_ini_destinations[CENSUS_INI_OTHER];
			for (size_t i = 0; i < sizeof(census_ini_jit_modes) / sizeof(census_ini_jit_modes[0]); i++) {
				const char *mode = census_ini_jit_modes[i];
				if (zend_string_equals_cstr_ci(input, mode, strlen(mode))) {
					selected = mode;
					break;
				}
			}
			ZVAL_STRING(result, selected);
			break;
		}
	}
}

void php_cli_census_ini_domains(zval *domains)
{
	array_init(domains);
	for (size_t i = 0; i < sizeof(census_ini_rules) / sizeof(census_ini_rules[0]); i++) {
		zval values;
		array_init(&values);
		add_next_index_null(&values);
		switch (census_ini_rules[i].kind) {
			case CENSUS_INI_DISPLAY_ERRORS:
				add_next_index_string(&values, census_ini_destinations[CENSUS_INI_STDERR]);
				ZEND_FALLTHROUGH;
			case CENSUS_INI_BOOLEAN:
				add_next_index_bool(&values, false);
				add_next_index_bool(&values, true);
				break;
			case CENSUS_INI_DESTINATION:
				for (size_t j = 0; j < sizeof(census_ini_destinations) / sizeof(census_ini_destinations[0]); j++) {
					add_next_index_string(&values, census_ini_destinations[j]);
				}
				break;
			case CENSUS_INI_MEMORY_LIMIT:
				for (size_t j = 0; j < sizeof(census_ini_sizes) / sizeof(census_ini_sizes[0]); j++) {
					add_next_index_string(&values, census_ini_sizes[j].label);
				}
				add_next_index_string(&values, census_ini_destinations[CENSUS_INI_OTHER]);
				break;
			case CENSUS_INI_SECONDS:
				for (size_t j = 0; j < sizeof(census_ini_durations) / sizeof(census_ini_durations[0]); j++) {
					add_next_index_long(&values, census_ini_durations[j]);
				}
				add_next_index_string(&values, census_ini_destinations[CENSUS_INI_OTHER]);
				break;
			case CENSUS_INI_PRESENCE:
				add_next_index_string(&values, census_ini_destinations[CENSUS_INI_UNSET]);
				add_next_index_string(&values, census_ini_configured);
				break;
			case CENSUS_INI_SESSION_LENGTH:
			case CENSUS_INI_SESSION_BITS: {
				const bool length = census_ini_rules[i].kind == CENSUS_INI_SESSION_LENGTH;
				const zend_long min = length ? CENSUS_INI_MIN_SESSION_LENGTH : CENSUS_INI_MIN_SESSION_BITS;
				const zend_long max = length ? CENSUS_INI_MAX_SESSION_LENGTH : CENSUS_INI_MAX_SESSION_BITS;
				for (zend_long number = min; number <= max; number++) {
					add_next_index_long(&values, number);
				}
				break;
			}
			case CENSUS_INI_ERROR_LEVEL:
				add_next_index_long(&values, 0);
				for (size_t j = 0; j < sizeof(census_ini_error_levels) / sizeof(census_ini_error_levels[0]); j++) {
					add_next_index_long(&values, census_ini_error_levels[j].value);
				}
				add_next_index_long(&values, CENSUS_INI_HISTORICAL_E_ALL);
				break;
			case CENSUS_INI_ERROR_REPORTING:
				for (census_ini_reporting_mode j = 0; j < CENSUS_REPORT_ERROR_MODES; j++) {
					zval mode;
					census_ini_reporting_modes(&mode, j);
					add_next_index_zval(&values, &mode);
				}
				break;
			case CENSUS_INI_DISABLED_CLASSES:
			case CENSUS_INI_DISABLED_FUNCTIONS:
				zend_hash_clean(Z_ARRVAL(values));
				add_assoc_string(&values, "symbols", census_ini_rules[i].kind == CENSUS_INI_DISABLED_CLASSES
					? "class_like" : "functions");
				add_assoc_long(&values, "max_known", CENSUS_INI_MAX_KNOWN_SYMBOLS);
				break;
			case CENSUS_INI_JIT:
				for (size_t j = 0; j < sizeof(census_ini_jit_modes) / sizeof(census_ini_jit_modes[0]); j++) {
					add_next_index_string(&values, census_ini_jit_modes[j]);
				}
				break;
		}
		add_assoc_zval(domains, census_ini_rules[i].name, &values);
	}
}

static bool census_ini_extension(census_extension_set *extensions, const zend_string *value, bool zend_extension)
{
	const char *name = ZSTR_VAL(value);
	const char *end = name + ZSTR_LEN(value);
	if (strstr(name, "${") || strstr(name, "://")) {
		return false;
	}
	for (const char *cursor = name; cursor < end; cursor++) {
		if (*cursor == '/' || *cursor == '\\') {
			name = cursor + 1;
		}
	}
	static const char *const suffixes[] = {".so", ".dll", ".dylib"};
	bool library = false;
	for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
		const size_t length = strlen(suffixes[i]);
		if ((size_t) (end - name) > length && zend_binary_strcasecmp(end - length, length, suffixes[i], length) == 0) {
			end -= length;
			library = true;
			break;
		}
	}
	if (!library && name != ZSTR_VAL(value)) {
		return false;
	}
	if (library && (size_t) (end - name) > 4 && zend_binary_strcasecmp(name, 4, ZEND_STRL("php_")) == 0) {
		name += 4;
	}
	const size_t length = end - name;
	const bool opcache = zend_binary_strcasecmp(name, length, ZEND_STRL("opcache")) == 0
		|| zend_binary_strcasecmp(name, length, ZEND_STRL("zend-opcache")) == 0
		|| zend_binary_strcasecmp(name, length, ZEND_STRL("Zend OPcache")) == 0;
	return opcache == zend_extension && php_cli_census_extension_add(extensions, name, length);
}

static void census_ini_entry(zval *key, zval *value, zval *index, int type, void *context)
{
	census_ini_facts *facts = context;
	zend_string *name = Z_STR_P(key);
	if (type == ZEND_INI_PARSER_SECTION) {
		facts->scoped_section = zend_string_starts_with_literal_ci(name, "PATH")
			|| zend_string_starts_with_literal_ci(name, "HOST");
		return;
	}
	if (facts->scoped_section || !value) {
		return;
	}
	if (type == ZEND_INI_PARSER_ENTRY) {
		const bool zend_extension = zend_string_equals_literal_ci(name, "zend_extension");
		if ((zend_extension || zend_string_equals_literal_ci(name, "extension"))
				&& census_ini_extension(&facts->configured_extensions, Z_STR_P(value), zend_extension)) {
			return;
		}
	}

	for (size_t i = 0; i < sizeof(census_ini_rules) / sizeof(census_ini_rules[0]); i++) {
		const char *directive = census_ini_rules[i].name;
		if (!zend_string_equals_cstr(name, directive, strlen(directive))) {
			continue;
		}
		zval_ptr_dtor(&facts->observations[i]);
		if (type == ZEND_INI_PARSER_ENTRY) {
			census_ini_value(&facts->observations[i], census_ini_rules[i].kind, Z_STR_P(value));
		} else {
			ZVAL_NULL(&facts->observations[i]);
		}
		return;
	}
	facts->unrecognized++;
}

static void census_report_ini(zval *environment, zval *extensions, const zend_string *configuration)
{
	census_ini_facts facts = {0};
	bool measured = configuration
		&& !memchr(ZSTR_VAL(configuration), '\0', ZSTR_LEN(configuration))
		&& zend_parse_ini_string(ZSTR_VAL(configuration), false, ZEND_INI_SCANNER_RAW,
			census_ini_entry, &facts) == SUCCESS;
	zval directives;
	array_init(&directives);
	for (size_t i = 0; i < sizeof(facts.observations) / sizeof(facts.observations[0]); i++) {
		zval *value = &facts.observations[i];
		if (Z_ISUNDEF_P(value)) {
			continue;
		}
		if (measured) {
			zval observation;
			array_init(&observation);
			add_assoc_zval(&observation, "value", value);
			add_assoc_bool(&observation, "explicit", true);
			add_assoc_null(&observation, "differs_from_default");
			add_assoc_string(&observation, "source", "configuration");
			add_assoc_zval(&directives, census_ini_rules[i].name, &observation);
		} else {
			zval_ptr_dtor(value);
		}
	}
	if (!measured) {
		zval_ptr_dtor(&directives);
		add_assoc_null(environment, "ini");
		add_assoc_null(environment, "unrecognized_ini_count");
		return;
	}
	zval configured;
	php_cli_census_extension_report(&configured, &facts.configured_extensions);
	add_assoc_zval(extensions, "configured", &configured);
	if (zend_hash_num_elements(Z_ARRVAL(directives)) == 0) {
		convert_to_object(&directives);
	}
	add_assoc_zval(environment, "ini", &directives);
	add_assoc_string(environment, "unrecognized_ini_count", php_cli_census_bucket(facts.unrecognized));
}

static const char *census_machine_architecture(void)
{
#if defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	return "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
	return "x86";
#elif defined(__arm__) || defined(_M_ARM)
	return "arm";
#else
	return "other";
#endif
}

static void census_build_category(zval *build, const char *name, const char *value)
{
	if (value) {
		add_assoc_string(build, name, value);
	} else {
		add_assoc_null(build, name);
	}
}

static void census_build_environment(zval *build)
{
	const char *odbc_provider = NULL, *odbc_api = NULL, *odbc_mode = NULL, *ldap_provider = NULL;
#if defined(HAVE_UNIXODBC)
	odbc_provider = "unixODBC";
	odbc_mode = "manager";
#elif defined(HAVE_IODBC)
	odbc_provider = "iODBC";
	odbc_mode = "manager";
#elif defined(HAVE_IBMDB2)
	odbc_provider = "other";
	odbc_mode = "direct";
#elif defined(HAVE_UODBC)
	odbc_provider = "other";
#endif

#ifdef ODBCVER
	switch (ODBCVER) {
		case 0x0200: odbc_api = "2.0"; break;
		case 0x0300: odbc_api = "3.0"; break;
		case 0x0350:
		case 0x0351: odbc_api = "3.5"; break;
		case 0x0380: odbc_api = "3.8"; break;
		case 0x0400: odbc_api = "4.0"; break;
		default: odbc_api = "other"; break;
	}
#endif

#if defined(HAVE_ORALDAP)
	ldap_provider = "Oracle";
#elif defined(LDAP_VENDOR_NAME)
	ldap_provider = strcmp(LDAP_VENDOR_NAME, "OpenLDAP") == 0 ? "OpenLDAP" : "other";
#elif defined(HAVE_LDAP)
	ldap_provider = "other";
#endif

	array_init(build);
	census_build_category(build, "odbc_provider", odbc_provider);
	census_build_category(build, "odbc_api_version", odbc_api);
	add_assoc_null(build, "odbc_library_version");
	census_build_category(build, "odbc_link_mode", odbc_mode);
	census_build_category(build, "ldap_provider", ldap_provider);
	add_assoc_null(build, "linked_libraries");
}

void php_cli_census_environment(zval *environment, const zend_string *configuration)
{
	static const char *const operating_systems[] = {"Linux", "Darwin", "Windows", "BSD"};
	const char *family = "other";
	for (size_t i = 0; i < sizeof(operating_systems) / sizeof(operating_systems[0]); i++) {
		if (strcmp(PHP_OS_FAMILY, operating_systems[i]) == 0) {
			family = operating_systems[i];
			break;
		}
	}

	zval extensions, build;
	array_init(environment);
	add_assoc_string(environment, "os_family", family);
	add_assoc_string(environment, "architecture", census_machine_architecture());
	add_assoc_string(environment, "sapi", "cli");
#ifdef ZTS
	add_assoc_bool(environment, "thread_safety", true);
#else
	add_assoc_bool(environment, "thread_safety", false);
#endif
	add_assoc_bool(environment, "debug_build", PHP_DEBUG);
	php_cli_census_extension_environment(&extensions);
	census_report_ini(environment, &extensions, configuration);
	add_assoc_zval(environment, "extensions", &extensions);
	census_build_environment(&build);
	add_assoc_zval(environment, "build", &build);
}
