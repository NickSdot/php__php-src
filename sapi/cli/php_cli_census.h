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

#ifndef PHP_CLI_CENSUS_H
#define PHP_CLI_CENSUS_H

enum {
	CENSUS_MAX_CALL_ARGUMENTS = 64,
};

enum {
	CENSUS_ARG_OMITTED,
	CENSUS_ARG_POSITIONAL,
	CENSUS_ARG_NAMED,
};

enum {
	CENSUS_VALUE_UNKNOWN,
	CENSUS_VALUE_STRING_EMPTY,
	CENSUS_VALUE_STRING_ONE_BYTE,
	CENSUS_VALUE_STRING_MULTIPLE_BYTES,
	CENSUS_VALUE_FALSE,
	CENSUS_VALUE_TRUE,
	CENSUS_VALUE_CLASS_NAME,
	CENSUS_VALUE_NULL,
	CENSUS_VALUE_NEGATIVE_INT,
	CENSUS_VALUE_ZERO_INT,
	CENSUS_VALUE_SMALL_POSITIVE_INT,
	CENSUS_VALUE_LARGE_POSITIVE_INT,
	CENSUS_VALUE_FLOAT,
	CENSUS_VALUE_ARRAY,
	CENSUS_VALUE_VARIABLE,
	CENSUS_VALUE_CONSTANT,
	CENSUS_VALUE_CALL,
	CENSUS_VALUE_PROPERTY,
	CENSUS_VALUE_CLOSURE,
	CENSUS_VALUE_NEW,
};

enum {
	CENSUS_RESULT_UNKNOWN,
	CENSUS_RESULT_IGNORED,
	CENSUS_RESULT_ASSIGNED,
	CENSUS_RESULT_RETURNED,
	CENSUS_RESULT_FIRST_CLASS_CALLABLE,
};

enum {
	CENSUS_OPERAND_NAME,
	CENSUS_OPERAND_SELF,
	CENSUS_OPERAND_PARENT,
	CENSUS_OPERAND_STATIC,
	CENSUS_OPERAND_OBJECT_EXPRESSION,
	CENSUS_OPERAND_COUNT,
};

enum {
	CENSUS_NAME_NOT_APPLICABLE,
	CENSUS_NAME_UNQUALIFIED,
	CENSUS_NAME_QUALIFIED,
	CENSUS_NAME_FULLY_QUALIFIED,
	CENSUS_NAME_RELATIVE,
	CENSUS_NAME_FORM_COUNT,
};

enum {
	CENSUS_IMPORT_NONE,
	CENSUS_IMPORT_CLASS,
	CENSUS_IMPORT_PREFIX,
	CENSUS_IMPORT_COUNT,
};

enum {
	CENSUS_CLASS_NAME_UNRESOLVED,
	CENSUS_CLASS_NAME_REGISTERED,
	CENSUS_CLASS_NAME_STATES,
};

typedef struct {
	uint8_t form;
	uint8_t value;
} census_call_argument;

/* Shapes are byte-array hash keys and contain only closed categories. */
_Static_assert(sizeof(census_call_argument) == 2, "Unexpected padding in Census call argument");

typedef enum {
	CENSUS_SYMBOL_CLASS,
	CENSUS_SYMBOL_INTERFACE,
	CENSUS_SYMBOL_TRAIT,
	CENSUS_SYMBOL_ENUM,
	CENSUS_SYMBOL_CONSTANT,
	CENSUS_SYMBOL_CLASS_CONSTANT,
	CENSUS_SYMBOL_ATTRIBUTE,
	CENSUS_SYMBOL_FAMILY_COUNT,
} census_symbol_family;

typedef enum {
	CENSUS_SYMBOL_INSTANTIATE,
	CENSUS_SYMBOL_EXTENDS,
	CENSUS_SYMBOL_IMPLEMENTS,
	CENSUS_SYMBOL_USE_TRAIT,
	CENSUS_SYMBOL_TYPE_REFERENCE,
	CENSUS_SYMBOL_INSTANCEOF,
	CENSUS_SYMBOL_READ,
	CENSUS_SYMBOL_APPLIED,
	CENSUS_SYMBOL_USE_COUNT,
} census_symbol_use;

typedef struct {
	size_t canonical_int_casts;
	size_t integer_cast_aliases;
	size_t namespace_constants;
	size_t namespace_constant_case_variants;
	size_t unresolved_calls;
	size_t class_names[CENSUS_OPERAND_COUNT][CENSUS_NAME_FORM_COUNT][CENSUS_IMPORT_COUNT][CENSUS_CLASS_NAME_STATES];
	HashTable call_shapes;
	HashTable symbol_uses;
} census_source_facts;

typedef enum {
	CENSUS_SOURCE_PARSED,
	CENSUS_SOURCE_PARSE_FAILED,
	CENSUS_SOURCE_LIMIT_REACHED,
} census_source_status;

/* Add facts from one source only after the parse and AST walk succeed. */
census_source_status php_cli_census_scan_source(zend_string *source, census_source_facts *facts);
const zend_internal_function *php_cli_census_signature(const char *name, size_t length);
const zend_class_entry *php_cli_census_class(const char *name, size_t length);
const zend_internal_function *php_cli_census_method(const zend_class_entry *ce, const char *name, size_t length);
bool php_cli_census_class_constant(const zend_class_entry *ce, zend_string *name);
const zend_constant *php_cli_census_constant(zend_string *name);
bool php_cli_census_attribute(const zend_class_entry *ce);
census_symbol_family php_cli_census_class_family(const zend_class_entry *ce);
zend_string *php_cli_census_member_name(const zend_class_entry *ce, const zend_string *name);
extern const char *const php_cli_census_symbol_families[CENSUS_SYMBOL_FAMILY_COUNT];
extern const char *const php_cli_census_symbol_uses[CENSUS_SYMBOL_USE_COUNT];
void php_cli_census_api_rules(zval *report);
const char *php_cli_census_bucket(size_t count);
void php_cli_census_environment(zval *environment, const zend_string *configuration);
int php_cli_census_run(const char *path);

#endif
