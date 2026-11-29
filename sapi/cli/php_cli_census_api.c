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
#include "zend_attributes.h"

const char *const php_cli_census_symbol_families[CENSUS_SYMBOL_FAMILY_COUNT] = {
	[CENSUS_SYMBOL_CLASS] = "classes",
	[CENSUS_SYMBOL_INTERFACE] = "interfaces",
	[CENSUS_SYMBOL_TRAIT] = "traits",
	[CENSUS_SYMBOL_ENUM] = "enums",
	[CENSUS_SYMBOL_CONSTANT] = "constants",
	[CENSUS_SYMBOL_CLASS_CONSTANT] = "class_constants",
	[CENSUS_SYMBOL_ATTRIBUTE] = "attributes",
	[CENSUS_SYMBOL_PROPERTY] = "properties",
	[CENSUS_SYMBOL_VARIABLE] = "variables",
	[CENSUS_SYMBOL_STREAM_WRAPPER] = "stream_wrappers",
	[CENSUS_SYMBOL_STREAM_FILTER] = "stream_filters",
};

const char *const php_cli_census_symbol_uses[CENSUS_SYMBOL_USE_COUNT] = {
	[CENSUS_SYMBOL_INSTANTIATE] = "instantiate",
	[CENSUS_SYMBOL_EXTENDS] = "extends",
	[CENSUS_SYMBOL_IMPLEMENTS] = "implements",
	[CENSUS_SYMBOL_USE_TRAIT] = "trait_use",
	[CENSUS_SYMBOL_TYPE_REFERENCE] = "type_reference",
	[CENSUS_SYMBOL_INSTANCEOF] = "instanceof",
	[CENSUS_SYMBOL_READ] = "read",
	[CENSUS_SYMBOL_APPLIED] = "applied",
	[CENSUS_SYMBOL_WRITE] = "write",
	[CENSUS_SYMBOL_ISSET] = "isset",
	[CENSUS_SYMBOL_UNSET] = "unset",
	[CENSUS_SYMBOL_REFERENCE] = "reference",
};

static const char *const census_predefined_variables[] = {"argc", "argv", "http_response_header"};
static const char *const census_filter_functions[] = {"stream_filter_append", "stream_filter_prepend"};

static const struct {
	const char *name;
	const char *factory_pattern;
} census_filters[CENSUS_FILTER_COUNT] = {
	[CENSUS_FILTER_DECHUNK] = {"dechunk", NULL},
	[CENSUS_FILTER_ROT13] = {"string.rot13", NULL},
	[CENSUS_FILTER_TOUPPER] = {"string.toupper", NULL},
	[CENSUS_FILTER_TOLOWER] = {"string.tolower", NULL},
	[CENSUS_FILTER_BASE64_ENCODE] = {"convert.base64-encode", "convert.*"},
	[CENSUS_FILTER_BASE64_DECODE] = {"convert.base64-decode", "convert.*"},
	[CENSUS_FILTER_QUOTED_PRINTABLE_ENCODE] = {"convert.quoted-printable-encode", "convert.*"},
	[CENSUS_FILTER_QUOTED_PRINTABLE_DECODE] = {"convert.quoted-printable-decode", "convert.*"},
	[CENSUS_FILTER_ZLIB_INFLATE] = {"zlib.inflate", "zlib.*"},
	[CENSUS_FILTER_ZLIB_DEFLATE] = {"zlib.deflate", "zlib.*"},
	[CENSUS_FILTER_BZIP2_COMPRESS] = {"bzip2.compress", "bzip2.*"},
	[CENSUS_FILTER_BZIP2_DECOMPRESS] = {"bzip2.decompress", "bzip2.*"},
};

static bool census_public_module(const zend_module_entry *module)
{
	return !module || strcmp(module->name, "zend_test") != 0;
}

static const zend_internal_function *census_public_function(const zend_function *function)
{
	if (!function || function->type != ZEND_INTERNAL_FUNCTION) {
		return NULL;
	}
	const zend_internal_function *signature = &function->internal_function;
	return census_public_module(signature->module) ? signature : NULL;
}

const zend_internal_function *php_cli_census_signature(const char *name, size_t length)
{
	return census_public_function(zend_hash_str_find_ptr_lc(CG(function_table), name, length));
}

static bool census_public_class(const zend_class_entry *ce)
{
	return ce && ce->type == ZEND_INTERNAL_CLASS && census_public_module(ce->info.internal.module);
}

const zend_class_entry *php_cli_census_class(const char *name, size_t length)
{
	const zend_class_entry *ce = zend_hash_str_find_ptr_lc(CG(class_table), name, length);
	return census_public_class(ce) ? ce : NULL;
}

static const zend_internal_function *census_public_method(const zend_function *function)
{
	const zend_internal_function *signature = census_public_function(function);
	if (!signature || !(signature->fn_flags & ZEND_ACC_PUBLIC) || !census_public_class(signature->scope)) {
		return NULL;
	}
	return signature;
}

const zend_internal_function *php_cli_census_method(const zend_class_entry *ce, const char *name, size_t length)
{
	return census_public_method(zend_hash_str_find_ptr_lc(&ce->function_table, name, length));
}

bool php_cli_census_class_constant(const zend_class_entry *ce, zend_string *name)
{
	const zend_class_constant *constant = zend_hash_find_ptr(&ce->constants_table, name);
	return constant && (ZEND_CLASS_CONST_FLAGS(constant) & ZEND_ACC_PUBLIC)
		&& census_public_class(constant->ce);
}

const zend_property_info *php_cli_census_property(const zend_class_entry *ce, zend_string *name)
{
	const zend_property_info *property = zend_hash_find_ptr(&ce->properties_info, name);
	return property && (property->flags & ZEND_ACC_PUBLIC) && census_public_class(property->ce) ? property : NULL;
}

zend_string *php_cli_census_property_name(const zend_class_entry *ce, const zend_string *name)
{
	return zend_string_concat3(ZSTR_VAL(ce->name), ZSTR_LEN(ce->name), "::$", 3, ZSTR_VAL(name), ZSTR_LEN(name));
}

bool php_cli_census_variable(zend_string *name)
{
	for (size_t i = 0; i < sizeof(census_predefined_variables) / sizeof(census_predefined_variables[0]); i++) {
		const char *registered = census_predefined_variables[i];
		if (zend_string_equals_cstr(name, registered, strlen(registered))) {
			return true;
		}
	}
	return zend_hash_exists(CG(auto_globals), name);
}

zend_string *php_cli_census_stream_wrapper(const zend_string *path)
{
	enum { MAX_SCHEME_LENGTH = 64 };
	const char *value = ZSTR_VAL(path);
	const char *colon = memchr(value, ':', MIN(ZSTR_LEN(path), MAX_SCHEME_LENGTH + 1));
	if (!colon || colon - value < 2) {
		return NULL;
	}
	const size_t length = colon - value;
	const size_t suffix = ZSTR_LEN(path) - length - 1;
	if (!(suffix >= 2 && memcmp(colon + 1, "//", 2) == 0)
			&& !(length == sizeof("data") - 1 && memcmp(value, "data", length) == 0)) {
		return NULL;
	}
	if (memchr(value, '\0', ZSTR_LEN(path))) {
		return NULL;
	}
	const HashTable *wrappers = php_stream_get_url_stream_wrappers_hash_global();
	if (zend_hash_str_exists(wrappers, value, length)) {
		return zend_string_init(value, length, false);
	}
	/* Only the scheme is inspected. The address and the remainder stay private. */
	zend_string *scheme = zend_string_alloc(length, false);
	zend_str_tolower_copy(ZSTR_VAL(scheme), value, length);
	ZSTR_VAL(scheme)[length] = '\0';
	if (zend_hash_exists(wrappers, scheme)) {
		return scheme;
	}
	zend_string_release(scheme);
	return NULL;
}

static bool census_filter_available(census_filter filter)
{
	const char *pattern = census_filters[filter].factory_pattern;
	const char *registered = pattern ? pattern : census_filters[filter].name;
	return zend_hash_str_exists(php_get_stream_filters_hash_global(), registered, strlen(registered));
}

census_filter php_cli_census_stream_filter(const zend_string *name)
{
	for (census_filter filter = CENSUS_FILTER_NONE + 1; filter < CENSUS_FILTER_COUNT; filter++) {
		const char *registered = census_filters[filter].name;
		const size_t length = strlen(registered);
		if (ZSTR_LEN(name) != length) {
			continue;
		}
		const char *pattern = census_filters[filter].factory_pattern;
		/* Wildcard factories match their prefix exactly and accept case variants in these selectors. */
		bool matches = memcmp(ZSTR_VAL(name), registered, length) == 0;
		if (!matches && pattern) {
			const size_t prefix = strlen(pattern) - 1;
			matches = memcmp(ZSTR_VAL(name), registered, prefix) == 0
				&& zend_binary_strcasecmp(ZSTR_VAL(name) + prefix, length - prefix,
					registered + prefix, length - prefix) == 0;
		}
		if (matches && census_filter_available(filter)) {
			return filter;
		}
	}
	return CENSUS_FILTER_NONE;
}

const char *php_cli_census_filter_name(census_filter filter)
{
	return census_filters[filter].name;
}

int php_cli_census_filter_parameter(const zend_internal_function *signature)
{
	for (size_t i = 0; i < sizeof(census_filter_functions) / sizeof(census_filter_functions[0]); i++) {
		const char *function = census_filter_functions[i];
		if (!zend_string_equals_cstr(signature->function_name, function, strlen(function))) {
			continue;
		}
		for (uint32_t position = 0; signature->arg_info && position < signature->num_args; position++) {
			if (zend_string_equals_literal(signature->arg_info[position].name, "filter_name")) {
				return position;
			}
		}
	}
	return -1;
}

static bool census_public_constant(const zend_constant *constant)
{
	if (!constant || ZEND_CONSTANT_MODULE_NUMBER(constant) == PHP_USER_CONSTANT
			|| zend_string_equals_literal_ci(constant->name, "true")
			|| zend_string_equals_literal_ci(constant->name, "false")
			|| zend_string_equals_literal_ci(constant->name, "null")) {
		return false;
	}
	const zend_module_entry *test = zend_hash_str_find_ptr(&module_registry, ZEND_STRL("zend_test"));
	return !test || ZEND_CONSTANT_MODULE_NUMBER(constant) != test->module_number;
}

const zend_constant *php_cli_census_constant(zend_string *name)
{
	const zend_constant *constant = zend_hash_find_ptr(EG(zend_constants), name);
	return census_public_constant(constant) ? constant : NULL;
}

bool php_cli_census_attribute(const zend_class_entry *ce)
{
	return ce->attributes && zend_get_attribute_str(ce->attributes, ZEND_STRL("attribute"));
}

census_symbol_family php_cli_census_class_family(const zend_class_entry *ce)
{
	if (ce->ce_flags & ZEND_ACC_INTERFACE) {
		return CENSUS_SYMBOL_INTERFACE;
	}
	if (ce->ce_flags & ZEND_ACC_TRAIT) {
		return CENSUS_SYMBOL_TRAIT;
	}
	return ce->ce_flags & ZEND_ACC_ENUM ? CENSUS_SYMBOL_ENUM : CENSUS_SYMBOL_CLASS;
}

zend_string *php_cli_census_member_name(const zend_class_entry *ce, const zend_string *name)
{
	return zend_string_concat3(ZSTR_VAL(ce->name), ZSTR_LEN(ce->name), "::", 2, ZSTR_VAL(name), ZSTR_LEN(name));
}

static int census_compare_function_names(Bucket *left, Bucket *right)
{
	return zend_binary_strcmp(ZSTR_VAL(left->key), ZSTR_LEN(left->key),
		ZSTR_VAL(right->key), ZSTR_LEN(right->key));
}

static const struct {
	const char *receiver;
	const char *method;
	census_reflection_kind kind;
} census_reflection_methods[] = {
	{"ReflectionClass", "getConstant", CENSUS_REFLECTION_CONSTANT},
	{"ReflectionClass", "getReflectionConstant", CENSUS_REFLECTION_CONSTANT},
	{"ReflectionClass", "hasConstant", CENSUS_REFLECTION_CONSTANT},
	{"ReflectionProperty", "getDefaultValue", CENSUS_REFLECTION_PROPERTY_DEFAULT},
	{"ReflectionProperty", "hasDefaultValue", CENSUS_REFLECTION_PROPERTY_DEFAULT},
	{"ReflectionProperty", "setValue", CENSUS_REFLECTION_PROPERTY_SETTER},
	{"ReflectionProperty", "setRawValue", CENSUS_REFLECTION_PROPERTY_SETTER},
};

census_reflection_kind php_cli_census_reflection_method(const zend_class_entry *receiver, const zend_internal_function *method)
{
	for (size_t i = 0; i < sizeof(census_reflection_methods) / sizeof(census_reflection_methods[0]); i++) {
		const char *class_name = census_reflection_methods[i].receiver;
		const char *member = census_reflection_methods[i].method;
		if (zend_string_equals_cstr(receiver->name, class_name, strlen(class_name))
				&& zend_string_equals_cstr(method->function_name, member, strlen(member))) {
			return census_reflection_methods[i].kind;
		}
	}
	return CENSUS_REFLECTION_NONE;
}

void php_cli_census_reflection_rules(zval *vocabulary)
{
	static const char *const kinds[] = {
		[CENSUS_REFLECTION_CONSTANT] = "constant",
		[CENSUS_REFLECTION_PROPERTY_DEFAULT] = "property_default",
		[CENSUS_REFLECTION_PROPERTY_SETTER] = "property_setter",
	};
	zval methods;
	array_init(&methods);
	for (size_t i = 0; i < sizeof(census_reflection_methods) / sizeof(census_reflection_methods[0]); i++) {
		const char *receiver = census_reflection_methods[i].receiver;
		const char *method = census_reflection_methods[i].method;
		zend_string *name = zend_string_concat3(receiver, strlen(receiver), "::", 2, method, strlen(method));
		add_assoc_string_ex(&methods, ZSTR_VAL(name), ZSTR_LEN(name), kinds[census_reflection_methods[i].kind]);
		zend_string_release(name);
	}
	add_assoc_zval(vocabulary, "reflection_methods", &methods);
}

/* Canonical public names from the bundled extensions, including optional builds. */
static const char *const census_extension_names[] = {
	"Core", "FFI", "PDO", "PDO_ODBC", "Phar", "Reflection", "SPL", "SimpleXML", "Zend OPcache",
	"bcmath", "bz2", "calendar", "com_dotnet", "ctype", "curl", "date", "dba", "dom", "enchant", "exif",
	"fileinfo", "filter", "ftp", "gd", "gettext", "gmp", "hash", "iconv", "imap", "intl", "json", "ldap",
	"lexbor", "libxml", "mbstring", "mysqli", "mysqlnd", "odbc", "openssl", "pcntl", "pcre", "pdo_dblib",
	"pdo_firebird", "pdo_mysql", "pdo_pgsql", "pdo_sqlite", "pgsql", "posix", "random", "readline", "session",
	"shmop", "snmp", "soap", "sockets", "sodium", "sqlite3", "standard", "sysvmsg", "sysvsem", "sysvshm",
	"tidy", "tokenizer", "uri", "xml", "xmlreader", "xmlwriter", "xsl", "zip", "zlib",
};

#define CENSUS_EXTENSION_COUNT (sizeof(census_extension_names) / sizeof(census_extension_names[0]))
_Static_assert(CENSUS_EXTENSION_COUNT <= sizeof(((census_extension_set *) 0)->words) * 8,
	"The extension catalogue must fit the Census extension set");

bool php_cli_census_extension_add(census_extension_set *extensions, const char *name, size_t length)
{
	if (zend_binary_strcasecmp(name, length, ZEND_STRL("zend-opcache")) == 0
			|| zend_binary_strcasecmp(name, length, ZEND_STRL("opcache")) == 0) {
		name = "Zend OPcache";
		length = sizeof("Zend OPcache") - 1;
	}
	for (size_t i = 0; i < CENSUS_EXTENSION_COUNT; i++) {
		const char *approved = census_extension_names[i];
		if (zend_binary_strcasecmp(name, length, approved, strlen(approved)) == 0) {
			extensions->words[i / 64] |= UINT64_C(1) << (i % 64);
			return true;
		}
	}
	return false;
}

void php_cli_census_extension_module(census_extension_set *extensions, const zend_module_entry *module)
{
	if (module && module->type == MODULE_PERSISTENT) {
		php_cli_census_extension_add(extensions, module->name, strlen(module->name));
	}
}

void php_cli_census_extension_constant(census_extension_set *extensions, const zend_constant *constant)
{
	const int number = ZEND_CONSTANT_MODULE_NUMBER(constant);
	const zend_module_entry *module;
	ZEND_HASH_FOREACH_PTR(&module_registry, module) {
		if (module->module_number == number) {
			php_cli_census_extension_module(extensions, module);
			return;
		}
	} ZEND_HASH_FOREACH_END();
}

void php_cli_census_extension_merge(census_extension_set *target, const census_extension_set *source)
{
	for (size_t i = 0; i < sizeof(target->words) / sizeof(target->words[0]); i++) {
		target->words[i] |= source->words[i];
	}
}

void php_cli_census_extension_report(zval *result, const census_extension_set *extensions)
{
	if (!extensions) {
		ZVAL_NULL(result);
		return;
	}
	array_init(result);
	for (size_t i = 0; i < CENSUS_EXTENSION_COUNT; i++) {
		if (extensions->words[i / 64] & (UINT64_C(1) << (i % 64))) {
			add_next_index_string(result, census_extension_names[i]);
		}
	}
}

void php_cli_census_extension_catalogue(zval *vocabulary)
{
	zval names;
	array_init_size(&names, CENSUS_EXTENSION_COUNT);
	for (size_t i = 0; i < CENSUS_EXTENSION_COUNT; i++) {
		add_next_index_string(&names, census_extension_names[i]);
	}
	add_assoc_zval(vocabulary, "extension_names", &names);
}

void php_cli_census_extension_environment(zval *extensions)
{
	census_extension_set modules = {0};
	const zend_module_entry *module;
	ZEND_HASH_FOREACH_PTR(&module_registry, module) {
		php_cli_census_extension_module(&modules, module);
	} ZEND_HASH_FOREACH_END();

	zval compiled;
	php_cli_census_extension_report(&compiled, &modules);
	array_init(extensions);
	add_assoc_zval(extensions, "compiled_in", &compiled);
	add_assoc_null(extensions, "loaded");
	add_assoc_null(extensions, "configured");
	add_assoc_null(extensions, "required");
	add_assoc_null(extensions, "referenced");

	if (!zend_hash_str_exists(&module_registry, ZEND_STRL("pdo"))) {
		add_assoc_null(extensions, "pdo_drivers");
		return;
	}
	static const struct {
		const char *module;
		const char *driver;
	} drivers[] = {
		{"pdo_mysql", "mysql"}, {"pdo_odbc", "odbc"}, {"pdo_pgsql", "pgsql"},
		{"pdo_sqlite", "sqlite"}, {"pdo_sqlsrv", "sqlsrv"},
	};
	static const char *const other_drivers[] = {"pdo_dblib", "pdo_firebird", "pdo_oci"};
	zval pdo;
	array_init(&pdo);
	for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++) {
		if (zend_hash_str_exists(&module_registry, drivers[i].module, strlen(drivers[i].module))) {
			add_next_index_string(&pdo, drivers[i].driver);
		}
	}
	for (size_t i = 0; i < sizeof(other_drivers) / sizeof(other_drivers[0]); i++) {
		if (zend_hash_str_exists(&module_registry, other_drivers[i], strlen(other_drivers[i]))) {
			add_next_index_string(&pdo, "other");
			break;
		}
	}
	add_assoc_zval(extensions, "pdo_drivers", &pdo);
}

static void census_api_parameters(zval *parameters, const zend_internal_function *signature)
{
	if (!signature->arg_info) {
		ZVAL_NULL(parameters);
		return;
	}

	const bool variadic = (signature->fn_flags & ZEND_ACC_VARIADIC) != 0;
	const uint32_t declared = signature->num_args + variadic;
	array_init_size(parameters, declared);
	for (uint32_t i = 0; i < declared; i++) {
		const zend_arg_info *info = &signature->arg_info[i];
		zval parameter;
		array_init(&parameter);
		add_assoc_str(&parameter, "name", zend_string_copy(info->name));
		add_assoc_bool(&parameter, "optional", i >= signature->required_num_args);
		add_assoc_bool(&parameter, "variadic", variadic && i == signature->num_args);
		if (info->default_value) {
			add_assoc_str(&parameter, "default_expression", zend_string_copy(info->default_value));
		} else {
			add_assoc_null(&parameter, "default_expression");
		}
		add_next_index_zval(parameters, &parameter);
	}
}

void php_cli_census_api_rules(zval *report)
{
	zval functions, methods, symbols, families[CENSUS_SYMBOL_FAMILY_COUNT];
	zval method_catalogue, constant_catalogue;
	array_init(&functions);
	array_init(&methods);
	array_init(&symbols);
	for (size_t i = 0; i < CENSUS_SYMBOL_FAMILY_COUNT; i++) {
		array_init(&families[i]);
	}

	const zend_function *function;
	ZEND_HASH_FOREACH_PTR(CG(function_table), function) {
		const zend_internal_function *signature = census_public_function(function);
		if (!signature) {
			continue;
		}
		zval parameters;
		census_api_parameters(&parameters, signature);
		zend_hash_add_new(Z_ARRVAL(functions), signature->function_name, &parameters);
	} ZEND_HASH_FOREACH_END();

	const zend_class_entry *ce;
	ZEND_HASH_FOREACH_PTR(CG(class_table), ce) {
		if (!census_public_class(ce)) {
			continue;
		}
		zval *family = &families[php_cli_census_class_family(ce)];
		if (!zend_hash_add_empty_element(Z_ARRVAL_P(family), ce->name)) {
			continue;
		}
		if (php_cli_census_attribute(ce)) {
			zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_ATTRIBUTE]), ce->name);
		}
		ZEND_HASH_FOREACH_PTR(&ce->function_table, function) {
			const zend_internal_function *signature = census_public_method(function);
			if (!signature) {
				continue;
			}
			zend_string *name = php_cli_census_member_name(ce, signature->function_name);
			zval parameters;
			census_api_parameters(&parameters, signature);
			if (!zend_hash_add_new(Z_ARRVAL(methods), name, &parameters)) {
				zval_ptr_dtor(&parameters);
			}
			zend_string_release(name);
		} ZEND_HASH_FOREACH_END();

		zend_string *constant_name;
		ZEND_HASH_FOREACH_STR_KEY(&ce->constants_table, constant_name) {
			if (php_cli_census_class_constant(ce, constant_name)) {
				zend_string *name = php_cli_census_member_name(ce, constant_name);
				zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_CLASS_CONSTANT]), name);
				zend_string_release(name);
			}
		} ZEND_HASH_FOREACH_END();
		zend_string *property_name;
		ZEND_HASH_FOREACH_STR_KEY(&ce->properties_info, property_name) {
			if (php_cli_census_property(ce, property_name)) {
				zend_string *name = php_cli_census_property_name(ce, property_name);
				zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_PROPERTY]), name);
				zend_string_release(name);
			}
		} ZEND_HASH_FOREACH_END();
	} ZEND_HASH_FOREACH_END();

	const zend_constant *constant;
	ZEND_HASH_FOREACH_PTR(EG(zend_constants), constant) {
		if (census_public_constant(constant)) {
			zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_CONSTANT]), constant->name);
		}
	} ZEND_HASH_FOREACH_END();
	HashTable *variables = Z_ARRVAL(families[CENSUS_SYMBOL_VARIABLE]);
	zend_string *variable;
	ZEND_HASH_FOREACH_STR_KEY(CG(auto_globals), variable) {
		zend_string *name = zend_string_concat2(ZEND_STRL("$"), ZSTR_VAL(variable), ZSTR_LEN(variable));
		zend_hash_add_empty_element(variables, name);
		zend_string_release(name);
	} ZEND_HASH_FOREACH_END();
	for (size_t i = 0; i < sizeof(census_predefined_variables) / sizeof(census_predefined_variables[0]); i++) {
		const char *variable_name = census_predefined_variables[i];
		zend_string *name = zend_string_concat2(ZEND_STRL("$"), variable_name, strlen(variable_name));
		zend_hash_add_empty_element(variables, name);
		zend_string_release(name);
	}
	zend_string *wrapper;
	ZEND_HASH_FOREACH_STR_KEY(php_stream_get_url_stream_wrappers_hash_global(), wrapper) {
		zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_STREAM_WRAPPER]), wrapper);
	} ZEND_HASH_FOREACH_END();
	zval selectors, function_selectors;
	array_init(&selectors);
	for (census_filter filter = CENSUS_FILTER_NONE + 1; filter < CENSUS_FILTER_COUNT; filter++) {
		if (census_filter_available(filter)) {
			const char *selector = php_cli_census_filter_name(filter);
			zend_hash_str_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_STREAM_FILTER]), selector, strlen(selector));
			add_next_index_string(&selectors, selector);
		}
	}
	array_init(&function_selectors);
	for (size_t i = 0; i < sizeof(census_filter_functions) / sizeof(census_filter_functions[0]); i++) {
		const char *name = census_filter_functions[i];
		const zend_internal_function *signature = php_cli_census_signature(name, strlen(name));
		const int position = signature ? php_cli_census_filter_parameter(signature) : -1;
		if (position >= 0) {
			zval parameters, allowed;
			array_init(&parameters);
			ZVAL_COPY(&allowed, &selectors);
			add_assoc_zval(&parameters, ZSTR_VAL(signature->arg_info[position].name), &allowed);
			add_assoc_zval(&function_selectors, name, &parameters);
		}
	}
	php_cli_census_catalogue_rules(&methods, &families[CENSUS_SYMBOL_CLASS_CONSTANT], &method_catalogue, &constant_catalogue);
	for (size_t i = 0; i < CENSUS_SYMBOL_FAMILY_COUNT; i++) {
		HashTable *family = Z_ARRVAL(families[i]);
		zend_hash_sort(family, census_compare_function_names, false);
		zval names;
		array_init_size(&names, zend_hash_num_elements(family));
		zend_string *name;
		ZEND_HASH_FOREACH_STR_KEY(family, name) {
			add_next_index_str(&names, zend_string_copy(name));
		} ZEND_HASH_FOREACH_END();
		add_assoc_zval(&symbols, php_cli_census_symbol_families[i], &names);
		zval_ptr_dtor(&families[i]);
	}

	zend_hash_sort(Z_ARRVAL(functions), census_compare_function_names, false);
	zend_hash_sort(Z_ARRVAL(methods), census_compare_function_names, false);
	array_init(report);
	add_assoc_string(report, "php_version", PHP_VERSION);
	add_assoc_zval(report, "functions", &functions);
	add_assoc_zval(report, "methods", &methods);
	add_assoc_zval(report, "symbols", &symbols);
	add_assoc_zval(report, "method_catalogue", &method_catalogue);
	add_assoc_zval(report, "constant_catalogue", &constant_catalogue);
	add_assoc_zval(report, "public_selectors", &selectors);
	add_assoc_zval(report, "function_selectors", &function_selectors);
	zval syntax;
	array_init_size(&syntax, CENSUS_SYNTAX_COUNT);
	for (size_t i = 0; i < CENSUS_SYNTAX_COUNT; i++) {
		add_next_index_string(&syntax, php_cli_census_syntax_names[i]);
	}
	add_assoc_zval(report, "syntax", &syntax);
	zval keywords, contexts;
	array_init_size(&keywords, CENSUS_KEYWORD_COUNT);
	for (size_t i = 0; i < CENSUS_KEYWORD_COUNT; i++) {
		add_next_index_string(&keywords, php_cli_census_keywords[i]);
	}
	array_init_size(&contexts, CENSUS_KEYWORD_CONTEXT_COUNT * CENSUS_KEYWORD_CASE_COUNT);
	for (size_t context = 0; context < CENSUS_KEYWORD_CONTEXT_COUNT; context++) {
		for (size_t spelling = 0; spelling < CENSUS_KEYWORD_CASE_COUNT; spelling++) {
			add_next_index_string(&contexts, php_cli_census_keyword_contexts[context][spelling]);
		}
	}
	add_assoc_zval(report, "keyword_candidates", &keywords);
	add_assoc_zval(report, "keyword_contexts", &contexts);
}
