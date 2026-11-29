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
	CENSUS_IS_A,
	CENSUS_IS_SUBCLASS_OF,
	CENSUS_FUNCTION_COUNT,
	CENSUS_PARAMETER_COUNT = 3,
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
};

enum {
	CENSUS_RESULT_UNKNOWN,
	CENSUS_RESULT_IGNORED,
	CENSUS_RESULT_ASSIGNED,
	CENSUS_RESULT_RETURNED,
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

typedef struct {
	uint8_t function;
	uint8_t result_use;
	uint8_t forms[CENSUS_PARAMETER_COUNT];
	uint8_t values[CENSUS_PARAMETER_COUNT];
} census_call_shape;

/* Shapes are byte-array hash keys and contain only closed categories. */
_Static_assert(sizeof(census_call_shape) == 2 + 2 * CENSUS_PARAMETER_COUNT,
	"Unexpected padding in Census call shape");

typedef struct {
	size_t canonical_int_casts;
	size_t integer_cast_aliases;
	size_t namespace_constants;
	size_t namespace_constant_case_variants;
	size_t unresolved_calls;
	size_t class_names[CENSUS_OPERAND_COUNT][CENSUS_NAME_FORM_COUNT][CENSUS_IMPORT_COUNT];
	HashTable call_shapes;
} census_source_facts;

typedef enum {
	CENSUS_SOURCE_PARSED,
	CENSUS_SOURCE_PARSE_FAILED,
	CENSUS_SOURCE_LIMIT_REACHED,
} census_source_status;

/* Add facts from one source only after the parse and AST walk succeed. */
census_source_status php_cli_census_scan_source(zend_string *source, census_source_facts *facts);
extern const char *const php_cli_census_functions[CENSUS_FUNCTION_COUNT];
const zend_internal_function *php_cli_census_signature(unsigned int function);
const char *php_cli_census_bucket(size_t count);
void php_cli_census_environment(zval *environment, const zend_string *configuration);
int php_cli_census_run(const char *path);

#endif
