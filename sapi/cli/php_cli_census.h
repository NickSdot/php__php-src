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
	CENSUS_CALL_HEADER_BYTES = 3,
	CENSUS_MAX_CALL_SHAPES = 1024,
	CENSUS_MAX_SYMBOL_USES = 4096,
	CENSUS_MAX_SNAPSHOT_BYTES = 4 * 1024 * 1024,
	CENSUS_PERIOD_LENGTH = 7,
	CENSUS_TOKEN_LENGTH = 32,
	CENSUS_ID_LENGTH = 64,
	CENSUS_REQUEST_HEADER_LENGTH = 2 + CENSUS_TOKEN_LENGTH + CENSUS_ID_LENGTH,
	CENSUS_REQUEST_PREFIX_LENGTH = CENSUS_REQUEST_HEADER_LENGTH + CENSUS_ID_LENGTH + 4,
	CENSUS_REPLY_LENGTH = 1 + CENSUS_PERIOD_LENGTH + CENSUS_ID_LENGTH + 1,
};

typedef enum {
	CENSUS_UPLOAD_UNAVAILABLE,
	CENSUS_UPLOAD_LEASE,
	CENSUS_UPLOAD_ACCEPTED,
	CENSUS_UPLOAD_RETRY,
} census_upload_status;

typedef struct {
	char period[CENSUS_PERIOD_LENGTH + 1];
	char id[CENSUS_ID_LENGTH + 1];
} census_upload_slot;

typedef struct {
	unsigned char prefix[CENSUS_REQUEST_PREFIX_LENGTH];
	size_t prefix_length;
	const zend_string *report;
} census_upload_request;

typedef struct {
	const char *endpoint;
	bool (*exchange)(const census_upload_request *request, unsigned char reply[CENSUS_REPLY_LENGTH]);
} census_remote_transport;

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
	CENSUS_VALUE_CAST_NULL,
	CENSUS_VALUE_CAST_BOOL,
	CENSUS_VALUE_CAST_INT,
	CENSUS_VALUE_CAST_FLOAT,
	CENSUS_VALUE_CAST_STRING,
	CENSUS_VALUE_CAST_ARRAY,
	CENSUS_VALUE_CAST_OBJECT,
};

typedef enum {
	CENSUS_FILTER_NONE,
	CENSUS_FILTER_DECHUNK,
	CENSUS_FILTER_ROT13,
	CENSUS_FILTER_TOUPPER,
	CENSUS_FILTER_TOLOWER,
	CENSUS_FILTER_BASE64_ENCODE,
	CENSUS_FILTER_BASE64_DECODE,
	CENSUS_FILTER_QUOTED_PRINTABLE_ENCODE,
	CENSUS_FILTER_QUOTED_PRINTABLE_DECODE,
	CENSUS_FILTER_ZLIB_INFLATE,
	CENSUS_FILTER_ZLIB_DEFLATE,
	CENSUS_FILTER_BZIP2_COMPRESS,
	CENSUS_FILTER_BZIP2_DECOMPRESS,
	CENSUS_FILTER_COUNT,
} census_filter;

enum {
	CENSUS_RESULT_UNKNOWN,
	CENSUS_RESULT_IGNORED,
	CENSUS_RESULT_ASSIGNED,
	CENSUS_RESULT_RETURNED,
	CENSUS_RESULT_FIRST_CLASS_CALLABLE,
	CENSUS_RESULT_STRING_CALLABLE,
};

enum {
	CENSUS_CALL_CALLBACK = 1 << 0,
	CENSUS_CALL_CATALOGUE = 1 << 1,
	CENSUS_CALL_REFLECTION = 1 << 2,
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
	CENSUS_CLASS_NAME_KNOWN_CLASS,
	CENSUS_CLASS_NAME_KNOWN_NAMESPACE,
	CENSUS_CLASS_NAME_STATES,
};

typedef enum {
	CENSUS_SERIALIZED_UNKNOWN,
	CENSUS_SERIALIZED_NO_UPPERCASE_S,
	CENSUS_SERIALIZED_UPPERCASE_S,
	CENSUS_SERIALIZED_STATES,
} census_serialized_status;

typedef struct {
	uint8_t form;
	uint8_t value;
	uint8_t filter;
	uint8_t serialized;
} census_call_argument;

/* Shapes are byte-array hash keys and contain only closed categories. */
_Static_assert(sizeof(census_call_argument) == 4, "Unexpected padding in Census call argument");
_Static_assert(CENSUS_FILTER_COUNT <= UINT8_MAX, "Census filter does not fit in a call shape");

typedef enum {
	CENSUS_SYMBOL_CLASS,
	CENSUS_SYMBOL_INTERFACE,
	CENSUS_SYMBOL_TRAIT,
	CENSUS_SYMBOL_ENUM,
	CENSUS_SYMBOL_CONSTANT,
	CENSUS_SYMBOL_CLASS_CONSTANT,
	CENSUS_SYMBOL_ATTRIBUTE,
	CENSUS_SYMBOL_PROPERTY,
	CENSUS_SYMBOL_VARIABLE,
	CENSUS_SYMBOL_STREAM_WRAPPER,
	CENSUS_SYMBOL_STREAM_FILTER,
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
	CENSUS_SYMBOL_WRITE,
	CENSUS_SYMBOL_ISSET,
	CENSUS_SYMBOL_UNSET,
	CENSUS_SYMBOL_REFERENCE,
	CENSUS_SYMBOL_USE_COUNT,
} census_symbol_use;

#define CENSUS_SYNTAX_RULES(X) \
	X(CAST_INT, "(int)") \
	X(CAST_INTEGER, "(integer)") \
	X(CAST_BOOL, "(bool)") \
	X(CAST_BOOLEAN, "(boolean)") \
	X(CAST_FLOAT, "(float)") \
	X(CAST_DOUBLE, "(double)") \
	X(CAST_STRING, "(string)") \
	X(CAST_BINARY, "(binary)") \
	X(STRICT_ON, "declare(strict_types=1)") \
	X(STRICT_OFF, "declare(strict_types=0)") \
	X(STRICT_OMITTED, "declare(strict_types omitted)") \
	X(NAMESPACE, "namespace") \
	X(USE_CLASS, "use_class") \
	X(USE_FUNCTION, "use_function") \
	X(USE_CONST, "use_const") \
	X(SHORT_ARRAY, "short_array") \
	X(LONG_ARRAY, "array()") \
	X(LIST, "list()") \
	X(SHORT_DESTRUCTURING, "short_destructuring") \
	X(FOREACH_LIST, "foreach_list()") \
	X(FOREACH_SHORT, "foreach_short_destructuring") \
	X(CASE_COLON, "case:") \
	X(CASE_SEMICOLON, "case;") \
	X(DEFAULT_COLON, "default:") \
	X(DEFAULT_SEMICOLON, "default;") \
	X(BACKTICKS, "backticks") \
	X(NEW_NO_PARENS, "new_without_parentheses") \
	X(NEW_PARENS, "new_with_parentheses") \
	X(MATCH, "match") \
	X(SWITCH, "switch") \
	X(RETURN_FINALLY, "return_in_finally") \
	X(TRY, "try") \
	X(FINALLY, "finally") \
	X(THROW, "throw") \
	X(GOTO, "goto") \
	X(YIELD, "yield") \
	X(YIELD_FROM, "yield_from") \
	X(REF_ASSIGN, "reference_assignment") \
	X(REF_PARAM, "reference_parameter") \
	X(REF_RETURN, "reference_return") \
	X(ATTRIBUTE, "attribute") \
	X(GROUPED_PROPERTY, "attribute_grouped_property") \
	X(GROUPED_CONSTANT, "attribute_grouped_constant") \
	X(HOOK, "property_hook") \
	X(PROMOTION, "constructor_promotion") \
	X(NAMED_ARG, "named_argument") \
	X(UNPACK_ARG, "argument_unpack") \
	X(FIRST_CLASS_CALLABLE, "first_class_callable") \
	X(DYNAMIC_CALL, "dynamic_function_call") \
	X(DYNAMIC_CLASS, "dynamic_class_name") \
	X(VARIABLE_VARIABLE, "variable_variable") \
	X(EVAL, "eval") \
	X(SILENCE, "error_suppression") \
	X(MAGIC_NAMESPACE, "__NAMESPACE__") \
	X(NAMESPACE_CONCAT, "namespace_string_concat") \
	X(INCLUDE, "include") \
	X(REQUIRE, "require") \
	X(INCLUDE_ONCE, "include_once") \
	X(REQUIRE_ONCE, "require_once") \
	X(STRICT_COMPARE, "strict_comparison") \
	X(LOOSE_COMPARE, "loose_comparison") \
	X(NULLSAFE, "nullsafe_access") \
	X(ANON_CLASS, "anonymous_class") \
	X(CLOSURE, "closure") \
	X(ARROW, "arrow_function") \
	X(ENUM, "enum") \
	X(FIBER_TYPE, "fiber_type_reference")

typedef enum {
#define CENSUS_SYNTAX_ID(id, name) CENSUS_SYNTAX_##id,
	CENSUS_SYNTAX_RULES(CENSUS_SYNTAX_ID)
#undef CENSUS_SYNTAX_ID
	CENSUS_SYNTAX_COUNT,
} census_syntax;

#define CENSUS_KEYWORD_CANDIDATES(X) \
	X(LET, "let") \
	X(IS, "is") \
	X(IN, "in") \
	X(OUT, "out") \
	X(INOUT, "inout") \
	X(NAMESPACE, "namespace") \
	X(READONLY, "readonly") \
	X(UNDERSCORE, "_")

enum {
#define CENSUS_KEYWORD_ID(id, name) CENSUS_KEYWORD_##id,
	CENSUS_KEYWORD_CANDIDATES(CENSUS_KEYWORD_ID)
#undef CENSUS_KEYWORD_ID
	CENSUS_KEYWORD_COUNT,
};

#define CENSUS_KEYWORD_CONTEXTS(X) \
	X(CLASS_ALIAS, "class_alias", "") \
	X(CLASS_CONSTANT, "class_constant", "_exact") \
	X(INTERFACE_CONSTANT, "interface_constant", "_exact") \
	X(TRAIT_CONSTANT, "trait_constant", "_exact") \
	X(ENUM_CONSTANT, "enum_constant", "_exact") \
	X(ENUM_CASE, "enum_case_declaration", "") \
	X(CLASS, "class_declaration", "") \
	X(CLASS_IMPORT, "class_import_alias", "") \
	X(CONSTANT, "constant_declaration", "") \
	X(CONSTANT_IMPORT, "constant_import_alias", "") \
	X(ENUM, "enum_declaration", "") \
	X(FUNCTION, "function_declaration", "") \
	X(FUNCTION_IMPORT, "function_import_alias", "") \
	X(INTERFACE, "interface_declaration", "") \
	X(METHOD, "method_declaration", "") \
	X(NAMESPACE, "namespace_component", "") \
	X(TRAIT, "trait_declaration", "")

typedef enum {
#define CENSUS_KEYWORD_CONTEXT_ID(id, name, exact_suffix) CENSUS_KEYWORD_CONTEXT_##id,
	CENSUS_KEYWORD_CONTEXTS(CENSUS_KEYWORD_CONTEXT_ID)
#undef CENSUS_KEYWORD_CONTEXT_ID
	CENSUS_KEYWORD_CONTEXT_COUNT,
} census_keyword_context;

enum {
	CENSUS_KEYWORD_EXACT,
	CENSUS_KEYWORD_CASE_VARIANT,
	CENSUS_KEYWORD_CASE_COUNT,
};

enum {
	CENSUS_GROUPED_PROPERTY,
	CENSUS_GROUPED_CLASS_CONSTANT,
	CENSUS_GROUPED_TARGETS,
	CENSUS_BUCKET_COUNT = 7,
};

typedef enum {
	CENSUS_OFFSET_READ,
	CENSUS_OFFSET_WRITE,
	CENSUS_OFFSET_ISSET,
	CENSUS_OFFSET_UNSET,
	CENSUS_OFFSET_REFERENCE,
	CENSUS_OFFSET_KEY_EXISTS,
	CENSUS_OFFSET_OPERATIONS,
} census_offset_operation;

typedef enum {
	CENSUS_TYPE_UNKNOWN,
	CENSUS_TYPE_NULL,
	CENSUS_TYPE_BOOL,
	CENSUS_TYPE_INT,
	CENSUS_TYPE_FLOAT,
	CENSUS_TYPE_STRING,
	CENSUS_TYPE_ARRAY,
	CENSUS_TYPE_OBJECT,
	CENSUS_TYPE_COUNT,
} census_value_type;

typedef enum {
	CENSUS_EVIDENCE_UNKNOWN,
	CENSUS_EVIDENCE_NO,
	CENSUS_EVIDENCE_YES,
} census_evidence;

typedef struct {
	uint8_t return_types;
	uint8_t direct_output;
	uint8_t transitive_output;
	uint8_t fallthrough;
} census_callback_effect;

typedef enum {
	CENSUS_OBJECT_RELATION_UNKNOWN,
	CENSUS_OBJECT_RELATION_SAME_CLASS,
	CENSUS_OBJECT_RELATION_SUBCLASS,
	CENSUS_OBJECT_RELATION_UNRELATED,
	CENSUS_OBJECT_RELATION_COUNT,
} census_object_relation;

typedef enum {
	CENSUS_MEMBER_DEFAULT_UNKNOWN,
	CENSUS_MEMBER_DEFAULT_ABSENT,
	CENSUS_MEMBER_DEFAULT_IMPLICIT_NULL,
	CENSUS_MEMBER_DEFAULT_EXPLICIT,
	CENSUS_MEMBER_DEFAULT_COUNT,
} census_member_default;

typedef struct {
	uint8_t member_static;
	uint8_t object_relation;
	uint8_t member_exists;
	uint8_t default_value;
} census_reflection_member;

typedef enum {
	CENSUS_REFLECTION_NONE,
	CENSUS_REFLECTION_CONSTANT,
	CENSUS_REFLECTION_PROPERTY_DEFAULT,
	CENSUS_REFLECTION_PROPERTY_SETTER,
} census_reflection_kind;

typedef union {
	census_callback_effect callback;
	census_reflection_member reflection;
} census_call_relation;

_Static_assert(sizeof(census_call_relation) == 4, "Unexpected padding in Census call relation");

enum {
	CENSUS_INCREMENT,
	CENSUS_DECREMENT,
	CENSUS_INCREMENT_OPERATORS,
};

enum {
	CENSUS_INCREMENT_NO_TRAIT,
	CENSUS_INCREMENT_NUMERIC_STRING,
	CENSUS_INCREMENT_NONNUMERIC_STRING,
	CENSUS_INCREMENT_TRAITS,
};

typedef enum {
	CENSUS_GUARD_NONE,
	CENSUS_GUARD_PHP_VERSION,
	CENSUS_GUARD_FUNCTION_EXISTS,
	CENSUS_GUARD_EXTENSION_LOADED,
	CENSUS_GUARD_CLASS_EXISTS,
	CENSUS_GUARD_MEMBER_EXISTS,
	CENSUS_GUARD_COUNT,
} census_guard;

typedef enum {
	CENSUS_DECLARATION_GLOBAL_CONSTANT,
	CENSUS_DECLARATION_CLASS_CONSTANT,
	CENSUS_DECLARATION_DEFINE,
	CENSUS_DECLARATION_KINDS,
} census_declaration_kind;

typedef enum {
	CENSUS_OVERLAP_UNKNOWN,
	CENSUS_OVERLAP_SAME_PATH,
	CENSUS_OVERLAP_EXCLUSIVE_PATHS,
	CENSUS_OVERLAP_KINDS,
} census_overlap;

typedef struct {
	const zend_ast *parent;
	const zend_ast *previous_statement;
	census_offset_operation offset_operation;
	uint32_t class_flags;
	bool in_finally;
	bool destructuring;
} census_syntax_context;

typedef enum {
	CENSUS_DECL_TYPE_UNKNOWN,
	CENSUS_DECL_TYPE_NULL,
	CENSUS_DECL_TYPE_BOOL,
	CENSUS_DECL_TYPE_INT,
	CENSUS_DECL_TYPE_FLOAT,
	CENSUS_DECL_TYPE_STRING,
	CENSUS_DECL_TYPE_ARRAY,
	CENSUS_DECL_TYPE_OBJECT,
	CENSUS_DECL_TYPE_RESOURCE,
	CENSUS_DECL_TYPE_CALLABLE,
	CENSUS_DECL_TYPE_ITERABLE,
	CENSUS_DECL_TYPE_MIXED,
	CENSUS_DECL_TYPE_VOID,
	CENSUS_DECL_TYPE_NEVER,
	CENSUS_DECL_TYPE_SELF,
	CENSUS_DECL_TYPE_STATIC,
	CENSUS_DECL_TYPE_NULLABLE,
	CENSUS_DECL_TYPE_UNION,
	CENSUS_DECL_TYPE_INTERSECTION,
	CENSUS_DECL_TYPE_DNF,
	CENSUS_DECL_TYPE_UNTYPED,
	CENSUS_DECL_TYPE_USER_DEFINED,
	CENSUS_DECL_TYPE_INTERNAL_CLASS,
	CENSUS_DECL_TYPE_COUNT,
} census_decl_type;

typedef enum {
	CENSUS_TYPE_PARAMETER,
	CENSUS_TYPE_RETURN,
	CENSUS_TYPE_PROPERTY,
	CENSUS_TYPE_CLASS_CONSTANT,
	CENSUS_TYPE_SLOTS,
} census_type_slot;

typedef enum {
	CENSUS_PSR4_COMPLIANT,
	CENSUS_PSR4_NONCOMPLIANT,
	CENSUS_PSR4_NOT_MAPPED,
	CENSUS_PSR4_UNRESOLVED,
	CENSUS_PSR4_STATES,
} census_psr4_status;

typedef struct census_psr4 census_psr4;

typedef struct {
	uint64_t words[2];
} census_extension_set;

typedef struct {
	HashTable namespaces;
	HashTable declarations;
	HashTable properties;
	HashTable magic_bodies;
	size_t files;
	size_t lines;
	size_t namespaced_files;
	size_t global_files;
	size_t psr4[CENSUS_PSR4_STATES];
	size_t types[CENSUS_TYPE_SLOTS][CENSUS_DECL_TYPE_COUNT];
	bool named_namespace;
	bool global_namespace;
} census_architecture;

typedef struct {
	size_t syntax[CENSUS_SYNTAX_COUNT];
	size_t grouped_attributes[CENSUS_GROUPED_TARGETS][CENSUS_BUCKET_COUNT];
	size_t array_offsets[CENSUS_OFFSET_OPERATIONS][CENSUS_TYPE_COUNT][CENSUS_TYPE_COUNT];
	size_t increments[CENSUS_INCREMENT_OPERATORS][CENSUS_TYPE_COUNT][CENSUS_INCREMENT_TRAITS];
	size_t guards[CENSUS_GUARD_COUNT];
	size_t redeclarations[CENSUS_DECLARATION_KINDS][CENSUS_DECLARATION_KINDS][CENSUS_OVERLAP_KINDS];
	bool saw_strict_types;
	size_t keyword_matches[CENSUS_KEYWORD_COUNT][CENSUS_KEYWORD_CONTEXT_COUNT][CENSUS_KEYWORD_CASE_COUNT];
	size_t unresolved_calls;
	size_t class_names[CENSUS_OPERAND_COUNT][CENSUS_NAME_FORM_COUNT][CENSUS_IMPORT_COUNT][CENSUS_CLASS_NAME_STATES];
	HashTable call_shapes;
	HashTable symbol_uses;
	census_architecture architecture;
	census_extension_set referenced_extensions;
} census_source_facts;

typedef enum {
	CENSUS_SOURCE_PARSED,
	CENSUS_SOURCE_PARSE_FAILED,
	CENSUS_SOURCE_LIMIT_REACHED,
} census_source_status;

/* Add facts from one source only after the parse and AST walk succeed. */
census_source_status php_cli_census_scan_source(zend_string *source, census_source_facts *facts,
	const zend_string *path, const census_psr4 *psr4);
census_serialized_status php_cli_census_serialized_payload(const zend_string *input);
const zend_internal_function *php_cli_census_signature(const char *name, size_t length);
const zend_class_entry *php_cli_census_class(const char *name, size_t length);
const zend_internal_function *php_cli_census_method(const zend_class_entry *ce, const char *name, size_t length);
typedef struct {
	const char *name;
	const char *default_expression;
} census_catalogue_parameter;

typedef struct {
	const char *name;
	const char *driver;
	const char *replacement;
	const census_catalogue_parameter *parameters;
	uint8_t count;
	uint8_t required;
} census_catalogue_method;

typedef struct {
	const zend_arg_info *runtime;
	const census_catalogue_parameter *catalogue;
	uint32_t count;
	uint32_t required;
	bool variadic;
} census_call_parameters;

static zend_always_inline census_call_parameters php_cli_census_runtime_parameters(const zend_internal_function *fn)
{
	return (census_call_parameters) {
		.runtime = fn->arg_info,
		.count = fn->num_args,
		.required = fn->required_num_args,
		.variadic = (fn->fn_flags & ZEND_ACC_VARIADIC) != 0,
	};
}

static zend_always_inline census_call_parameters php_cli_census_catalogue_parameters(const census_catalogue_method *method)
{
	return (census_call_parameters) {
		.catalogue = method->parameters,
		.count = method->count,
		.required = method->required,
	};
}

const census_catalogue_method *php_cli_census_catalogue_method(const char *receiver, size_t receiver_length,
	const char *method, size_t method_length);
const char *php_cli_census_catalogue_constant(const zend_string *receiver, const zend_string *member);
void php_cli_census_catalogue_rules(zval *methods, zval *class_constants, zval *method_catalogue, zval *constant_catalogue);
census_reflection_kind php_cli_census_reflection_method(const zend_class_entry *receiver, const zend_internal_function *method);
void php_cli_census_reflection_rules(zval *vocabulary);
bool php_cli_census_class_constant(const zend_class_entry *ce, zend_string *name);
const zend_property_info *php_cli_census_property(const zend_class_entry *ce, zend_string *name);
zend_string *php_cli_census_property_name(const zend_class_entry *ce, const zend_string *name);
bool php_cli_census_variable(zend_string *name);
zend_string *php_cli_census_stream_wrapper(const zend_string *path);
census_filter php_cli_census_stream_filter(const zend_string *name);
const char *php_cli_census_filter_name(census_filter filter);
int php_cli_census_filter_parameter(const zend_internal_function *signature);
const zend_constant *php_cli_census_constant(zend_string *name);
bool php_cli_census_attribute(const zend_class_entry *ce);
census_symbol_family php_cli_census_class_family(const zend_class_entry *ce);
zend_string *php_cli_census_member_name(const zend_class_entry *ce, const zend_string *name);
extern const char *const php_cli_census_symbol_families[CENSUS_SYMBOL_FAMILY_COUNT];
extern const char *const php_cli_census_symbol_uses[CENSUS_SYMBOL_USE_COUNT];
void php_cli_census_api_rules(zval *report);
void php_cli_census_report_rules(zval *report);
void php_cli_census_architecture_init(census_architecture *architecture);
void php_cli_census_architecture_destroy(census_architecture *architecture);
void php_cli_census_architecture_merge(census_architecture *target, const census_architecture *file,
	const zend_string *source);
void php_cli_census_architecture_namespace(census_architecture *architecture, zend_string *name);
void php_cli_census_architecture_decl(census_architecture *architecture, const zend_ast_decl *decl,
	bool namespaced, const zend_class_entry *ancestor, const zend_class_entry *const *interfaces,
	size_t interface_count);
void php_cli_census_architecture_property(census_architecture *architecture, census_decl_type type,
	uint32_t flags, const zend_ast *value, zend_ast *hooks, bool promoted);
int php_cli_census_magic_method(const zend_string *name);
void php_cli_census_architecture_magic(census_architecture *architecture, int method,
	uint32_t return_types, const zend_ast *body, bool has_goto);
void php_cli_census_architecture_report(zval *report, census_architecture *architecture);
void php_cli_census_architecture_rules(zval *rules);
void php_cli_census_ini_domains(zval *domains);
extern const char *const php_cli_census_syntax_names[CENSUS_SYNTAX_COUNT];
extern const char *const php_cli_census_keywords[CENSUS_KEYWORD_COUNT];
extern const char *const php_cli_census_keyword_contexts[CENSUS_KEYWORD_CONTEXT_COUNT][CENSUS_KEYWORD_CASE_COUNT];
void php_cli_census_record_keyword(census_source_facts *facts, census_keyword_context context,
	const char *text, size_t length);
const zend_string *php_cli_census_namespace_suffix(const zend_ast *ast);
void php_cli_census_syntax_token(census_source_facts *facts, int token, const char *text, size_t length);
void php_cli_census_syntax_node(census_source_facts *facts, zend_ast *ast, census_syntax_context context);
census_syntax_context php_cli_census_syntax_child(zend_ast *parent, uint32_t child_index, census_syntax_context context);
unsigned int php_cli_census_bucket_index(size_t count);
extern const char *const php_cli_census_bucket_labels[CENSUS_BUCKET_COUNT];
const char *php_cli_census_bucket(size_t count);
void php_cli_census_environment(zval *environment, const zend_string *configuration);
void php_cli_census_extension_environment(zval *extensions);
bool php_cli_census_extension_add(census_extension_set *extensions, const char *name, size_t length);
void php_cli_census_extension_module(census_extension_set *extensions, const zend_module_entry *module);
void php_cli_census_extension_constant(census_extension_set *extensions, const zend_constant *constant);
void php_cli_census_extension_merge(census_extension_set *target, const census_extension_set *source);
void php_cli_census_extension_report(zval *result, const census_extension_set *extensions);
void php_cli_census_extension_catalogue(zval *vocabulary);

typedef struct {
	HashTable roots;
	HashTable ancestors;
	HashTable releases;
	HashTable dependency_psr4;
	census_psr4 *application_psr4;
	zval autoload;
	census_extension_set required_extensions;
	size_t unknown_packages;
	bool available;
	bool requirements_measured;
} census_composer;

void php_cli_census_composer_init(census_composer *composer, int root);
void php_cli_census_composer_destroy(census_composer *composer);
void php_cli_census_composer_report(zval *report, const census_composer *composer);
void php_cli_census_composer_rules(zval *rules);
bool php_cli_census_composer_verify(census_composer *composer, zend_string *path, int directory);
census_psr4_status php_cli_census_psr4_class(const census_psr4 *psr4, const zend_string *path,
	const zend_string *namespace_name, zend_string *name);
int php_cli_census_open_directory(int root, const char *path);
zend_string *php_cli_census_read_file(int directory, const char *filename, size_t limit);
bool php_cli_census_write_json(zval *document);
bool php_cli_census_collect(const char *path, const char *period, const char *dedup_id, zval *report);
bool php_cli_census_valid_period(const char *period);
bool php_cli_census_valid_id(const char *id);
bool php_cli_census_receiver_available(int root, const census_remote_transport *remote);
census_upload_status php_cli_census_exchange(int root, const census_remote_transport *remote,
	const unsigned char token[CENSUS_TOKEN_LENGTH], const char *dedup_id, const census_upload_slot *lease,
	const zend_string *report, census_upload_slot *reply);
int php_cli_census_workflow(int argc, char *const argv[], const census_remote_transport *remote);
int php_cli_census_run(int argc, char *const argv[], const census_remote_transport *remote);

#ifdef PHP_CENSUS_HTTPS_ENDPOINT
extern const census_remote_transport php_cli_census_https;
int php_cli_with_census_remote(int argc, char *argv[], const census_remote_transport *remote);
#endif

#endif
