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
#include "ext/json/php_json.h"
#include "zend_smart_str.h"

enum {
	CENSUS_MAX_ARCHITECTURE_SHAPES = 2048,
	CENSUS_MAX_NAMESPACES = 4096,
};

static const char *const census_architecture_types[CENSUS_DECL_TYPE_COUNT] = {
	[CENSUS_DECL_TYPE_UNKNOWN] = "unknown",
	[CENSUS_DECL_TYPE_NULL] = "null",
	[CENSUS_DECL_TYPE_BOOL] = "bool",
	[CENSUS_DECL_TYPE_INT] = "int",
	[CENSUS_DECL_TYPE_FLOAT] = "float",
	[CENSUS_DECL_TYPE_STRING] = "string",
	[CENSUS_DECL_TYPE_ARRAY] = "array",
	[CENSUS_DECL_TYPE_OBJECT] = "object",
	[CENSUS_DECL_TYPE_RESOURCE] = "resource",
	[CENSUS_DECL_TYPE_CALLABLE] = "callable",
	[CENSUS_DECL_TYPE_ITERABLE] = "iterable",
	[CENSUS_DECL_TYPE_MIXED] = "mixed",
	[CENSUS_DECL_TYPE_VOID] = "void",
	[CENSUS_DECL_TYPE_NEVER] = "never",
	[CENSUS_DECL_TYPE_SELF] = "self",
	[CENSUS_DECL_TYPE_STATIC] = "static",
	[CENSUS_DECL_TYPE_NULLABLE] = "nullable",
	[CENSUS_DECL_TYPE_UNION] = "union",
	[CENSUS_DECL_TYPE_INTERSECTION] = "intersection",
	[CENSUS_DECL_TYPE_DNF] = "dnf",
	[CENSUS_DECL_TYPE_UNTYPED] = "untyped",
	[CENSUS_DECL_TYPE_USER_DEFINED] = "user_defined",
	[CENSUS_DECL_TYPE_INTERNAL_CLASS] = "internal_class",
};

static const char *const census_type_slots[CENSUS_TYPE_SLOTS] = {
	[CENSUS_TYPE_PARAMETER] = "parameters",
	[CENSUS_TYPE_RETURN] = "returns",
	[CENSUS_TYPE_PROPERTY] = "properties",
	[CENSUS_TYPE_CLASS_CONSTANT] = "class_constants",
};

static const char *const census_psr4_categories[CENSUS_PSR4_STATES] = {
	[CENSUS_PSR4_COMPLIANT] = "compliant",
	[CENSUS_PSR4_NONCOMPLIANT] = "noncompliant",
	[CENSUS_PSR4_NOT_MAPPED] = "not_mapped",
	[CENSUS_PSR4_UNRESOLVED] = "unresolved",
};

static const char *const census_architecture_kinds[] = {
	"class", "interface", "trait", "enum", "anonymous_class", "function", "method", "closure", "arrow_function",
};

static const char *const census_magic_methods[] = {
	"__construct", "__destruct", "__call", "__callStatic", "__get", "__set", "__isset", "__unset",
	"__sleep", "__wakeup", "__serialize", "__unserialize", "__toString", "__invoke", "__set_state", "__clone",
	"__debugInfo",
};

static const struct {
	const char *interface;
	const char *method;
} census_interface_methods[] = {
	{"SessionHandlerInterface", "open"},
	{"SessionHandlerInterface", "close"},
	{"SessionHandlerInterface", "read"},
	{"SessionHandlerInterface", "write"},
	{"SessionHandlerInterface", "destroy"},
	{"SessionHandlerInterface", "gc"},
	{"SessionIdInterface", "create_sid"},
	{"SessionUpdateTimestampHandlerInterface", "validateId"},
	{"SessionUpdateTimestampHandlerInterface", "updateTimestamp"},
	{"JsonSerializable", "jsonSerialize"},
	{"ArrayAccess", "offsetGet"},
	{"ArrayAccess", "offsetSet"},
	{"ArrayAccess", "offsetExists"},
	{"ArrayAccess", "offsetUnset"},
};

static const struct {
	uint32_t flag;
	const char *name;
} census_modifiers[] = {
	{ZEND_ACC_FINAL, "final"},
	{ZEND_ACC_EXPLICIT_ABSTRACT_CLASS, "abstract"},
	{ZEND_ACC_READONLY_CLASS, "readonly"},
	{ZEND_ACC_STATIC, "static"},
	{ZEND_ACC_PUBLIC, "public"},
	{ZEND_ACC_PROTECTED, "protected"},
	{ZEND_ACC_PRIVATE, "private"},
	{ZEND_ACC_RETURN_REFERENCE, "by_reference"},
};

static const char *const census_property_defaults[] = {
	"explicit_array", "explicit", "absent", "implicit_null", "unknown",
};

static size_t census_architecture_lines(const zend_string *source)
{
	const char *bytes = ZSTR_VAL(source);
	const size_t length = ZSTR_LEN(source);
	size_t lines = 0;
	for (size_t i = 0; i < length; i++) {
		lines += bytes[i] == '\n' || (bytes[i] == '\r' && (i + 1 == length || bytes[i + 1] != '\n'));
	}
	return lines + (length > 0 && bytes[length - 1] != '\n' && bytes[length - 1] != '\r');
}

void php_cli_census_architecture_init(census_architecture *architecture)
{
	zend_hash_init(&architecture->namespaces, 0, NULL, NULL, false);
	zend_hash_init(&architecture->declarations, 0, NULL, NULL, false);
	zend_hash_init(&architecture->properties, 0, NULL, NULL, false);
	zend_hash_init(&architecture->magic_bodies, 0, NULL, NULL, false);
}

void php_cli_census_architecture_destroy(census_architecture *architecture)
{
	zend_hash_destroy(&architecture->magic_bodies);
	zend_hash_destroy(&architecture->properties);
	zend_hash_destroy(&architecture->declarations);
	zend_hash_destroy(&architecture->namespaces);
}

static void census_architecture_count(HashTable *table, zend_string *key, size_t count)
{
	zval *entry = zend_hash_find(table, key);
	if (entry) {
		Z_LVAL_P(entry) += count;
	} else if (zend_hash_num_elements(table) < CENSUS_MAX_ARCHITECTURE_SHAPES) {
		zval value;
		ZVAL_LONG(&value, count);
		zend_hash_add_new(table, key, &value);
	}
}

/* A shape key holds canonical JSON from the collector's closed vocabulary. */
static void census_architecture_observe(HashTable *table, zval *row)
{
	smart_str json = {0};
	if (php_json_encode(&json, row, 0) == SUCCESS) {
		smart_str_0(&json);
		census_architecture_count(table, json.s, 1);
	}
	smart_str_free(&json);
	zval_ptr_dtor(row);
}

static void census_architecture_counts_merge(HashTable *table, const HashTable *file)
{
	zend_string *key;
	zval *value;
	ZEND_HASH_FOREACH_STR_KEY_VAL(file, key, value) {
		census_architecture_count(table, key, Z_LVAL_P(value));
	} ZEND_HASH_FOREACH_END();
}

void php_cli_census_architecture_namespace(census_architecture *architecture, zend_string *name)
{
	if (!name) {
		architecture->global_namespace = true;
		return;
	}
	architecture->named_namespace = true;
	if (zend_hash_num_elements(&architecture->namespaces) < CENSUS_MAX_NAMESPACES && ZSTR_LEN(name) <= 1024) {
		zend_string *key = zend_string_tolower(name);
		zend_hash_add_empty_element(&architecture->namespaces, key);
		zend_string_release(key);
	}
}

void php_cli_census_architecture_merge(census_architecture *target, const census_architecture *file,
		const zend_string *source)
{
	target->files++;
	target->lines += census_architecture_lines(source);
	target->namespaced_files += file->named_namespace;
	target->global_files += file->global_namespace || !file->named_namespace;
	for (size_t i = 0; i < CENSUS_PSR4_STATES; i++) {
		target->psr4[i] += file->psr4[i];
	}

	zend_string *namespace_name;
	ZEND_HASH_FOREACH_STR_KEY(&file->namespaces, namespace_name) {
		if (zend_hash_num_elements(&target->namespaces) >= CENSUS_MAX_NAMESPACES) {
			break;
		}
		zend_hash_add_empty_element(&target->namespaces, namespace_name);
	} ZEND_HASH_FOREACH_END();

	for (size_t slot = 0; slot < CENSUS_TYPE_SLOTS; slot++) {
		for (size_t type = 0; type < CENSUS_DECL_TYPE_COUNT; type++) {
			target->types[slot][type] += file->types[slot][type];
		}
	}
	census_architecture_counts_merge(&target->declarations, &file->declarations);
	census_architecture_counts_merge(&target->properties, &file->properties);
	census_architecture_counts_merge(&target->magic_bodies, &file->magic_bodies);
}

int php_cli_census_magic_method(const zend_string *name)
{
	if (name) {
		for (size_t i = 0; i < sizeof(census_magic_methods) / sizeof(census_magic_methods[0]); i++) {
			const char *method = census_magic_methods[i];
			if (zend_string_equals_cstr_ci(name, method, strlen(method))) {
				return i;
			}
		}
	}
	return -1;
}

static const char *census_architecture_kind(const zend_ast_decl *decl)
{
	switch (decl->kind) {
		case ZEND_AST_FUNC_DECL: return "function";
		case ZEND_AST_METHOD: return "method";
		case ZEND_AST_CLOSURE: return "closure";
		case ZEND_AST_ARROW_FUNC: return "arrow_function";
	}
	if (decl->flags & ZEND_ACC_INTERFACE) {
		return "interface";
	}
	if (decl->flags & ZEND_ACC_TRAIT) {
		return "trait";
	}
	if (decl->flags & ZEND_ACC_ENUM) {
		return "enum";
	}
	return decl->flags & ZEND_ACC_ANON_CLASS ? "anonymous_class" : "class";
}

static void census_architecture_members(zval *row, zend_ast *body,
		const zend_class_entry *const *interfaces, size_t interface_count)
{
	zval traits, magic, methods;
	array_init(&traits);
	array_init(&magic);
	array_init(&methods);
	uint32_t magic_mask = 0, method_mask = 0;
	_Static_assert(sizeof(census_magic_methods) / sizeof(census_magic_methods[0]) <= 32,
		"Census magic method catalogue exceeds mask");
	_Static_assert(sizeof(census_interface_methods) / sizeof(census_interface_methods[0]) <= 32,
		"Census interface method catalogue exceeds mask");

	if (body) {
		zend_ast_list *members = zend_ast_get_list(body);
		for (uint32_t i = 0; i < members->children; i++) {
			const zend_ast *member = members->child[i];
			if (member && member->kind == ZEND_AST_METHOD) {
				const zend_ast_decl *decl = (const zend_ast_decl *) member;
				const int id = php_cli_census_magic_method(decl->name);
				if (id >= 0) {
					magic_mask |= (uint32_t) 1 << id;
				}
				if (!(decl->flags & (ZEND_ACC_PRIVATE | ZEND_ACC_PROTECTED))) {
					for (size_t j = 0; j < sizeof(census_interface_methods) / sizeof(census_interface_methods[0]); j++) {
						const char *method = census_interface_methods[j].method;
						if (!zend_string_equals_cstr_ci(decl->name, method, strlen(method))) {
							continue;
						}
						const char *interface = census_interface_methods[j].interface;
						for (size_t k = 0; k < interface_count; k++) {
							if (interfaces[k] && zend_string_equals_cstr(interfaces[k]->name, interface, strlen(interface))) {
								method_mask |= (uint32_t) 1 << j;
								break;
							}
						}
					}
				}
			} else if (member && member->kind == ZEND_AST_USE_TRAIT) {
				const zend_ast_list *names = (const zend_ast_list *) member->child[0];
				for (uint32_t j = 0; j < names->children && zend_hash_num_elements(Z_ARRVAL(traits)) < 64; j++) {
					add_next_index_string(&traits, "unknown");
				}
			}
		}
	}
	for (size_t i = 0; i < sizeof(census_magic_methods) / sizeof(census_magic_methods[0]); i++) {
		if (magic_mask & ((uint32_t) 1 << i)) {
			add_next_index_string(&magic, census_magic_methods[i]);
		}
	}
	for (size_t i = 0; i < sizeof(census_interface_methods) / sizeof(census_interface_methods[0]); i++) {
		if (method_mask & ((uint32_t) 1 << i)) {
			const char *interface = census_interface_methods[i].interface;
			const char *method = census_interface_methods[i].method;
			add_next_index_str(&methods, zend_string_concat3(interface, strlen(interface), "::", 2, method, strlen(method)));
		}
	}
	add_assoc_zval(row, "uses_traits", &traits);
	add_assoc_zval(row, "magic_methods", &magic);
	add_assoc_zval(row, "public_interface_methods", &methods);
}

void php_cli_census_architecture_decl(census_architecture *architecture, const zend_ast_decl *decl,
		bool namespaced, const zend_class_entry *ancestor, const zend_class_entry *const *interfaces,
		size_t interface_count)
{
	zval row, modifiers;
	array_init(&row);
	add_assoc_string(&row, "kind", census_architecture_kind(decl));
	add_assoc_bool(&row, "namespaced", namespaced);
	array_init(&modifiers);
	const uint32_t modifier_mask = decl->kind == ZEND_AST_CLASS
		? ZEND_ACC_FINAL | ZEND_ACC_EXPLICIT_ABSTRACT_CLASS | ZEND_ACC_READONLY_CLASS
		: ZEND_ACC_FINAL | ZEND_ACC_ABSTRACT | ZEND_ACC_STATIC | ZEND_ACC_PPP_MASK | ZEND_ACC_RETURN_REFERENCE;
	for (size_t i = 0; i < sizeof(census_modifiers) / sizeof(census_modifiers[0]); i++) {
		if (modifier_mask & decl->flags & census_modifiers[i].flag) {
			add_next_index_string(&modifiers, census_modifiers[i].name);
		}
	}
	add_assoc_zval(&row, "modifiers", &modifiers);

	if (decl->kind == ZEND_AST_CLASS) {
		if (decl->flags & ZEND_ACC_INTERFACE) {
			if (interface_count) {
				if (interface_count == 1 && interfaces[0]) {
					add_assoc_str(&row, "extends", zend_string_copy(interfaces[0]->name));
				} else {
					add_assoc_string(&row, "extends", "unknown");
				}
			}
		} else {
			if (ancestor) {
				add_assoc_str(&row, "extends", zend_string_copy(ancestor->name));
			} else if (decl->child[0]) {
				add_assoc_string(&row, "extends", "unknown");
			} else {
				add_assoc_null(&row, "extends");
			}
			zval implemented;
			array_init(&implemented);
			for (size_t i = 0; i < interface_count; i++) {
				if (interfaces[i]) {
					add_next_index_str(&implemented, zend_string_copy(interfaces[i]->name));
				} else {
					add_next_index_string(&implemented, "unknown");
				}
			}
			add_assoc_zval(&row, "implements", &implemented);
		}
		if (!(decl->flags & (ZEND_ACC_INTERFACE | ZEND_ACC_TRAIT | ZEND_ACC_ENUM))) {
			size_t known_depth = 0;
			for (const zend_class_entry *parent = ancestor; parent && known_depth < 64; parent = parent->parent) {
				known_depth++;
			}
			add_assoc_string(&row, "inheritance_depth",
				(!ancestor && decl->child[0]) || known_depth == 64 ? "unknown" : php_cli_census_bucket(known_depth));
		}
		if (decl->flags & ZEND_ACC_ENUM) {
			zend_ast *type = decl->child[4];
			if (!type) {
				add_assoc_null(&row, "backing_type");
			} else if (type->kind == ZEND_AST_ZVAL && type->attr == ZEND_NAME_NOT_FQ
					&& zend_string_equals_literal_ci(zend_ast_get_str(type), "int")) {
				add_assoc_string(&row, "backing_type", "int");
			} else if (type->kind == ZEND_AST_ZVAL && type->attr == ZEND_NAME_NOT_FQ
					&& zend_string_equals_literal_ci(zend_ast_get_str(type), "string")) {
				add_assoc_string(&row, "backing_type", "string");
			} else {
				add_assoc_string(&row, "backing_type", "unknown");
			}
		}
		census_architecture_members(&row, decl->child[2], interfaces,
			decl->flags & ZEND_ACC_INTERFACE ? 0 : interface_count);
	}

	census_architecture_observe(&architecture->declarations, &row);
}

void php_cli_census_architecture_property(census_architecture *architecture, census_decl_type type,
		uint32_t flags, const zend_ast *value, zend_ast *hooks, bool promoted)
{
	zval row, hook_names;
	array_init(&row);
	add_assoc_string(&row, "type", census_architecture_types[type]);
	add_assoc_string(&row, "visibility", flags & ZEND_ACC_PRIVATE ? "private"
		: flags & ZEND_ACC_PROTECTED ? "protected" : "public");
	add_assoc_bool(&row, "static", flags & ZEND_ACC_STATIC);
	add_assoc_bool(&row, "readonly", flags & ZEND_ACC_READONLY);
	const char *default_kind;
	if (value && !promoted) {
		default_kind = census_property_defaults[value->kind == ZEND_AST_ARRAY ? 0 : 1];
	} else if (hooks) {
		default_kind = census_property_defaults[4];
	} else {
		default_kind = census_property_defaults[type == CENSUS_DECL_TYPE_UNTYPED ? 3 : 2];
	}
	add_assoc_string(&row, "default", default_kind);
	add_assoc_bool(&row, "promoted", promoted);
	array_init(&hook_names);
	bool get = false, set = false;
	if (hooks) {
		zend_ast_list *list = zend_ast_get_list(hooks);
		for (uint32_t i = 0; i < list->children; i++) {
			const zend_ast_decl *hook = (const zend_ast_decl *) list->child[i];
			get |= zend_string_equals_literal_ci(hook->name, "get");
			set |= zend_string_equals_literal_ci(hook->name, "set");
		}
	}
	if (get) {
		add_next_index_string(&hook_names, "get");
	}
	if (set) {
		add_next_index_string(&hook_names, "set");
	}
	add_assoc_zval(&row, "hooks", &hook_names);
	architecture->types[CENSUS_TYPE_PROPERTY][type]++;
	census_architecture_observe(&architecture->properties, &row);
}

void php_cli_census_architecture_magic(census_architecture *architecture, int method,
		uint32_t return_types, const zend_ast *body, bool has_goto)
{
	_Static_assert(CENSUS_DECL_TYPE_COUNT <= 32, "Census return type catalogue exceeds mask");
	if (!body || body->kind != ZEND_AST_STMT_LIST) {
		return;
	}
	const zend_ast_list *statements = (const zend_ast_list *) body;
	bool empty = true, terminal = false;
	for (uint32_t i = 0; i < statements->children; i++) {
		const zend_ast *statement = statements->child[i];
		if (statement) {
			empty = false;
			terminal |= statement->kind == ZEND_AST_RETURN || statement->kind == ZEND_AST_THROW;
		}
	}
	zval row, types;
	array_init(&row);
	add_assoc_string(&row, "method", census_magic_methods[method]);
	array_init(&types);
	if (!return_types) {
		return_types = (uint32_t) 1 << (empty ? CENSUS_DECL_TYPE_NULL : CENSUS_DECL_TYPE_UNKNOWN);
	}
	for (size_t i = 0; i < CENSUS_DECL_TYPE_COUNT; i++) {
		if (return_types & ((uint32_t) 1 << i)) {
			add_next_index_string(&types, census_architecture_types[i]);
		}
	}
	add_assoc_zval(&row, "return_types", &types);
	if (!has_goto && (empty || terminal)) {
		add_assoc_bool(&row, "fallthrough", empty);
	} else {
		add_assoc_null(&row, "fallthrough");
	}
	census_architecture_observe(&architecture->magic_bodies, &row);
}

static int census_architecture_shape_compare(Bucket *a, Bucket *b)
{
	return zend_binary_strcmp(ZSTR_VAL(a->key), ZSTR_LEN(a->key), ZSTR_VAL(b->key), ZSTR_LEN(b->key));
}

static void census_architecture_rows(zval *rows, HashTable *table)
{
	array_init_size(rows, zend_hash_num_elements(table));
	zend_hash_sort(table, census_architecture_shape_compare, false);
	zend_string *key;
	zval *count;
	ZEND_HASH_FOREACH_STR_KEY_VAL(table, key, count) {
		zval row;
		if (php_json_decode_ex(&row, ZSTR_VAL(key), ZSTR_LEN(key), PHP_JSON_OBJECT_AS_ARRAY, 16) == SUCCESS) {
			add_assoc_string(&row, "count", php_cli_census_bucket(Z_LVAL_P(count)));
			add_next_index_zval(rows, &row);
		}
	} ZEND_HASH_FOREACH_END();
}

void php_cli_census_architecture_report(zval *report, census_architecture *architecture)
{
	array_init(report);
	add_assoc_string(report, "files", php_cli_census_bucket(architecture->files));
	const size_t lines = architecture->lines;
	add_assoc_string(report, "lines", lines > 10000 ? "10001+" : lines > 500 ? "501-10000" : php_cli_census_bucket(lines));

	zval namespaces;
	array_init(&namespaces);
	add_assoc_string(&namespaces, "namespaced_files", php_cli_census_bucket(architecture->namespaced_files));
	add_assoc_string(&namespaces, "global_files", php_cli_census_bucket(architecture->global_files));
	add_assoc_string(&namespaces, "distinct_namespaces", php_cli_census_bucket(zend_hash_num_elements(&architecture->namespaces)));
	add_assoc_zval(report, "namespaces", &namespaces);
	zval psr4;
	array_init(&psr4);
	for (size_t i = 0; i < CENSUS_PSR4_STATES; i++) {
		add_assoc_string(&psr4, census_psr4_categories[i], php_cli_census_bucket(architecture->psr4[i]));
	}
	add_assoc_zval(report, "psr4", &psr4);

	zval declarations, properties, magic;
	census_architecture_rows(&declarations, &architecture->declarations);
	census_architecture_rows(&properties, &architecture->properties);
	census_architecture_rows(&magic, &architecture->magic_bodies);
	add_assoc_zval(report, "declarations", &declarations);
	add_assoc_zval(report, "properties", &properties);
	add_assoc_zval(report, "magic_method_bodies", &magic);

	zval type_slots;
	array_init(&type_slots);
	for (size_t slot = 0; slot < CENSUS_TYPE_SLOTS; slot++) {
		zval histogram;
		array_init(&histogram);
		for (size_t type = 0; type < CENSUS_DECL_TYPE_COUNT; type++) {
			if (architecture->types[slot][type]) {
				add_assoc_string(&histogram, census_architecture_types[type],
					php_cli_census_bucket(architecture->types[slot][type]));
			}
		}
		if (!zend_hash_num_elements(Z_ARRVAL(histogram))) {
			convert_to_object(&histogram);
		}
		add_assoc_zval(&type_slots, census_type_slots[slot], &histogram);
	}
	add_assoc_zval(report, "types", &type_slots);
}

static void census_architecture_names(zval *rules, const char *name, const char *const *values, size_t count)
{
	zval list;
	array_init_size(&list, count);
	for (size_t i = 0; i < count; i++) {
		add_next_index_string(&list, values[i]);
	}
	add_assoc_zval(rules, name, &list);
}

void php_cli_census_architecture_rules(zval *rules)
{
	zval vocabulary;
	array_init(&vocabulary);
#define CENSUS_NAMES(name, table) census_architecture_names(&vocabulary, name, table, sizeof(table) / sizeof(table[0]))
	CENSUS_NAMES("declaration_kinds", census_architecture_kinds);
	CENSUS_NAMES("types", census_architecture_types);
	CENSUS_NAMES("type_slots", census_type_slots);
	CENSUS_NAMES("property_defaults", census_property_defaults);
	CENSUS_NAMES("magic_methods", census_magic_methods);
	CENSUS_NAMES("psr4_categories", census_psr4_categories);
#undef CENSUS_NAMES
	zval methods, modifiers;
	array_init(&methods);
	array_init(&modifiers);
	for (size_t i = 0; i < sizeof(census_interface_methods) / sizeof(census_interface_methods[0]); i++) {
		const char *interface = census_interface_methods[i].interface;
		const char *method = census_interface_methods[i].method;
		add_next_index_str(&methods, zend_string_concat3(interface, strlen(interface), "::", 2, method, strlen(method)));
	}
	for (size_t i = 0; i < sizeof(census_modifiers) / sizeof(census_modifiers[0]); i++) {
		add_next_index_string(&modifiers, census_modifiers[i].name);
	}
	add_assoc_zval(&vocabulary, "public_interface_methods", &methods);
	add_assoc_zval(&vocabulary, "modifiers", &modifiers);
	add_assoc_long(&vocabulary, "max_shapes", CENSUS_MAX_ARCHITECTURE_SHAPES);
	add_assoc_zval(rules, "architecture", &vocabulary);
}
