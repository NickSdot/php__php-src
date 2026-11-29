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
#include "php_main.h"
#include "php_cli_census.h"
#include "ext/json/php_json.h"
#include "zend_hrtime.h"
#include "zend_smart_str.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
	CENSUS_MAX_SOURCE_BYTES = 4 * 1024 * 1024,
	CENSUS_MAX_INI_BYTES = 128 * 1024,
	CENSUS_MAX_ENTRIES = 100000,
	CENSUS_MAX_DIRECTORY_DEPTH = 64,
	CENSUS_MAX_SECONDS = 30,
};

typedef struct {
	size_t discovered;
	size_t parsed;
	size_t failed;
	size_t skipped;
	bool measured;
	census_source_facts facts;
} census_scan;

typedef struct {
	zend_hrtime_t deadline;
	HashTable seen_files;
	size_t entries;
	bool limit_reached;
	census_composer composer;
} census_collection;

static bool census_php_file(const char *name)
{
	const char *extension = strrchr(name, '.');
	return extension && zend_binary_strcasecmp(extension, strlen(extension), ZEND_STRL(".php")) == 0;
}

static bool census_excluded_directory(const char *name)
{
	return strcmp(name, ".git") == 0 || strcmp(name, ".hg") == 0 || strcmp(name, ".svn") == 0;
}

/* Read no more than the original size plus one byte to detect concurrent growth. */
static zend_string *census_read_source(int file, size_t size)
{
	zend_string *source = zend_string_alloc(size, false);
	size_t used = 0;
	while (used <= size) {
		ssize_t bytes = read(file, ZSTR_VAL(source) + used, size + 1 - used);
		if (bytes < 0 && errno == EINTR) {
			continue;
		}
		if (bytes < 0) {
			zend_string_release(source);
			return NULL;
		}
		if (bytes == 0) {
			ZSTR_LEN(source) = used;
			ZSTR_VAL(source)[used] = '\0';
			return source;
		}
		used += (size_t) bytes;
	}
	zend_string_release(source);
	return NULL;
}

static int census_open_regular(int directory, const char *name, struct stat *metadata, size_t limit)
{
	int file = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (file != -1 && (fstat(file, metadata) == -1 || !S_ISREG(metadata->st_mode)
			|| metadata->st_size < 0 || (uintmax_t) metadata->st_size > limit)) {
		close(file);
		return -1;
	}
	return file;
}

int php_cli_census_open_directory(int root, const char *path)
{
	const int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
	int directory = openat(root, ".", flags);
	while (directory != -1 && *path) {
		const char *separator = strchr(path, '/');
		const size_t length = separator ? (size_t) (separator - path) : strlen(path);
		char component[256];
		if (length == 0 || length >= sizeof(component)
				|| (length == 1 && path[0] == '.') || (length == 2 && memcmp(path, "..", 2) == 0)) {
			close(directory);
			return -1;
		}
		memcpy(component, path, length);
		component[length] = '\0';
		const int child = openat(directory, component, flags);
		close(directory);
		directory = child;
		if (!separator) {
			break;
		}
		path = separator + 1;
	}
	return directory;
}

zend_string *php_cli_census_read_file(int directory, const char *name, size_t limit)
{
	struct stat metadata;
	if (fstatat(directory, name, &metadata, AT_SYMLINK_NOFOLLOW) == -1
			|| !S_ISREG(metadata.st_mode)) {
		return NULL;
	}
	int file = census_open_regular(directory, name, &metadata, limit);
	if (file == -1) {
		return NULL;
	}
	zend_string *source = census_read_source(file, metadata.st_size);
	close(file);
	return source;
}

static void census_scan_file(census_collection *collection, census_scan *scan, int directory, const char *name,
		const zend_string *path, const census_psr4 *psr4)
{
	scan->discovered++;
	struct stat metadata;
	int file = census_open_regular(directory, name, &metadata, CENSUS_MAX_SOURCE_BYTES);
	if (file == -1) {
		scan->skipped++;
		return;
	}

	char key[2 * sizeof(uintmax_t) * 3 + 2];
	size_t key_length = snprintf(key, sizeof(key), "%" PRIuMAX ":%" PRIuMAX,
		(uintmax_t) metadata.st_dev, (uintmax_t) metadata.st_ino);
	if (zend_hash_str_exists(&collection->seen_files, key, key_length)) {
		close(file);
		scan->skipped++;
		return;
	}

	zend_string *source = census_read_source(file, metadata.st_size);
	close(file);
	if (!source) {
		scan->skipped++;
		return;
	}
	zend_hash_str_add_empty_element(&collection->seen_files, key, key_length);

	census_source_status status = php_cli_census_scan_source(source, &scan->facts, path, psr4);
	zend_string_release(source);
	switch (status) {
		case CENSUS_SOURCE_PARSED:
			scan->parsed++;
			break;
		case CENSUS_SOURCE_PARSE_FAILED:
			scan->failed++;
			break;
		case CENSUS_SOURCE_LIMIT_REACHED:
			scan->skipped++;
			break;
	}
}

/* Takes ownership of directory, including if fdopendir() fails. */
static void census_scan_directory(census_collection *collection, census_scan *scan, int directory,
		zend_string *path, unsigned int depth, bool dependency_pass, bool in_scope, const census_psr4 *psr4)
{
	if (in_scope) {
		scan->measured = true;
	}
	if (dependency_pass && in_scope && php_cli_census_composer_verify(&collection->composer, path, directory)) {
		close(directory);
		return;
	}

	DIR *entries = fdopendir(directory);
	if (!entries) {
		close(directory);
		scan->skipped++;
		return;
	}
	const bool track_paths = psr4 || zend_hash_num_elements(&collection->composer.roots) != 0;
	while (!collection->limit_reached) {
		errno = 0;
		const struct dirent *entry = readdir(entries);
		if (!entry) {
			scan->skipped += errno != 0;
			break;
		}
		const char *name = entry->d_name;
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || census_excluded_directory(name)) {
			continue;
		}
		if (++collection->entries > CENSUS_MAX_ENTRIES || zend_hrtime() >= collection->deadline) {
			collection->limit_reached = true;
			scan->skipped++;
			break;
		}

		zend_string *child_path = NULL;
		bool root = false;
		if (track_paths) {
			child_path = path
				? zend_string_concat3(ZSTR_VAL(path), ZSTR_LEN(path), "/", 1, name, strlen(name))
				: zend_string_init(name, strlen(name), false);
			root = zend_hash_exists(&collection->composer.roots, child_path);
			if ((!dependency_pass && root) || (dependency_pass && !in_scope && !root
					&& !zend_hash_exists(&collection->composer.ancestors, child_path))) {
				zend_string_release(child_path);
				continue;
			}
		}

		struct stat metadata;
		if (fstatat(directory, name, &metadata, AT_SYMLINK_NOFOLLOW) == -1) {
			scan->skipped++;
		} else if (S_ISDIR(metadata.st_mode)) {
			int child = depth < CENSUS_MAX_DIRECTORY_DEPTH
				? openat(directory, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
				: -1;
			if (child == -1) {
				scan->skipped++;
			} else {
				const census_psr4 *child_psr4 = dependency_pass && root
					? zend_hash_find_ptr(&collection->composer.dependency_psr4, child_path) : psr4;
				census_scan_directory(collection, scan, child, child_path, depth + 1,
					dependency_pass, in_scope || root, child_psr4);
			}
		} else if (dependency_pass && !in_scope) {
			/* An observed dependency path disappeared or changed kind. */
			scan->skipped++;
		} else if (S_ISREG(metadata.st_mode) && census_php_file(name)) {
			census_scan_file(collection, scan, directory, name, child_path, psr4);
		} else {
			scan->skipped++;
		}
		if (child_path) {
			zend_string_release(child_path);
		}
	}
	closedir(entries);
}

static void census_scan_init(census_scan *scan)
{
	zend_hash_init(&scan->facts.call_shapes, 0, NULL, NULL, false);
	zend_hash_init(&scan->facts.symbol_uses, 0, NULL, NULL, false);
	php_cli_census_architecture_init(&scan->facts.architecture);
}

static void census_scan_destroy(census_scan *scan)
{
	php_cli_census_architecture_destroy(&scan->facts.architecture);
	zend_hash_destroy(&scan->facts.symbol_uses);
	zend_hash_destroy(&scan->facts.call_shapes);
}

const char *const php_cli_census_bucket_labels[CENSUS_BUCKET_COUNT] = {
	"0", "1", "2-5", "6-20", "21-100", "101-500", "501+",
};

unsigned int php_cli_census_bucket_index(size_t count)
{
	static const size_t maxima[CENSUS_BUCKET_COUNT - 1] = {0, 1, 5, 20, 100, 500};
	for (unsigned int i = 0; i < CENSUS_BUCKET_COUNT - 1; i++) {
		if (count <= maxima[i]) {
			return i;
		}
	}
	return CENSUS_BUCKET_COUNT - 1;
}

const char *php_cli_census_bucket(size_t count)
{
	return php_cli_census_bucket_labels[php_cli_census_bucket_index(count)];
}

static int census_compare_calls(Bucket *left, Bucket *right)
{
	return zend_binary_strcmp(ZSTR_VAL(left->key), ZSTR_LEN(left->key),
		ZSTR_VAL(right->key), ZSTR_LEN(right->key));
}

static const char *const census_argument_forms[] = {
	[CENSUS_ARG_OMITTED] = "omitted",
	[CENSUS_ARG_POSITIONAL] = "positional",
	[CENSUS_ARG_NAMED] = "named",
};
static const struct {
	const char *type;
	const char *trait;
	const char *expression;
} census_argument_values[] = {
	[CENSUS_VALUE_UNKNOWN] = {"unknown", NULL, "unknown"},
	[CENSUS_VALUE_STRING_EMPTY] = {"string", "zero_bytes", "literal"},
	[CENSUS_VALUE_STRING_ONE_BYTE] = {"string", "one_byte", "literal"},
	[CENSUS_VALUE_STRING_MULTIPLE_BYTES] = {"string", "multiple_bytes", "literal"},
	[CENSUS_VALUE_FALSE] = {"bool", "false", "literal"},
	[CENSUS_VALUE_TRUE] = {"bool", "true", "literal"},
	[CENSUS_VALUE_CLASS_NAME] = {"string", NULL, "class_constant"},
	[CENSUS_VALUE_NULL] = {"null", "null", "literal"},
	[CENSUS_VALUE_NEGATIVE_INT] = {"int", "integer_negative", "literal"},
	[CENSUS_VALUE_ZERO_INT] = {"int", "integer_zero", "literal"},
	[CENSUS_VALUE_SMALL_POSITIVE_INT] = {"int", "integer_1_255", "literal"},
	[CENSUS_VALUE_LARGE_POSITIVE_INT] = {"int", "integer_above_255", "literal"},
	[CENSUS_VALUE_FLOAT] = {"float", NULL, "literal"},
	[CENSUS_VALUE_ARRAY] = {"array", NULL, "array"},
	[CENSUS_VALUE_VARIABLE] = {"unknown", NULL, "variable"},
	[CENSUS_VALUE_CONSTANT] = {"unknown", NULL, "constant"},
	[CENSUS_VALUE_CALL] = {"unknown", NULL, "call"},
	[CENSUS_VALUE_PROPERTY] = {"unknown", NULL, "property"},
	[CENSUS_VALUE_CLOSURE] = {"object", "closure", "closure"},
	[CENSUS_VALUE_NEW] = {"object", NULL, "new"},
	[CENSUS_VALUE_CAST_NULL] = {"null", NULL, "operator"},
	[CENSUS_VALUE_CAST_BOOL] = {"bool", NULL, "operator"},
	[CENSUS_VALUE_CAST_INT] = {"int", NULL, "operator"},
	[CENSUS_VALUE_CAST_FLOAT] = {"float", NULL, "operator"},
	[CENSUS_VALUE_CAST_STRING] = {"string", NULL, "operator"},
	[CENSUS_VALUE_CAST_ARRAY] = {"array", NULL, "operator"},
	[CENSUS_VALUE_CAST_OBJECT] = {"object", NULL, "operator"},
};

static void census_add_argument_value(zval *argument, unsigned int value)
{
	zval types, traits;
	array_init(&types);
	array_init(&traits);
	add_next_index_string(&types, census_argument_values[value].type);
	if (census_argument_values[value].trait) {
		add_next_index_string(&traits, census_argument_values[value].trait);
	}
	add_assoc_zval(argument, "types", &types);
	add_assoc_zval(argument, "traits", &traits);
	add_assoc_string(argument, "expression", census_argument_values[value].expression);
}

static const char *const census_serialized_traits[CENSUS_SERIALIZED_STATES] = {
	[CENSUS_SERIALIZED_NO_UPPERCASE_S] = "serialized_no_uppercase_s",
	[CENSUS_SERIALIZED_UPPERCASE_S] = "serialized_uppercase_s",
};

static void census_report_argument(zval *argument, census_call_argument fact, const char *name)
{
	array_init(argument);
	add_assoc_string(argument, "parameter", name);
	add_assoc_string(argument, "form", census_argument_forms[fact.form]);
	if (fact.form == CENSUS_ARG_OMITTED) {
		return;
	}

	census_add_argument_value(argument, fact.value);
	if (fact.serialized != CENSUS_SERIALIZED_UNKNOWN) {
		zval *traits = zend_hash_str_find(Z_ARRVAL_P(argument), ZEND_STRL("traits"));
		add_next_index_string(traits, census_serialized_traits[fact.serialized]);
	}
	if (fact.filter != CENSUS_FILTER_NONE) {
		add_assoc_string(argument, "public_selector", php_cli_census_filter_name(fact.filter));
	}
}

static zval *census_call_entry(zval *calls_by_name, const char *name, size_t length)
{
	zval *entry = zend_hash_str_find(Z_ARRVAL_P(calls_by_name), name, length);
	if (entry) {
		return entry;
	}

	zval value, calls, other_uses;
	array_init(&value);
	array_init(&calls);
	object_init(&other_uses);
	add_assoc_zval(&value, "calls", &calls);
	add_assoc_zval(&value, "other_uses", &other_uses);
	return zend_hash_str_add_new(Z_ARRVAL_P(calls_by_name), name, length, &value);
}

static const char *const census_result_uses[] = {
	[CENSUS_RESULT_UNKNOWN] = "unknown",
	[CENSUS_RESULT_IGNORED] = "ignored",
	[CENSUS_RESULT_ASSIGNED] = "assigned",
	[CENSUS_RESULT_RETURNED] = "returned",
};

static const char *const census_guard_names[CENSUS_GUARD_COUNT] = {
	[CENSUS_GUARD_PHP_VERSION] = "php_version_check",
	[CENSUS_GUARD_FUNCTION_EXISTS] = "function_exists",
	[CENSUS_GUARD_EXTENSION_LOADED] = "extension_loaded",
	[CENSUS_GUARD_CLASS_EXISTS] = "class_exists",
	[CENSUS_GUARD_MEMBER_EXISTS] = "member_exists",
};

static void census_report_callback(zval *call, const census_callback_effect *effect);
static void census_report_reflection(zval *call, const census_reflection_member *member);

static void census_report_calls(zval *functions, zval *methods, const census_source_facts *facts)
{
	array_init(functions);
	array_init(methods);

	zend_string *key;
	zval *count;
	ZEND_HASH_FOREACH_STR_KEY_VAL(&facts->call_shapes, key, count) {
		const char *name = ZSTR_VAL(key);
		const size_t name_length = strlen(name);
		const char *separator = strstr(name, "::");
		zval *entry = census_call_entry(separator ? methods : functions, name, name_length);
		const unsigned int result_use = (uint8_t) ZSTR_VAL(key)[name_length + 1];
		if (result_use == CENSUS_RESULT_FIRST_CLASS_CALLABLE || result_use == CENSUS_RESULT_STRING_CALLABLE) {
			zval *uses = zend_hash_str_find(Z_ARRVAL_P(entry), ZEND_STRL("other_uses"));
			const char *use = result_use == CENSUS_RESULT_FIRST_CLASS_CALLABLE ? "first_class_callable" : "string_callable";
			add_property_string(uses, use, php_cli_census_bucket(Z_LVAL_P(count)));
			continue;
		}

		const uint8_t guard = (uint8_t) ZSTR_VAL(key)[name_length + 2];
		const uint8_t flags = (uint8_t) ZSTR_VAL(key)[name_length + 3];
		const bool catalogued = (flags & CENSUS_CALL_CATALOGUE) != 0;
		const bool has_callback = (flags & CENSUS_CALL_CALLBACK) != 0;
		const bool has_reflection = (flags & CENSUS_CALL_REFLECTION) != 0;
		census_call_parameters parameters;
		if (catalogued) {
			const char *method = separator + 2;
			const census_catalogue_method *rule = php_cli_census_catalogue_method(name, separator - name,
				method, name_length - (method - name));
			ZEND_ASSERT(rule);
			parameters = php_cli_census_catalogue_parameters(rule);
		} else {
			const zend_internal_function *signature;
			if (separator) {
				const zend_class_entry *receiver = php_cli_census_class(name, separator - name);
				const char *method = separator + 2;
				ZEND_ASSERT(receiver);
				signature = php_cli_census_method(receiver, method, name_length - (method - name));
			} else {
				signature = php_cli_census_signature(name, name_length);
			}
			ZEND_ASSERT(signature);
			parameters = php_cli_census_runtime_parameters(signature);
		}
		const size_t effect_offset = name_length + 1 + CENSUS_CALL_HEADER_BYTES;
		const size_t argument_offset = effect_offset + (has_callback || has_reflection ? sizeof(census_call_relation) : 0);
		const char *argument_bytes = ZSTR_VAL(key) + argument_offset;
		const size_t argument_count = (ZSTR_LEN(key) - argument_offset) / sizeof(census_call_argument);
		zval arguments, row;
		array_init(&arguments);
		for (size_t i = 0; i < argument_count; i++) {
			census_call_argument fact;
			memcpy(&fact, argument_bytes + i * sizeof(fact), sizeof(fact));
			const bool variadic = i >= parameters.count;
			const size_t position = variadic ? parameters.count : i;
			const char *parameter = parameters.runtime ? ZSTR_VAL(parameters.runtime[position].name)
				: parameters.catalogue[position].name;
			zval argument;
			census_report_argument(&argument, fact, parameter);
			if (variadic) {
				add_assoc_long(&argument, "variadic_index", i - position);
			}
			add_next_index_zval(&arguments, &argument);
		}
		array_init(&row);
		add_assoc_string(&row, "count", php_cli_census_bucket(Z_LVAL_P(count)));
		add_assoc_string(&row, "resolution", catalogued ? "possible" : "confirmed");
		add_assoc_zval(&row, "arguments", &arguments);
		add_assoc_string(&row, "result_use", census_result_uses[result_use]);
		if (guard != CENSUS_GUARD_NONE) {
			add_assoc_string(&row, "guard", census_guard_names[guard]);
		}
		if (separator) {
			add_assoc_stringl(&row, "receiver", name, separator - name);
		}
		if (has_callback) {
			census_call_relation relation;
			memcpy(&relation, ZSTR_VAL(key) + effect_offset, sizeof(relation));
			census_report_callback(&row, &relation.callback);
		} else if (has_reflection) {
			census_call_relation relation;
			memcpy(&relation, ZSTR_VAL(key) + effect_offset, sizeof(relation));
			census_report_reflection(&row, &relation.reflection);
		}
		zval *calls = zend_hash_str_find(Z_ARRVAL_P(entry), ZEND_STRL("calls"));
		add_next_index_zval(calls, &row);
	} ZEND_HASH_FOREACH_END();

	if (!zend_hash_num_elements(Z_ARRVAL_P(functions))) {
		convert_to_object(functions);
	}
	if (!zend_hash_num_elements(Z_ARRVAL_P(methods))) {
		convert_to_object(methods);
	}
}

static void census_report_symbols(zval *symbols, const census_source_facts *facts)
{
	zval families[CENSUS_SYMBOL_FAMILY_COUNT];
	for (size_t i = 0; i < CENSUS_SYMBOL_FAMILY_COUNT; i++) {
		array_init(&families[i]);
	}

	zend_string *key;
	zval *count;
	ZEND_HASH_FOREACH_STR_KEY_VAL(&facts->symbol_uses, key, count) {
		const char *bytes = ZSTR_VAL(key);
		const size_t length = ZSTR_LEN(key);
		HashTable *family = Z_ARRVAL(families[(uint8_t) bytes[0]]);
		zval *uses = zend_hash_str_find(family, bytes + 1, length - 2);
		if (!uses) {
			zval value;
			array_init(&value);
			uses = zend_hash_str_add_new(family, bytes + 1, length - 2, &value);
		}
		add_assoc_string(uses, php_cli_census_symbol_uses[(uint8_t) bytes[length - 1]],
			php_cli_census_bucket(Z_LVAL_P(count)));
	} ZEND_HASH_FOREACH_END();

	array_init(symbols);
	for (size_t i = 0; i < CENSUS_SYMBOL_FAMILY_COUNT; i++) {
		if (!zend_hash_num_elements(Z_ARRVAL(families[i]))) {
			convert_to_object(&families[i]);
		}
		add_assoc_zval(symbols, php_cli_census_symbol_families[i], &families[i]);
	}
}

static void census_report_keywords(zval *matches, const census_source_facts *facts)
{
	array_init(matches);
	for (size_t keyword = 0; keyword < CENSUS_KEYWORD_COUNT; keyword++) {
		zval occurrences;
		array_init(&occurrences);
		for (size_t context = 0; context < CENSUS_KEYWORD_CONTEXT_COUNT; context++) {
			for (size_t spelling = 0; spelling < CENSUS_KEYWORD_CASE_COUNT; spelling++) {
				const size_t count = facts->keyword_matches[keyword][context][spelling];
				if (count) {
					add_assoc_string(&occurrences, php_cli_census_keyword_contexts[context][spelling],
						php_cli_census_bucket(count));
				}
			}
		}
		if (zend_hash_num_elements(Z_ARRVAL(occurrences))) {
			add_assoc_zval(matches, php_cli_census_keywords[keyword], &occurrences);
		} else {
			zval_ptr_dtor(&occurrences);
		}
	}
	if (!zend_hash_num_elements(Z_ARRVAL_P(matches))) {
		convert_to_object(matches);
	}
}

static const char *const census_name_operands[] = {
	[CENSUS_OPERAND_NAME] = "name",
	[CENSUS_OPERAND_SELF] = "self",
	[CENSUS_OPERAND_PARENT] = "parent",
	[CENSUS_OPERAND_STATIC] = "static",
	[CENSUS_OPERAND_OBJECT_EXPRESSION] = "object_expression",
};
static const char *const census_name_forms[] = {
	[CENSUS_NAME_NOT_APPLICABLE] = "not_applicable",
	[CENSUS_NAME_UNQUALIFIED] = "unqualified",
	[CENSUS_NAME_QUALIFIED] = "qualified",
	[CENSUS_NAME_FULLY_QUALIFIED] = "fully_qualified",
	[CENSUS_NAME_RELATIVE] = "relative",
};
static const char *const census_name_imports[] = {
	[CENSUS_IMPORT_NONE] = "none",
	[CENSUS_IMPORT_CLASS] = "class",
	[CENSUS_IMPORT_PREFIX] = "prefix",
};
static const char *const census_name_resolutions[] = {
	[CENSUS_CLASS_NAME_UNRESOLVED] = "ambiguous",
	[CENSUS_CLASS_NAME_KNOWN_CLASS] = "known_class",
	[CENSUS_CLASS_NAME_KNOWN_NAMESPACE] = "known_namespace_prefix",
	[CENSUS_CLASS_NAME_STATES] = "unknown",
};

static void census_report_class_names(zval *rows, const census_source_facts *facts)
{
	array_init(rows);
	for (unsigned int operand = 0; operand < CENSUS_OPERAND_COUNT; operand++) {
		for (unsigned int form = 0; form < CENSUS_NAME_FORM_COUNT; form++) {
			for (unsigned int import = 0; import < CENSUS_IMPORT_COUNT; import++) {
				const size_t *counts = facts->class_names[operand][form][import];
				for (unsigned int state = 0; state < CENSUS_CLASS_NAME_STATES; state++) {
					if (counts[state] == 0) {
						continue;
					}
					zval row;
					array_init(&row);
					add_assoc_string(&row, "count", php_cli_census_bucket(counts[state]));
					add_assoc_string(&row, "operand", census_name_operands[operand]);
					add_assoc_string(&row, "name_form", census_name_forms[form]);
					add_assoc_string(&row, "import_match", census_name_imports[import]);
					add_assoc_string(&row, "resolution", census_name_resolutions[
						operand == CENSUS_OPERAND_NAME ? state : CENSUS_CLASS_NAME_STATES]);
					add_next_index_zval(rows, &row);
				}
			}
		}
	}
}

static const char *const census_attribute_targets[CENSUS_GROUPED_TARGETS] = {
	[CENSUS_GROUPED_PROPERTY] = "property",
	[CENSUS_GROUPED_CLASS_CONSTANT] = "class_constant",
};

static void census_report_grouped_attributes(zval *rows, const census_source_facts *facts)
{
	array_init(rows);
	for (size_t target = 0; target < CENSUS_GROUPED_TARGETS; target++) {
		for (size_t bucket = 0; bucket < CENSUS_BUCKET_COUNT; bucket++) {
			const size_t count = facts->grouped_attributes[target][bucket];
			if (count == 0) {
				continue;
			}
			zval row;
			array_init(&row);
			add_assoc_string(&row, "count", php_cli_census_bucket(count));
			add_assoc_string(&row, "target", census_attribute_targets[target]);
			add_assoc_string(&row, "declarations", php_cli_census_bucket_labels[bucket]);
			add_next_index_zval(rows, &row);
		}
	}
}

static const char *const census_offset_operations[CENSUS_OFFSET_OPERATIONS] = {
	[CENSUS_OFFSET_READ] = "read",
	[CENSUS_OFFSET_WRITE] = "write",
	[CENSUS_OFFSET_ISSET] = "isset",
	[CENSUS_OFFSET_UNSET] = "unset",
	[CENSUS_OFFSET_REFERENCE] = "reference",
	[CENSUS_OFFSET_KEY_EXISTS] = "array_key_exists",
};
static const char *const census_offset_types[CENSUS_TYPE_COUNT] = {
	[CENSUS_TYPE_UNKNOWN] = "unknown",
	[CENSUS_TYPE_NULL] = "null",
	[CENSUS_TYPE_BOOL] = "bool",
	[CENSUS_TYPE_INT] = "int",
	[CENSUS_TYPE_FLOAT] = "float",
	[CENSUS_TYPE_STRING] = "string",
	[CENSUS_TYPE_ARRAY] = "array",
	[CENSUS_TYPE_OBJECT] = "object",
};

static void census_report_evidence(zval *row, const char *name, census_evidence evidence)
{
	if (evidence == CENSUS_EVIDENCE_UNKNOWN) {
		add_assoc_null(row, name);
	} else {
		add_assoc_bool(row, name, evidence == CENSUS_EVIDENCE_YES);
	}
}

static void census_report_callback(zval *call, const census_callback_effect *effect)
{
	zval row, types, relations;
	array_init(&row);
	add_assoc_string(&row, "kind", "callback_effect");
	array_init(&types);
	for (size_t i = 0; i < CENSUS_TYPE_COUNT; i++) {
		if (effect->return_types & (1u << i)) {
			add_next_index_string(&types, census_offset_types[i]);
		}
	}
	add_assoc_zval(&row, "return_types", &types);
	census_report_evidence(&row, "direct_output", effect->direct_output);
	census_report_evidence(&row, "transitive_output", effect->transitive_output);
	census_report_evidence(&row, "fallthrough", effect->fallthrough);
	array_init(&relations);
	add_next_index_zval(&relations, &row);
	add_assoc_zval(call, "relations", &relations);
}

static const char *const census_object_relations[CENSUS_OBJECT_RELATION_COUNT] = {
	[CENSUS_OBJECT_RELATION_UNKNOWN] = "unknown",
	[CENSUS_OBJECT_RELATION_SAME_CLASS] = "same_class",
	[CENSUS_OBJECT_RELATION_SUBCLASS] = "subclass",
	[CENSUS_OBJECT_RELATION_UNRELATED] = "unrelated_class",
};

static const char *const census_member_defaults[CENSUS_MEMBER_DEFAULT_COUNT] = {
	[CENSUS_MEMBER_DEFAULT_UNKNOWN] = "unknown",
	[CENSUS_MEMBER_DEFAULT_ABSENT] = "absent",
	[CENSUS_MEMBER_DEFAULT_IMPLICIT_NULL] = "implicit_null",
	[CENSUS_MEMBER_DEFAULT_EXPLICIT] = "explicit",
};

static void census_report_reflection(zval *call, const census_reflection_member *member)
{
	zval row, relations;
	array_init(&row);
	add_assoc_string(&row, "kind", "reflected_member");
	census_report_evidence(&row, "member_static", member->member_static);
	add_assoc_string(&row, "object_relation", census_object_relations[member->object_relation]);
	census_report_evidence(&row, "member_exists", member->member_exists);
	add_assoc_string(&row, "default_value", census_member_defaults[member->default_value]);
	array_init(&relations);
	add_next_index_zval(&relations, &row);
	add_assoc_zval(call, "relations", &relations);
}

static void census_report_array_offsets(zval *rows, const census_source_facts *facts)
{
	array_init(rows);
	for (size_t op = 0; op < CENSUS_OFFSET_OPERATIONS; op++) {
		for (size_t container = 0; container < CENSUS_TYPE_COUNT; container++) {
			for (size_t key = 0; key < CENSUS_TYPE_COUNT; key++) {
				const size_t count = facts->array_offsets[op][container][key];
				if (count == 0) {
					continue;
				}
				zval row, container_types, key_types;
				array_init(&row);
				array_init(&container_types);
				array_init(&key_types);
				add_next_index_string(&container_types, census_offset_types[container]);
				add_next_index_string(&key_types, census_offset_types[key]);
				add_assoc_zval(&row, "container_types", &container_types);
				add_assoc_zval(&row, "key_types", &key_types);
				add_assoc_string(&row, "operation", census_offset_operations[op]);
				add_assoc_string(&row, "count", php_cli_census_bucket(count));
				add_next_index_zval(rows, &row);
			}
		}
	}
}

static const char *const census_measured_families[] = {
	"functions", "methods", "symbols", "class_name_resolution", "syntax",
	"grouped_attributes", "array_offsets", "increments", "keyword_matches", "constant_redeclarations", "guards",
	"architecture",
};

static const char *const census_declaration_names[CENSUS_DECLARATION_KINDS] = {
	[CENSUS_DECLARATION_GLOBAL_CONSTANT] = "global_constant",
	[CENSUS_DECLARATION_CLASS_CONSTANT] = "class_constant",
	[CENSUS_DECLARATION_DEFINE] = "define_call",
};

static const char *const census_overlap_names[CENSUS_OVERLAP_KINDS] = {
	[CENSUS_OVERLAP_UNKNOWN] = "unknown",
	[CENSUS_OVERLAP_SAME_PATH] = "same_path",
	[CENSUS_OVERLAP_EXCLUSIVE_PATHS] = "exclusive_paths",
};

static void census_report_redeclarations(zval *rows, const census_source_facts *facts)
{
	array_init(rows);
	for (size_t first = 0; first < CENSUS_DECLARATION_KINDS; first++) {
		for (size_t second = first; second < CENSUS_DECLARATION_KINDS; second++) {
			for (size_t overlap = 0; overlap < CENSUS_OVERLAP_KINDS; overlap++) {
				const size_t count = facts->redeclarations[first][second][overlap];
				if (count) {
					zval row, declarations;
					array_init(&row);
					array_init(&declarations);
					add_next_index_string(&declarations, census_declaration_names[first]);
					add_next_index_string(&declarations, census_declaration_names[second]);
					add_assoc_zval(&row, "declarations", &declarations);
					add_assoc_string(&row, "overlap", census_overlap_names[overlap]);
					add_assoc_string(&row, "count", php_cli_census_bucket(count));
					add_next_index_zval(rows, &row);
				}
			}
		}
	}
}

static void census_report_guards(zval *guards, const census_source_facts *facts)
{
	array_init(guards);
	for (size_t i = 1; i < CENSUS_GUARD_COUNT; i++) {
		if (facts->guards[i]) {
			add_assoc_string(guards, census_guard_names[i], php_cli_census_bucket(facts->guards[i]));
		}
	}
	if (!zend_hash_num_elements(Z_ARRVAL_P(guards))) {
		convert_to_object(guards);
	}
}

static const char *const census_increment_operators[CENSUS_INCREMENT_OPERATORS] = {
	[CENSUS_INCREMENT] = "++",
	[CENSUS_DECREMENT] = "--",
};

static const char *const census_increment_traits[CENSUS_INCREMENT_TRAITS] = {
	[CENSUS_INCREMENT_NUMERIC_STRING] = "numeric",
	[CENSUS_INCREMENT_NONNUMERIC_STRING] = "nonnumeric",
};

static void census_report_increments(zval *rows, const census_source_facts *facts)
{
	array_init(rows);
	for (size_t op = 0; op < CENSUS_INCREMENT_OPERATORS; op++) {
		for (size_t type = 0; type < CENSUS_TYPE_COUNT; type++) {
			for (size_t trait = 0; trait < CENSUS_INCREMENT_TRAITS; trait++) {
				const size_t count = facts->increments[op][type][trait];
				if (!count) {
					continue;
				}
				zval row, types, traits;
				array_init(&row);
				array_init(&types);
				array_init(&traits);
				add_next_index_string(&types, census_offset_types[type]);
				if (trait != CENSUS_INCREMENT_NO_TRAIT) {
					add_next_index_string(&traits, census_increment_traits[trait]);
				}
				add_assoc_string(&row, "operator", census_increment_operators[op]);
				add_assoc_string(&row, "count", php_cli_census_bucket(count));
				add_assoc_zval(&row, "operand_types", &types);
				add_assoc_zval(&row, "traits", &traits);
				add_next_index_zval(rows, &row);
			}
		}
	}
}

static void census_add_names(zval *target, const char *key, const char *const *names, size_t count)
{
	zval values;
	array_init_size(&values, count);
	for (size_t i = 0; i < count; i++) {
		add_next_index_string(&values, names[i]);
	}
	add_assoc_zval(target, key, &values);
}

void php_cli_census_report_rules(zval *report)
{
	zval vocabulary, limits, arguments, environment, ini;
	array_init(&vocabulary);
#define CENSUS_ADD_NAMES(key, table) census_add_names(&vocabulary, key, table, sizeof(table) / sizeof(table[0]))
	CENSUS_ADD_NAMES("buckets", php_cli_census_bucket_labels);
	CENSUS_ADD_NAMES("symbol_uses", php_cli_census_symbol_uses);
	CENSUS_ADD_NAMES("argument_forms", census_argument_forms);
	CENSUS_ADD_NAMES("result_uses", census_result_uses);
	CENSUS_ADD_NAMES("class_operands", census_name_operands);
	CENSUS_ADD_NAMES("class_name_forms", census_name_forms);
	CENSUS_ADD_NAMES("class_imports", census_name_imports);
	CENSUS_ADD_NAMES("class_resolutions", census_name_resolutions);
	CENSUS_ADD_NAMES("attribute_targets", census_attribute_targets);
	CENSUS_ADD_NAMES("offset_operations", census_offset_operations);
	CENSUS_ADD_NAMES("offset_types", census_offset_types);
	CENSUS_ADD_NAMES("object_relations", census_object_relations);
	CENSUS_ADD_NAMES("member_defaults", census_member_defaults);
	CENSUS_ADD_NAMES("increment_operators", census_increment_operators);
	census_add_names(&vocabulary, "increment_traits", census_increment_traits + 1, CENSUS_INCREMENT_TRAITS - 1);
	census_add_names(&vocabulary, "guards", census_guard_names + 1, CENSUS_GUARD_COUNT - 1);
	census_add_names(&vocabulary, "serialized_traits", census_serialized_traits + 1, CENSUS_SERIALIZED_STATES - 1);
	CENSUS_ADD_NAMES("declaration_kinds", census_declaration_names);
	CENSUS_ADD_NAMES("declaration_overlap", census_overlap_names);
	CENSUS_ADD_NAMES("measured_families", census_measured_families);
#undef CENSUS_ADD_NAMES
	zval unavailable;
	array_init(&unavailable);
	add_assoc_zval(&vocabulary, "unavailable_families", &unavailable);
	php_cli_census_architecture_rules(report);
	array_init(&arguments);
	for (size_t i = 0; i < sizeof(census_argument_values) / sizeof(census_argument_values[0]); i++) {
		zval value;
		array_init(&value);
		census_add_argument_value(&value, i);
		add_next_index_zval(&arguments, &value);
	}
	add_assoc_zval(&vocabulary, "argument_values", &arguments);
	php_cli_census_environment(&environment, NULL);
	add_assoc_zval(&vocabulary, "environment", &environment);
	php_cli_census_ini_domains(&ini);
	add_assoc_zval(&vocabulary, "ini_domains", &ini);
	php_cli_census_extension_catalogue(&vocabulary);
	php_cli_census_reflection_rules(&vocabulary);
	add_assoc_zval(report, "report_vocabulary", &vocabulary);

	array_init(&limits);
	add_assoc_long(&limits, "report_bytes", CENSUS_MAX_SNAPSHOT_BYTES);
	add_assoc_long(&limits, "call_arguments", CENSUS_MAX_CALL_ARGUMENTS);
	add_assoc_long(&limits, "call_shapes", CENSUS_MAX_CALL_SHAPES);
	add_assoc_long(&limits, "symbol_uses", CENSUS_MAX_SYMBOL_USES);
	add_assoc_zval(report, "report_limits", &limits);
}

static void census_report_group(zval *group, census_scan *scan, zval *data)
{
	zval families;
	array_init(&families);

	array_init(group);
	add_assoc_bool(group, "complete", false);
	if (scan) {
		add_assoc_string(group, "files_discovered", php_cli_census_bucket(scan->discovered));
		add_assoc_string(group, "files_parsed", php_cli_census_bucket(scan->parsed));
		add_assoc_string(group, "files_failed", php_cli_census_bucket(scan->failed));
		add_assoc_string(group, "files_skipped", php_cli_census_bucket(scan->skipped));
		add_assoc_string(group, "unresolved_calls", php_cli_census_bucket(scan->facts.unresolved_calls));

		zval functions, methods, symbols, class_names;
		census_report_calls(&functions, &methods, &scan->facts);
		census_report_symbols(&symbols, &scan->facts);
		census_report_class_names(&class_names, &scan->facts);
		add_assoc_zval(data, "functions", &functions);
		add_assoc_zval(data, "methods", &methods);
		add_assoc_zval(data, "symbols", &symbols);
		add_assoc_zval(data, "class_name_resolution", &class_names);

		zval syntax;
		array_init(&syntax);
		for (size_t i = 0; i < CENSUS_SYNTAX_COUNT; i++) {
			add_assoc_string(&syntax, php_cli_census_syntax_names[i], php_cli_census_bucket(scan->facts.syntax[i]));
		}
		add_assoc_zval(data, "syntax", &syntax);
		zval grouped_attributes;
		census_report_grouped_attributes(&grouped_attributes, &scan->facts);
		add_assoc_zval(data, "grouped_attributes", &grouped_attributes);
		zval array_offsets;
		census_report_array_offsets(&array_offsets, &scan->facts);
		add_assoc_zval(data, "array_offsets", &array_offsets);
		zval increments;
		census_report_increments(&increments, &scan->facts);
		add_assoc_zval(data, "increments", &increments);
		zval redeclarations, guards;
		census_report_redeclarations(&redeclarations, &scan->facts);
		census_report_guards(&guards, &scan->facts);
		add_assoc_zval(data, "constant_redeclarations", &redeclarations);
		add_assoc_zval(data, "guards", &guards);

		zval candidates;
		census_report_keywords(&candidates, &scan->facts);
		add_assoc_zval(data, "keyword_matches", &candidates);
		zval architecture;
		php_cli_census_architecture_report(&architecture, &scan->facts.architecture);
		add_assoc_zval(data, "architecture", &architecture);
	} else {
		add_assoc_null(group, "files_discovered");
		add_assoc_null(group, "files_parsed");
		add_assoc_null(group, "files_failed");
		add_assoc_null(group, "files_skipped");
		add_assoc_null(group, "unresolved_calls");
	}
	for (size_t i = 0; i < sizeof(census_measured_families) / sizeof(census_measured_families[0]); i++) {
		add_assoc_string(&families, census_measured_families[i], scan ? "partial" : "unavailable");
	}
	add_assoc_zval(group, "families", &families);
}

/* Takes ownership of the document. */
bool php_cli_census_write_json(zval *document)
{
	smart_str json = {0};
	zend_result encoded = php_json_encode(&json, document, PHP_JSON_PRETTY_PRINT);
	zval_ptr_dtor(document);
	bool written = encoded == SUCCESS
		&& fwrite(ZSTR_VAL(json.s), 1, ZSTR_LEN(json.s), stdout) == ZSTR_LEN(json.s)
		&& fputc('\n', stdout) != EOF && fflush(stdout) == 0;
	smart_str_free(&json);
	if (!written) {
		fputs("Census could not write JSON output.\n", stderr);
	}
	return written;
}

/* Takes ownership of environment. */
static void census_build_report(zval *report, census_scan *application_scan,
		census_scan *dependency_scan, zval *environment, const census_composer *composer,
		const char *period, const char *dedup_id)
{
	zval coverage, application, dependencies, application_coverage, dependency_coverage, package_report;
	array_init(report);
	/* Keep the period first so a due check can read a snapshot's fixed-size prefix. */
	if (period) {
		add_assoc_string(report, "period", period);
		add_assoc_string(report, "dedup_id", dedup_id);
	} else {
		add_assoc_null(report, "period");
		add_assoc_null(report, "dedup_id");
	}
	array_init(&coverage);
	array_init(&application);
	census_report_group(&application_coverage, application_scan, &application);
	if (dependency_scan->measured) {
		array_init(&dependencies);
		census_report_group(&dependency_coverage, dependency_scan, &dependencies);
	} else {
		ZVAL_NULL(&dependencies);
		census_report_group(&dependency_coverage, NULL, NULL);
	}
	php_cli_census_composer_report(&package_report, composer);
	zval *extensions = zend_hash_str_find(Z_ARRVAL_P(environment), ZEND_STRL("extensions"));
	zval required, referenced;
	php_cli_census_extension_report(&required, composer->requirements_measured ? &composer->required_extensions : NULL);
	add_assoc_zval(extensions, "required", &required);
	census_extension_set references = application_scan->facts.referenced_extensions;
	php_cli_census_extension_merge(&references, &dependency_scan->facts.referenced_extensions);
	php_cli_census_extension_report(&referenced,
		application_scan->parsed || dependency_scan->parsed ? &references : NULL);
	add_assoc_zval(extensions, "referenced", &referenced);
	add_assoc_zval(&coverage, "application", &application_coverage);
	add_assoc_zval(&coverage, "other_dependencies", &dependency_coverage);
	add_assoc_string(report, "php_version", PHP_VERSION);
	add_assoc_zval(report, "environment", environment);
	add_assoc_zval(report, "composer", &package_report);
	add_assoc_zval(report, "coverage", &coverage);
	add_assoc_zval(report, "application", &application);
	add_assoc_zval(report, "other_dependencies", &dependencies);
}

bool php_cli_census_collect(const char *path, const char *period, const char *dedup_id, zval *report)
{
	int directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory == -1) {
		fputs("Census could not open the selected directory.\n", stderr);
		return false;
	}

	zval environment;
	zend_string *configuration = php_cli_census_read_file(directory, "php.ini", CENSUS_MAX_INI_BYTES);
	php_cli_census_environment(&environment, configuration);
	if (configuration) {
		zend_string_release(configuration);
	}

	census_collection collection = {
		.deadline = zend_hrtime() + CENSUS_MAX_SECONDS * (zend_hrtime_t) ZEND_NANO_IN_SEC,
	};
	php_cli_census_composer_init(&collection.composer, directory);
	zend_hash_init(&collection.seen_files, 0, NULL, NULL, false);

	census_scan application = {0}, dependencies = {0};
	census_scan_init(&application);
	census_scan_init(&dependencies);
	const int application_root = php_cli_census_open_directory(directory, "");
	if (application_root == -1) {
		application.skipped++;
	} else {
		census_scan_directory(&collection, &application, application_root, NULL, 0, false, true,
			collection.composer.application_psr4);
	}

	if (zend_hash_num_elements(&collection.composer.roots) && !collection.limit_reached) {
		const int dependency_root = php_cli_census_open_directory(directory, "");
		if (dependency_root != -1) {
			census_scan_directory(&collection, &dependencies, dependency_root, NULL, 0, true, false, NULL);
		}
	}
	close(directory);
	zend_hash_destroy(&collection.seen_files);
	zend_hash_sort(&application.facts.call_shapes, census_compare_calls, false);
	zend_hash_sort(&application.facts.symbol_uses, census_compare_calls, false);
	zend_hash_sort(&dependencies.facts.call_shapes, census_compare_calls, false);
	zend_hash_sort(&dependencies.facts.symbol_uses, census_compare_calls, false);

	census_build_report(report, &application, &dependencies, &environment, &collection.composer, period, dedup_id);
	census_scan_destroy(&dependencies);
	census_scan_destroy(&application);
	php_cli_census_composer_destroy(&collection.composer);
	return true;
}

int php_cli_census_run(int argc, char *const argv[], const census_remote_transport *remote)
{
	if (php_request_startup() == FAILURE) {
		fputs("Census could not initialize the parser.\n", stderr);
		return 1;
	}
	volatile int status = 1;
	zend_try {
		status = php_cli_census_workflow(argc, argv, remote);
	} zend_catch {
		fputs("Census could not finish the scan.\n", stderr);
	} zend_end_try();
	php_request_shutdown(NULL);
	return status;
}
