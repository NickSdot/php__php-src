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
	} ZEND_HASH_FOREACH_END();

	const zend_constant *constant;
	ZEND_HASH_FOREACH_PTR(EG(zend_constants), constant) {
		if (census_public_constant(constant)) {
			zend_hash_add_empty_element(Z_ARRVAL(families[CENSUS_SYMBOL_CONSTANT]), constant->name);
		}
	} ZEND_HASH_FOREACH_END();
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
	zval syntax;
	array_init_size(&syntax, CENSUS_SYNTAX_COUNT);
	for (size_t i = 0; i < CENSUS_SYNTAX_COUNT; i++) {
		add_next_index_string(&syntax, php_cli_census_syntax_names[i]);
	}
	add_assoc_zval(report, "syntax", &syntax);
}
