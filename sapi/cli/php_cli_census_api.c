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

static const zend_internal_function *census_public_function(const zend_function *function)
{
	if (!function || function->type != ZEND_INTERNAL_FUNCTION) {
		return NULL;
	}
	const zend_internal_function *signature = &function->internal_function;
	if (signature->module && strcmp(signature->module->name, "zend_test") == 0) {
		return NULL;
	}
	return signature;
}

const zend_internal_function *php_cli_census_signature(const char *name, size_t length)
{
	return census_public_function(zend_hash_str_find_ptr_lc(CG(function_table), name, length));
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
	zval functions;
	array_init(&functions);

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
	zend_hash_sort(Z_ARRVAL(functions), census_compare_function_names, false);

	array_init(report);
	add_assoc_string(report, "php_version", PHP_VERSION);
	add_assoc_zval(report, "functions", &functions);
}
