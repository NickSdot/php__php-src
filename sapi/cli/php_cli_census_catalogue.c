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

/* Removed in PHP 8.4. The signature is from php-8.3.0 ext/dom/php_dom.stub.php. */
static const census_catalogue_parameter dom_get_feature[] = {
	{"feature", NULL}, {"version", NULL},
};

/* The PDO parameters follow the driver stubs, including names that changed between spellings. */
#define PGSQL_COPY_OPTIONS {"separator", "\"\\t\""}, {"nullAs", "\"\\\\\\\\N\""}, {"fields", "null"}
static const census_catalogue_parameter pgsql_copy_from_array[] = {
	{"tableName", NULL}, {"rows", NULL}, PGSQL_COPY_OPTIONS,
};
static const census_catalogue_parameter pgsql_copy_file[] = {
	{"tableName", NULL}, {"filename", NULL}, PGSQL_COPY_OPTIONS,
};
static const census_catalogue_parameter pgsql_copy_to_array[] = {
	{"tableName", NULL}, PGSQL_COPY_OPTIONS,
};
#undef PGSQL_COPY_OPTIONS
static const census_catalogue_parameter pgsql_notify_legacy[] = {
	{"fetchMode", "PDO::FETCH_DEFAULT"}, {"timeoutMilliseconds", "0"},
};
static const census_catalogue_parameter pgsql_notify[] = {
	{"fetchMode", "\\PDO::FETCH_DEFAULT"}, {"timeoutMilliseconds", "0"},
};
static const census_catalogue_parameter pgsql_lob_open[] = {
	{"oid", NULL}, {"mode", "\"rb\""},
};
static const census_catalogue_parameter pgsql_lob_unlink[] = {
	{"oid", NULL},
};
static const census_catalogue_parameter sqlite_aggregate[] = {
	{"name", NULL}, {"step", NULL}, {"finalize", NULL}, {"numArgs", "-1"},
};
static const census_catalogue_parameter sqlite_collation[] = {
	{"name", NULL}, {"callback", NULL},
};
static const census_catalogue_parameter sqlite_function_legacy[] = {
	{"name", NULL}, {"callback", NULL}, {"numArgs", "-1"}, {"flags", "0"},
};
static const census_catalogue_parameter sqlite_function[] = {
	{"function_name", NULL}, {"callback", NULL}, {"num_args", "-1"}, {"flags", "0"},
};

/* Drivers expose their overloads on both PDO instances and the matching subclass. */
#define PDO_METHOD(class_name, driver_name, legacy, modern, legacy_args, modern_args, count, required) \
	{"PDO::" legacy, driver_name, class_name "::" modern, legacy_args, count, required}, \
	{class_name "::" legacy, driver_name, class_name "::" modern, legacy_args, count, required}, \
	{class_name "::" modern, driver_name, NULL, modern_args, count, required}
#define PGSQL_METHOD(legacy, modern, args, count, required) \
	PDO_METHOD("Pdo\\Pgsql", "pgsql", legacy, modern, args, args, count, required)
#define SQLITE_METHOD(legacy, modern, args, count, required) \
	PDO_METHOD("Pdo\\Sqlite", "sqlite", legacy, modern, args, args, count, required)
static const census_catalogue_method census_methods[] = {
	{"DOMImplementation::getFeature", NULL, NULL, dom_get_feature, 2, 2},
	PGSQL_METHOD("pgsqlCopyFromArray", "copyFromArray", pgsql_copy_from_array, 5, 2),
	PGSQL_METHOD("pgsqlCopyFromFile", "copyFromFile", pgsql_copy_file, 5, 2),
	PGSQL_METHOD("pgsqlCopyToArray", "copyToArray", pgsql_copy_to_array, 4, 1),
	PGSQL_METHOD("pgsqlCopyToFile", "copyToFile", pgsql_copy_file, 5, 2),
	PDO_METHOD("Pdo\\Pgsql", "pgsql", "pgsqlGetNotify", "getNotify", pgsql_notify_legacy, pgsql_notify, 2, 0),
	PGSQL_METHOD("pgsqlGetPid", "getPid", NULL, 0, 0),
	PGSQL_METHOD("pgsqlLOBCreate", "lobCreate", NULL, 0, 0),
	PGSQL_METHOD("pgsqlLOBOpen", "lobOpen", pgsql_lob_open, 2, 1),
	PGSQL_METHOD("pgsqlLOBUnlink", "lobUnlink", pgsql_lob_unlink, 1, 1),
	SQLITE_METHOD("sqliteCreateAggregate", "createAggregate", sqlite_aggregate, 4, 3),
	SQLITE_METHOD("sqliteCreateCollation", "createCollation", sqlite_collation, 2, 2),
	PDO_METHOD("Pdo\\Sqlite", "sqlite", "sqliteCreateFunction", "createFunction", sqlite_function_legacy, sqlite_function, 4, 2),
};
#undef SQLITE_METHOD
#undef PGSQL_METHOD
#undef PDO_METHOD

/* These are the PDO aliases in the PHP 8.5 deprecations vote and their registered peer names. */
#define DBLIB(name) {"PDO::DBLIB_" name, "Pdo\\Dblib::" name, "dblib"}
#define FIREBIRD(name) {"PDO::FB_" name, "Pdo\\Firebird::" name, "firebird"}
#define MYSQL(name) {"PDO::MYSQL_" name, "Pdo\\Mysql::" name, "mysql"}
#define ODBC(name) {"PDO::ODBC_" name, "Pdo\\Odbc::" name, "odbc"}
#define PGSQL(name) {"PDO::PGSQL_" name, "Pdo\\Pgsql::" name, "pgsql"}
#define SQLITE(name) {"PDO::SQLITE_" name, "Pdo\\Sqlite::" name, "sqlite"}
static const struct {
	const char *legacy;
	const char *replacement;
	const char *driver;
} census_constants[] = {
	DBLIB("ATTR_CONNECTION_TIMEOUT"), DBLIB("ATTR_QUERY_TIMEOUT"), DBLIB("ATTR_STRINGIFY_UNIQUEIDENTIFIER"),
	DBLIB("ATTR_VERSION"), DBLIB("ATTR_TDS_VERSION"), DBLIB("ATTR_SKIP_EMPTY_ROWSETS"), DBLIB("ATTR_DATETIME_CONVERT"),
	FIREBIRD("ATTR_DATE_FORMAT"), FIREBIRD("ATTR_TIME_FORMAT"), FIREBIRD("ATTR_TIMESTAMP_FORMAT"),
	MYSQL("ATTR_USE_BUFFERED_QUERY"), MYSQL("ATTR_LOCAL_INFILE"), MYSQL("ATTR_LOCAL_INFILE_DIRECTORY"),
	MYSQL("ATTR_INIT_COMMAND"), MYSQL("ATTR_MAX_BUFFER_SIZE"), MYSQL("ATTR_READ_DEFAULT_FILE"),
	MYSQL("ATTR_READ_DEFAULT_GROUP"), MYSQL("ATTR_COMPRESS"), MYSQL("ATTR_DIRECT_QUERY"), MYSQL("ATTR_FOUND_ROWS"),
	MYSQL("ATTR_IGNORE_SPACE"), MYSQL("ATTR_SSL_KEY"), MYSQL("ATTR_SSL_CERT"), MYSQL("ATTR_SSL_CA"),
	MYSQL("ATTR_SSL_CAPATH"), MYSQL("ATTR_SSL_CIPHER"), MYSQL("ATTR_SSL_VERIFY_SERVER_CERT"),
	MYSQL("ATTR_SERVER_PUBLIC_KEY"), MYSQL("ATTR_MULTI_STATEMENTS"),
	ODBC("ATTR_USE_CURSOR_LIBRARY"), ODBC("ATTR_ASSUME_UTF8"), ODBC("SQL_USE_IF_NEEDED"),
	ODBC("SQL_USE_DRIVER"), ODBC("SQL_USE_ODBC"),
	PGSQL("ATTR_DISABLE_PREPARES"),
	SQLITE("ATTR_EXTENDED_RESULT_CODES"), SQLITE("ATTR_OPEN_FLAGS"), SQLITE("ATTR_READONLY_STATEMENT"),
	SQLITE("DETERMINISTIC"), SQLITE("OPEN_READONLY"), SQLITE("OPEN_READWRITE"), SQLITE("OPEN_CREATE"),
};
#undef SQLITE
#undef PGSQL
#undef ODBC
#undef MYSQL
#undef FIREBIRD
#undef DBLIB

static bool census_catalogue_member_matches(const char *name, const char *receiver, size_t receiver_length,
		const char *member, size_t member_length, bool method)
{
	const char *separator = strstr(name, "::");
	const char *suffix = separator + 2;
	if (zend_binary_strcasecmp(name, separator - name, receiver, receiver_length) != 0) {
		return false;
	}
	const size_t length = strlen(suffix);
	return method ? zend_binary_strcasecmp(suffix, length, member, member_length) == 0
		: zend_binary_strcmp(suffix, length, member, member_length) == 0;
}

const census_catalogue_method *php_cli_census_catalogue_method(const char *receiver, size_t receiver_length,
		const char *method, size_t method_length)
{
	for (size_t i = 0; i < sizeof(census_methods) / sizeof(census_methods[0]); i++) {
		if (census_catalogue_member_matches(census_methods[i].name, receiver, receiver_length, method, method_length, true)) {
			return &census_methods[i];
		}
	}
	return NULL;
}

const char *php_cli_census_catalogue_constant(const zend_string *receiver, const zend_string *member)
{
	for (size_t i = 0; i < sizeof(census_constants) / sizeof(census_constants[0]); i++) {
		const char *names[] = {census_constants[i].legacy, census_constants[i].replacement};
		for (size_t j = 0; j < 2; j++) {
			if (census_catalogue_member_matches(names[j], ZSTR_VAL(receiver), ZSTR_LEN(receiver),
					ZSTR_VAL(member), ZSTR_LEN(member), false)) {
				return names[j];
			}
		}
	}
	return NULL;
}

static void census_catalogue_method_parameters(zval *parameters, const census_catalogue_method *method)
{
	array_init_size(parameters, method->count);
	for (uint32_t i = 0; i < method->count; i++) {
		const census_catalogue_parameter *info = &method->parameters[i];
		zval parameter;
		array_init(&parameter);
		add_assoc_string(&parameter, "name", info->name);
		add_assoc_bool(&parameter, "optional", i >= method->required);
		add_assoc_bool(&parameter, "variadic", false);
		if (info->default_expression) {
			add_assoc_string(&parameter, "default_expression", info->default_expression);
		} else {
			add_assoc_null(&parameter, "default_expression");
		}
		add_next_index_zval(parameters, &parameter);
	}
}

void php_cli_census_catalogue_rules(zval *methods, zval *class_constants, zval *method_catalogue, zval *constant_catalogue)
{
	array_init(method_catalogue);
	for (size_t i = 0; i < sizeof(census_methods) / sizeof(census_methods[0]); i++) {
		const census_catalogue_method *method = &census_methods[i];
		const size_t length = strlen(method->name);
		const bool registered = zend_hash_str_exists(Z_ARRVAL_P(methods), method->name, length);
		if (!registered) {
			zval parameters;
			census_catalogue_method_parameters(&parameters, method);
			zend_hash_str_add_new(Z_ARRVAL_P(methods), method->name, length, &parameters);
		}
		zval rule;
		array_init(&rule);
		add_assoc_bool(&rule, "registered", registered);
		if (method->driver) {
			add_assoc_string(&rule, "driver", method->driver);
		}
		if (method->replacement) {
			add_assoc_string(&rule, "replacement", method->replacement);
		}
		add_assoc_zval(method_catalogue, method->name, &rule);
	}

	array_init(constant_catalogue);
	for (size_t i = 0; i < sizeof(census_constants) / sizeof(census_constants[0]); i++) {
		const char *legacy = census_constants[i].legacy;
		const char *replacement = census_constants[i].replacement;
		const char *names[] = {legacy, replacement};
		for (size_t j = 0; j < 2; j++) {
			zval empty;
			ZVAL_NULL(&empty);
			zend_hash_str_add_new(Z_ARRVAL_P(class_constants), names[j], strlen(names[j]), &empty);
		}
		zval rule;
		array_init(&rule);
		add_assoc_string(&rule, "driver", census_constants[i].driver);
		add_assoc_string(&rule, "replacement", replacement);
		add_assoc_zval(constant_catalogue, legacy, &rule);
	}
}
