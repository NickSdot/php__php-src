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
#include "zend_exceptions.h"
#include "zend_language_parser.h"
#include "zend_language_scanner.h"
#include "zend_language_scanner_defs.h"

enum {
	CENSUS_MAX_AST_DEPTH = 256,
	CENSUS_MAX_CALL_SHAPES = 1024,
	CENSUS_MAX_TOKENS = 8192,
};

typedef struct {
	zend_string *namespace_name;
	HashTable function_imports;
	HashTable class_imports;
	HashTable constant_imports;
} census_scope;

static void census_scope_init(census_scope *scope, zend_string *namespace_name)
{
	scope->namespace_name = namespace_name;
	zend_hash_init(&scope->function_imports, 0, NULL, ZVAL_PTR_DTOR, false);
	zend_hash_init(&scope->class_imports, 0, NULL, ZVAL_PTR_DTOR, false);
	zend_hash_init(&scope->constant_imports, 0, NULL, NULL, false);
}

static void census_scope_destroy(census_scope *scope)
{
	zend_hash_destroy(&scope->constant_imports);
	zend_hash_destroy(&scope->class_imports);
	zend_hash_destroy(&scope->function_imports);
}

static zend_string *census_qualified_name(zend_string *prefix, const char *name, size_t length)
{
	return zend_string_concat3(ZSTR_VAL(prefix), ZSTR_LEN(prefix), "\\", 1, name, length);
}

static zend_string *census_import_key(const char *name, size_t length)
{
	zend_string *key = zend_string_alloc(length, false);
	zend_str_tolower_copy(ZSTR_VAL(key), name, length);
	ZSTR_VAL(key)[length] = '\0';
	return key;
}

static void census_import(census_scope *scope, zend_ast *entry, unsigned int kind, zend_string *prefix)
{
	zend_string *name = zend_ast_get_str(entry->child[0]);
	const char *target = ZSTR_VAL(name);
	size_t target_length = ZSTR_LEN(name);
	if (target_length && target[0] == '\\') {
		target++;
		target_length--;
	}

	const char *alias;
	size_t alias_length;
	if (entry->child[1]) {
		zend_string *explicit_alias = zend_ast_get_str(entry->child[1]);
		alias = ZSTR_VAL(explicit_alias);
		alias_length = ZSTR_LEN(explicit_alias);
	} else {
		const char *separator = strrchr(target, '\\');
		alias = separator ? separator + 1 : target;
		alias_length = target_length - (alias - target);
	}

	if (kind == ZEND_SYMBOL_CONST) {
		zend_hash_str_add_empty_element(&scope->constant_imports, alias, alias_length);
		return;
	}

	HashTable *imports = kind == ZEND_SYMBOL_FUNCTION ? &scope->function_imports : &scope->class_imports;
	zend_string *key = census_import_key(alias, alias_length);
	zval qualified;
	ZVAL_STR(&qualified, prefix ? census_qualified_name(prefix, target, target_length)
		: zend_string_init(target, target_length, false));
	if (!zend_hash_add(imports, key, &qualified)) {
		zval_ptr_dtor(&qualified);
	}
	zend_string_release(key);
}

static void census_imports(census_scope *scope, zend_ast *ast)
{
	bool grouped = ast->kind == ZEND_AST_GROUP_USE;
	zend_string *prefix = grouped ? zend_ast_get_str(ast->child[0]) : NULL;
	zend_ast_list *entries = zend_ast_get_list(grouped ? ast->child[1] : ast);
	for (uint32_t i = 0; i < entries->children; i++) {
		zend_ast *entry = entries->child[i];
		census_import(scope, entry, ast->attr ? ast->attr : entry->attr, prefix);
	}
}

static zend_string *census_ast_string(zend_ast *ast)
{
	if (ast->kind == ZEND_AST_ZVAL && Z_TYPE_P(zend_ast_get_zval(ast)) == IS_STRING) {
		return zend_ast_get_str(ast);
	}
	return NULL;
}

static unsigned int census_integer_value(zend_long value)
{
	if (value < 0) {
		return CENSUS_VALUE_NEGATIVE_INT;
	}
	if (value == 0) {
		return CENSUS_VALUE_ZERO_INT;
	}
	return value <= 255 ? CENSUS_VALUE_SMALL_POSITIVE_INT : CENSUS_VALUE_LARGE_POSITIVE_INT;
}

static unsigned int census_argument_value(zend_ast *ast, const census_scope *scope)
{
	if (ast->kind == ZEND_AST_ZVAL) {
		const zval *value = zend_ast_get_zval(ast);
		switch (Z_TYPE_P(value)) {
			case IS_STRING:
				if (Z_STRLEN_P(value) == 0) {
					return CENSUS_VALUE_STRING_EMPTY;
				}
				return Z_STRLEN_P(value) == 1 ? CENSUS_VALUE_STRING_ONE_BYTE : CENSUS_VALUE_STRING_MULTIPLE_BYTES;
			case IS_LONG: return census_integer_value(Z_LVAL_P(value));
			case IS_DOUBLE: return CENSUS_VALUE_FLOAT;
			default: return CENSUS_VALUE_UNKNOWN;
		}
	}

	switch (ast->kind) {
		case ZEND_AST_UNARY_MINUS:
		case ZEND_AST_UNARY_PLUS: {
			zend_ast *operand = ast->child[0];
			if (operand->kind != ZEND_AST_ZVAL) {
				return CENSUS_VALUE_UNKNOWN;
			}
			const zval *value = zend_ast_get_zval(operand);
			if (Z_TYPE_P(value) == IS_LONG && Z_LVAL_P(value) >= 0) {
				return census_integer_value(ast->kind == ZEND_AST_UNARY_MINUS ? -Z_LVAL_P(value) : Z_LVAL_P(value));
			}
			return Z_TYPE_P(value) == IS_DOUBLE ? CENSUS_VALUE_FLOAT : CENSUS_VALUE_UNKNOWN;
		}
		case ZEND_AST_CLASS_NAME:
			return census_ast_string(ast->child[0]) ? CENSUS_VALUE_CLASS_NAME : CENSUS_VALUE_UNKNOWN;
		case ZEND_AST_ARRAY: return CENSUS_VALUE_ARRAY;
		case ZEND_AST_VAR: return CENSUS_VALUE_VARIABLE;
		case ZEND_AST_CALL:
		case ZEND_AST_METHOD_CALL:
		case ZEND_AST_NULLSAFE_METHOD_CALL:
		case ZEND_AST_STATIC_CALL:
			return CENSUS_VALUE_CALL;
		case ZEND_AST_PROP:
		case ZEND_AST_NULLSAFE_PROP:
		case ZEND_AST_STATIC_PROP:
			return CENSUS_VALUE_PROPERTY;
		case ZEND_AST_CLOSURE:
		case ZEND_AST_ARROW_FUNC:
			return CENSUS_VALUE_CLOSURE;
		case ZEND_AST_NEW: return CENSUS_VALUE_NEW;
		case ZEND_AST_CONST: {
			zend_ast *name_ast = ast->child[0];
			zend_string *name = zend_ast_get_str(name_ast);
			if (name_ast->attr == ZEND_NAME_RELATIVE
					|| (name_ast->attr == ZEND_NAME_NOT_FQ && zend_hash_exists(&scope->constant_imports, name))) {
				return CENSUS_VALUE_CONSTANT;
			}
			if (zend_string_equals_literal_ci(name, "false")) {
				return CENSUS_VALUE_FALSE;
			}
			if (zend_string_equals_literal_ci(name, "true")) {
				return CENSUS_VALUE_TRUE;
			}
			return zend_string_equals_literal_ci(name, "null") ? CENSUS_VALUE_NULL : CENSUS_VALUE_CONSTANT;
		}
		default: return CENSUS_VALUE_UNKNOWN;
	}
}

static bool census_add_call(census_source_facts *facts, zend_string *key, size_t count)
{
	zval *existing = zend_hash_find(&facts->call_shapes, key);
	if (existing) {
		Z_LVAL_P(existing) += count;
		return true;
	}
	if (zend_hash_num_elements(&facts->call_shapes) >= CENSUS_MAX_CALL_SHAPES) {
		return false;
	}
	zval total;
	ZVAL_LONG(&total, count);
	zend_hash_add_new(&facts->call_shapes, key, &total);
	return true;
}

static bool census_call_arguments(census_call_argument *arguments, uint32_t *argument_count,
		zend_ast_list *args, const zend_internal_function *signature, const census_scope *scope)
{
	uint32_t fixed_count = signature->num_args;
	if (fixed_count > CENSUS_MAX_CALL_ARGUMENTS || signature->required_num_args > fixed_count
			|| args->children > CENSUS_MAX_CALL_ARGUMENTS
			|| (fixed_count && !signature->arg_info)) {
		return false;
	}
	*argument_count = fixed_count;
	bool have_named = false;
	for (uint32_t i = 0; i < args->children; i++) {
		zend_ast *argument = args->child[i];
		if (!argument || argument->kind == ZEND_AST_UNPACK || argument->kind == ZEND_AST_PLACEHOLDER_ARG) {
			return false;
		}
		uint32_t parameter = i;
		unsigned int form = CENSUS_ARG_POSITIONAL;
		if (argument->kind == ZEND_AST_NAMED_ARG) {
			zend_string *name = zend_ast_get_str(argument->child[0]);
			for (parameter = 0; parameter < fixed_count; parameter++) {
				if (zend_string_equals(name, signature->arg_info[parameter].name)) {
					break;
				}
			}
			if (parameter == fixed_count) {
				return false;
			}
			argument = argument->child[1];
			if (argument->kind == ZEND_AST_PLACEHOLDER_ARG) {
				return false;
			}
			form = CENSUS_ARG_NAMED;
			have_named = true;
		} else if (have_named) {
			return false;
		}

		if (parameter >= fixed_count) {
			if (!(signature->fn_flags & ZEND_ACC_VARIADIC) || !signature->arg_info) {
				return false;
			}
			*argument_count = parameter + 1;
		}
		if (arguments[parameter].form != CENSUS_ARG_OMITTED) {
			return false;
		}
		arguments[parameter].form = form;
		arguments[parameter].value = census_argument_value(argument, scope);
	}
	for (uint32_t i = 0; i < signature->required_num_args; i++) {
		if (arguments[i].form == CENSUS_ARG_OMITTED) {
			return false;
		}
	}
	return true;
}

static const zend_internal_function *census_resolve_function(zend_ast *callee, census_scope *scope,
		census_source_facts *facts)
{
	zend_string *name = census_ast_string(callee);
	if (!name) {
		facts->unresolved_calls++;
		return NULL;
	}
	const char *bytes = ZSTR_VAL(name);
	size_t length = ZSTR_LEN(name);
	if (length && bytes[0] == '\\') {
		return php_cli_census_signature(bytes + 1, length - 1);
	}
	if (callee->attr == ZEND_NAME_FQ) {
		return php_cli_census_signature(bytes, length);
	}

	zend_string *prefix = scope->namespace_name;
	const char *separator = memchr(bytes, '\\', length);
	if (callee->attr != ZEND_NAME_RELATIVE) {
		if (!separator) {
			zend_string *key = census_import_key(bytes, length);
			const zval *alias = zend_hash_find(&scope->function_imports, key);
			zend_string_release(key);
			if (alias) {
				return php_cli_census_signature(Z_STRVAL_P(alias), Z_STRLEN_P(alias));
			}
		} else {
			zend_string *key = census_import_key(bytes, separator - bytes);
			const zval *alias = zend_hash_find(&scope->class_imports, key);
			zend_string_release(key);
			if (alias) {
				prefix = Z_STR_P(alias);
				length -= separator + 1 - bytes;
				bytes = separator + 1;
			}
		}
	}
	if (!prefix) {
		return php_cli_census_signature(bytes, length);
	}

	zend_string *qualified = census_qualified_name(prefix, bytes, length);
	const zend_internal_function *signature = php_cli_census_signature(ZSTR_VAL(qualified), ZSTR_LEN(qualified));
	zend_string_release(qualified);

	if (!signature && !separator && callee->attr != ZEND_NAME_RELATIVE
			&& php_cli_census_signature(bytes, length)) {
		/* An unqualified call in a namespace may prefer a project declaration. */
		facts->unresolved_calls++;
	}
	return signature;
}

static void census_scan_call(zend_ast *ast, zend_ast_kind parent, census_scope *scope, census_source_facts *facts)
{
	const zend_internal_function *signature = census_resolve_function(ast->child[0], scope, facts);
	if (!signature) {
		return;
	}

	uint8_t result_use;
	uint32_t count = 0;
	census_call_argument arguments[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	if (ast->child[1]->kind == ZEND_AST_CALLABLE_CONVERT) {
		result_use = CENSUS_RESULT_FIRST_CLASS_CALLABLE;
	} else {
		switch (parent) {
			case ZEND_AST_STMT_LIST: result_use = CENSUS_RESULT_IGNORED; break;
			case ZEND_AST_ASSIGN: result_use = CENSUS_RESULT_ASSIGNED; break;
			case ZEND_AST_RETURN: result_use = CENSUS_RESULT_RETURNED; break;
			default: result_use = CENSUS_RESULT_UNKNOWN; break;
		}
		if (!census_call_arguments(arguments, &count, zend_ast_get_list(ast->child[1]), signature, scope)) {
			facts->unresolved_calls++;
			return;
		}
	}

	/* A key consists of the registered name, NUL, result use, and argument categories. */
	const zend_string *name = signature->function_name;
	const size_t offset = ZSTR_LEN(name) + 1;
	zend_string *key = zend_string_alloc(offset + 1 + count * sizeof(arguments[0]), false);
	memcpy(ZSTR_VAL(key), ZSTR_VAL(name), offset);
	ZSTR_VAL(key)[offset] = result_use;
	memcpy(ZSTR_VAL(key) + offset + 1, arguments, count * sizeof(arguments[0]));
	ZSTR_VAL(key)[ZSTR_LEN(key)] = '\0';
	if (!census_add_call(facts, key, 1)) {
		facts->unresolved_calls++;
	}
	zend_string_release(key);
}

static void census_scan_class_name(zend_ast *ast, const census_scope *scope, census_source_facts *facts)
{
	unsigned int operand = CENSUS_OPERAND_OBJECT_EXPRESSION;
	unsigned int form = CENSUS_NAME_NOT_APPLICABLE;
	unsigned int import = CENSUS_IMPORT_NONE;
	zend_ast *child = ast->child[0];
	zend_string *name = census_ast_string(child);
	if (name) {
		operand = CENSUS_OPERAND_NAME;
		if (child->attr == ZEND_NAME_FQ) {
			form = CENSUS_NAME_FULLY_QUALIFIED;
		} else if (child->attr == ZEND_NAME_RELATIVE) {
			form = CENSUS_NAME_RELATIVE;
		} else if (zend_string_equals_literal_ci(name, "self")) {
			operand = CENSUS_OPERAND_SELF;
		} else if (zend_string_equals_literal_ci(name, "parent")) {
			operand = CENSUS_OPERAND_PARENT;
		} else if (zend_string_equals_literal_ci(name, "static")) {
			operand = CENSUS_OPERAND_STATIC;
		} else {
			const char *separator = memchr(ZSTR_VAL(name), '\\', ZSTR_LEN(name));
			form = separator ? CENSUS_NAME_QUALIFIED : CENSUS_NAME_UNQUALIFIED;
			size_t length = separator ? (size_t) (separator - ZSTR_VAL(name)) : ZSTR_LEN(name);
			zend_string *key = census_import_key(ZSTR_VAL(name), length);
			if (zend_hash_exists(&scope->class_imports, key)) {
				import = separator ? CENSUS_IMPORT_PREFIX : CENSUS_IMPORT_CLASS;
			}
			zend_string_release(key);
		}
	}
	facts->class_names[operand][form][import]++;
}

typedef struct {
	census_source_facts *facts;
	size_t tokens;
	bool limited;
} census_parse;

static void census_scan_token(zend_php_scanner_event event, int token, int line,
		const char *text, size_t length, void *context)
{
	if (event != ON_TOKEN || token == END) {
		return;
	}

	census_parse *parse = context;
	if (++parse->tokens > CENSUS_MAX_TOKENS) {
		/* Let the parser release its stack and partial AST normally. */
		parse->limited = true;
		zend_stop_lexing();
		return;
	}
	if (token != T_INT_CAST) {
		return;
	}

	census_source_facts *facts = parse->facts;
	const char *name = text + 1;
	while (*name == ' ' || *name == '\t') {
		name++;
	}
	const char *end = text + length - 1;
	while (end[-1] == ' ' || end[-1] == '\t') {
		end--;
	}

	if (zend_binary_strcasecmp(name, end - name, ZEND_STRL("integer")) == 0) {
		facts->integer_cast_aliases++;
	} else {
		facts->canonical_int_casts++;
	}
}

static void census_scan_class_constants(const zend_ast_list *declarations, census_source_facts *facts)
{
	for (uint32_t i = 0; i < declarations->children; i++) {
		zend_ast *declaration = declarations->child[i];
		if (declaration->kind != ZEND_AST_CONST_ELEM) {
			continue;
		}
		zend_string *name = zend_ast_get_str(declaration->child[0]);
		if (zend_string_equals_literal(name, "namespace")) {
			facts->namespace_constants++;
		} else if (zend_string_equals_literal_ci(name, "namespace")) {
			facts->namespace_constant_case_variants++;
		}
	}
}

static bool census_scan_ast(zend_ast *ast, zend_ast_kind parent, size_t depth,
		census_scope *scope, census_source_facts *facts)
{
	if (!ast) {
		return true;
	}
	if (depth == CENSUS_MAX_AST_DEPTH) {
		return false;
	}
	switch (ast->kind) {
		case ZEND_AST_NAMESPACE: {
			zend_string *namespace_name = ast->child[0] ? zend_ast_get_str(ast->child[0]) : NULL;
			if (ast->child[1]) {
				census_scope nested;
				census_scope_init(&nested, namespace_name);
				bool success = census_scan_ast(ast->child[1], ast->kind, depth + 1, &nested, facts);
				census_scope_destroy(&nested);
				return success;
			}
			scope->namespace_name = namespace_name;
			zend_hash_clean(&scope->function_imports);
			zend_hash_clean(&scope->class_imports);
			zend_hash_clean(&scope->constant_imports);
			return true;
		}
		case ZEND_AST_USE:
		case ZEND_AST_GROUP_USE:
			census_imports(scope, ast);
			return true;
		case ZEND_AST_CALL:
			census_scan_call(ast, parent, scope, facts);
			break;
		case ZEND_AST_CLASS_NAME:
			census_scan_class_name(ast, scope, facts);
			break;
		case ZEND_AST_CLASS_CONST_DECL:
			census_scan_class_constants(zend_ast_get_list(ast), facts);
			break;
	}

	zend_ast **children;
	uint32_t count;
	if (zend_ast_is_list(ast)) {
		zend_ast_list *list = zend_ast_get_list(ast);
		children = list->child;
		count = list->children;
	} else if (zend_ast_is_decl(ast)) {
		zend_ast_decl *decl = (zend_ast_decl *) ast;
		children = decl->child;
		count = sizeof(decl->child) / sizeof(decl->child[0]);
	} else if (zend_ast_is_special(ast)) {
		return true;
	} else {
		children = ast->child;
		count = zend_ast_get_num_children(ast);
	}

	for (uint32_t i = 0; i < count; i++) {
		if (!census_scan_ast(children[i], ast->kind, depth + 1, scope, facts)) {
			return false;
		}
	}
	return true;
}

static void census_merge_facts(census_source_facts *facts, const census_source_facts *file)
{
	facts->canonical_int_casts += file->canonical_int_casts;
	facts->integer_cast_aliases += file->integer_cast_aliases;
	facts->namespace_constants += file->namespace_constants;
	facts->namespace_constant_case_variants += file->namespace_constant_case_variants;
	facts->unresolved_calls += file->unresolved_calls;

	zend_string *key;
	zval *count;
	ZEND_HASH_FOREACH_STR_KEY_VAL(&file->call_shapes, key, count) {
		if (!census_add_call(facts, key, Z_LVAL_P(count))) {
			facts->unresolved_calls += Z_LVAL_P(count);
		}
	} ZEND_HASH_FOREACH_END();

	for (unsigned int operand = 0; operand < CENSUS_OPERAND_COUNT; operand++) {
		for (unsigned int form = 0; form < CENSUS_NAME_FORM_COUNT; form++) {
			for (unsigned int import = 0; import < CENSUS_IMPORT_COUNT; import++) {
				facts->class_names[operand][form][import] += file->class_names[operand][form][import];
			}
		}
	}
}

census_source_status php_cli_census_scan_source(zend_string *source, census_source_facts *facts)
{
	census_source_facts file_facts = {0};
	census_parse parse = { .facts = &file_facts };
	zend_lex_state previous_scanner;
	const bool previous_compiling = CG(in_compilation);
	const bool previous_increment_lineno = CG(increment_lineno);
	const uint32_t previous_fn_flags = CG(extra_fn_flags);
	zval input;

	ZVAL_STR_COPY(&input, source);
	zend_save_lexical_state(&previous_scanner);
	CG(in_compilation) = true;
	CG(extra_fn_flags) = 0;
	zend_prepare_string_for_scanning(&input, ZSTR_EMPTY_ALLOC());
	CG(ast) = NULL;
	CG(ast_arena) = zend_arena_create(32 * 1024);
	LANG_SCNG(yy_state) = yycINITIAL;
	LANG_SCNG(on_event) = census_scan_token;
	LANG_SCNG(on_event_context) = &parse;

	census_source_status status = CENSUS_SOURCE_PARSE_FAILED;
	int parsed = zendparse();
	if (parse.limited) {
		status = CENSUS_SOURCE_LIMIT_REACHED;
	} else if (parsed == SUCCESS && !EG(exception)) {
		census_scope scope;
		census_scope_init(&scope, NULL);
		zend_hash_init(&file_facts.call_shapes, 0, NULL, NULL, false);
		if (census_scan_ast(CG(ast), ZEND_AST_STMT_LIST, 0, &scope, &file_facts)) {
			status = CENSUS_SOURCE_PARSED;
			census_merge_facts(facts, &file_facts);
		} else {
			status = CENSUS_SOURCE_LIMIT_REACHED;
		}
		zend_hash_destroy(&file_facts.call_shapes);
		census_scope_destroy(&scope);
	}

	zend_ast_destroy(CG(ast));
	zend_arena_destroy(CG(ast_arena));
	zend_restore_lexical_state(&previous_scanner);
	CG(in_compilation) = previous_compiling;
	CG(increment_lineno) = previous_increment_lineno;
	CG(extra_fn_flags) = previous_fn_flags;
	zval_ptr_dtor_str(&input);
	if (EG(exception)) {
		zend_clear_exception();
	}

	return status;
}
