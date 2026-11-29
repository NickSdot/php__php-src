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
#include "zend_language_parser.h"

const char *const php_cli_census_syntax_names[CENSUS_SYNTAX_COUNT] = {
#define CENSUS_SYNTAX_NAME(id, name) [CENSUS_SYNTAX_##id] = name,
	CENSUS_SYNTAX_RULES(CENSUS_SYNTAX_NAME)
#undef CENSUS_SYNTAX_NAME
};

const char *const php_cli_census_keywords[CENSUS_KEYWORD_COUNT] = {
#define CENSUS_KEYWORD_NAME(id, name) [CENSUS_KEYWORD_##id] = name,
	CENSUS_KEYWORD_CANDIDATES(CENSUS_KEYWORD_NAME)
#undef CENSUS_KEYWORD_NAME
};

const char *const php_cli_census_keyword_contexts[CENSUS_KEYWORD_CONTEXT_COUNT][CENSUS_KEYWORD_CASE_COUNT] = {
#define CENSUS_KEYWORD_CONTEXT_NAME(id, name, exact_suffix) \
	[CENSUS_KEYWORD_CONTEXT_##id] = {name exact_suffix, name "_case_variant"},
	CENSUS_KEYWORD_CONTEXTS(CENSUS_KEYWORD_CONTEXT_NAME)
#undef CENSUS_KEYWORD_CONTEXT_NAME
};

void php_cli_census_record_keyword(census_source_facts *facts, census_keyword_context context,
		const char *text, size_t length)
{
	for (size_t i = 0; i < CENSUS_KEYWORD_COUNT; i++) {
		const char *candidate = php_cli_census_keywords[i];
		if (length == strlen(candidate) && zend_binary_strcasecmp(text, length, candidate, length) == 0) {
			const bool exact = memcmp(text, candidate, length) == 0;
			facts->keyword_matches[i][context][exact ? CENSUS_KEYWORD_EXACT : CENSUS_KEYWORD_CASE_VARIANT]++;
			return;
		}
	}
}

const zend_string *php_cli_census_namespace_suffix(const zend_ast *ast)
{
	if (ast->kind != ZEND_AST_BINARY_OP || ast->attr != ZEND_CONCAT) {
		return NULL;
	}
	const zend_ast *prefix = ast->child[0];
	zend_ast *suffix = ast->child[1];
	if (prefix->kind != ZEND_AST_MAGIC_CONST || prefix->attr != T_NS_C
			|| suffix->kind != ZEND_AST_ZVAL || Z_TYPE_P(zend_ast_get_zval(suffix)) != IS_STRING) {
		return NULL;
	}
	const zend_string *value = zend_ast_get_str(suffix);
	return ZSTR_LEN(value) > 1 && ZSTR_VAL(value)[0] == '\\' ? value : NULL;
}

void php_cli_census_syntax_token(census_source_facts *facts, int token, const char *text, size_t length)
{
	census_syntax canonical, alias;
	switch (token) {
		case T_INT_CAST: canonical = CENSUS_SYNTAX_CAST_INT; alias = CENSUS_SYNTAX_CAST_INTEGER; break;
		case T_BOOL_CAST: canonical = CENSUS_SYNTAX_CAST_BOOL; alias = CENSUS_SYNTAX_CAST_BOOLEAN; break;
		case T_DOUBLE_CAST: canonical = CENSUS_SYNTAX_CAST_FLOAT; alias = CENSUS_SYNTAX_CAST_DOUBLE; break;
		case T_STRING_CAST: canonical = CENSUS_SYNTAX_CAST_STRING; alias = CENSUS_SYNTAX_CAST_BINARY; break;
		default: return;
	}
	const char *word = text + 1;
	const char *end = text + length - 1;
	while (word < end && (*word == ' ' || *word == '\t')) {
		word++;
	}
	while (end > word && (end[-1] == ' ' || end[-1] == '\t')) {
		end--;
	}
	const census_syntax variants[] = {canonical, alias};
	for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
		const char *name = php_cli_census_syntax_names[variants[i]];
		if (zend_binary_strcasecmp(word, end - word, name + 1, strlen(name) - 2) == 0) {
			facts->syntax[variants[i]]++;
			return;
		}
	}
}

static void census_declare(census_source_facts *facts, zend_ast *ast)
{
	const zend_ast_list *directives = zend_ast_get_list(ast->child[0]);
	for (uint32_t i = 0; i < directives->children; i++) {
		zend_ast *directive = directives->child[i];
		zend_string *name = zend_ast_get_str(directive->child[0]);
		if (!zend_string_equals_literal_ci(name, "strict_types")) {
			continue;
		}
		facts->saw_strict_types = true;
		zend_ast *expression = directive->child[1];
		if (expression->kind == ZEND_AST_ZVAL) {
			const zval *value = zend_ast_get_zval(expression);
			if (Z_TYPE_P(value) == IS_LONG && (Z_LVAL_P(value) == 0 || Z_LVAL_P(value) == 1)) {
				facts->syntax[Z_LVAL_P(value) == 0 ? CENSUS_SYNTAX_STRICT_OFF : CENSUS_SYNTAX_STRICT_ON]++;
			}
		}
	}
}

static void census_import_syntax(census_source_facts *facts, zend_ast *ast)
{
	const zend_ast_list *entries = zend_ast_get_list(ast->kind == ZEND_AST_GROUP_USE ? ast->child[1] : ast);
	for (uint32_t i = 0; i < entries->children; i++) {
		switch (ast->attr ? ast->attr : entries->child[i]->attr) {
			case ZEND_SYMBOL_CLASS: facts->syntax[CENSUS_SYNTAX_USE_CLASS]++; break;
			case ZEND_SYMBOL_FUNCTION: facts->syntax[CENSUS_SYNTAX_USE_FUNCTION]++; break;
			case ZEND_SYMBOL_CONST: facts->syntax[CENSUS_SYNTAX_USE_CONST]++; break;
		}
	}
}

static void census_array_syntax(census_source_facts *facts, zend_ast *ast, census_syntax_context context)
{
	const bool foreach = context.parent && context.parent->kind == ZEND_AST_FOREACH;
	if (context.destructuring) {
		if (ast->attr == ZEND_ARRAY_SYNTAX_LIST) {
			facts->syntax[foreach ? CENSUS_SYNTAX_FOREACH_LIST : CENSUS_SYNTAX_LIST]++;
		} else if (ast->attr == ZEND_ARRAY_SYNTAX_SHORT) {
			facts->syntax[foreach ? CENSUS_SYNTAX_FOREACH_SHORT : CENSUS_SYNTAX_SHORT_DESTRUCTURING]++;
		}
	} else if (ast->attr == ZEND_ARRAY_SYNTAX_SHORT) {
		facts->syntax[CENSUS_SYNTAX_SHORT_ARRAY]++;
	} else if (ast->attr == ZEND_ARRAY_SYNTAX_LONG) {
		facts->syntax[CENSUS_SYNTAX_LONG_ARRAY]++;
	}
}

static void census_grouped_attributes(census_source_facts *facts, zend_ast *ast)
{
	const bool property = ast->kind == ZEND_AST_PROP_GROUP;
	zend_ast *attributes = ast->child[property ? 2 : 1];
	if (!attributes) {
		return;
	}
	const zend_ast_list *declarations = zend_ast_get_list(ast->child[property ? 1 : 0]);
	if (declarations->children > 1) {
		facts->syntax[property ? CENSUS_SYNTAX_GROUPED_PROPERTY : CENSUS_SYNTAX_GROUPED_CONSTANT]++;
		const unsigned int target = property ? CENSUS_GROUPED_PROPERTY : CENSUS_GROUPED_CLASS_CONSTANT;
		facts->grouped_attributes[target][php_cli_census_bucket_index(declarations->children)]++;
	}
}

static void census_simple_syntax(census_source_facts *facts, zend_ast *ast, census_syntax_context context)
{
	census_syntax name;
	switch (ast->kind) {
		case ZEND_AST_NAMESPACE: name = CENSUS_SYNTAX_NAMESPACE; break;
		case ZEND_AST_SHELL_EXEC: name = CENSUS_SYNTAX_BACKTICKS; break;
		case ZEND_AST_NEW:
			name = ast->attr & ZEND_NEW_WITHOUT_PARENS ? CENSUS_SYNTAX_NEW_NO_PARENS : CENSUS_SYNTAX_NEW_PARENS;
			if (ast->child[0]->kind != ZEND_AST_CLASS && ast->child[0]->kind != ZEND_AST_ZVAL) {
				facts->syntax[CENSUS_SYNTAX_DYNAMIC_CLASS]++;
			}
			break;
		case ZEND_AST_MATCH: name = CENSUS_SYNTAX_MATCH; break;
		case ZEND_AST_SWITCH: name = CENSUS_SYNTAX_SWITCH; break;
		case ZEND_AST_SWITCH_CASE:
			if (ast->child[0]) {
				name = ast->attr & ZEND_ALT_CASE_SYNTAX ? CENSUS_SYNTAX_CASE_SEMICOLON : CENSUS_SYNTAX_CASE_COLON;
			} else {
				name = ast->attr & ZEND_ALT_CASE_SYNTAX
					? CENSUS_SYNTAX_DEFAULT_SEMICOLON : CENSUS_SYNTAX_DEFAULT_COLON;
			}
			break;
		case ZEND_AST_RETURN:
			if (!context.in_finally) {
				return;
			}
			name = CENSUS_SYNTAX_RETURN_FINALLY;
			break;
		case ZEND_AST_TRY:
			name = CENSUS_SYNTAX_TRY;
			facts->syntax[CENSUS_SYNTAX_FINALLY] += ast->child[2] != NULL;
			break;
		case ZEND_AST_THROW: name = CENSUS_SYNTAX_THROW; break;
		case ZEND_AST_GOTO: name = CENSUS_SYNTAX_GOTO; break;
		case ZEND_AST_YIELD: name = CENSUS_SYNTAX_YIELD; break;
		case ZEND_AST_YIELD_FROM: name = CENSUS_SYNTAX_YIELD_FROM; break;
		case ZEND_AST_ASSIGN_REF: name = CENSUS_SYNTAX_REF_ASSIGN; break;
		case ZEND_AST_ATTRIBUTE: name = CENSUS_SYNTAX_ATTRIBUTE; break;
		case ZEND_AST_NAMED_ARG: name = CENSUS_SYNTAX_NAMED_ARG; break;
		case ZEND_AST_UNPACK:
			if (!context.parent || context.parent->kind != ZEND_AST_ARG_LIST) {
				return;
			}
			name = CENSUS_SYNTAX_UNPACK_ARG;
			break;
		case ZEND_AST_CALLABLE_CONVERT: name = CENSUS_SYNTAX_FIRST_CLASS_CALLABLE; break;
		case ZEND_AST_CALL:
			if (ast->child[0]->kind == ZEND_AST_ZVAL) {
				return;
			}
			name = CENSUS_SYNTAX_DYNAMIC_CALL;
			break;
		case ZEND_AST_VAR:
			if (ast->child[0]->kind == ZEND_AST_ZVAL) {
				return;
			}
			name = CENSUS_SYNTAX_VARIABLE_VARIABLE;
			break;
		case ZEND_AST_SILENCE: name = CENSUS_SYNTAX_SILENCE; break;
		case ZEND_AST_MAGIC_CONST:
			if (ast->attr != T_NS_C) {
				return;
			}
			name = CENSUS_SYNTAX_MAGIC_NAMESPACE;
			break;
		case ZEND_AST_INCLUDE_OR_EVAL:
			switch (ast->attr) {
				case ZEND_EVAL: name = CENSUS_SYNTAX_EVAL; break;
				case ZEND_INCLUDE: name = CENSUS_SYNTAX_INCLUDE; break;
				case ZEND_REQUIRE: name = CENSUS_SYNTAX_REQUIRE; break;
				case ZEND_INCLUDE_ONCE: name = CENSUS_SYNTAX_INCLUDE_ONCE; break;
				case ZEND_REQUIRE_ONCE: name = CENSUS_SYNTAX_REQUIRE_ONCE; break;
				default: return;
			}
			break;
		case ZEND_AST_BINARY_OP:
			switch (ast->attr) {
				case ZEND_CONCAT:
					if (!php_cli_census_namespace_suffix(ast)) {
						return;
					}
					name = CENSUS_SYNTAX_NAMESPACE_CONCAT;
					break;
				case ZEND_IS_IDENTICAL:
				case ZEND_IS_NOT_IDENTICAL:
					name = CENSUS_SYNTAX_STRICT_COMPARE;
					break;
				case ZEND_IS_EQUAL:
				case ZEND_IS_NOT_EQUAL:
					name = CENSUS_SYNTAX_LOOSE_COMPARE;
					break;
				default: return;
			}
			break;
		case ZEND_AST_NULLSAFE_PROP:
		case ZEND_AST_NULLSAFE_METHOD_CALL:
			name = CENSUS_SYNTAX_NULLSAFE;
			break;
		default: return;
	}
	facts->syntax[name]++;
}

void php_cli_census_syntax_node(census_source_facts *facts, zend_ast *ast, census_syntax_context context)
{
	if (zend_ast_is_decl(ast)) {
		const zend_ast_decl *decl = (const zend_ast_decl *) ast;
		switch (ast->kind) {
			case ZEND_AST_CLASS:
				facts->syntax[CENSUS_SYNTAX_ANON_CLASS] += (decl->flags & ZEND_ACC_ANON_CLASS) != 0;
				facts->syntax[CENSUS_SYNTAX_ENUM] += (decl->flags & ZEND_ACC_ENUM) != 0;
				return;
			case ZEND_AST_CLOSURE: facts->syntax[CENSUS_SYNTAX_CLOSURE]++; break;
			case ZEND_AST_ARROW_FUNC: facts->syntax[CENSUS_SYNTAX_ARROW]++; break;
			case ZEND_AST_PROPERTY_HOOK: facts->syntax[CENSUS_SYNTAX_HOOK]++; break;
		}
		facts->syntax[CENSUS_SYNTAX_REF_RETURN] += (decl->flags & ZEND_ACC_RETURN_REFERENCE) != 0;
		return;
	}

	switch (ast->kind) {
		case ZEND_AST_DECLARE: census_declare(facts, ast); break;
		case ZEND_AST_USE:
		case ZEND_AST_GROUP_USE:
			census_import_syntax(facts, ast);
			break;
		case ZEND_AST_ARRAY: census_array_syntax(facts, ast, context); break;
		case ZEND_AST_PROP_GROUP:
		case ZEND_AST_CLASS_CONST_GROUP:
			census_grouped_attributes(facts, ast);
			break;
		case ZEND_AST_PARAM: {
			const uint32_t modifiers = ZEND_ACC_PPP_MASK | ZEND_ACC_PPP_SET_MASK | ZEND_ACC_READONLY | ZEND_ACC_FINAL;
			facts->syntax[CENSUS_SYNTAX_REF_PARAM] += (ast->attr & ZEND_PARAM_REF) != 0;
			facts->syntax[CENSUS_SYNTAX_PROMOTION] += (ast->attr & modifiers) != 0 || ast->child[5] != NULL;
			break;
		}
		default: census_simple_syntax(facts, ast, context);
	}
}

static census_offset_operation census_child_offset_operation(zend_ast *parent, uint32_t index,
		census_syntax_context context)
{
	switch (parent->kind) {
		case ZEND_AST_ASSIGN:
		case ZEND_AST_ASSIGN_OP:
		case ZEND_AST_ASSIGN_COALESCE:
			return index == 0 ? CENSUS_OFFSET_WRITE : CENSUS_OFFSET_READ;
		case ZEND_AST_ASSIGN_REF:
		case ZEND_AST_REF:
			return CENSUS_OFFSET_REFERENCE;
		case ZEND_AST_PRE_INC:
		case ZEND_AST_PRE_DEC:
		case ZEND_AST_POST_INC:
		case ZEND_AST_POST_DEC:
			return CENSUS_OFFSET_WRITE;
		case ZEND_AST_ISSET:
		case ZEND_AST_EMPTY:
			return CENSUS_OFFSET_ISSET;
		case ZEND_AST_COALESCE:
			return index == 0 ? CENSUS_OFFSET_ISSET : CENSUS_OFFSET_READ;
		case ZEND_AST_UNSET:
			return CENSUS_OFFSET_UNSET;
		case ZEND_AST_DIM:
			return index == 0 ? context.offset_operation : CENSUS_OFFSET_READ;
		case ZEND_AST_FOREACH:
			return index == 1 || index == 2 ? CENSUS_OFFSET_WRITE : CENSUS_OFFSET_READ;
		case ZEND_AST_ARRAY_ELEM:
			return context.destructuring && index == 0 ? CENSUS_OFFSET_WRITE : CENSUS_OFFSET_READ;
		default:
			return CENSUS_OFFSET_READ;
	}
}

census_syntax_context php_cli_census_syntax_child(zend_ast *parent, uint32_t index, census_syntax_context context)
{
	const bool destructuring =
		(parent->kind == ZEND_AST_ASSIGN && index == 0)
		|| (parent->kind == ZEND_AST_FOREACH && (index == 1 || index == 2))
		|| (context.destructuring && (parent->kind == ZEND_AST_ARRAY
			|| (parent->kind == ZEND_AST_ARRAY_ELEM && index == 0)));
	return (census_syntax_context) {
		.parent = parent,
		.offset_operation = census_child_offset_operation(parent, index, context),
		.class_flags = parent->kind == ZEND_AST_CLASS ? ((zend_ast_decl *) parent)->flags : context.class_flags,
		.in_finally = (context.in_finally && !zend_ast_is_decl(parent)) || (parent->kind == ZEND_AST_TRY && index == 2),
		.destructuring = destructuring,
	};
}
