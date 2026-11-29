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
#include "ext/hash/php_hash.h"
#include "ext/hash/php_hash_sha.h"
#include "ext/json/php_json.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
	CENSUS_COMPOSER_MAX_JSON_BYTES = 4 * 1024 * 1024,
	CENSUS_COMPOSER_MAX_JSON_ITEMS = 100000,
	CENSUS_COMPOSER_MAX_PATH = 4096,
	CENSUS_PSR4_MAX_BASES = 256,
	CENSUS_PSR4_MAX_BYTES = 16 * 1024,
	CENSUS_PSR4_MAX_PACKAGES = 256,
	CENSUS_ARTIFACT_MAX_BYTES = 16 * 1024 * 1024,
	CENSUS_ARTIFACT_MAX_ENTRIES = 1024,
	CENSUS_ARTIFACT_MAX_DEPTH = 24,
};

typedef struct {
	const char *name;
	const char *version;
	const char *reference;
	const char *surface_sha256;
} census_public_release;

struct census_psr4 {
	HashTable prefixes;
	size_t bases;
	size_t bytes;
	bool incomplete;
};

/* SHA-256 over the regular files in git archive, ordered by path bytes. */
static const census_public_release census_public_releases[] = {
	{
		"psr/log", "3.0.2", "f16e1d5863e37f8d8c2a01719f5b34baa2b714d3",
		"e82608716b18208b61281b930aa90e7ac9b65b3f7b96a34d990b32d828e46598",
	},
};

enum {
	CENSUS_PACKAGE_LOCKED,
	CENSUS_PACKAGE_PENDING,
	CENSUS_PACKAGE_LOCAL,
	CENSUS_PACKAGE_VERIFIED,
};

static zval *census_json_field(const zval *object, const char *key, size_t length)
{
	if (object && Z_TYPE_P(object) == IS_OBJECT) {
		return zend_hash_str_find(Z_OBJPROP_P(object), key, length);
	}
	return NULL;
}

static zend_string *census_json_string(const zval *object, const char *key, size_t length)
{
	const zval *value = census_json_field(object, key, length);
	return value && Z_TYPE_P(value) == IS_STRING ? Z_STR_P(value) : NULL;
}

static bool census_json_within_budget(const zend_string *source)
{
	const char *bytes = ZSTR_VAL(source);
	const size_t length = ZSTR_LEN(source);
	size_t items = 0;
	bool quoted = false;
	for (size_t i = 0; i < length; i++) {
		if (bytes[i] == '"') {
			quoted = !quoted;
		} else if (quoted && bytes[i] == '\\' && i + 1 < length) {
			i++;
		} else if (!quoted && (bytes[i] == '[' || bytes[i] == '{' || bytes[i] == ',' || bytes[i] == ':')
				&& ++items > CENSUS_COMPOSER_MAX_JSON_ITEMS) {
			return false;
		}
	}
	return true;
}

static void census_read_json(zval *value, int directory, const char *filename)
{
	ZVAL_NULL(value);
	if (directory == -1) {
		return;
	}
	zend_string *source = php_cli_census_read_file(directory, filename, CENSUS_COMPOSER_MAX_JSON_BYTES);
	if (!source) {
		return;
	}
	if (census_json_within_budget(source)) {
		php_json_decode_ex(value, ZSTR_VAL(source), ZSTR_LEN(source), 0, 32);
	}
	zend_string_release(source);
}

/* Normalize a relative path against a normalized in-project base. */
static zend_string *census_normalize_path(zend_string *base, zend_string *path, bool allow_empty)
{
	const char *bytes = ZSTR_VAL(path);
	size_t length = ZSTR_LEN(path);
	if ((!allow_empty && length == 0) || length > CENSUS_COMPOSER_MAX_PATH || *bytes == '/'
			|| memchr(bytes, '\0', length) || strpbrk(bytes, "\\:$")) {
		return NULL;
	}

	char normalized[CENSUS_COMPOSER_MAX_PATH + 1];
	size_t used = base ? ZSTR_LEN(base) : 0;
	if (used > CENSUS_COMPOSER_MAX_PATH) {
		return NULL;
	}
	if (base) {
		memcpy(normalized, ZSTR_VAL(base), used);
	}
	bool added_component = false;
	while (length > 0) {
		const char *slash = memchr(bytes, '/', length);
		const size_t part = slash ? (size_t) (slash - bytes) : length;
		if (part == 2 && memcmp(bytes, "..", 2) == 0) {
			if (used == 0 || added_component) {
				return NULL;
			}
			while (used && normalized[used - 1] != '/') {
				used--;
			}
			if (used) {
				used--;
			}
		} else if (part && !(part == 1 && *bytes == '.')) {
			if (part > 255 || used + (used != 0) + part > CENSUS_COMPOSER_MAX_PATH) {
				return NULL;
			}
			if ((part == 4 && (memcmp(bytes, ".git", 4) == 0 || memcmp(bytes, ".svn", 4) == 0))
					|| (part == 3 && memcmp(bytes, ".hg", 3) == 0)) {
				return NULL;
			}
			if (used) {
				normalized[used++] = '/';
			}
			memcpy(normalized + used, bytes, part);
			used += part;
			added_component = true;
		}
		if (!slash) {
			break;
		}
		bytes += part + 1;
		length -= part + 1;
	}
	return used ? zend_string_init(normalized, used, false) : (allow_empty ? ZSTR_EMPTY_ALLOC() : NULL);
}

static bool census_psr4_prefix(const zend_string *prefix)
{
	const size_t length = ZSTR_LEN(prefix);
	const unsigned char *bytes = (const unsigned char *) ZSTR_VAL(prefix);
	if (!length) {
		return true;
	}
	if (length > 1024 || bytes[length - 1] != '\\') {
		return false;
	}
	bool start = true;
	for (size_t i = 0; i < length; i++) {
		const unsigned char c = bytes[i];
		if (c == '\\' && !start) {
			start = true;
		} else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80
				|| (!start && c >= '0' && c <= '9')) {
			start = false;
		} else {
			return false;
		}
	}
	return true;
}

static zend_string *census_psr4_base(const zval *value, zend_string *package)
{
	if (Z_TYPE_P(value) != IS_STRING) {
		return NULL;
	}
	zend_string *base = census_normalize_path(NULL, Z_STR_P(value), true);
	if (!base || !package) {
		return base;
	}
	const size_t length = ZSTR_LEN(base);
	zend_string *full = !length ? zend_string_copy(package) : NULL;
	if (length && ZSTR_LEN(package) + 1 + length <= CENSUS_COMPOSER_MAX_PATH) {
		full = zend_string_concat3(ZSTR_VAL(package), ZSTR_LEN(package), "/", 1, ZSTR_VAL(base), length);
	}
	zend_string_release(base);
	return full;
}

static bool census_psr4_add(census_psr4 *psr4, const zend_string *prefix, zval *bases,
		const zval *value, zend_string *package)
{
	zend_string *base = census_psr4_base(value, package);
	const size_t bytes = (base ? ZSTR_LEN(base) : 0) + (zend_hash_num_elements(Z_ARRVAL_P(bases)) ? 0 : ZSTR_LEN(prefix));
	if (psr4->bases >= CENSUS_PSR4_MAX_BASES || psr4->bytes + bytes > CENSUS_PSR4_MAX_BYTES) {
		if (base) {
			zend_string_release(base);
		}
		psr4->incomplete = true;
		return false;
	}
	psr4->bases++;
	psr4->bytes += bytes;
	if (base) {
		add_next_index_str(bases, base);
	} else {
		add_next_index_null(bases);
	}
	return true;
}

static void census_psr4_read(census_psr4 *psr4, const zval *autoload, zend_string *package)
{
	if (!autoload) {
		return;
	}
	const zval *rules = census_json_field(autoload, ZEND_STRL("psr-4"));
	if (Z_TYPE_P(autoload) != IS_OBJECT || (rules && Z_TYPE_P(rules) != IS_OBJECT)) {
		psr4->incomplete = true;
		return;
	}
	if (!rules) {
		return;
	}
	zend_string *prefix;
	const zval *mapping;
	ZEND_HASH_FOREACH_STR_KEY_VAL(Z_OBJPROP_P(rules), prefix, mapping) {
		if (!prefix || !census_psr4_prefix(prefix)) {
			psr4->incomplete = true;
			continue;
		}
		if (Z_TYPE_P(mapping) == IS_ARRAY && !zend_hash_num_elements(Z_ARRVAL_P(mapping))) {
			continue;
		}
		zval *bases = zend_hash_find(&psr4->prefixes, prefix);
		if (!bases) {
			zval list;
			array_init(&list);
			bases = zend_hash_add_new(&psr4->prefixes, prefix, &list);
		}
		if (Z_TYPE_P(mapping) == IS_ARRAY) {
			const zval *value;
			ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(mapping), value) {
				if (!census_psr4_add(psr4, prefix, bases, value, package)) {
					return;
				}
			} ZEND_HASH_FOREACH_END();
		} else if (!census_psr4_add(psr4, prefix, bases, mapping, package)) {
			return;
		}
	} ZEND_HASH_FOREACH_END();
}

static census_psr4 *census_psr4_create(const zval *metadata, zend_string *package)
{
	census_psr4 *psr4 = ecalloc(1, sizeof(*psr4));
	zend_hash_init(&psr4->prefixes, 0, NULL, ZVAL_PTR_DTOR, false);
	census_psr4_read(psr4, census_json_field(metadata, ZEND_STRL("autoload")), package);
	if (!package) {
		census_psr4_read(psr4, census_json_field(metadata, ZEND_STRL("autoload-dev")), NULL);
	}
	return psr4;
}

static void census_psr4_destroy(census_psr4 *psr4)
{
	zend_hash_destroy(&psr4->prefixes);
	efree(psr4);
}

static void census_psr4_destroy_entry(zval *entry)
{
	census_psr4_destroy(Z_PTR_P(entry));
}

static bool census_psr4_path_matches(const zend_string *path, const zend_string *base,
		const char *suffix, size_t suffix_length)
{
	const size_t base_length = ZSTR_LEN(base);
	const size_t offset = base_length + (base_length != 0);
	const char *bytes = ZSTR_VAL(path);
	if (ZSTR_LEN(path) != offset + suffix_length + sizeof(".php") - 1
			|| (base_length && (bytes[base_length] != '/' || memcmp(bytes, ZSTR_VAL(base), base_length) != 0))
			|| memcmp(bytes + offset + suffix_length, ZEND_STRL(".php")) != 0) {
		return false;
	}
	for (size_t i = 0; i < suffix_length; i++) {
		if (bytes[offset + i] != (suffix[i] == '\\' ? '/' : suffix[i])) {
			return false;
		}
	}
	return true;
}

census_psr4_status php_cli_census_psr4_class(const census_psr4 *psr4, const zend_string *path,
		const zend_string *namespace_name, zend_string *name)
{
	if (!psr4 || !path) {
		return CENSUS_PSR4_UNRESOLVED;
	}
	if (!zend_hash_num_elements(&psr4->prefixes)) {
		return psr4->incomplete ? CENSUS_PSR4_UNRESOLVED : CENSUS_PSR4_NOT_MAPPED;
	}
	zend_string *qualified = namespace_name
		? zend_string_concat3(ZSTR_VAL(namespace_name), ZSTR_LEN(namespace_name), "\\", 1, ZSTR_VAL(name), ZSTR_LEN(name))
		: zend_string_copy(name);
	bool mapped = false, unresolved = psr4->incomplete;
	zend_string *prefix;
	const zval *bases;
	ZEND_HASH_FOREACH_STR_KEY_VAL(&psr4->prefixes, prefix, bases) {
		const size_t length = ZSTR_LEN(prefix);
		if (length >= ZSTR_LEN(qualified) || zend_binary_strcasecmp(ZSTR_VAL(qualified), length, ZSTR_VAL(prefix), length)) {
			continue;
		}
		mapped = true;
		if (memcmp(ZSTR_VAL(qualified), ZSTR_VAL(prefix), length) != 0) {
			continue;
		}
		const zval *base;
		ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(bases), base) {
			if (Z_TYPE_P(base) == IS_NULL) {
				unresolved = true;
			} else if (census_psr4_path_matches(path, Z_STR_P(base), ZSTR_VAL(qualified) + length,
					ZSTR_LEN(qualified) - length)) {
				zend_string_release(qualified);
				return CENSUS_PSR4_COMPLIANT;
			}
		} ZEND_HASH_FOREACH_END();
	} ZEND_HASH_FOREACH_END();
	zend_string_release(qualified);
	if (unresolved) {
		return CENSUS_PSR4_UNRESOLVED;
	}
	return mapped ? CENSUS_PSR4_NONCOMPLIANT : CENSUS_PSR4_NOT_MAPPED;
}

static bool census_package_name(zend_string *name)
{
	if (!name || ZSTR_LEN(name) > 255) {
		return false;
	}
	const char *value = ZSTR_VAL(name);
	const char *separator = strchr(value, '/');
	if (!separator || separator == value || !separator[1] || strchr(separator + 1, '/')) {
		return false;
	}
	if (*value == '.' || separator[1] == '.') {
		return false;
	}
	for (size_t i = 0; i < ZSTR_LEN(name); i++) {
		const char c = value[i];
		if (c != '/' && c != '-' && c != '_' && c != '.'
				&& !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) {
			return false;
		}
	}
	return true;
}

static int census_release_index(zend_string *name, zend_string *version)
{
	if (!version) {
		return -1;
	}
	for (size_t i = 0; i < sizeof(census_public_releases) / sizeof(census_public_releases[0]); i++) {
		const census_public_release *release = &census_public_releases[i];
		if (zend_string_equals_cstr(name, release->name, strlen(release->name))
				&& zend_string_equals_cstr(version, release->version, strlen(release->version))) {
			return i;
		}
	}
	return -1;
}

static bool census_openable_root(int root, zend_string *path)
{
	if (!path) {
		return false;
	}
	const int directory = php_cli_census_open_directory(root, ZSTR_VAL(path));
	if (directory == -1) {
		return false;
	}
	close(directory);
	return true;
}

static bool census_add_dependency_root(census_composer *composer, zend_string *path, int release)
{
	zval candidate;
	ZVAL_LONG(&candidate, release);
	if (!zend_hash_add(&composer->roots, path, &candidate)) {
		return false;
	}
	const char *bytes = ZSTR_VAL(path);
	for (size_t i = 0; i < ZSTR_LEN(path); i++) {
		if (bytes[i] == '/') {
			zend_hash_str_add_empty_element(&composer->ancestors, bytes, i);
		}
	}
	return true;
}

static zend_string *census_install_path(const zval *package, zend_string *name,
		zend_string *vendor, zend_string *metadata)
{
	const zval *path = census_json_field(package, ZEND_STRL("install-path"));
	if (path) {
		return Z_TYPE_P(path) == IS_STRING ? census_normalize_path(metadata, Z_STR_P(path), false) : NULL;
	}

	zend_string *type = census_json_string(package, ZEND_STRL("type"));
	if (type && zend_string_equals_literal(type, "metapackage")) {
		return NULL;
	}
	return zend_string_concat3(ZSTR_VAL(vendor), ZSTR_LEN(vendor), "/", 1, ZSTR_VAL(name), ZSTR_LEN(name));
}

static bool census_encloses_vendor(zend_string *path, zend_string *vendor)
{
	const size_t length = ZSTR_LEN(path);
	return zend_string_equals(path, vendor)
		|| (length < ZSTR_LEN(vendor) && ZSTR_VAL(vendor)[length] == '/'
			&& memcmp(ZSTR_VAL(path), ZSTR_VAL(vendor), length) == 0);
}

static bool census_package_manifest_matches(int directory, const char *name)
{
	zval manifest;
	census_read_json(&manifest, directory, "composer.json");
	zend_string *declared = census_json_string(&manifest, ZEND_STRL("name"));
	const bool match = declared && zend_string_equals_cstr(declared, name, strlen(name));
	zval_ptr_dtor(&manifest);
	return match;
}

static void census_installed_packages(census_composer *composer, int root, zend_string *vendor,
		zend_string *metadata, const zval *packages, HashTable *seen)
{
	if (!packages || Z_TYPE_P(packages) != IS_ARRAY) {
		return;
	}
	const zval *package;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(packages), package) {
		zend_string *name = census_json_string(package, ZEND_STRL("name"));
		if (!census_package_name(name)) {
			continue;
		}
		const int release = census_release_index(name, census_json_string(package, ZEND_STRL("version")));
		const bool first = !zend_hash_exists(seen, name);
		zend_string *path = census_install_path(package, name, vendor, metadata);
		const int directory = path && !census_encloses_vendor(path, vendor)
			? php_cli_census_open_directory(root, ZSTR_VAL(path)) : -1;
		if (directory != -1) {
			const bool accepted = census_add_dependency_root(composer, path, first ? release : -1);
			close(directory);
			if (accepted && zend_hash_num_elements(&composer->dependency_psr4) < CENSUS_PSR4_MAX_PACKAGES) {
				zend_hash_add_new_ptr(&composer->dependency_psr4, path, census_psr4_create(package, path));
			}
			if (accepted && first && release >= 0) {
				zval content;
				ZVAL_LONG(&content, CENSUS_PACKAGE_PENDING);
				zend_hash_index_add(&composer->releases, release, &content);
			}
		}
		if (first) {
			zval selected;
			ZVAL_LONG(&selected, release);
			zend_hash_add_new(seen, name, &selected);
		}
		if (path) {
			zend_string_release(path);
		}
	} ZEND_HASH_FOREACH_END();
}

static void census_locked_packages(census_composer *composer, const zval *packages, HashTable *seen)
{
	if (!packages || Z_TYPE_P(packages) != IS_ARRAY) {
		return;
	}
	const zval *package;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(packages), package) {
		zend_string *name = census_json_string(package, ZEND_STRL("name"));
		if (!census_package_name(name)) {
			continue;
		}
		const int release = census_release_index(name, census_json_string(package, ZEND_STRL("version")));
		const zval *installed = zend_hash_find(seen, name);
		if (installed && Z_LVAL_P(installed) != release) {
			continue;
		}
		if (!installed) {
			zval selected;
			ZVAL_LONG(&selected, release);
			zend_hash_add_new(seen, name, &selected);
		}
		if (release >= 0) {
			zval content;
			ZVAL_LONG(&content, CENSUS_PACKAGE_LOCKED);
			zend_hash_index_add(&composer->releases, release, &content);
		}
	} ZEND_HASH_FOREACH_END();
}

static bool census_autoload_mode(const zval *autoload, const char *mode)
{
	const zval *declaration = census_json_field(autoload, mode, strlen(mode));
	return declaration && ((Z_TYPE_P(declaration) == IS_ARRAY && zend_hash_num_elements(Z_ARRVAL_P(declaration)))
		|| (Z_TYPE_P(declaration) == IS_OBJECT && zend_hash_num_elements(Z_OBJPROP_P(declaration))));
}

static void census_autoload(zval *result, const zval *manifest)
{
	static const char *const modes[] = {"psr-4", "psr-0", "classmap", "files"};
	const zval *autoload = census_json_field(manifest, ZEND_STRL("autoload"));
	const zval *dev = census_json_field(manifest, ZEND_STRL("autoload-dev"));
	array_init(result);
	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
		if (Z_TYPE_P(manifest) == IS_OBJECT) {
			add_assoc_bool(result, modes[i], census_autoload_mode(autoload, modes[i]) || census_autoload_mode(dev, modes[i]));
		} else {
			add_assoc_null(result, modes[i]);
		}
	}
	add_assoc_null(result, "custom");
}

static bool census_composer_requirements(census_extension_set *extensions, const zval *object,
		const char *section, size_t section_length)
{
	if (!object || Z_TYPE_P(object) != IS_OBJECT) {
		return false;
	}
	const zval *requirements = census_json_field(object, section, section_length);
	if (!requirements || (Z_TYPE_P(requirements) == IS_ARRAY && !zend_hash_num_elements(Z_ARRVAL_P(requirements)))) {
		return true;
	}
	if (Z_TYPE_P(requirements) != IS_OBJECT) {
		return false;
	}
	zend_string *name;
	const zval *constraint;
	ZEND_HASH_FOREACH_STR_KEY_VAL(Z_OBJPROP_P(requirements), name, constraint) {
		if (name && Z_TYPE_P(constraint) == IS_STRING && zend_string_starts_with_literal_ci(name, "ext-")) {
			php_cli_census_extension_add(extensions, ZSTR_VAL(name) + 4, ZSTR_LEN(name) - 4);
		}
	} ZEND_HASH_FOREACH_END();
	return true;
}

static bool census_composer_package_requirements(census_extension_set *extensions, const zval *packages)
{
	if (!packages || Z_TYPE_P(packages) != IS_ARRAY) {
		return false;
	}
	bool measured = !zend_hash_num_elements(Z_ARRVAL_P(packages));
	const zval *package;
	ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(packages), package) {
		measured |= census_composer_requirements(extensions, package, ZEND_STRL("require"));
	} ZEND_HASH_FOREACH_END();
	return measured;
}

void php_cli_census_composer_init(census_composer *composer, int root)
{
	zend_hash_init(&composer->roots, 0, NULL, NULL, false);
	zend_hash_init(&composer->ancestors, 0, NULL, NULL, false);
	zend_hash_init(&composer->releases, 0, NULL, NULL, false);
	zend_hash_init(&composer->dependency_psr4, 0, NULL, census_psr4_destroy_entry, false);
	zval manifest, lock, installed;
	census_read_json(&manifest, root, "composer.json");
	census_read_json(&lock, root, "composer.lock");
	census_autoload(&composer->autoload, &manifest);
	composer->application_psr4 = Z_TYPE(manifest) == IS_OBJECT ? census_psr4_create(&manifest, NULL) : NULL;

	const zval *config = census_json_field(&manifest, ZEND_STRL("config"));
	const zval *vendor_setting = census_json_field(config, ZEND_STRL("vendor-dir"));
	zend_string *vendor = !vendor_setting ? zend_string_init(ZEND_STRL("vendor"), false)
		: (Z_TYPE_P(vendor_setting) == IS_STRING ? census_normalize_path(NULL, Z_STR_P(vendor_setting), false) : NULL);
	zend_string *metadata = vendor
		? zend_string_concat2(ZSTR_VAL(vendor), ZSTR_LEN(vendor), ZEND_STRL("/composer")) : NULL;
	const int metadata_fd = metadata ? php_cli_census_open_directory(root, ZSTR_VAL(metadata)) : -1;
	census_read_json(&installed, metadata_fd, "installed.json");
	if (metadata_fd != -1) {
		close(metadata_fd);
	}
	const zval *packages = Z_TYPE(installed) == IS_ARRAY ? &installed
		: census_json_field(&installed, ZEND_STRL("packages"));
	const zval *locked = census_json_field(&lock, ZEND_STRL("packages"));
	const zval *locked_dev = census_json_field(&lock, ZEND_STRL("packages-dev"));
	census_extension_set *extensions = &composer->required_extensions;
	composer->requirements_measured = census_composer_requirements(extensions, &manifest, ZEND_STRL("require"));
	composer->requirements_measured |= census_composer_requirements(extensions, &manifest, ZEND_STRL("require-dev"));
	composer->requirements_measured |= census_composer_requirements(extensions, &lock, ZEND_STRL("platform"));
	composer->requirements_measured |= census_composer_requirements(extensions, &lock, ZEND_STRL("platform-dev"));
	composer->requirements_measured |= census_composer_package_requirements(extensions, locked);
	composer->requirements_measured |= census_composer_package_requirements(extensions, locked_dev);
	composer->requirements_measured |= census_composer_package_requirements(extensions, packages);
	composer->available = Z_TYPE(manifest) == IS_OBJECT || Z_TYPE(lock) == IS_OBJECT
		|| (packages && Z_TYPE_P(packages) == IS_ARRAY);

	HashTable seen;
	zend_hash_init(&seen, 0, NULL, NULL, false);
	if (composer->available && census_openable_root(root, vendor)) {
		census_add_dependency_root(composer, vendor, -1);
		census_installed_packages(composer, root, vendor, metadata, packages, &seen);
	}
	census_locked_packages(composer, locked, &seen);
	census_locked_packages(composer, locked_dev, &seen);

	zval *reference;
	ZEND_HASH_FOREACH_VAL(&seen, reference) {
		const zend_long release = Z_LVAL_P(reference);
		composer->unknown_packages += release < 0 || !zend_hash_index_exists(&composer->releases, release);
	} ZEND_HASH_FOREACH_END();

	zend_hash_destroy(&seen);
	if (metadata) {
		zend_string_release(metadata);
	}
	if (vendor) {
		zend_string_release(vendor);
	}
	zval_ptr_dtor(&installed);
	zval_ptr_dtor(&lock);
	zval_ptr_dtor(&manifest);
}

void php_cli_census_composer_destroy(census_composer *composer)
{
	if (composer->application_psr4) {
		census_psr4_destroy(composer->application_psr4);
	}
	zend_hash_destroy(&composer->dependency_psr4);
	zend_hash_destroy(&composer->roots);
	zend_hash_destroy(&composer->ancestors);
	zend_hash_destroy(&composer->releases);
	zval_ptr_dtor(&composer->autoload);
}

static int census_compare_paths(Bucket *left, Bucket *right)
{
	return zend_binary_strcmp(ZSTR_VAL(left->key), ZSTR_LEN(left->key),
		ZSTR_VAL(right->key), ZSTR_LEN(right->key));
}

static bool census_artifact_files(HashTable *files, int directory, zend_string *prefix,
		unsigned int depth, size_t *visited)
{
	DIR *entries = fdopendir(directory);
	if (!entries) {
		close(directory);
		return false;
	}
	bool valid = true;
	while (valid) {
		errno = 0;
		const struct dirent *entry = readdir(entries);
		if (!entry) {
			valid = errno == 0;
			break;
		}
		const char *name = entry->d_name;
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
			continue;
		}
		if (++*visited > CENSUS_ARTIFACT_MAX_ENTRIES) {
			valid = false;
			break;
		}
		struct stat metadata;
		if (fstatat(directory, name, &metadata, AT_SYMLINK_NOFOLLOW) == -1) {
			valid = false;
			break;
		}
		zend_string *path = prefix
			? zend_string_concat3(ZSTR_VAL(prefix), ZSTR_LEN(prefix), "/", 1, name, strlen(name))
			: zend_string_init(name, strlen(name), false);
		if (S_ISREG(metadata.st_mode)) {
			zend_hash_add_empty_element(files, path);
		} else if (S_ISDIR(metadata.st_mode) && depth < CENSUS_ARTIFACT_MAX_DEPTH) {
			const int child = php_cli_census_open_directory(directory, name);
			valid = child != -1 && census_artifact_files(files, child, path, depth + 1, visited);
		} else {
			valid = false;
		}
		zend_string_release(path);
	}
	closedir(entries);
	return valid;
}

static void census_hash_size(PHP_SHA256_CTX *hash, size_t size)
{
	uint64_t value = size;
	unsigned char bytes[8];
	for (size_t i = sizeof(bytes); i > 0; i--) {
		bytes[i - 1] = (unsigned char) value;
		value >>= 8;
	}
	PHP_SHA256Update(hash, bytes, sizeof(bytes));
}

static zend_string *census_artifact_bytes(int root, zend_string *path, size_t limit)
{
	const char *bytes = ZSTR_VAL(path);
	const char *slash = strrchr(bytes, '/');
	if (!slash) {
		return php_cli_census_read_file(root, bytes, limit);
	}
	zend_string *prefix = zend_string_init(bytes, slash - bytes, false);
	const int directory = php_cli_census_open_directory(root, ZSTR_VAL(prefix));
	zend_string_release(prefix);
	if (directory == -1) {
		return NULL;
	}
	zend_string *source = php_cli_census_read_file(directory, slash + 1, limit);
	close(directory);
	return source;
}

static bool census_artifact_matches(int root, const census_public_release *release)
{
	int directory = php_cli_census_open_directory(root, "");
	if (directory == -1) {
		return false;
	}
	HashTable files;
	zend_hash_init(&files, 0, NULL, NULL, false);
	size_t visited = 0;
	bool valid = census_artifact_files(&files, directory, NULL, 0, &visited);
	if (valid) {
		zend_hash_sort(&files, census_compare_paths, false);
		PHP_SHA256_CTX hash;
		PHP_SHA256Init(&hash);
		size_t remaining = CENSUS_ARTIFACT_MAX_BYTES;
		zend_string *filename;
		ZEND_HASH_FOREACH_STR_KEY(&files, filename) {
			zend_string *source = census_artifact_bytes(root, filename, remaining);
			if (!source) {
				valid = false;
				break;
			}
			remaining -= ZSTR_LEN(source);
			census_hash_size(&hash, ZSTR_LEN(filename));
			PHP_SHA256Update(&hash, (const unsigned char *) ZSTR_VAL(filename), ZSTR_LEN(filename));
			census_hash_size(&hash, ZSTR_LEN(source));
			PHP_SHA256Update(&hash, (const unsigned char *) ZSTR_VAL(source), ZSTR_LEN(source));
			zend_string_release(source);
		} ZEND_HASH_FOREACH_END();
		unsigned char digest[32];
		PHP_SHA256Final(digest, &hash);
		char encoded[65];
		static const char hex[] = "0123456789abcdef";
		for (size_t i = 0; i < sizeof(digest); i++) {
			encoded[2 * i] = hex[digest[i] >> 4];
			encoded[2 * i + 1] = hex[digest[i] & 0x0f];
		}
		encoded[64] = '\0';
		valid = valid && strcmp(encoded, release->surface_sha256) == 0;
	}
	zend_hash_destroy(&files);
	return valid;
}

bool php_cli_census_composer_verify(census_composer *composer, zend_string *path, int directory)
{
	const zval *candidate = zend_hash_find(&composer->roots, path);
	if (!candidate || Z_LVAL_P(candidate) < 0) {
		return false;
	}
	const zend_long release = Z_LVAL_P(candidate);
	const census_public_release *rule = &census_public_releases[release];
	if (!census_package_manifest_matches(directory, rule->name)) {
		return false;
	}
	zval *content = zend_hash_index_find(&composer->releases, release);
	ZEND_ASSERT(content);
	if (!census_artifact_matches(directory, rule)) {
		ZVAL_LONG(content, CENSUS_PACKAGE_LOCAL);
		return false;
	}
	ZVAL_LONG(content, CENSUS_PACKAGE_VERIFIED);
	return true;
}

void php_cli_census_composer_report(zval *report, const census_composer *composer)
{
	if (!composer->available) {
		ZVAL_NULL(report);
		return;
	}

	static const char *const states[] = {
		[CENSUS_PACKAGE_LOCKED] = "locked_only",
		[CENSUS_PACKAGE_LOCAL] = "locally_measured",
		[CENSUS_PACKAGE_VERIFIED] = "verified_public",
	};
	zval releases, autoload;
	array_init(&releases);
	size_t unknown_packages = composer->unknown_packages;
	for (size_t i = 0; i < sizeof(census_public_releases) / sizeof(census_public_releases[0]); i++) {
		const zval *state = zend_hash_index_find(&composer->releases, i);
		if (state && Z_LVAL_P(state) == CENSUS_PACKAGE_PENDING) {
			unknown_packages++;
		} else if (state) {
			zval entry;
			array_init(&entry);
			add_assoc_string(&entry, "name", census_public_releases[i].name);
			add_assoc_string(&entry, "version", census_public_releases[i].version);
			add_assoc_string(&entry, "content", states[Z_LVAL_P(state)]);
			add_next_index_zval(&releases, &entry);
		}
	}
	array_init(report);
	ZVAL_COPY(&autoload, &composer->autoload);
	add_assoc_zval(report, "autoload", &autoload);
	add_assoc_zval(report, "packages", &releases);
	add_assoc_string(report, "unrecognized_package_count", php_cli_census_bucket(unknown_packages));
}

void php_cli_census_composer_rules(zval *rules)
{
	zval releases;
	array_init(&releases);
	for (size_t i = 0; i < sizeof(census_public_releases) / sizeof(census_public_releases[0]); i++) {
		const census_public_release *release = &census_public_releases[i];
		zval entry;
		array_init(&entry);
		add_assoc_string(&entry, "name", release->name);
		add_assoc_string(&entry, "version", release->version);
		add_assoc_string(&entry, "reference", release->reference);
		add_assoc_string(&entry, "surface_sha256", release->surface_sha256);
		add_next_index_zval(&releases, &entry);
	}
	add_assoc_zval(rules, "composer_releases", &releases);
}
