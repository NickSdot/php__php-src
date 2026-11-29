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
#include "main/streams/php_stream_plain_wrapper.h"

#include <fcntl.h>

enum {
	CENSUS_MAX_AST_DEPTH = 256,
	CENSUS_MAX_TOKENS = 8192,
	CENSUS_MAX_INDEXED_NAMES = 1024,
	CENSUS_MAX_INDEXED_NAME_BYTES = 1024,
	CENSUS_MAX_CONSTANT_DECLARATIONS = 512,
	CENSUS_MAX_DECLARATION_INTERFACES = 64,
	CENSUS_MAX_REFLECTION_MEMBERS_PER_FILE = 8192,
};

typedef struct census_branch_path {
	const struct census_branch_path *outer;
	const zend_ast *owner;
	const zend_ast *arm;
	unsigned int depth;
} census_branch_path;

typedef struct census_guard_frame {
	const struct census_guard_frame *outer;
	const zend_string *target;
	const zend_string *reflector;
	zend_ast *reflector_constructor;
	const zend_ast *guarded_statement;
	census_guard kind;
	bool positive;
} census_guard_frame;

typedef struct {
	const census_branch_path *branch;
	const census_guard_frame *guard;
	const zend_ast *execution_scope;
	const zend_ast_decl *class_decl;
	const zend_ast *statement;
	const zend_ast *previous_statement;
	const zend_string *path;
	const census_psr4 *psr4;
	size_t *callback_nodes_left;
	size_t *reflection_members_left;
	uint32_t *magic_return_types;
	bool repeated;
	bool has_goto;
} census_flow;

typedef struct census_constant_declaration {
	const struct census_constant_declaration *previous;
	const census_branch_path *branch;
	const zend_ast *execution_scope;
	const zend_ast *statement;
	census_declaration_kind kind;
	bool repeated_or_jumping;
} census_constant_declaration;

typedef struct {
	HashTable classes;
	HashTable namespaces;
	HashTable functions;
} census_name_index;

typedef struct {
	HashTable names;
	size_t declarations;
} census_constant_index;

typedef struct {
	zend_string *namespace_name;
	const census_name_index *file_names;
	census_constant_index *file_constants;
	HashTable function_imports;
	HashTable class_imports;
	HashTable constant_imports;
} census_scope;

static void census_scope_init(census_scope *scope, zend_string *namespace_name,
		const census_name_index *file_names, census_constant_index *file_constants)
{
	scope->namespace_name = namespace_name;
	scope->file_names = file_names;
	scope->file_constants = file_constants;
	zend_hash_init(&scope->function_imports, 0, NULL, ZVAL_PTR_DTOR, false);
	zend_hash_init(&scope->class_imports, 0, NULL, ZVAL_PTR_DTOR, false);
	zend_hash_init(&scope->constant_imports, 0, NULL, ZVAL_PTR_DTOR, false);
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

static void census_import(census_scope *scope, census_source_facts *facts,
		zend_ast *entry, unsigned int kind, zend_string *prefix)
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

	HashTable *imports;
	census_keyword_context context;
	switch (kind) {
		case ZEND_SYMBOL_CONST:
			imports = &scope->constant_imports;
			context = CENSUS_KEYWORD_CONTEXT_CONSTANT_IMPORT;
			break;
		case ZEND_SYMBOL_FUNCTION:
			imports = &scope->function_imports;
			context = CENSUS_KEYWORD_CONTEXT_FUNCTION_IMPORT;
			break;
		default:
			imports = &scope->class_imports;
			context = CENSUS_KEYWORD_CONTEXT_CLASS_IMPORT;
			break;
	}
	php_cli_census_record_keyword(facts, context, alias, alias_length);
	zend_string *key = kind == ZEND_SYMBOL_CONST
		? zend_string_init(alias, alias_length, false) : census_import_key(alias, alias_length);
	zval qualified;
	ZVAL_STR(&qualified, prefix ? census_qualified_name(prefix, target, target_length)
		: zend_string_init(target, target_length, false));
	if (!zend_hash_add(imports, key, &qualified)) {
		zval_ptr_dtor(&qualified);
	}
	zend_string_release(key);
}

static void census_imports(census_scope *scope, census_source_facts *facts, zend_ast *ast)
{
	bool grouped = ast->kind == ZEND_AST_GROUP_USE;
	zend_string *prefix = grouped ? zend_ast_get_str(ast->child[0]) : NULL;
	zend_ast_list *entries = zend_ast_get_list(grouped ? ast->child[1] : ast);
	for (uint32_t i = 0; i < entries->children; i++) {
		zend_ast *entry = entries->child[i];
		census_import(scope, facts, entry, ast->attr ? ast->attr : entry->attr, prefix);
	}
}

static zend_string *census_ast_string(zend_ast *ast)
{
	if (ast && ast->kind == ZEND_AST_ZVAL && Z_TYPE_P(zend_ast_get_zval(ast)) == IS_STRING) {
		return zend_ast_get_str(ast);
	}
	return NULL;
}

static void census_index_namespace(HashTable *namespaces, const zend_string *name)
{
	if (!name || ZSTR_LEN(name) > CENSUS_MAX_INDEXED_NAME_BYTES) {
		return;
	}
	const char *start = ZSTR_VAL(name);
	const char *component = start;
	while (zend_hash_num_elements(namespaces) < CENSUS_MAX_INDEXED_NAMES) {
		const char *end = strchr(component, '\\');
		const size_t length = end ? (size_t) (end - start) : ZSTR_LEN(name);
		zend_string *key = census_import_key(start, length);
		zend_hash_add_empty_element(namespaces, key);
		zend_string_release(key);
		if (!end) {
			break;
		}
		component = end + 1;
	}
}

static zend_string *census_index_name(zend_string *namespace_name, zend_string *name)
{
	if (!name) {
		return NULL;
	}
	const size_t namespace_length = namespace_name ? ZSTR_LEN(namespace_name) + 1 : 0;
	if (namespace_length + ZSTR_LEN(name) > CENSUS_MAX_INDEXED_NAME_BYTES) {
		return NULL;
	}
	zend_string *qualified = namespace_name ? census_qualified_name(namespace_name, ZSTR_VAL(name), ZSTR_LEN(name))
		: zend_string_copy(name);
	zend_string *key = zend_string_tolower(qualified);
	zend_string_release(qualified);
	return key;
}

/* Index declarations directly in the file or a namespace block. Conditional definitions have no entry. */
static void census_index_declarations(census_name_index *index, zend_ast *statements, zend_string *namespace_name,
		bool allow_namespaces)
{
	if (!statements || statements->kind != ZEND_AST_STMT_LIST) {
		return;
	}
	zend_ast_list *list = zend_ast_get_list(statements);
	for (uint32_t i = 0; i < list->children; i++) {
		zend_ast *statement = list->child[i];
		if (!statement) {
			continue;
		}
		if (statement->kind == ZEND_AST_NAMESPACE && allow_namespaces) {
			zend_string *name = census_ast_string(statement->child[0]);
			census_index_namespace(&index->namespaces, name);
			if (statement->child[1]) {
				census_index_declarations(index, statement->child[1], name, false);
			} else {
				namespace_name = name;
			}
		} else if (statement->kind == ZEND_AST_CLASS && zend_hash_num_elements(&index->classes) < CENSUS_MAX_INDEXED_NAMES) {
			zend_ast_decl *decl = (zend_ast_decl *) statement;
			if (!(decl->flags & ZEND_ACC_ANON_CLASS)) {
				zend_string *key = census_index_name(namespace_name, decl->name);
				if (key) {
					if (zend_hash_exists(&index->classes, key)) {
						zend_hash_update_ptr(&index->classes, key, NULL);
					} else {
						zend_hash_add_new_ptr(&index->classes, key, decl);
					}
					zend_string_release(key);
				}
			}
		} else if (statement->kind == ZEND_AST_FUNC_DECL) {
			zend_ast_decl *decl = (zend_ast_decl *) statement;
			zend_string *key = census_index_name(namespace_name, decl->name);
			if (key) {
				if (zend_hash_exists(&index->functions, key)) {
					zend_hash_update_ptr(&index->functions, key, NULL);
				} else if (zend_hash_num_elements(&index->functions) < CENSUS_MAX_INDEXED_NAMES) {
					zend_hash_add_new_ptr(&index->functions, key, decl);
				}
				zend_string_release(key);
			}
		}
	}
}

static zend_string *census_resolve_name(zend_ast *ast, const census_scope *scope, uint32_t kind,
		bool *has_global_fallback)
{
	if (has_global_fallback) {
		*has_global_fallback = false;
	}
	zend_string *name = census_ast_string(ast);
	if (!name) {
		return NULL;
	}
	const char *bytes = ZSTR_VAL(name);
	size_t length = ZSTR_LEN(name);
	if (length && bytes[0] == '\\') {
		return zend_string_init(bytes + 1, length - 1, false);
	}
	const uint32_t type = ast->attr & ~ZEND_TYPE_NULLABLE;
	if (type == ZEND_NAME_FQ) {
		return zend_string_copy(name);
	}
	if (type == ZEND_NAME_RELATIVE) {
		return scope->namespace_name ? census_qualified_name(scope->namespace_name, bytes, length)
			: zend_string_copy(name);
	}

	const char *separator = memchr(bytes, '\\', length);
	const HashTable *imports = &scope->class_imports;
	if (!separator && kind != ZEND_SYMBOL_CLASS) {
		imports = kind == ZEND_SYMBOL_FUNCTION ? &scope->function_imports : &scope->constant_imports;
	}
	const bool case_sensitive = imports == &scope->constant_imports;
	zend_string *key = case_sensitive ? zend_string_copy(name)
		: census_import_key(bytes, separator ? (size_t) (separator - bytes) : length);
	const zval *alias = zend_hash_find(imports, key);
	zend_string_release(key);
	if (alias) {
		return separator
			? census_qualified_name(Z_STR_P(alias), separator + 1, length - (separator + 1 - bytes))
			: zend_string_copy(Z_STR_P(alias));
	}
	if (has_global_fallback) {
		*has_global_fallback = !separator && scope->namespace_name != NULL;
	}
	return scope->namespace_name ? census_qualified_name(scope->namespace_name, bytes, length)
		: zend_string_copy(name);
}

static const zend_class_entry *census_resolve_class(zend_ast *ast, const census_scope *scope)
{
	zend_string *name = census_resolve_name(ast, scope, ZEND_SYMBOL_CLASS, NULL);
	if (!name) {
		return NULL;
	}
	const zend_class_entry *ce = php_cli_census_class(ZSTR_VAL(name), ZSTR_LEN(name));
	zend_string_release(name);
	return ce;
}

static census_decl_type census_declared_type(zend_ast *ast, const census_scope *scope)
{
	if (!ast) {
		return CENSUS_DECL_TYPE_UNTYPED;
	}
	if (ast->kind == ZEND_AST_TYPE_UNION) {
		zend_ast_list *list = zend_ast_get_list(ast);
		for (uint32_t i = 0; i < list->children; i++) {
			if (list->child[i]->kind == ZEND_AST_TYPE_INTERSECTION) {
				return CENSUS_DECL_TYPE_DNF;
			}
		}
		return CENSUS_DECL_TYPE_UNION;
	}
	if (ast->kind == ZEND_AST_TYPE_INTERSECTION) {
		return CENSUS_DECL_TYPE_INTERSECTION;
	}
	if (ast->attr & ZEND_TYPE_NULLABLE) {
		return CENSUS_DECL_TYPE_NULLABLE;
	}
	if (ast->kind == ZEND_AST_TYPE) {
		switch (ast->attr) {
			case IS_ARRAY: return CENSUS_DECL_TYPE_ARRAY;
			case IS_CALLABLE: return CENSUS_DECL_TYPE_CALLABLE;
			case IS_STATIC: return CENSUS_DECL_TYPE_STATIC;
			default: return CENSUS_DECL_TYPE_UNKNOWN;
		}
	}
	const zend_string *name = census_ast_string(ast);
	if (!name) {
		return CENSUS_DECL_TYPE_UNKNOWN;
	}
	static const struct {
		const char *name;
		census_decl_type type;
	} builtins[] = {
		{"null", CENSUS_DECL_TYPE_NULL}, {"true", CENSUS_DECL_TYPE_BOOL}, {"false", CENSUS_DECL_TYPE_BOOL},
		{"bool", CENSUS_DECL_TYPE_BOOL}, {"int", CENSUS_DECL_TYPE_INT}, {"float", CENSUS_DECL_TYPE_FLOAT},
		{"string", CENSUS_DECL_TYPE_STRING}, {"object", CENSUS_DECL_TYPE_OBJECT}, {"mixed", CENSUS_DECL_TYPE_MIXED},
		{"iterable", CENSUS_DECL_TYPE_ITERABLE}, {"void", CENSUS_DECL_TYPE_VOID}, {"never", CENSUS_DECL_TYPE_NEVER},
		{"self", CENSUS_DECL_TYPE_SELF},
	};
	if (ast->attr == ZEND_NAME_NOT_FQ) {
		for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++) {
			const char *builtin = builtins[i].name;
			if (zend_string_equals_cstr_ci(name, builtin, strlen(builtin))) {
				return builtins[i].type;
			}
		}
	}
	zend_string *resolved = census_resolve_name(ast, scope, ZEND_SYMBOL_CLASS, NULL);
	if (!resolved) {
		return CENSUS_DECL_TYPE_UNKNOWN;
	}
	census_decl_type type = CENSUS_DECL_TYPE_UNKNOWN;
	if (php_cli_census_class(ZSTR_VAL(resolved), ZSTR_LEN(resolved))) {
		type = CENSUS_DECL_TYPE_INTERNAL_CLASS;
	} else {
		zend_string *key = zend_string_tolower(resolved);
		if (zend_hash_exists(&scope->file_names->classes, key)) {
			type = CENSUS_DECL_TYPE_USER_DEFINED;
		}
		zend_string_release(key);
	}
	zend_string_release(resolved);
	return type;
}

static zend_string *census_constant_key(const zend_string *name, census_declaration_kind kind,
		const census_scope *scope, const census_flow *flow)
{
	const size_t length = ZSTR_LEN(name);
	const size_t namespace_length = scope->namespace_name ? ZSTR_LEN(scope->namespace_name) : 0;
	if (!length || length > CENSUS_MAX_INDEXED_NAME_BYTES
			|| memchr(ZSTR_VAL(name), '\0', length)) {
		return NULL;
	}
	if (kind == CENSUS_DECLARATION_CLASS_CONSTANT) {
		if (!flow->class_decl) {
			return NULL;
		}
		if (flow->class_decl->flags & ZEND_ACC_ANON_CLASS) {
			return zend_string_concat3("A", 1, (const char *) &flow->class_decl, sizeof(flow->class_decl),
				ZSTR_VAL(name), length);
		}
		const zend_string *owner = flow->class_decl->name;
		if (!owner || namespace_length + ZSTR_LEN(owner) + length > CENSUS_MAX_INDEXED_NAME_BYTES) {
			return NULL;
		}
		zend_string *qualified = scope->namespace_name
			? census_qualified_name(scope->namespace_name, ZSTR_VAL(owner), ZSTR_LEN(owner))
			: zend_string_init(ZSTR_VAL(owner), ZSTR_LEN(owner), false);
		zend_str_tolower(ZSTR_VAL(qualified), ZSTR_LEN(qualified));
		zend_string *key = zend_string_concat3("C", 1, ZSTR_VAL(qualified), ZSTR_LEN(qualified) + 1,
			ZSTR_VAL(name), length);
		zend_string_release(qualified);
		return key;
	}

	zend_string *key;
	if (kind == CENSUS_DECLARATION_GLOBAL_CONSTANT && scope->namespace_name) {
		if (namespace_length + length > CENSUS_MAX_INDEXED_NAME_BYTES) {
			return NULL;
		}
		zend_string *qualified = census_qualified_name(scope->namespace_name, ZSTR_VAL(name), length);
		key = zend_string_concat2("G", 1, ZSTR_VAL(qualified), ZSTR_LEN(qualified));
		zend_string_release(qualified);
	} else {
		if (kind == CENSUS_DECLARATION_DEFINE && strstr(ZSTR_VAL(name), "::")) {
			return NULL;
		}
		key = zend_string_concat2("G", 1, ZSTR_VAL(name), length);
	}
	/* Zend folds the namespace prefix and keeps the constant's last component case-sensitive. */
	const char *separator = strrchr(ZSTR_VAL(key) + 1, '\\');
	if (separator) {
		zend_str_tolower(ZSTR_VAL(key) + 1, separator - (ZSTR_VAL(key) + 1));
	}
	return key;
}

static census_overlap census_declaration_overlap(const census_constant_declaration *first,
		const census_flow *second, bool direct)
{
	if (first->execution_scope != second->execution_scope || first->repeated_or_jumping
			|| second->repeated || second->has_goto) {
		return CENSUS_OVERLAP_UNKNOWN;
	}
	if (first->branch == second->branch && first->statement && direct
			&& (first->statement == second->statement || first->statement == second->previous_statement)) {
		return CENSUS_OVERLAP_SAME_PATH;
	}
	const census_branch_path *left = first->branch;
	const census_branch_path *right = second->branch;
	while (left && right && left != right) {
		if (left->depth > right->depth) {
			left = left->outer;
		} else if (right->depth > left->depth) {
			right = right->outer;
		} else {
			if (left->owner == right->owner && left->arm != right->arm) {
				return CENSUS_OVERLAP_EXCLUSIVE_PATHS;
			}
			left = left->outer;
			right = right->outer;
		}
	}
	return CENSUS_OVERLAP_UNKNOWN;
}

static void census_record_declaration(census_source_facts *facts, const zend_string *name,
		census_declaration_kind kind, const census_scope *scope, const census_flow *flow, bool direct)
{
	census_constant_index *index = scope->file_constants;
	if (!name || index->declarations >= CENSUS_MAX_CONSTANT_DECLARATIONS) {
		return;
	}
	zend_string *key = census_constant_key(name, kind, scope, flow);
	if (!key) {
		return;
	}
	const census_constant_declaration *previous = zend_hash_find_ptr(&index->names, key);
	for (const census_constant_declaration *entry = previous; entry; entry = entry->previous) {
		const bool earlier_kind = entry->kind <= kind;
		const census_declaration_kind left = earlier_kind ? entry->kind : kind;
		const census_declaration_kind right = earlier_kind ? kind : entry->kind;
		facts->redeclarations[left][right][census_declaration_overlap(entry, flow, direct)]++;
	}
	census_constant_declaration *entry = zend_arena_alloc(&CG(ast_arena), sizeof(*entry));
	*entry = (census_constant_declaration) {
		.previous = previous,
		.branch = flow->branch,
		.execution_scope = flow->execution_scope,
		.statement = direct ? flow->statement : NULL,
		.kind = kind,
		.repeated_or_jumping = flow->repeated || flow->has_goto,
	};
	zend_hash_update_ptr(&index->names, key, entry);
	index->declarations++;
	zend_string_release(key);
}

static void census_add_symbol_use(census_source_facts *facts, zend_string *key, size_t count)
{
	zval *existing = zend_hash_find(&facts->symbol_uses, key);
	if (existing) {
		Z_LVAL_P(existing) += count;
		return;
	}
	if (zend_hash_num_elements(&facts->symbol_uses) >= CENSUS_MAX_SYMBOL_USES) {
		return;
	}
	zval total;
	ZVAL_LONG(&total, count);
	zend_hash_add_new(&facts->symbol_uses, key, &total);
}

static void census_record_symbol(census_source_facts *facts, census_symbol_family family,
		const zend_string *name, census_symbol_use use)
{
	zend_string *key = zend_string_alloc(ZSTR_LEN(name) + 2, false);
	ZSTR_VAL(key)[0] = family;
	memcpy(ZSTR_VAL(key) + 1, ZSTR_VAL(name), ZSTR_LEN(name));
	ZSTR_VAL(key)[ZSTR_LEN(name) + 1] = use;
	ZSTR_VAL(key)[ZSTR_LEN(key)] = '\0';
	census_add_symbol_use(facts, key, 1);
	zend_string_release(key);
}

static void census_record_class(census_source_facts *facts, const zend_class_entry *ce, census_symbol_use use)
{
	if (ce) {
		php_cli_census_extension_module(&facts->referenced_extensions, ce->info.internal.module);
		census_record_symbol(facts, php_cli_census_class_family(ce), ce->name, use);
	}
}

static void census_record_type(zend_ast *ast, const census_scope *scope, census_source_facts *facts)
{
	if (ast && (ast->kind == ZEND_AST_TYPE_UNION || ast->kind == ZEND_AST_TYPE_INTERSECTION)) {
		zend_ast_list *types = zend_ast_get_list(ast);
		for (uint32_t i = 0; i < types->children; i++) {
			census_record_type(types->child[i], scope, facts);
		}
		return;
	}
	const zend_class_entry *ce = census_resolve_class(ast, scope);
	census_record_class(facts, ce, CENSUS_SYMBOL_TYPE_REFERENCE);
	if (ce && zend_string_equals_literal(ce->name, "Fiber")) {
		facts->syntax[CENSUS_SYNTAX_FIBER_TYPE]++;
	}
}

static void census_record_class_list(zend_ast *ast, const census_scope *scope,
		census_source_facts *facts, census_symbol_use use)
{
	if (ast) {
		zend_ast_list *names = zend_ast_get_list(ast);
		for (uint32_t i = 0; i < names->children; i++) {
			census_record_class(facts, census_resolve_class(names->child[i], scope), use);
		}
	}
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
		case ZEND_AST_CAST:
			switch (ast->attr) {
				case IS_NULL: return CENSUS_VALUE_CAST_NULL;
				case _IS_BOOL: return CENSUS_VALUE_CAST_BOOL;
				case IS_LONG: return CENSUS_VALUE_CAST_INT;
				case IS_DOUBLE: return CENSUS_VALUE_CAST_FLOAT;
				case IS_STRING: return CENSUS_VALUE_CAST_STRING;
				case IS_ARRAY: return CENSUS_VALUE_CAST_ARRAY;
				case IS_OBJECT: return CENSUS_VALUE_CAST_OBJECT;
				default: return CENSUS_VALUE_UNKNOWN;
			}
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
					|| (name_ast->attr == ZEND_NAME_NOT_FQ && (!scope || zend_hash_exists(&scope->constant_imports, name)))) {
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

static census_value_type census_type_for_value(unsigned int value)
{
	switch (value) {
		case CENSUS_VALUE_NULL:
		case CENSUS_VALUE_CAST_NULL: return CENSUS_TYPE_NULL;
		case CENSUS_VALUE_FALSE:
		case CENSUS_VALUE_TRUE:
		case CENSUS_VALUE_CAST_BOOL: return CENSUS_TYPE_BOOL;
		case CENSUS_VALUE_NEGATIVE_INT:
		case CENSUS_VALUE_ZERO_INT:
		case CENSUS_VALUE_SMALL_POSITIVE_INT:
		case CENSUS_VALUE_LARGE_POSITIVE_INT:
		case CENSUS_VALUE_CAST_INT: return CENSUS_TYPE_INT;
		case CENSUS_VALUE_FLOAT:
		case CENSUS_VALUE_CAST_FLOAT: return CENSUS_TYPE_FLOAT;
		case CENSUS_VALUE_STRING_EMPTY:
		case CENSUS_VALUE_STRING_ONE_BYTE:
		case CENSUS_VALUE_STRING_MULTIPLE_BYTES:
		case CENSUS_VALUE_CLASS_NAME:
		case CENSUS_VALUE_CAST_STRING: return CENSUS_TYPE_STRING;
		case CENSUS_VALUE_ARRAY:
		case CENSUS_VALUE_CAST_ARRAY: return CENSUS_TYPE_ARRAY;
		case CENSUS_VALUE_CLOSURE:
		case CENSUS_VALUE_NEW:
		case CENSUS_VALUE_CAST_OBJECT: return CENSUS_TYPE_OBJECT;
		default: return CENSUS_TYPE_UNKNOWN;
	}
}

static census_value_type census_type_for_expression(zend_ast *ast, const census_scope *scope)
{
	if (!ast) {
		/* An append has no key expression. */
		return CENSUS_TYPE_UNKNOWN;
	}
	if (ast->kind == ZEND_AST_PRINT) {
		return CENSUS_TYPE_INT;
	}
	return census_type_for_value(census_argument_value(ast, scope));
}

static const zend_string *census_variable_name(const zend_ast *operand)
{
	return operand && operand->kind == ZEND_AST_VAR ? census_ast_string(operand->child[0]) : NULL;
}

static void census_scan_increment(zend_ast *ast, const zend_ast *previous, const census_scope *scope,
		census_source_facts *facts)
{
	const unsigned int operation = ast->kind == ZEND_AST_PRE_INC || ast->kind == ZEND_AST_POST_INC
		? CENSUS_INCREMENT : CENSUS_DECREMENT;
	census_value_type type = CENSUS_TYPE_UNKNOWN;
	unsigned int trait = CENSUS_INCREMENT_NO_TRAIT;
	const zend_string *current = census_variable_name(ast->child[0]);
	if (current && previous && previous->kind == ZEND_AST_ASSIGN) {
		const zend_string *assigned = census_variable_name(previous->child[0]);
		if (assigned && zend_string_equals(current, assigned)) {
			zend_ast *value = previous->child[1];
			type = census_type_for_expression(value, scope);
			const zend_string *literal = census_ast_string(value);
			if (literal) {
				trait = is_numeric_string(ZSTR_VAL(literal), ZSTR_LEN(literal), NULL, NULL, false)
					? CENSUS_INCREMENT_NUMERIC_STRING : CENSUS_INCREMENT_NONNUMERIC_STRING;
			}
		}
	}
	facts->increments[operation][type][trait]++;
}

static bool census_call_arguments(census_call_argument *arguments, zend_ast **operands, uint32_t *argument_count,
		zend_ast_list *args, census_call_parameters parameters, const census_scope *scope)
{
	const uint32_t fixed_count = parameters.count;
	if (fixed_count > CENSUS_MAX_CALL_ARGUMENTS || parameters.required > fixed_count
			|| args->children > CENSUS_MAX_CALL_ARGUMENTS
			|| (fixed_count && !parameters.runtime && !parameters.catalogue)) {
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
				const char *catalogued = parameters.catalogue ? parameters.catalogue[parameter].name : NULL;
				if (parameters.runtime ? zend_string_equals(name, parameters.runtime[parameter].name)
						: zend_string_equals_cstr(name, catalogued, strlen(catalogued))) {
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
			if (!parameters.variadic || !parameters.runtime) {
				return false;
			}
			*argument_count = parameter + 1;
		}
		if (arguments[parameter].form != CENSUS_ARG_OMITTED) {
			return false;
		}
		arguments[parameter].form = form;
		arguments[parameter].value = census_argument_value(argument, scope);
		operands[parameter] = argument;
	}
	for (uint32_t i = 0; i < parameters.required; i++) {
		if (arguments[i].form == CENSUS_ARG_OMITTED) {
			return false;
		}
	}
	return true;
}

static const zend_internal_function *census_resolve_function(zend_ast *callee, const census_scope *scope,
		census_source_facts *facts)
{
	bool has_global_fallback;
	zend_string *name = census_resolve_name(callee, scope, ZEND_SYMBOL_FUNCTION, &has_global_fallback);
	if (!name) {
		if (facts) {
			facts->unresolved_calls++;
		}
		return NULL;
	}
	const zend_internal_function *signature = php_cli_census_signature(ZSTR_VAL(name), ZSTR_LEN(name));
	zend_string_release(name);
	if (facts && !signature && has_global_fallback) {
		zend_string *original = zend_ast_get_str(callee);
		if (php_cli_census_signature(ZSTR_VAL(original), ZSTR_LEN(original))) {
			/* An unqualified call in a namespace may prefer a project declaration. */
			facts->unresolved_calls++;
		}
	}
	return signature;
}

static bool census_version_constant(zend_ast *ast, const census_scope *scope, const char *constant, size_t length)
{
	if (!ast || ast->kind != ZEND_AST_CONST) {
		return false;
	}
	zend_string *name = census_resolve_name(ast->child[0], scope, ZEND_SYMBOL_CONST, NULL);
	if (!name) {
		return false;
	}
	const bool matches = zend_string_equals_cstr(name, constant, length);
	zend_string_release(name);
	return matches;
}

static bool census_version_comparison(zend_ast *ast, const census_scope *scope)
{
	if (ast->kind == ZEND_AST_BINARY_OP) {
		switch (ast->attr) {
			case ZEND_IS_IDENTICAL:
			case ZEND_IS_NOT_IDENTICAL:
			case ZEND_IS_EQUAL:
			case ZEND_IS_NOT_EQUAL:
			case ZEND_IS_SMALLER:
			case ZEND_IS_SMALLER_OR_EQUAL:
				break;
			default:
				return false;
		}
	} else if (ast->kind != ZEND_AST_GREATER && ast->kind != ZEND_AST_GREATER_EQUAL) {
		return false;
	}
	for (size_t i = 0; i < 2; i++) {
		zend_ast *constant = ast->child[i];
		zend_ast *operand = ast->child[1 - i];
		if (operand->kind != ZEND_AST_ZVAL) {
			continue;
		}
		const uint8_t type = Z_TYPE_P(zend_ast_get_zval(operand));
		if ((type == IS_LONG && census_version_constant(constant, scope, ZEND_STRL("PHP_VERSION_ID")))
				|| (type == IS_STRING && census_version_constant(constant, scope, ZEND_STRL("PHP_VERSION")))) {
			return true;
		}
	}
	return false;
}

static bool census_version_operator(const zend_string *operation)
{
	static const char *const operators[] = {
		"<", "<=", ">", ">=", "=", "==", "!=", "<>", "lt", "le", "gt", "ge", "eq", "ne",
	};
	if (operation) {
		for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); i++) {
			if (zend_string_equals_cstr(operation, operators[i], strlen(operators[i]))) {
				return true;
			}
		}
	}
	return false;
}

static zend_ast *census_reflector_assignment(const zend_ast *assignment, const zend_string *name,
		const census_scope *scope)
{
	if (!name || !assignment || assignment->kind != ZEND_AST_ASSIGN) {
		return NULL;
	}
	const zend_string *assigned = census_variable_name(assignment->child[0]);
	zend_ast *value = assignment->child[1];
	if (!assigned || !zend_string_equals(assigned, name) || !value || value->kind != ZEND_AST_NEW) {
		return NULL;
	}
	const zend_class_entry *ce = census_resolve_class(value->child[0], scope);
	return ce && (zend_string_equals_literal(ce->name, "ReflectionClass")
			|| zend_string_equals_literal(ce->name, "ReflectionProperty")) ? value : NULL;
}

static void census_member_guard(census_guard_frame *frame, zend_ast *condition, const zend_ast *previous,
		const census_scope *scope)
{
	const zend_string *method = census_ast_string(condition->child[1]);
	if (!method || !zend_string_equals_literal_ci(method, "hasConstant") || condition->child[2]->kind != ZEND_AST_ARG_LIST) {
		return;
	}
	const zend_string *name = census_variable_name(condition->child[0]);
	zend_ast *constructor = census_reflector_assignment(previous, name, scope);
	if (!constructor) {
		return;
	}
	const zend_class_entry *ce = census_resolve_class(constructor->child[0], scope);
	if (!ce || !zend_string_equals_literal(ce->name, "ReflectionClass")) {
		return;
	}
	zend_ast_list *args = zend_ast_get_list(condition->child[2]);
	if (args->children != 1 || !args->child[0]) {
		return;
	}
	zend_ast *argument = args->child[0];
	if (argument->kind == ZEND_AST_NAMED_ARG) {
		if (!zend_string_equals_literal(zend_ast_get_str(argument->child[0]), "name")) {
			return;
		}
		argument = argument->child[1];
	}
	const zend_string *target = census_ast_string(argument);
	if (target && ZSTR_LEN(target)) {
		frame->kind = CENSUS_GUARD_MEMBER_EXISTS;
		frame->target = target;
		frame->reflector = name;
		frame->reflector_constructor = constructor;
	}
}

static census_guard_frame census_guard_for_condition(zend_ast *condition, const census_scope *scope,
		const zend_ast *previous)
{
	census_guard_frame frame = {.positive = true};
	if (!condition) {
		return frame;
	}
	if (condition->kind == ZEND_AST_UNARY_OP && condition->attr == ZEND_BOOL_NOT) {
		frame.positive = false;
		condition = condition->child[0];
	}
	if (census_version_comparison(condition, scope)) {
		frame.kind = CENSUS_GUARD_PHP_VERSION;
		return frame;
	}
	if (condition->kind == ZEND_AST_METHOD_CALL) {
		census_member_guard(&frame, condition, previous, scope);
		return frame;
	}
	if (condition->kind != ZEND_AST_CALL || condition->child[1]->kind != ZEND_AST_ARG_LIST) {
		return frame;
	}
	const zend_internal_function *signature = census_resolve_function(condition->child[0], scope, NULL);
	if (!signature) {
		return frame;
	}
	const zend_string *name = signature->function_name;
	const bool version_compare = zend_string_equals_literal(name, "version_compare");
	census_guard kind;
	if (version_compare) {
		kind = CENSUS_GUARD_PHP_VERSION;
	} else if (zend_string_equals_literal(name, "function_exists")) {
		kind = CENSUS_GUARD_FUNCTION_EXISTS;
	} else if (zend_string_equals_literal(name, "extension_loaded")) {
		kind = CENSUS_GUARD_EXTENSION_LOADED;
	} else if (zend_string_equals_literal(name, "class_exists")) {
		kind = CENSUS_GUARD_CLASS_EXISTS;
	} else {
		return frame;
	}
	census_call_argument arguments[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	zend_ast *operands[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	uint32_t count;
	if (!census_call_arguments(arguments, operands, &count, zend_ast_get_list(condition->child[1]),
			php_cli_census_runtime_parameters(signature), scope)) {
		return frame;
	}
	if (version_compare) {
		const zend_string *operation = census_ast_string(operands[2]);
		if (census_version_operator(operation)
				&& ((census_version_constant(operands[0], scope, ZEND_STRL("PHP_VERSION")) && census_ast_string(operands[1]))
				|| (census_version_constant(operands[1], scope, ZEND_STRL("PHP_VERSION")) && census_ast_string(operands[0])))) {
			frame.kind = kind;
		}
		return frame;
	}
	frame.target = census_ast_string(operands[0]);
	if (!frame.target && kind == CENSUS_GUARD_CLASS_EXISTS && operands[0]->kind == ZEND_AST_CLASS_NAME) {
		const zend_class_entry *ce = census_resolve_class(operands[0]->child[0], scope);
		frame.target = ce ? ce->name : NULL;
	}
	if (frame.target && ZSTR_LEN(frame.target)) {
		frame.kind = kind;
	}
	return frame;
}

static census_guard census_call_guard(const census_guard_frame *frame, const zend_class_entry *receiver,
		const zend_internal_function *signature)
{
	for (; frame; frame = frame->outer) {
		if (frame->kind == CENSUS_GUARD_PHP_VERSION) {
			return frame->kind;
		}
		const char *candidate = NULL;
		if (frame->kind == CENSUS_GUARD_FUNCTION_EXISTS && !receiver) {
			candidate = ZSTR_VAL(signature->function_name);
		} else if (frame->kind == CENSUS_GUARD_CLASS_EXISTS && receiver) {
			candidate = ZSTR_VAL(receiver->name);
		} else if (frame->kind == CENSUS_GUARD_EXTENSION_LOADED && signature->module) {
			candidate = signature->module->name;
		}
		if (candidate) {
			const char *target = ZSTR_VAL(frame->target);
			const size_t leading_slash = frame->kind != CENSUS_GUARD_EXTENSION_LOADED && target[0] == '\\';
			if (zend_binary_strcasecmp(target + leading_slash, ZSTR_LEN(frame->target) - leading_slash,
					candidate, strlen(candidate)) == 0) {
				return frame->positive ? frame->kind : CENSUS_GUARD_NONE;
			}
		}
	}
	return CENSUS_GUARD_NONE;
}

static void census_record_stream_wrapper(census_source_facts *facts, const zend_string *path, census_symbol_use use)
{
	zend_string *wrapper = path ? php_cli_census_stream_wrapper(path) : NULL;
	if (wrapper) {
		census_record_symbol(facts, CENSUS_SYMBOL_STREAM_WRAPPER, wrapper, use);
		zend_string_release(wrapper);
	}
}

static void census_record_stream_call(census_source_facts *facts, const zend_internal_function *signature,
		zend_ast *const *operands, census_call_argument *arguments)
{
	const int position = php_cli_census_filter_parameter(signature);
	if (position >= 0) {
		const zend_string *name = census_ast_string(operands[position]);
		const census_filter filter = name ? php_cli_census_stream_filter(name) : CENSUS_FILTER_NONE;
		if (filter != CENSUS_FILTER_NONE) {
			arguments[position].filter = filter;
			const char *registered = php_cli_census_filter_name(filter);
			zend_string *symbol = zend_string_init(registered, strlen(registered), false);
			census_record_symbol(facts, CENSUS_SYMBOL_STREAM_FILTER, symbol, CENSUS_SYMBOL_APPLIED);
			zend_string_release(symbol);
		}
		return;
	}
	const zend_string *first = census_ast_string(operands[0]);
	const zend_string *second = census_ast_string(operands[1]);
	if (!first && !second) {
		return;
	}
	const zend_string *name = signature->function_name;
	if (zend_string_equals_literal(name, "fopen")) {
		int flags;
		if (!second || php_stream_parse_fopen_modes(ZSTR_VAL(second), &flags) == FAILURE) {
			census_record_stream_wrapper(facts, first, CENSUS_SYMBOL_REFERENCE);
			return;
		}
		if ((flags & O_ACCMODE) != O_WRONLY) {
			census_record_stream_wrapper(facts, first, CENSUS_SYMBOL_READ);
		}
		if ((flags & O_ACCMODE) != O_RDONLY) {
			census_record_stream_wrapper(facts, first, CENSUS_SYMBOL_WRITE);
		}
		return;
	}

	/* Positions are the public signature's path operands after named-argument mapping. */
	static const struct {
		const char *function;
		census_symbol_use first;
		bool writes_second;
	} paths[] = {
		{"copy", CENSUS_SYMBOL_READ, true},
		{"rename", CENSUS_SYMBOL_WRITE, true},
		{"file", .first = CENSUS_SYMBOL_READ},
		{"file_get_contents", .first = CENSUS_SYMBOL_READ},
		{"readfile", .first = CENSUS_SYMBOL_READ},
		{"file_exists", .first = CENSUS_SYMBOL_READ},
		{"is_file", .first = CENSUS_SYMBOL_READ},
		{"is_dir", .first = CENSUS_SYMBOL_READ},
		{"stat", .first = CENSUS_SYMBOL_READ},
		{"lstat", .first = CENSUS_SYMBOL_READ},
		{"opendir", .first = CENSUS_SYMBOL_READ},
		{"scandir", .first = CENSUS_SYMBOL_READ},
		{"stream_is_local", .first = CENSUS_SYMBOL_REFERENCE},
		{"file_put_contents", .first = CENSUS_SYMBOL_WRITE},
		{"unlink", .first = CENSUS_SYMBOL_WRITE},
		{"mkdir", .first = CENSUS_SYMBOL_WRITE},
		{"rmdir", .first = CENSUS_SYMBOL_WRITE},
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (zend_string_equals_cstr(name, paths[i].function, strlen(paths[i].function))) {
			census_record_stream_wrapper(facts, first, paths[i].first);
			if (paths[i].writes_second) {
				census_record_stream_wrapper(facts, second, CENSUS_SYMBOL_WRITE);
			}
			return;
		}
	}
}

static void census_record_class_alias(census_source_facts *facts, zend_ast *operand)
{
	if (!operand) {
		return;
	}
	const zend_string *alias = census_ast_string(operand);
	if (!alias) {
		alias = php_cli_census_namespace_suffix(operand);
	}
	if (alias && zend_is_valid_class_name(alias)) {
		const char *separator = strrchr(ZSTR_VAL(alias), '\\');
		const char *name = separator ? separator + 1 : ZSTR_VAL(alias);
		php_cli_census_record_keyword(facts, CENSUS_KEYWORD_CONTEXT_CLASS_ALIAS,
			name, ZSTR_LEN(alias) - (name - ZSTR_VAL(alias)));
	}
}

enum {
	CENSUS_CALLBACK_MAX_DEPTH = 48,
	CENSUS_CALLBACK_MAX_NODES = 512,
	CENSUS_CALLBACK_FILE_NODES = 4096,
};

typedef struct {
	const HashTable *functions;
	const census_scope *scope;
	size_t *file_nodes_left;
	size_t nodes_left;
	uint8_t return_types;
	bool follow_calls;
	bool incomplete;
	bool direct_output;
	bool transitive_output;
	bool unknown_effects;
	bool may_exit;
	bool has_goto;
} census_callback_walk;

static const zend_ast_decl *census_local_function(const HashTable *functions, const zend_string *name)
{
	const char *text = ZSTR_VAL(name);
	size_t length = ZSTR_LEN(name);
	if (length && *text == '\\') {
		text++;
		length--;
	}
	return length && length <= CENSUS_MAX_INDEXED_NAME_BYTES
		? zend_hash_str_find_ptr_lc(functions, text, length) : NULL;
}

static zend_string *census_callback_call_name(zend_ast *callee, const census_scope *scope)
{
	if (scope) {
		return census_resolve_name(callee, scope, ZEND_SYMBOL_FUNCTION, NULL);
	}
	zend_string *name = census_ast_string(callee);
	return name && callee->attr == ZEND_NAME_FQ ? zend_string_copy(name) : NULL;
}

static census_callback_effect census_callback_body(const zend_ast_decl *decl, const census_scope *scope,
	const HashTable *functions, size_t *file_nodes_left, bool follow_calls);

static void census_callback_call(zend_ast *ast, census_callback_walk *walk)
{
	walk->may_exit = true;
	if (ast->child[1]->kind == ZEND_AST_CALLABLE_CONVERT) {
		walk->unknown_effects = true;
		return;
	}
	zend_string *name = census_callback_call_name(ast->child[0], walk->scope);
	if (!name) {
		walk->unknown_effects = true;
		return;
	}
	const zend_ast_decl *target = census_local_function(walk->functions, name);
	if (target && walk->follow_calls && !(target->flags & ZEND_ACC_GENERATOR)) {
		census_callback_effect nested = census_callback_body(target, NULL, walk->functions, walk->file_nodes_left, false);
		walk->transitive_output |= nested.direct_output == CENSUS_EVIDENCE_YES;
		walk->unknown_effects |= nested.direct_output != CENSUS_EVIDENCE_NO
			|| nested.transitive_output != CENSUS_EVIDENCE_NO;
	} else {
		const zend_internal_function *fn = !target ? php_cli_census_signature(ZSTR_VAL(name), ZSTR_LEN(name)) : NULL;
		walk->transitive_output |= fn && (zend_string_equals_literal(fn->function_name, "printf")
			|| zend_string_equals_literal(fn->function_name, "vprintf")
			|| zend_string_equals_literal(fn->function_name, "var_dump")
			|| zend_string_equals_literal(fn->function_name, "readfile"));
		walk->unknown_effects = true;
	}
	zend_string_release(name);
}

static void census_callback_ast(zend_ast *ast, census_callback_walk *walk, unsigned int depth)
{
	if (!ast || walk->incomplete) {
		return;
	}
	if (depth > CENSUS_CALLBACK_MAX_DEPTH || !walk->nodes_left || !*walk->file_nodes_left) {
		walk->incomplete = true;
		return;
	}
	walk->nodes_left--;
	(*walk->file_nodes_left)--;
	if (zend_ast_is_decl(ast)) {
		/* The nested body belongs to a different execution scope. */
		walk->unknown_effects |= ast->kind == ZEND_AST_CLASS;
		walk->may_exit |= ast->kind == ZEND_AST_CLASS;
		return;
	}
	switch (ast->kind) {
		case ZEND_AST_RETURN: {
			const census_value_type type = ast->child[0] ? census_type_for_expression(ast->child[0], walk->scope)
				: CENSUS_TYPE_NULL;
			walk->return_types |= (uint8_t) (1u << type);
			walk->may_exit = true;
			break;
		}
		case ZEND_AST_GOTO:
			walk->has_goto = true;
			ZEND_FALLTHROUGH;
		case ZEND_AST_THROW:
			walk->may_exit = true;
			break;
		case ZEND_AST_ECHO:
		case ZEND_AST_PRINT: {
			const census_value_type type = census_type_for_expression(ast->child[0], walk->scope);
			walk->direct_output = true;
			if (type < CENSUS_TYPE_NULL || type > CENSUS_TYPE_STRING) {
				walk->unknown_effects = true;
				walk->may_exit = true;
			}
			break;
		}
		case ZEND_AST_CALL:
			census_callback_call(ast, walk);
			break;
		case ZEND_AST_STMT_LIST:
		case ZEND_AST_ARG_LIST:
		case ZEND_AST_ZVAL:
		case ZEND_AST_CONST:
		case ZEND_AST_VAR:
		case ZEND_AST_IF:
		case ZEND_AST_IF_ELEM:
			break;
		default:
			walk->unknown_effects = true;
			walk->may_exit = true;
			break;
	}
	if (zend_ast_is_list(ast)) {
		zend_ast_list *list = zend_ast_get_list(ast);
		for (uint32_t i = 0; i < list->children && !walk->incomplete; i++) {
			census_callback_ast(list->child[i], walk, depth + 1);
		}
	} else if (!zend_ast_is_special(ast)) {
		const uint32_t count = zend_ast_get_num_children(ast);
		for (uint32_t i = 0; i < count && !walk->incomplete; i++) {
			census_callback_ast(ast->child[i], walk, depth + 1);
		}
	}
}

static census_callback_effect census_callback_body(const zend_ast_decl *decl, const census_scope *scope,
		const HashTable *functions, size_t *file_nodes_left, bool follow_calls)
{
	_Static_assert(CENSUS_TYPE_COUNT <= 8, "Callback return types must fit in their mask");
	census_callback_walk walk = {
		.functions = functions, .scope = scope, .file_nodes_left = file_nodes_left,
		.nodes_left = CENSUS_CALLBACK_MAX_NODES, .follow_calls = follow_calls,
	};
	zend_ast *body = decl->child[2];
	census_callback_ast(body, &walk, 0);
	census_evidence fallthrough = CENSUS_EVIDENCE_UNKNOWN;
	if (decl->kind == ZEND_AST_ARROW_FUNC) {
		walk.return_types = (uint8_t) (1u << census_type_for_expression(body, scope));
		fallthrough = CENSUS_EVIDENCE_NO;
	} else if (!walk.incomplete && !walk.has_goto && body && body->kind == ZEND_AST_STMT_LIST) {
		zend_ast_list *list = zend_ast_get_list(body);
		for (uint32_t i = 0; i < list->children; i++) {
			const zend_ast *statement = list->child[i];
			if (statement && (statement->kind == ZEND_AST_RETURN || statement->kind == ZEND_AST_THROW)) {
				fallthrough = CENSUS_EVIDENCE_NO;
				break;
			}
		}
		if (!walk.may_exit) {
			fallthrough = CENSUS_EVIDENCE_YES;
			walk.return_types |= (uint8_t) (1u << CENSUS_TYPE_NULL);
		}
	}
	if (walk.incomplete || !walk.return_types) {
		walk.return_types |= (uint8_t) (1u << CENSUS_TYPE_UNKNOWN);
	}
	return (census_callback_effect) {
		.return_types = walk.return_types,
		.direct_output = walk.direct_output ? CENSUS_EVIDENCE_YES
			: walk.incomplete ? CENSUS_EVIDENCE_UNKNOWN : CENSUS_EVIDENCE_NO,
		.transitive_output = walk.transitive_output ? CENSUS_EVIDENCE_YES
			: walk.unknown_effects || walk.incomplete ? CENSUS_EVIDENCE_UNKNOWN : CENSUS_EVIDENCE_NO,
		.fallthrough = fallthrough,
	};
}

static census_callback_effect census_bound_callback(zend_ast *operand, const census_scope *scope,
		size_t *nodes_left, census_call_argument *argument)
{
	if (!operand) {
		return (census_callback_effect) {0};
	}
	const HashTable *functions = &scope->file_names->functions;
	const zend_ast_decl *decl = NULL;
	const census_scope *body_scope = NULL;
	if (operand->kind == ZEND_AST_CLOSURE || operand->kind == ZEND_AST_ARROW_FUNC) {
		decl = (const zend_ast_decl *) operand;
		body_scope = scope;
	} else if (operand->kind == ZEND_AST_CALL && operand->child[1]->kind == ZEND_AST_CALLABLE_CONVERT) {
		zend_string *name = census_callback_call_name(operand->child[0], scope);
		if (name) {
			decl = census_local_function(functions, name);
			zend_string_release(name);
		}
		if (decl) {
			argument->value = CENSUS_VALUE_CLOSURE;
		}
	} else {
		const zend_string *name = census_ast_string(operand);
		if (name) {
			decl = census_local_function(functions, name);
		}
	}
	return decl && !(decl->flags & ZEND_ACC_GENERATOR)
		? census_callback_body(decl, body_scope, functions, nodes_left, true) : (census_callback_effect) {0};
}

static uint8_t census_call_result(const zend_ast *args, zend_ast_kind parent)
{
	if (args->kind == ZEND_AST_CALLABLE_CONVERT) {
		return CENSUS_RESULT_FIRST_CLASS_CALLABLE;
	}
	switch (parent) {
		case ZEND_AST_STMT_LIST: return CENSUS_RESULT_IGNORED;
		case ZEND_AST_ASSIGN: return CENSUS_RESULT_ASSIGNED;
		case ZEND_AST_RETURN: return CENSUS_RESULT_RETURNED;
		default: return CENSUS_RESULT_UNKNOWN;
	}
}

static void census_record_call_shape(census_source_facts *facts, const zend_string *name, uint8_t result_use,
		census_guard guard, uint8_t flags, const census_call_relation *relation,
		const census_call_argument *arguments, uint32_t count)
{
	/* A key contains the public name, fixed flags, optional effects, and argument categories. */
	const size_t offset = ZSTR_LEN(name) + 1;
	const size_t effect_bytes = relation ? sizeof(*relation) : 0;
	const size_t argument_offset = offset + CENSUS_CALL_HEADER_BYTES + effect_bytes;
	zend_string *key = zend_string_alloc(argument_offset + count * sizeof(*arguments), false);
	memcpy(ZSTR_VAL(key), ZSTR_VAL(name), offset);
	ZSTR_VAL(key)[offset] = result_use;
	ZSTR_VAL(key)[offset + 1] = guard;
	ZSTR_VAL(key)[offset + 2] = flags;
	if (relation) {
		memcpy(ZSTR_VAL(key) + offset + CENSUS_CALL_HEADER_BYTES, relation, effect_bytes);
	}
	if (count) {
		memcpy(ZSTR_VAL(key) + argument_offset, arguments, count * sizeof(*arguments));
	}
	ZSTR_VAL(key)[ZSTR_LEN(key)] = '\0';
	if (!census_add_call(facts, key, 1)) {
		facts->unresolved_calls++;
	}
	zend_string_release(key);
}

static void census_record_catalogue_callable(zend_ast *operand, const census_scope *scope, census_source_facts *facts);
static bool census_reflection_effect(const zend_class_entry *receiver, const zend_internal_function *method,
	zend_ast *constructor, zend_ast *const *operands, const census_scope *scope, size_t *members_left,
	census_reflection_member *member);

static void census_record_call(const zend_class_entry *receiver, const zend_internal_function *signature,
		zend_ast *args, const zend_ast *call, zend_ast_kind parent, const census_scope *scope,
	const census_flow *flow, zend_ast *reflector, census_source_facts *facts)
{
	php_cli_census_extension_module(&facts->referenced_extensions, signature->module);
	if (receiver) {
		php_cli_census_extension_module(&facts->referenced_extensions, receiver->info.internal.module);
	}
	const uint8_t result_use = census_call_result(args, parent);
	census_guard guard = CENSUS_GUARD_NONE;
	census_call_relation relation = {0};
	uint8_t flags = 0;
	uint32_t count = 0;
	census_call_argument arguments[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	if (result_use != CENSUS_RESULT_FIRST_CLASS_CALLABLE) {
		zend_ast *operands[CENSUS_MAX_CALL_ARGUMENTS] = {0};
		if (!census_call_arguments(arguments, operands, &count, zend_ast_get_list(args),
				php_cli_census_runtime_parameters(signature), scope)) {
			facts->unresolved_calls++;
			return;
		}
		if (!receiver && count == 2 && zend_string_equals_literal(signature->function_name, "array_key_exists")) {
			const census_value_type key = census_type_for_value(arguments[0].value);
			const census_value_type container = census_type_for_value(arguments[1].value);
			facts->array_offsets[CENSUS_OFFSET_KEY_EXISTS][container][key]++;
		}
		if (!receiver) {
			census_record_stream_call(facts, signature, operands, arguments);
			if (zend_string_equals_literal(signature->function_name, "class_alias")) {
				census_record_class_alias(facts, operands[1]);
			} else if (zend_string_equals_literal(signature->function_name, "define")) {
				census_record_declaration(facts, census_ast_string(operands[0]), CENSUS_DECLARATION_DEFINE,
					scope, flow, call == flow->statement);
			} else if (zend_string_equals_literal(signature->function_name, "extension_loaded")) {
				const zend_string *extension = census_ast_string(operands[0]);
				if (extension) {
					php_cli_census_extension_add(&facts->referenced_extensions, ZSTR_VAL(extension), ZSTR_LEN(extension));
				}
			} else if (zend_string_equals_literal(signature->function_name, "ob_start")) {
				relation.callback = census_bound_callback(operands[0], scope, flow->callback_nodes_left, &arguments[0]);
				if (relation.callback.return_types) {
					flags = CENSUS_CALL_CALLBACK;
				}
			} else if (zend_string_equals_literal(signature->function_name, "unserialize")) {
				arguments[0].serialized = php_cli_census_serialized_payload(census_ast_string(operands[0]));
			} else if (zend_string_equals_literal(signature->function_name, "is_callable")
					|| zend_string_equals_literal(signature->function_name, "call_user_func")
					|| zend_string_equals_literal(signature->function_name, "call_user_func_array")) {
				census_record_catalogue_callable(operands[0], scope, facts);
			}
		} else if ((call->kind == ZEND_AST_METHOD_CALL || call->kind == ZEND_AST_NULLSAFE_METHOD_CALL)
				&& census_reflection_effect(receiver, signature, reflector, operands, scope,
					flow->reflection_members_left, &relation.reflection)) {
			flags = CENSUS_CALL_REFLECTION;
		}
		guard = census_call_guard(flow->guard, receiver, signature);
		if (flags == CENSUS_CALL_REFLECTION && zend_string_equals_literal(receiver->name, "ReflectionClass")
				&& !zend_string_equals_literal(signature->function_name, "hasConstant")) {
			const zend_string *name = census_ast_string(operands[0]);
			for (const census_guard_frame *frame = flow->guard; frame && name; frame = frame->outer) {
				if (frame->kind == CENSUS_GUARD_MEMBER_EXISTS && frame->positive && frame->reflector_constructor == reflector
						&& frame->guarded_statement == flow->statement && zend_string_equals(name, frame->target)) {
					guard = CENSUS_GUARD_MEMBER_EXISTS;
					break;
				}
			}
		}
	}

	zend_string *name = receiver ? php_cli_census_member_name(receiver, signature->function_name)
		: zend_string_copy(signature->function_name);
	census_record_call_shape(facts, name, result_use, guard, flags, flags ? &relation : NULL, arguments, count);
	zend_string_release(name);
}

static bool census_concrete_class(const zend_class_entry *ce)
{
	return ce && !(ce->ce_flags & (ZEND_ACC_INTERFACE | ZEND_ACC_TRAIT | ZEND_ACC_ENUM
		| ZEND_ACC_EXPLICIT_ABSTRACT_CLASS | ZEND_ACC_IMPLICIT_ABSTRACT_CLASS))
		&& (!ce->constructor || (ce->constructor->common.fn_flags & ZEND_ACC_PUBLIC));
}

static void census_scan_new(zend_ast *ast, zend_ast_kind parent, const census_scope *scope,
		const census_flow *flow, census_source_facts *facts)
{
	const zend_class_entry *ce = census_resolve_class(ast->child[0], scope);
	if (!census_concrete_class(ce)) {
		return;
	}
	census_record_class(facts, ce, CENSUS_SYMBOL_INSTANTIATE);
	const zend_internal_function *ctor = php_cli_census_method(ce, ZEND_STRL("__construct"));
	if (ctor) {
		census_record_call(ce, ctor, ast->child[1], ast, parent, scope, flow, NULL, facts);
	}
}

static const zend_class_entry *census_member_receiver(zend_ast *target, bool is_static, const census_scope *scope)
{
	if (is_static) {
		return census_resolve_class(target, scope);
	}
	if (target->kind == ZEND_AST_NEW) {
		const zend_class_entry *ce = census_resolve_class(target->child[0], scope);
		return census_concrete_class(ce) ? ce : NULL;
	}
	return NULL;
}

static zend_string *census_catalogue_class_name(zend_ast *operand, const census_scope *scope)
{
	zend_string *name = census_resolve_name(operand, scope, ZEND_SYMBOL_CLASS, NULL);
	if (!name || !zend_hash_num_elements(&scope->file_names->classes)) {
		return name;
	}
	zend_string *key = zend_string_tolower(name);
	const bool project_class = zend_hash_exists(&scope->file_names->classes, key);
	zend_string_release(key);
	if (project_class) {
		zend_string_release(name);
		return NULL;
	}
	return name;
}

static const char *census_pdo_driver(zend_ast *arguments)
{
	if (!arguments || arguments->kind != ZEND_AST_ARG_LIST) {
		return NULL;
	}
	zend_ast_list *args = zend_ast_get_list(arguments);
	const zend_string *dsn = NULL;
	for (uint32_t i = 0; i < args->children; i++) {
		zend_ast *argument = args->child[i];
		if (!argument || argument->kind == ZEND_AST_UNPACK) {
			return NULL;
		}
		if (argument->kind == ZEND_AST_NAMED_ARG) {
			if (zend_string_equals_literal(zend_ast_get_str(argument->child[0]), "dsn")) {
				dsn = census_ast_string(argument->child[1]);
			}
		} else if (i == 0) {
			dsn = census_ast_string(argument);
		}
	}
	if (!dsn) {
		return NULL;
	}
	const char *separator = memchr(ZSTR_VAL(dsn), ':', ZSTR_LEN(dsn));
	static const char *const drivers[] = {"dblib", "firebird", "mysql", "odbc", "pgsql", "sqlite"};
	if (separator) {
		const size_t length = separator - ZSTR_VAL(dsn);
		for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++) {
			const char *driver = drivers[i];
			if (length == strlen(driver) && memcmp(ZSTR_VAL(dsn), driver, length) == 0) {
				return driver;
			}
		}
	}
	return NULL;
}

static const census_catalogue_method *census_catalogue_instance_method(zend_ast *receiver, const zend_string *method,
		const census_scope *scope)
{
	if (!method || !receiver || receiver->kind != ZEND_AST_NEW) {
		return NULL;
	}
	zend_string *name = census_catalogue_class_name(receiver->child[0], scope);
	if (!name) {
		return NULL;
	}
	const census_catalogue_method *member = php_cli_census_catalogue_method(ZSTR_VAL(name), ZSTR_LEN(name),
		ZSTR_VAL(method), ZSTR_LEN(method));
	if (member && member->driver && zend_string_equals_literal_ci(name, "PDO")) {
		const char *driver = census_pdo_driver(receiver->child[1]);
		if (driver && strcmp(driver, member->driver) != 0) {
			member = NULL;
		}
	}
	zend_string_release(name);
	return member;
}

static void census_record_catalogue_callable(zend_ast *operand, const census_scope *scope, census_source_facts *facts)
{
	if (!operand || operand->kind != ZEND_AST_ARRAY) {
		return;
	}
	zend_ast_list *items = zend_ast_get_list(operand);
	if (items->children != 2) {
		return;
	}
	for (uint32_t i = 0; i < 2; i++) {
		const zend_ast *item = items->child[i];
		if (!item || item->kind != ZEND_AST_ARRAY_ELEM || item->attr || item->child[1]) {
			return;
		}
	}
	const census_catalogue_method *method = census_catalogue_instance_method(items->child[0]->child[0],
		census_ast_string(items->child[1]->child[0]), scope);
	if (method) {
		zend_string *name = zend_string_init(method->name, strlen(method->name), false);
		census_record_call_shape(facts, name, CENSUS_RESULT_STRING_CALLABLE, CENSUS_GUARD_NONE, CENSUS_CALL_CATALOGUE,
			NULL, NULL, 0);
		zend_string_release(name);
	}
}

static void census_record_catalogue_call(const census_catalogue_method *method, zend_ast *args, zend_ast_kind parent,
		const census_scope *scope, census_source_facts *facts)
{
	const uint8_t result_use = census_call_result(args, parent);
	census_call_argument arguments[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	uint32_t count = 0;
	if (result_use != CENSUS_RESULT_FIRST_CLASS_CALLABLE) {
		zend_ast *operands[CENSUS_MAX_CALL_ARGUMENTS] = {0};
		if (!census_call_arguments(arguments, operands, &count, zend_ast_get_list(args),
				php_cli_census_catalogue_parameters(method), scope)) {
			facts->unresolved_calls++;
			return;
		}
	}
	zend_string *name = zend_string_init(method->name, strlen(method->name), false);
	census_record_call_shape(facts, name, result_use, CENSUS_GUARD_NONE, CENSUS_CALL_CATALOGUE, NULL, arguments, count);
	zend_string_release(name);
}

typedef struct {
	const zend_class_entry *native;
	const zend_ast_decl *local;
} census_reflected_class;

static census_reflected_class census_reflection_class_name(const char *name, size_t length, const census_scope *scope)
{
	if (length && *name == '\\') {
		name++;
		length--;
	}
	if (!length || length > CENSUS_MAX_INDEXED_NAME_BYTES) {
		return (census_reflected_class) {0};
	}
	if (zend_hash_num_elements(&scope->file_names->classes)) {
		zend_string *key = census_import_key(name, length);
		const zval *local = zend_hash_find(&scope->file_names->classes, key);
		zend_string_release(key);
		if (local) {
			return (census_reflected_class) {.local = Z_PTR_P(local)};
		}
	}
	return (census_reflected_class) {.native = php_cli_census_class(name, length)};
}

static census_reflected_class census_reflection_class(zend_ast *expression, const census_scope *scope)
{
	if (!expression) {
		return (census_reflected_class) {0};
	}
	if (expression->kind == ZEND_AST_CLASS_NAME || expression->kind == ZEND_AST_NEW) {
		zend_string *name = census_resolve_name(expression->child[0], scope, ZEND_SYMBOL_CLASS, NULL);
		if (name) {
			census_reflected_class result = census_reflection_class_name(ZSTR_VAL(name), ZSTR_LEN(name), scope);
			zend_string_release(name);
			return result;
		}
	} else {
		const zend_string *name = census_ast_string(expression);
		if (name) {
			return census_reflection_class_name(ZSTR_VAL(name), ZSTR_LEN(name), scope);
		}
	}
	return (census_reflected_class) {0};
}

static census_object_relation census_reflection_object_relation(census_reflected_class declaring, zend_ast *object,
		const census_scope *scope)
{
	if (!object || object->kind != ZEND_AST_NEW || (!declaring.native && !declaring.local)) {
		return CENSUS_OBJECT_RELATION_UNKNOWN;
	}
	census_reflected_class candidate = census_reflection_class(object, scope);
	const uint32_t non_concrete = ZEND_ACC_TRAIT | ZEND_ACC_INTERFACE | ZEND_ACC_ENUM | ZEND_ACC_EXPLICIT_ABSTRACT_CLASS;
	if ((candidate.native && !census_concrete_class(candidate.native))
			|| (candidate.local && (candidate.local->flags & non_concrete))) {
		return CENSUS_OBJECT_RELATION_UNKNOWN;
	}
	for (unsigned int depth = 0; depth < 32 && (candidate.native || candidate.local); depth++) {
		if ((candidate.native && candidate.native == declaring.native) || (candidate.local && candidate.local == declaring.local)) {
			return depth ? CENSUS_OBJECT_RELATION_SUBCLASS : CENSUS_OBJECT_RELATION_SAME_CLASS;
		}
		if (candidate.native) {
			candidate.native = candidate.native->parent;
			if (!candidate.native) {
				return CENSUS_OBJECT_RELATION_UNRELATED;
			}
		} else {
			zend_ast *parent = candidate.local->child[0];
			if (!parent) {
				return CENSUS_OBJECT_RELATION_UNRELATED;
			}
			zend_string *name = census_ast_string(parent);
			if (!name || parent->attr != ZEND_NAME_FQ) {
				break;
			}
			candidate = census_reflection_class_name(ZSTR_VAL(name), ZSTR_LEN(name), scope);
		}
	}
	return CENSUS_OBJECT_RELATION_UNKNOWN;
}

static census_member_default census_reflection_native_default(const zend_property_info *property)
{
	if (property->offset == ZEND_VIRTUAL_PROPERTY_OFFSET) {
		return CENSUS_MEMBER_DEFAULT_UNKNOWN;
	}
	const zend_class_entry *owner = property->ce;
	const zval *value;
	if (property->flags & ZEND_ACC_STATIC) {
		if (!owner->default_static_members_table || property->offset >= owner->default_static_members_count) {
			return CENSUS_MEMBER_DEFAULT_UNKNOWN;
		}
		value = &owner->default_static_members_table[property->offset];
		ZVAL_DEINDIRECT(value);
	} else {
		const uint32_t offset = OBJ_PROP_TO_NUM(property->offset);
		if (!owner->default_properties_table || offset >= owner->default_properties_count) {
			return CENSUS_MEMBER_DEFAULT_UNKNOWN;
		}
		value = &owner->default_properties_table[offset];
	}
	if (Z_ISUNDEF_P(value)) {
		return CENSUS_MEMBER_DEFAULT_ABSENT;
	}
	return Z_TYPE_P(value) != IS_NULL || ZEND_TYPE_IS_SET(property->type)
		? CENSUS_MEMBER_DEFAULT_EXPLICIT : CENSUS_MEMBER_DEFAULT_UNKNOWN;
}

static census_member_default census_reflection_source_default(const zend_ast *type, const zend_ast *initializer,
		const zend_ast *hooks)
{
	if (initializer) {
		return CENSUS_MEMBER_DEFAULT_EXPLICIT;
	}
	if (hooks) {
		return CENSUS_MEMBER_DEFAULT_UNKNOWN;
	}
	return type ? CENSUS_MEMBER_DEFAULT_ABSENT : CENSUS_MEMBER_DEFAULT_IMPLICIT_NULL;
}

static void census_reflection_local_member(census_reflection_member *result, const zend_ast_decl *decl,
		const zend_string *name, bool property, bool object_instance, size_t *members_left)
{
	const zend_ast_list *members = (const zend_ast_list *) decl->child[2];
	if (!members || members->kind != ZEND_AST_STMT_LIST) {
		return;
	}
	bool incomplete = decl->child[0] || decl->child[1] || (property && object_instance);
	for (uint32_t i = 0; i < members->children; i++) {
		if (!*members_left) {
			return;
		}
		(*members_left)--;
		const zend_ast *member = members->child[i];
		if (!member) {
			continue;
		}
		incomplete |= member->kind == ZEND_AST_USE_TRAIT;
		if (!property && member->kind == ZEND_AST_ENUM_CASE && zend_string_equals(zend_ast_get_str(member->child[0]), name)) {
			result->member_exists = CENSUS_EVIDENCE_YES;
			return;
		}
		const zend_ast_list *names = NULL;
		bool promoted = false;
		if (property && member->kind == ZEND_AST_PROP_GROUP) {
			names = (const zend_ast_list *) member->child[1];
		} else if (!property && member->kind == ZEND_AST_CLASS_CONST_GROUP) {
			names = (const zend_ast_list *) member->child[0];
		} else if (property && member->kind == ZEND_AST_METHOD) {
			const zend_ast_decl *method = (const zend_ast_decl *) member;
			if (zend_string_equals_literal_ci(method->name, "__construct")) {
				names = (const zend_ast_list *) method->child[0];
				promoted = true;
			}
		}
		if (!names) {
			continue;
		}
		for (uint32_t j = 0; j < names->children; j++) {
			if (!*members_left) {
				return;
			}
			(*members_left)--;
			const zend_ast *item = names->child[j];
			if (promoted && !(item->attr & (ZEND_ACC_PPP_MASK | ZEND_ACC_PPP_SET_MASK | ZEND_ACC_READONLY | ZEND_ACC_FINAL))
					&& !item->child[5]) {
				continue;
			}
			if (!zend_string_equals(zend_ast_get_str(item->child[promoted ? 1 : 0]), name)) {
				continue;
			}
			result->member_exists = CENSUS_EVIDENCE_YES;
			if (property) {
				result->member_static = !promoted && (member->attr & ZEND_ACC_STATIC)
					? CENSUS_EVIDENCE_YES : CENSUS_EVIDENCE_NO;
				result->default_value = promoted
					? census_reflection_source_default(item->child[0], NULL, item->child[5])
					: census_reflection_source_default(member->child[0], item->child[1], item->child[3]);
			}
			return;
		}
	}
	if (!incomplete) {
		result->member_exists = CENSUS_EVIDENCE_NO;
	}
}

static bool census_reflection_effect(const zend_class_entry *receiver, const zend_internal_function *method,
		zend_ast *constructor, zend_ast *const *operands, const census_scope *scope, size_t *members_left,
		census_reflection_member *member)
{
	const census_reflection_kind kind = php_cli_census_reflection_method(receiver, method);
	if (kind == CENSUS_REFLECTION_NONE) {
		return false;
	}
	const bool property = kind != CENSUS_REFLECTION_CONSTANT;
	*member = (census_reflection_member) {.member_static = property ? CENSUS_EVIDENCE_UNKNOWN : CENSUS_EVIDENCE_YES};
	const zend_internal_function *ctor = php_cli_census_method(receiver, ZEND_STRL("__construct"));
	if (!ctor || !constructor || constructor->kind != ZEND_AST_NEW || constructor->child[1]->kind != ZEND_AST_ARG_LIST) {
		return true;
	}
	census_call_argument arguments[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	zend_ast *bindings[CENSUS_MAX_CALL_ARGUMENTS] = {0};
	uint32_t count;
	if (!census_call_arguments(arguments, bindings, &count, zend_ast_get_list(constructor->child[1]),
			php_cli_census_runtime_parameters(ctor), scope) || !bindings[0]) {
		return true;
	}
	const zend_string *name = census_ast_string(property ? bindings[1] : operands[0]);
	if (!name) {
		return true;
	}
	census_reflected_class reflected = census_reflection_class(bindings[0], scope);
	census_reflected_class declaring = reflected;
	const bool object_instance = bindings[0]->kind == ZEND_AST_NEW;
	if (reflected.local) {
		census_reflection_local_member(member, reflected.local, name, property, object_instance, members_left);
	} else if (reflected.native && !property) {
		member->member_exists = zend_hash_exists(&reflected.native->constants_table, name) ? CENSUS_EVIDENCE_YES : CENSUS_EVIDENCE_NO;
	} else if (reflected.native) {
		const zend_property_info *info = zend_hash_find_ptr(&reflected.native->properties_info, name);
		if (info) {
			member->member_exists = CENSUS_EVIDENCE_YES;
			member->member_static = info->flags & ZEND_ACC_STATIC ? CENSUS_EVIDENCE_YES : CENSUS_EVIDENCE_NO;
			member->default_value = census_reflection_native_default(info);
			declaring.native = info->ce;
		} else if (!object_instance) {
			member->member_exists = CENSUS_EVIDENCE_NO;
		}
	}
	if (kind == CENSUS_REFLECTION_PROPERTY_SETTER && member->member_exists == CENSUS_EVIDENCE_YES && operands[1]) {
		member->object_relation = census_reflection_object_relation(declaring, operands[0], scope);
	}
	return true;
}

static zend_ast *census_reflected_receiver(zend_ast *call, const census_scope *scope, const census_flow *flow)
{
	zend_ast *receiver = call->child[0];
	const zend_string *name = census_variable_name(receiver);
	if (!name || flow->has_goto || !flow->statement) {
		return receiver;
	}
	const zend_ast *statement = flow->statement;
	if (statement != call && (statement->kind != ZEND_AST_ASSIGN || statement->child[1] != call
			|| !census_variable_name(statement->child[0]))) {
		return receiver;
	}
	zend_ast *constructor = census_reflector_assignment(flow->previous_statement, name, scope);
	if (constructor) {
		return constructor;
	}
	for (const census_guard_frame *frame = flow->guard; frame; frame = frame->outer) {
		if (frame->kind == CENSUS_GUARD_MEMBER_EXISTS && frame->guarded_statement == statement
				&& zend_string_equals(name, frame->reflector)) {
			return frame->reflector_constructor;
		}
	}
	return receiver;
}

static void census_scan_method(zend_ast *ast, zend_ast_kind parent, const census_scope *scope,
		const census_flow *flow, census_source_facts *facts)
{
	const bool is_static = ast->kind == ZEND_AST_STATIC_CALL;
	zend_string *method = census_ast_string(ast->child[1]);
	zend_ast *receiver = is_static ? ast->child[0] : census_reflected_receiver(ast, scope, flow);
	const zend_class_entry *ce = census_member_receiver(receiver, is_static, scope);
	const zend_internal_function *signature = method && ce
		? php_cli_census_method(ce, ZSTR_VAL(method), ZSTR_LEN(method)) : NULL;
	if (signature && (!is_static || (signature->fn_flags & ZEND_ACC_STATIC))) {
		census_record_call(ce, signature, ast->child[2], ast, parent, scope, flow, receiver, facts);
		return;
	}
	const census_catalogue_method *entry = !is_static
		? census_catalogue_instance_method(ast->child[0], method, scope) : NULL;
	if (entry) {
		census_record_catalogue_call(entry, ast->child[2], parent, scope, facts);
		return;
	}
	facts->unresolved_calls++;
}

static census_symbol_use census_access_use(census_offset_operation operation)
{
	switch (operation) {
		case CENSUS_OFFSET_WRITE: return CENSUS_SYMBOL_WRITE;
		case CENSUS_OFFSET_ISSET: return CENSUS_SYMBOL_ISSET;
		case CENSUS_OFFSET_UNSET: return CENSUS_SYMBOL_UNSET;
		case CENSUS_OFFSET_REFERENCE: return CENSUS_SYMBOL_REFERENCE;
		default: return CENSUS_SYMBOL_READ;
	}
}

static void census_scan_property(zend_ast *ast, const census_scope *scope, census_source_facts *facts,
		census_offset_operation operation)
{
	const bool is_static = ast->kind == ZEND_AST_STATIC_PROP;
	zend_string *operand = census_ast_string(ast->child[1]);
	const zend_class_entry *ce = operand ? census_member_receiver(ast->child[0], is_static, scope) : NULL;
	const zend_property_info *property = ce ? php_cli_census_property(ce, operand) : NULL;
	if (property && ((property->flags & ZEND_ACC_STATIC) != 0) == is_static) {
		php_cli_census_extension_module(&facts->referenced_extensions, ce->info.internal.module);
		php_cli_census_extension_module(&facts->referenced_extensions, property->ce->info.internal.module);
		zend_string *name = php_cli_census_property_name(ce, operand);
		census_record_symbol(facts, CENSUS_SYMBOL_PROPERTY, name, census_access_use(operation));
		zend_string_release(name);
	}
}

static void census_scan_variable(zend_ast *ast, census_source_facts *facts, census_offset_operation operation)
{
	zend_string *variable = census_ast_string(ast->child[0]);
	if (variable && php_cli_census_variable(variable)) {
		zend_string *name = zend_string_concat2(ZEND_STRL("$"), ZSTR_VAL(variable), ZSTR_LEN(variable));
		census_record_symbol(facts, CENSUS_SYMBOL_VARIABLE, name, census_access_use(operation));
		zend_string_release(name);
	}
}

static void census_scan_class_constant(zend_ast *ast, const census_scope *scope, census_source_facts *facts)
{
	zend_string *constant = census_ast_string(ast->child[1]);
	if (!constant) {
		return;
	}
	zend_string *class_name = census_catalogue_class_name(ast->child[0], scope);
	if (!class_name) {
		return;
	}
	const zend_class_entry *ce = php_cli_census_class(ZSTR_VAL(class_name), ZSTR_LEN(class_name));
	if (ce && php_cli_census_class_constant(ce, constant)) {
		php_cli_census_extension_module(&facts->referenced_extensions, ce->info.internal.module);
		zend_string *name = php_cli_census_member_name(ce, constant);
		census_record_symbol(facts, CENSUS_SYMBOL_CLASS_CONSTANT, name, CENSUS_SYMBOL_READ);
		zend_string_release(name);
	} else {
		const char *entry = php_cli_census_catalogue_constant(class_name, constant);
		if (entry) {
			zend_string *name = zend_string_init(entry, strlen(entry), false);
			census_record_symbol(facts, CENSUS_SYMBOL_CLASS_CONSTANT, name, CENSUS_SYMBOL_READ);
			zend_string_release(name);
		}
	}
	zend_string_release(class_name);
}

static void census_scan_constant(zend_ast *ast, const census_scope *scope, census_source_facts *facts)
{
	zend_string *name = census_resolve_name(ast->child[0], scope, ZEND_SYMBOL_CONST, NULL);
	if (name) {
		const zend_constant *constant = php_cli_census_constant(name);
		if (constant) {
			php_cli_census_extension_constant(&facts->referenced_extensions, constant);
			census_record_symbol(facts, CENSUS_SYMBOL_CONSTANT, constant->name, CENSUS_SYMBOL_READ);
		}
		zend_string_release(name);
	}
}

static unsigned int census_class_name_state(zend_ast *operand, const census_scope *scope, census_source_facts *facts)
{
	zend_string *name = census_resolve_name(operand, scope, ZEND_SYMBOL_CLASS, NULL);
	if (!name) {
		return CENSUS_CLASS_NAME_UNRESOLVED;
	}
	const zend_class_entry *ce = php_cli_census_class(ZSTR_VAL(name), ZSTR_LEN(name));
	if (ce) {
		php_cli_census_extension_module(&facts->referenced_extensions, ce->info.internal.module);
	}
	bool known_class = ce != NULL;
	bool known_namespace = false;
	if (ZSTR_LEN(name) <= CENSUS_MAX_INDEXED_NAME_BYTES) {
		zend_string *key = zend_string_tolower(name);
		known_class |= zend_hash_exists(&scope->file_names->classes, key);
		known_namespace = zend_hash_exists(&scope->file_names->namespaces, key);
		zend_string_release(key);
	}
	zend_string_release(name);
	/* A spelling can name both a class and a namespace. The operand alone cannot distinguish intent. */
	if (known_class == known_namespace) {
		return CENSUS_CLASS_NAME_UNRESOLVED;
	}
	return known_class ? CENSUS_CLASS_NAME_KNOWN_CLASS : CENSUS_CLASS_NAME_KNOWN_NAMESPACE;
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
	const unsigned int state = operand == CENSUS_OPERAND_NAME
		? census_class_name_state(child, scope, facts) : CENSUS_CLASS_NAME_UNRESOLVED;
	facts->class_names[operand][form][import][state]++;
}

typedef struct {
	census_source_facts *facts;
	size_t tokens;
	bool limited;
	bool has_goto;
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
	parse->has_goto |= token == T_GOTO;
	php_cli_census_syntax_token(parse->facts, token, text, length);
}

static void census_scan_namespace_keywords(census_source_facts *facts, const zend_string *name)
{
	const char *component = ZSTR_VAL(name);
	const char *separator;
	while ((separator = strchr(component, '\\'))) {
		php_cli_census_record_keyword(facts, CENSUS_KEYWORD_CONTEXT_NAMESPACE, component, separator - component);
		component = separator + 1;
	}
	php_cli_census_record_keyword(facts, CENSUS_KEYWORD_CONTEXT_NAMESPACE,
		component, ZSTR_LEN(name) - (component - ZSTR_VAL(name)));
}

static census_keyword_context census_class_keyword_context(uint32_t flags, bool constant)
{
	if (flags & ZEND_ACC_INTERFACE) {
		return constant ? CENSUS_KEYWORD_CONTEXT_INTERFACE_CONSTANT : CENSUS_KEYWORD_CONTEXT_INTERFACE;
	}
	if (flags & ZEND_ACC_TRAIT) {
		return constant ? CENSUS_KEYWORD_CONTEXT_TRAIT_CONSTANT : CENSUS_KEYWORD_CONTEXT_TRAIT;
	}
	if (flags & ZEND_ACC_ENUM) {
		return constant ? CENSUS_KEYWORD_CONTEXT_ENUM_CONSTANT : CENSUS_KEYWORD_CONTEXT_ENUM;
	}
	return constant ? CENSUS_KEYWORD_CONTEXT_CLASS_CONSTANT : CENSUS_KEYWORD_CONTEXT_CLASS;
}

static bool census_scan_ast(zend_ast *ast, census_syntax_context context, size_t depth,
		census_scope *scope, census_flow flow, census_source_facts *facts)
{
	if (!ast) {
		return true;
	}
	if (depth == CENSUS_MAX_AST_DEPTH) {
		return false;
	}
	php_cli_census_syntax_node(facts, ast, context);
	const zend_ast_kind parent = context.parent ? context.parent->kind : ZEND_AST_STMT_LIST;
	if (parent == ZEND_AST_STMT_LIST) {
		flow.statement = ast;
		flow.previous_statement = context.previous_statement;
	}
	if (zend_ast_is_decl(ast) && ast->kind != ZEND_AST_CLASS) {
		flow.execution_scope = ast;
		flow.branch = NULL;
		flow.guard = NULL;
		flow.magic_return_types = NULL;
	}
	int magic_method = -1;
	uint32_t magic_returns = 0;
	census_guard_frame guard = {0};
	census_branch_path *arm = NULL;
	switch (ast->kind) {
		case ZEND_AST_NAMESPACE: {
			zend_string *namespace_name = ast->child[0] ? zend_ast_get_str(ast->child[0]) : NULL;
			php_cli_census_architecture_namespace(&facts->architecture, namespace_name);
			if (namespace_name) {
				census_scan_namespace_keywords(facts, namespace_name);
			}
			if (ast->child[1]) {
				census_scope nested;
				census_scope_init(&nested, namespace_name, scope->file_names, scope->file_constants);
				bool success = census_scan_ast(ast->child[1],
					php_cli_census_syntax_child(ast, 1, context), depth + 1, &nested, flow, facts);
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
			census_imports(scope, facts, ast);
			return true;
		case ZEND_AST_CALL: {
			const zend_internal_function *signature = census_resolve_function(ast->child[0], scope, facts);
			if (signature) {
				census_record_call(NULL, signature, ast->child[1], ast, parent, scope, &flow, NULL, facts);
			}
			break;
		}
		case ZEND_AST_STATIC_CALL:
		case ZEND_AST_METHOD_CALL:
		case ZEND_AST_NULLSAFE_METHOD_CALL:
			census_scan_method(ast, parent, scope, &flow, facts);
			break;
		case ZEND_AST_NEW:
			census_scan_new(ast, parent, scope, &flow, facts);
			break;
		case ZEND_AST_IF_ELEM: {
			ZEND_ASSERT(parent == ZEND_AST_IF);
			const zend_ast_list *siblings = (const zend_ast_list *) context.parent;
			if (ast->child[0]) {
				guard = census_guard_for_condition(ast->child[0], scope, flow.previous_statement);
				if (guard.kind != CENSUS_GUARD_NONE) {
					facts->guards[guard.kind]++;
				}
			} else if (siblings->children == 2) {
				/* Only a simple if/else has one known predicate for the else arm. */
				guard = census_guard_for_condition(siblings->child[0]->child[0], scope, flow.previous_statement);
				guard.positive = !guard.positive;
			}
			if (guard.kind == CENSUS_GUARD_MEMBER_EXISTS) {
				zend_ast *body = ast->child[1];
				if (body && body->kind == ZEND_AST_STMT_LIST) {
					const zend_ast_list *statements = (const zend_ast_list *) body;
					guard.guarded_statement = statements->children ? statements->child[0] : NULL;
				} else {
					guard.guarded_statement = body;
				}
			}
			guard.outer = flow.guard;
			arm = zend_arena_alloc(&CG(ast_arena), sizeof(*arm));
			*arm = (census_branch_path) {
				.outer = flow.branch,
				.owner = context.parent,
				.arm = ast,
				.depth = flow.branch ? flow.branch->depth + 1 : 1,
			};
			break;
		}
		case ZEND_AST_FOR:
		case ZEND_AST_FOREACH:
		case ZEND_AST_WHILE:
		case ZEND_AST_DO_WHILE:
			flow.repeated = true;
			break;
		case ZEND_AST_PROP:
		case ZEND_AST_NULLSAFE_PROP:
		case ZEND_AST_STATIC_PROP:
			census_scan_property(ast, scope, facts, context.offset_operation);
			break;
		case ZEND_AST_VAR:
			census_scan_variable(ast, facts, context.offset_operation);
			break;
		case ZEND_AST_PRE_INC:
		case ZEND_AST_POST_INC:
		case ZEND_AST_PRE_DEC:
		case ZEND_AST_POST_DEC:
			census_scan_increment(ast, context.previous_statement, scope, facts);
			break;
		case ZEND_AST_INCLUDE_OR_EVAL:
			if (ast->attr != ZEND_EVAL) {
				census_record_stream_wrapper(facts, census_ast_string(ast->child[0]), CENSUS_SYMBOL_READ);
			}
			break;
		case ZEND_AST_DIM: {
			const census_value_type container = census_type_for_expression(ast->child[0], scope);
			const census_value_type key = census_type_for_expression(ast->child[1], scope);
			facts->array_offsets[context.offset_operation][container][key]++;
			break;
		}
		case ZEND_AST_CONST:
			census_scan_constant(ast, scope, facts);
			break;
		case ZEND_AST_CLASS_CONST:
			census_scan_class_constant(ast, scope, facts);
			break;
		case ZEND_AST_CLASS: {
			zend_ast_decl *decl = (zend_ast_decl *) ast;
			flow.class_decl = decl;
			flow.guard = NULL;
			flow.magic_return_types = NULL;
			if (decl->name && !(decl->flags & ZEND_ACC_ANON_CLASS)) {
				php_cli_census_record_keyword(facts, census_class_keyword_context(decl->flags, false),
					ZSTR_VAL(decl->name), ZSTR_LEN(decl->name));
				const census_psr4_status status = php_cli_census_psr4_class(flow.psr4, flow.path,
					scope->namespace_name, decl->name);
				facts->architecture.psr4[status]++;
			}
			const zend_class_entry *ancestor = census_resolve_class(decl->child[0], scope);
			const zend_class_entry *interfaces[CENSUS_MAX_DECLARATION_INTERFACES];
			size_t interface_count = 0;
			if (decl->child[1]) {
				zend_ast_list *list = zend_ast_get_list(decl->child[1]);
				interface_count = MIN(list->children, CENSUS_MAX_DECLARATION_INTERFACES);
				for (size_t i = 0; i < interface_count; i++) {
					const zend_class_entry *interface = census_resolve_class(list->child[i], scope);
					interfaces[i] = interface && (interface->ce_flags & ZEND_ACC_INTERFACE) ? interface : NULL;
				}
			}
			const uint32_t non_classes = ZEND_ACC_INTERFACE | ZEND_ACC_TRAIT | ZEND_ACC_ENUM;
			php_cli_census_architecture_decl(&facts->architecture, decl, scope->namespace_name != NULL,
				ancestor && !(ancestor->ce_flags & non_classes) ? ancestor : NULL, interfaces, interface_count);
			census_record_class(facts, ancestor, CENSUS_SYMBOL_EXTENDS);
			census_record_class_list(decl->child[1], scope, facts,
				decl->flags & ZEND_ACC_INTERFACE ? CENSUS_SYMBOL_EXTENDS : CENSUS_SYMBOL_IMPLEMENTS);
			break;
		}
		case ZEND_AST_USE_TRAIT:
			census_record_class_list(ast->child[0], scope, facts, CENSUS_SYMBOL_USE_TRAIT);
			break;
		case ZEND_AST_PARAM: {
			census_record_type(ast->child[0], scope, facts);
			const census_decl_type type = census_declared_type(ast->child[0], scope);
			facts->architecture.types[CENSUS_TYPE_PARAMETER][type]++;
			const uint32_t promotion = ZEND_ACC_PPP_MASK | ZEND_ACC_PPP_SET_MASK | ZEND_ACC_READONLY | ZEND_ACC_FINAL;
			if ((ast->attr & promotion) || ast->child[5]) {
				const zend_ast *owner = flow.execution_scope;
				if (owner && owner->kind == ZEND_AST_METHOD
						&& zend_string_equals_literal_ci(((const zend_ast_decl *) owner)->name, "__construct")) {
					const bool readonly = flow.class_decl && (flow.class_decl->flags & ZEND_ACC_READONLY_CLASS);
					const uint32_t flags = ast->attr | (readonly ? ZEND_ACC_READONLY : 0);
					php_cli_census_architecture_property(&facts->architecture, type, flags, ast->child[2],
						ast->child[5], true);
				}
			}
			break;
		}
		case ZEND_AST_PROP_GROUP: {
			census_record_type(ast->child[0], scope, facts);
			const census_decl_type type = census_declared_type(ast->child[0], scope);
			const bool readonly = flow.class_decl && (flow.class_decl->flags & ZEND_ACC_READONLY_CLASS);
			const uint32_t flags = ast->attr | (readonly ? ZEND_ACC_READONLY : 0);
			zend_ast_list *list = zend_ast_get_list(ast->child[1]);
			for (uint32_t i = 0; i < list->children; i++) {
				zend_ast *property = list->child[i];
				php_cli_census_architecture_property(&facts->architecture, type, flags,
					property->child[1], property->child[3], false);
			}
			break;
		}
		case ZEND_AST_CLASS_CONST_GROUP: {
			census_record_type(ast->child[2], scope, facts);
			const census_decl_type type = census_declared_type(ast->child[2], scope);
			facts->architecture.types[CENSUS_TYPE_CLASS_CONSTANT][type] += zend_ast_get_list(ast->child[0])->children;
			break;
		}
		case ZEND_AST_FUNC_DECL:
		case ZEND_AST_METHOD:
		case ZEND_AST_CLOSURE:
		case ZEND_AST_ARROW_FUNC: {
			const zend_ast_decl *decl = (zend_ast_decl *) ast;
			if (decl->name && (ast->kind == ZEND_AST_FUNC_DECL || ast->kind == ZEND_AST_METHOD)) {
				const census_keyword_context keyword = ast->kind == ZEND_AST_METHOD
					? CENSUS_KEYWORD_CONTEXT_METHOD : CENSUS_KEYWORD_CONTEXT_FUNCTION;
				php_cli_census_record_keyword(facts, keyword, ZSTR_VAL(decl->name), ZSTR_LEN(decl->name));
			}
			census_record_type(decl->child[3], scope, facts);
			facts->architecture.types[CENSUS_TYPE_RETURN][census_declared_type(decl->child[3], scope)]++;
			php_cli_census_architecture_decl(&facts->architecture, decl, scope->namespace_name != NULL, NULL, NULL, 0);
			if (ast->kind == ZEND_AST_METHOD) {
				magic_method = php_cli_census_magic_method(decl->name);
				if (magic_method >= 0) {
					flow.magic_return_types = &magic_returns;
				}
			}
			break;
		}
		case ZEND_AST_RETURN:
			if (flow.magic_return_types) {
				static const census_decl_type kinds[CENSUS_TYPE_COUNT] = {
					[CENSUS_TYPE_UNKNOWN] = CENSUS_DECL_TYPE_UNKNOWN,
					[CENSUS_TYPE_NULL] = CENSUS_DECL_TYPE_NULL,
					[CENSUS_TYPE_BOOL] = CENSUS_DECL_TYPE_BOOL,
					[CENSUS_TYPE_INT] = CENSUS_DECL_TYPE_INT,
					[CENSUS_TYPE_FLOAT] = CENSUS_DECL_TYPE_FLOAT,
					[CENSUS_TYPE_STRING] = CENSUS_DECL_TYPE_STRING,
					[CENSUS_TYPE_ARRAY] = CENSUS_DECL_TYPE_ARRAY,
					[CENSUS_TYPE_OBJECT] = CENSUS_DECL_TYPE_OBJECT,
				};
				const census_decl_type type = ast->child[0] ? kinds[census_type_for_expression(ast->child[0], scope)]
					: CENSUS_DECL_TYPE_NULL;
				*flow.magic_return_types |= (uint32_t) 1 << type;
			}
			break;
		case ZEND_AST_INSTANCEOF:
			census_record_class(facts, census_resolve_class(ast->child[1], scope), CENSUS_SYMBOL_INSTANCEOF);
			break;
		case ZEND_AST_ATTRIBUTE: {
			const zend_class_entry *ce = census_resolve_class(ast->child[0], scope);
			if (ce && php_cli_census_attribute(ce)) {
				php_cli_census_extension_module(&facts->referenced_extensions, ce->info.internal.module);
				census_record_symbol(facts, CENSUS_SYMBOL_ATTRIBUTE, ce->name, CENSUS_SYMBOL_APPLIED);
			}
			break;
		}
		case ZEND_AST_CLASS_NAME:
			census_scan_class_name(ast, scope, facts);
			break;
		case ZEND_AST_CONST_ELEM:
			if (parent == ZEND_AST_CONST_DECL || parent == ZEND_AST_CLASS_CONST_DECL) {
				const zend_string *name = zend_ast_get_str(ast->child[0]);
				const census_keyword_context keyword = parent == ZEND_AST_CLASS_CONST_DECL
					? census_class_keyword_context(context.class_flags, true) : CENSUS_KEYWORD_CONTEXT_CONSTANT;
				php_cli_census_record_keyword(facts, keyword, ZSTR_VAL(name), ZSTR_LEN(name));
				const bool class_constant = parent == ZEND_AST_CLASS_CONST_DECL;
				const bool direct = flow.statement && flow.statement->kind == (class_constant
					? ZEND_AST_CLASS_CONST_GROUP : ZEND_AST_CONST_DECL);
				census_record_declaration(facts, name, class_constant
					? CENSUS_DECLARATION_CLASS_CONSTANT : CENSUS_DECLARATION_GLOBAL_CONSTANT, scope, &flow, direct);
			}
			break;
		case ZEND_AST_ENUM_CASE: {
			const zend_string *name = zend_ast_get_str(ast->child[0]);
			php_cli_census_record_keyword(facts, CENSUS_KEYWORD_CONTEXT_ENUM_CASE, ZSTR_VAL(name), ZSTR_LEN(name));
			break;
		}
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
		census_syntax_context child = php_cli_census_syntax_child(ast, i, context);
		census_flow child_flow = flow;
		if (arm && i == 1) {
			child_flow.branch = arm;
			child_flow.previous_statement = NULL;
			child_flow.statement = children[i];
			if (guard.kind != CENSUS_GUARD_NONE && !flow.has_goto) {
				child_flow.guard = &guard;
			}
		}
		if (ast->kind == ZEND_AST_STMT_LIST && i > 0) {
			child.previous_statement = children[i - 1];
		} else if (ast->kind == ZEND_AST_ASSIGN && i == 1 && census_variable_name(ast->child[0])) {
			child.previous_statement = context.previous_statement;
		}
		if (!census_scan_ast(children[i], child, depth + 1, scope, child_flow, facts)) {
			return false;
		}
	}
	if (magic_method >= 0) {
		php_cli_census_architecture_magic(&facts->architecture, magic_method, magic_returns,
			((const zend_ast_decl *) ast)->child[2], flow.has_goto);
	}
	return true;
}

static void census_merge_facts(census_source_facts *facts, const census_source_facts *file)
{
	php_cli_census_extension_merge(&facts->referenced_extensions, &file->referenced_extensions);
	for (size_t i = 0; i < CENSUS_SYNTAX_COUNT; i++) {
		facts->syntax[i] += file->syntax[i];
	}
	facts->syntax[CENSUS_SYNTAX_STRICT_OMITTED] += !file->saw_strict_types;
	for (size_t target = 0; target < CENSUS_GROUPED_TARGETS; target++) {
		for (size_t bucket = 0; bucket < CENSUS_BUCKET_COUNT; bucket++) {
			facts->grouped_attributes[target][bucket] += file->grouped_attributes[target][bucket];
		}
	}
	for (size_t op = 0; op < CENSUS_OFFSET_OPERATIONS; op++) {
		for (size_t container = 0; container < CENSUS_TYPE_COUNT; container++) {
			for (size_t key = 0; key < CENSUS_TYPE_COUNT; key++) {
				facts->array_offsets[op][container][key] += file->array_offsets[op][container][key];
			}
		}
	}
	for (size_t op = 0; op < CENSUS_INCREMENT_OPERATORS; op++) {
		for (size_t type = 0; type < CENSUS_TYPE_COUNT; type++) {
			for (size_t trait = 0; trait < CENSUS_INCREMENT_TRAITS; trait++) {
				facts->increments[op][type][trait] += file->increments[op][type][trait];
			}
		}
	}
	for (size_t keyword = 0; keyword < CENSUS_KEYWORD_COUNT; keyword++) {
		for (size_t context = 0; context < CENSUS_KEYWORD_CONTEXT_COUNT; context++) {
			for (size_t spelling = 0; spelling < CENSUS_KEYWORD_CASE_COUNT; spelling++) {
				facts->keyword_matches[keyword][context][spelling] += file->keyword_matches[keyword][context][spelling];
			}
		}
	}
	facts->unresolved_calls += file->unresolved_calls;
	for (size_t guard = 1; guard < CENSUS_GUARD_COUNT; guard++) {
		facts->guards[guard] += file->guards[guard];
	}
	for (size_t first = 0; first < CENSUS_DECLARATION_KINDS; first++) {
		for (size_t second = first; second < CENSUS_DECLARATION_KINDS; second++) {
			for (size_t overlap = 0; overlap < CENSUS_OVERLAP_KINDS; overlap++) {
				facts->redeclarations[first][second][overlap] += file->redeclarations[first][second][overlap];
			}
		}
	}

	zend_string *key;
	zval *count;
	ZEND_HASH_FOREACH_STR_KEY_VAL(&file->call_shapes, key, count) {
		if (!census_add_call(facts, key, Z_LVAL_P(count))) {
			facts->unresolved_calls += Z_LVAL_P(count);
		}
	} ZEND_HASH_FOREACH_END();
	ZEND_HASH_FOREACH_STR_KEY_VAL(&file->symbol_uses, key, count) {
		census_add_symbol_use(facts, key, Z_LVAL_P(count));
	} ZEND_HASH_FOREACH_END();

	for (unsigned int operand = 0; operand < CENSUS_OPERAND_COUNT; operand++) {
		for (unsigned int form = 0; form < CENSUS_NAME_FORM_COUNT; form++) {
			for (unsigned int import = 0; import < CENSUS_IMPORT_COUNT; import++) {
				for (unsigned int state = 0; state < CENSUS_CLASS_NAME_STATES; state++) {
					facts->class_names[operand][form][import][state] += file->class_names[operand][form][import][state];
				}
			}
		}
	}
}

census_source_status php_cli_census_scan_source(zend_string *source, census_source_facts *facts,
		const zend_string *path, const census_psr4 *psr4)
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
		census_name_index file_names;
		zend_hash_init(&file_names.classes, 0, NULL, NULL, false);
		zend_hash_init(&file_names.namespaces, 0, NULL, NULL, false);
		zend_hash_init(&file_names.functions, 0, NULL, NULL, false);
		census_index_declarations(&file_names, CG(ast), NULL, true);
		census_constant_index file_constants = {0};
		zend_hash_init(&file_constants.names, 0, NULL, NULL, false);
		census_scope scope;
		census_scope_init(&scope, NULL, &file_names, &file_constants);
		zend_hash_init(&file_facts.call_shapes, 0, NULL, NULL, false);
		zend_hash_init(&file_facts.symbol_uses, 0, NULL, NULL, false);
		php_cli_census_architecture_init(&file_facts.architecture);
		size_t callback_nodes_left = CENSUS_CALLBACK_FILE_NODES;
		size_t reflection_members_left = CENSUS_MAX_REFLECTION_MEMBERS_PER_FILE;
		const census_flow flow = {
			.path = path, .psr4 = psr4, .has_goto = parse.has_goto, .callback_nodes_left = &callback_nodes_left,
			.reflection_members_left = &reflection_members_left,
		};
		if (census_scan_ast(CG(ast), (census_syntax_context) {0}, 0, &scope, flow, &file_facts)) {
			status = CENSUS_SOURCE_PARSED;
			census_merge_facts(facts, &file_facts);
			php_cli_census_architecture_merge(&facts->architecture, &file_facts.architecture, source);
		} else {
			status = CENSUS_SOURCE_LIMIT_REACHED;
		}
		zend_hash_destroy(&file_facts.symbol_uses);
		php_cli_census_architecture_destroy(&file_facts.architecture);
		zend_hash_destroy(&file_facts.call_shapes);
		census_scope_destroy(&scope);
		zend_hash_destroy(&file_constants.names);
		zend_hash_destroy(&file_names.namespaces);
		zend_hash_destroy(&file_names.functions);
		zend_hash_destroy(&file_names.classes);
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
