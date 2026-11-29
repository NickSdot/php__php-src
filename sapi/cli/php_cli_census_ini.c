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

typedef enum {
	CENSUS_INI_BOOLEAN,
	CENSUS_INI_DISPLAY_ERRORS,
	CENSUS_INI_DESTINATION,
	CENSUS_INI_MEMORY_LIMIT,
	CENSUS_INI_SECONDS,
	CENSUS_INI_PRESENCE,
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

static const struct {
	const char *name;
	census_ini_kind kind;
} census_ini_rules[] = {
	{"auto_prepend_file", CENSUS_INI_PRESENCE},
	{"display_errors", CENSUS_INI_DISPLAY_ERRORS},
	{"error_log", CENSUS_INI_DESTINATION},
	{"include_path", CENSUS_INI_PRESENCE},
	{"max_execution_time", CENSUS_INI_SECONDS},
	{"memory_limit", CENSUS_INI_MEMORY_LIMIT},
	{"open_basedir", CENSUS_INI_PRESENCE},
	{"register_argc_argv", CENSUS_INI_BOOLEAN},
	{"report_memleaks", CENSUS_INI_BOOLEAN},
};

typedef struct {
	zval observations[sizeof(census_ini_rules) / sizeof(census_ini_rules[0])];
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
		}
		add_assoc_zval(domains, census_ini_rules[i].name, &values);
	}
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

static void census_report_ini(zval *environment, const zend_string *configuration)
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
	array_init(&extensions);
	add_assoc_null(&extensions, "compiled_in");
	add_assoc_null(&extensions, "loaded");
	add_assoc_null(&extensions, "configured");
	add_assoc_null(&extensions, "required");
	add_assoc_null(&extensions, "referenced");
	add_assoc_null(&extensions, "pdo_drivers");
	add_assoc_zval(environment, "extensions", &extensions);
	array_init(&build);
	add_assoc_null(&build, "odbc_provider");
	add_assoc_null(&build, "odbc_api_version");
	add_assoc_null(&build, "odbc_library_version");
	add_assoc_null(&build, "odbc_link_mode");
	add_assoc_null(&build, "ldap_provider");
	add_assoc_null(&build, "linked_libraries");
	add_assoc_zval(environment, "build", &build);
	census_report_ini(environment, configuration);
}
