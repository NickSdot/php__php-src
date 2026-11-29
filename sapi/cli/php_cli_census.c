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
	zend_hrtime_t deadline;
	HashTable seen_files;
	size_t entries;
	size_t discovered;
	size_t parsed;
	size_t failed;
	size_t skipped;
	bool limit_reached;
	census_source_facts facts;
} census_scan;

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

static zend_string *census_read_configuration(int directory)
{
	struct stat metadata;
	if (fstatat(directory, "php.ini", &metadata, AT_SYMLINK_NOFOLLOW) == -1
			|| !S_ISREG(metadata.st_mode)) {
		return NULL;
	}
	int file = census_open_regular(directory, "php.ini", &metadata, CENSUS_MAX_INI_BYTES);
	if (file == -1) {
		return NULL;
	}
	zend_string *source = census_read_source(file, metadata.st_size);
	close(file);
	return source;
}

static void census_scan_file(census_scan *scan, int directory, const char *name)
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
	if (zend_hash_str_exists(&scan->seen_files, key, key_length)) {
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
	zend_hash_str_add_empty_element(&scan->seen_files, key, key_length);

	census_source_status status = php_cli_census_scan_source(source, &scan->facts);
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
static void census_scan_directory(census_scan *scan, int directory, unsigned int depth)
{
	DIR *entries = fdopendir(directory);
	if (!entries) {
		close(directory);
		scan->skipped++;
		return;
	}

	while (!scan->limit_reached) {
		errno = 0;
		struct dirent *entry = readdir(entries);
		if (!entry) {
			scan->skipped += errno != 0;
			break;
		}
		const char *name = entry->d_name;
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || census_excluded_directory(name)) {
			continue;
		}
		if (++scan->entries > CENSUS_MAX_ENTRIES || zend_hrtime() >= scan->deadline) {
			scan->limit_reached = true;
			scan->skipped++;
			break;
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
				census_scan_directory(scan, child, depth + 1);
			}
		} else if (S_ISREG(metadata.st_mode) && census_php_file(name)) {
			census_scan_file(scan, directory, name);
		} else {
			scan->skipped++;
		}
	}
	closedir(entries);
}

const char *php_cli_census_bucket(size_t count)
{
	static const struct {
		size_t maximum;
		const char *label;
	} buckets[] = {
		{0, "0"}, {1, "1"}, {5, "2-5"}, {20, "6-20"}, {100, "21-100"}, {500, "101-500"},
	};
	for (size_t i = 0; i < sizeof(buckets) / sizeof(buckets[0]); i++) {
		if (count <= buckets[i].maximum) {
			return buckets[i].label;
		}
	}
	return "501+";
}

static int census_compare_calls(Bucket *left, Bucket *right)
{
	return memcmp(ZSTR_VAL(left->key), ZSTR_VAL(right->key), sizeof(census_call_shape));
}

static void census_report_argument(zval *argument, const census_call_shape *shape,
		unsigned int parameter, const char *name)
{
	static const char *const forms[] = {
		[CENSUS_ARG_OMITTED] = "omitted",
		[CENSUS_ARG_POSITIONAL] = "positional",
		[CENSUS_ARG_NAMED] = "named",
	};
	static const struct {
		const char *type;
		const char *trait;
		const char *expression;
	} values[] = {
		[CENSUS_VALUE_UNKNOWN] = {"unknown", NULL, "unknown"},
		[CENSUS_VALUE_STRING_EMPTY] = {"string", "zero_bytes", "literal"},
		[CENSUS_VALUE_STRING_ONE_BYTE] = {"string", "one_byte", "literal"},
		[CENSUS_VALUE_STRING_MULTIPLE_BYTES] = {"string", "multiple_bytes", "literal"},
		[CENSUS_VALUE_FALSE] = {"bool", "false", "literal"},
		[CENSUS_VALUE_TRUE] = {"bool", "true", "literal"},
		[CENSUS_VALUE_CLASS_NAME] = {"string", NULL, "class_constant"},
	};
	array_init(argument);
	add_assoc_string(argument, "parameter", name);
	add_assoc_string(argument, "form", forms[shape->forms[parameter]]);
	if (shape->forms[parameter] == CENSUS_ARG_OMITTED) {
		return;
	}

	unsigned int category = shape->values[parameter];
	zval types, traits;
	array_init(&types);
	array_init(&traits);
	add_next_index_string(&types, values[category].type);
	if (values[category].trait) {
		add_next_index_string(&traits, values[category].trait);
	}
	add_assoc_zval(argument, "types", &types);
	add_assoc_zval(argument, "traits", &traits);
	add_assoc_string(argument, "expression", values[category].expression);
}

static void census_report_functions(zval *functions, const census_source_facts *facts)
{
	static const char *const result_uses[] = {
		[CENSUS_RESULT_UNKNOWN] = "unknown",
		[CENSUS_RESULT_IGNORED] = "ignored",
		[CENSUS_RESULT_ASSIGNED] = "assigned",
		[CENSUS_RESULT_RETURNED] = "returned",
	};
	array_init(functions);
	for (unsigned int function = 0; function < CENSUS_FUNCTION_COUNT; function++) {
		const zend_internal_function *signature = php_cli_census_signature(function);
		if (!signature) {
			continue;
		}
		zval calls;
		array_init(&calls);
		zend_string *key;
		zval *count;
		ZEND_HASH_FOREACH_STR_KEY_VAL(&facts->call_shapes, key, count) {
			census_call_shape shape;
			memcpy(&shape, ZSTR_VAL(key), sizeof(shape));
			if (shape.function != function) {
				continue;
			}
			zval arguments, row;
			array_init(&arguments);
			for (unsigned int i = 0; i < CENSUS_PARAMETER_COUNT; i++) {
				zval argument;
				census_report_argument(&argument, &shape, i, ZSTR_VAL(signature->arg_info[i].name));
				add_next_index_zval(&arguments, &argument);
			}
			array_init(&row);
			add_assoc_string(&row, "count", php_cli_census_bucket(Z_LVAL_P(count)));
			add_assoc_string(&row, "resolution", "confirmed");
			add_assoc_zval(&row, "arguments", &arguments);
			add_assoc_string(&row, "result_use", result_uses[shape.result_use]);
			add_next_index_zval(&calls, &row);
		} ZEND_HASH_FOREACH_END();

		if (!zend_hash_num_elements(Z_ARRVAL(calls))) {
			zval_ptr_dtor(&calls);
			continue;
		}
		zval entry, other_uses;
		array_init(&entry);
		object_init(&other_uses);
		add_assoc_zval(&entry, "calls", &calls);
		add_assoc_zval(&entry, "other_uses", &other_uses);
		add_assoc_zval(functions, php_cli_census_functions[function], &entry);
	}
	if (!zend_hash_num_elements(Z_ARRVAL_P(functions))) {
		convert_to_object(functions);
	}
}

static void census_report_class_names(zval *rows, const census_source_facts *facts)
{
	static const char *const operands[] = {
		[CENSUS_OPERAND_NAME] = "name",
		[CENSUS_OPERAND_SELF] = "self",
		[CENSUS_OPERAND_PARENT] = "parent",
		[CENSUS_OPERAND_STATIC] = "static",
		[CENSUS_OPERAND_OBJECT_EXPRESSION] = "object_expression",
	};
	static const char *const names[] = {
		[CENSUS_NAME_NOT_APPLICABLE] = "not_applicable",
		[CENSUS_NAME_UNQUALIFIED] = "unqualified",
		[CENSUS_NAME_QUALIFIED] = "qualified",
		[CENSUS_NAME_FULLY_QUALIFIED] = "fully_qualified",
		[CENSUS_NAME_RELATIVE] = "relative",
	};
	static const char *const imports[] = {
		[CENSUS_IMPORT_NONE] = "none",
		[CENSUS_IMPORT_CLASS] = "class",
		[CENSUS_IMPORT_PREFIX] = "prefix",
	};
	array_init(rows);
	for (unsigned int operand = 0; operand < CENSUS_OPERAND_COUNT; operand++) {
		for (unsigned int form = 0; form < CENSUS_NAME_FORM_COUNT; form++) {
			for (unsigned int import = 0; import < CENSUS_IMPORT_COUNT; import++) {
				size_t count = facts->class_names[operand][form][import];
				if (count == 0) {
					continue;
				}
				zval row;
				array_init(&row);
				add_assoc_string(&row, "count", php_cli_census_bucket(count));
				add_assoc_string(&row, "operand", operands[operand]);
				add_assoc_string(&row, "name_form", names[form]);
				add_assoc_string(&row, "import_match", imports[import]);
				add_assoc_string(&row, "resolution", operand == CENSUS_OPERAND_NAME ? "ambiguous" : "unknown");
				add_next_index_zval(rows, &row);
			}
		}
	}
}

static void census_report_group(zval *group, const census_scan *scan, zval *data)
{
	static const char *const unavailable[] = {
		"architecture", "methods", "symbols",
		"array_offsets", "increments", "constant_redeclarations", "grouped_attributes", "guards",
	};
	zval families;
	array_init(&families);
	for (size_t i = 0; i < sizeof(unavailable) / sizeof(unavailable[0]); i++) {
		add_assoc_string(&families, unavailable[i], "unavailable");
		if (scan) {
			add_assoc_null(data, unavailable[i]);
		}
	}

	array_init(group);
	add_assoc_bool(group, "complete", false);
	if (scan) {
		add_assoc_string(group, "files_discovered", php_cli_census_bucket(scan->discovered));
		add_assoc_string(group, "files_parsed", php_cli_census_bucket(scan->parsed));
		add_assoc_string(group, "files_failed", php_cli_census_bucket(scan->failed));
		add_assoc_string(group, "files_skipped", php_cli_census_bucket(scan->skipped));
		add_assoc_string(group, "unresolved_calls", php_cli_census_bucket(scan->facts.unresolved_calls));

		zval functions, class_names;
		census_report_functions(&functions, &scan->facts);
		census_report_class_names(&class_names, &scan->facts);
		add_assoc_zval(data, "functions", &functions);
		add_assoc_zval(data, "class_name_resolution", &class_names);

		zval syntax;
		array_init(&syntax);
		add_assoc_string(&syntax, "(int)", php_cli_census_bucket(scan->facts.canonical_int_casts));
		add_assoc_string(&syntax, "(integer)", php_cli_census_bucket(scan->facts.integer_cast_aliases));
		add_assoc_zval(data, "syntax", &syntax);

		zval candidates, occurrences;
		array_init(&candidates);
		array_init(&occurrences);
		add_assoc_string(&occurrences, "class_constant_exact", php_cli_census_bucket(scan->facts.namespace_constants));
		add_assoc_string(&occurrences, "class_constant_case_variant",
			php_cli_census_bucket(scan->facts.namespace_constant_case_variants));
		add_assoc_zval(&candidates, "namespace", &occurrences);
		add_assoc_zval(data, "keyword_matches", &candidates);
	} else {
		add_assoc_null(group, "files_discovered");
		add_assoc_null(group, "files_parsed");
		add_assoc_null(group, "files_failed");
		add_assoc_null(group, "files_skipped");
		add_assoc_null(group, "unresolved_calls");
	}
	add_assoc_string(&families, "functions", scan ? "partial" : "unavailable");
	add_assoc_string(&families, "class_name_resolution", scan ? "partial" : "unavailable");
	add_assoc_string(&families, "syntax", scan ? "partial" : "unavailable");
	add_assoc_string(&families, "keyword_matches", scan ? "partial" : "unavailable");
	add_assoc_zval(group, "families", &families);
}

/* Takes ownership of environment. */
static bool census_write_report(const census_scan *scan, zval *environment)
{
	zval report, coverage, application, application_coverage, dependency_coverage;
	array_init(&report);
	array_init(&coverage);
	array_init(&application);
	census_report_group(&application_coverage, scan, &application);
	census_report_group(&dependency_coverage, NULL, NULL);
	add_assoc_zval(&coverage, "application", &application_coverage);
	add_assoc_zval(&coverage, "other_dependencies", &dependency_coverage);
	add_assoc_string(&report, "php_version", PHP_VERSION);
	add_assoc_null(&report, "period");
	add_assoc_null(&report, "dedup_id");
	add_assoc_zval(&report, "environment", environment);
	add_assoc_null(&report, "composer");
	add_assoc_zval(&report, "coverage", &coverage);
	add_assoc_zval(&report, "application", &application);
	add_assoc_null(&report, "other_dependencies");

	smart_str json = {0};
	zend_result encoded = php_json_encode(&json, &report, PHP_JSON_PRETTY_PRINT);
	zval_ptr_dtor(&report);
	bool written = encoded == SUCCESS
		&& fwrite(ZSTR_VAL(json.s), 1, ZSTR_LEN(json.s), stdout) == ZSTR_LEN(json.s)
		&& fputc('\n', stdout) != EOF && fflush(stdout) == 0;
	smart_str_free(&json);
	return written;
}

static int census_collect(const char *path)
{
	int directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory == -1) {
		fputs("Census could not open the selected directory.\n", stderr);
		return 1;
	}

	zval environment;
	zend_string *configuration = census_read_configuration(directory);
	php_cli_census_environment(&environment, configuration);
	if (configuration) {
		zend_string_release(configuration);
	}

	census_scan scan = { .deadline = zend_hrtime() + CENSUS_MAX_SECONDS * (zend_hrtime_t) ZEND_NANO_IN_SEC };
	zend_hash_init(&scan.seen_files, 0, NULL, NULL, false);
	zend_hash_init(&scan.facts.call_shapes, 0, NULL, NULL, false);
	census_scan_directory(&scan, directory, 0);
	zend_hash_destroy(&scan.seen_files);
	zend_hash_sort(&scan.facts.call_shapes, census_compare_calls, false);

	bool written = census_write_report(&scan, &environment);
	zend_hash_destroy(&scan.facts.call_shapes);
	if (!written) {
		fputs("Census could not write a report.\n", stderr);
		return 1;
	}
	return 0;
}

int php_cli_census_run(const char *path)
{
	if (php_request_startup() == FAILURE) {
		fputs("Census could not initialize the parser.\n", stderr);
		return 1;
	}
	volatile int status = 1;
	zend_try {
		status = census_collect(path);
	} zend_catch {
		fputs("Census could not finish the scan.\n", stderr);
	} zend_end_try();
	php_request_shutdown(NULL);
	return status;
}
