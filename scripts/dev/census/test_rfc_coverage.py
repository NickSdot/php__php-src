"""Check the public-symbol and argument subsets referenced by RFC_COVERAGE.md."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


FUNCTIONS = {
    "8.4-03": ("constant",),
    "8.4-04": ("unserialize",),
    "8.4-07": (
        "xml_set_object", "xml_set_element_handler", "xml_set_character_data_handler",
        "xml_set_processing_instruction_handler", "xml_set_default_handler",
        "xml_set_unparsed_entity_decl_handler", "xml_set_notation_decl_handler",
        "xml_set_external_entity_ref_handler", "xml_set_start_namespace_decl_handler",
        "xml_set_end_namespace_decl_handler",
    ),
    "8.4-08": ("dba_key_split",),
    "8.4-09": ("hash", "hash_init", "hash_file"),
    "8.4-11": ("fputcsv", "fgetcsv", "str_getcsv"),
    "8.4-12": ("error_reporting",),
    "8.4-13": ("strtok",),
    "8.4-14": ("ob_start",),
    "8.4-15": ("ob_start",),
    "8.4-16": ("file_put_contents",),
    "8.4-17": ("mysqli_ping",),
    "8.4-18": ("mysqli_refresh",),
    "8.4-19": ("mysqli_kill",),
    "8.4-20": ("mysqli_store_result",),
    "8.4-21": ("lcg_value",),
    "8.4-22": ("uniqid",),
    "8.4-23": ("md5", "sha1", "md5_file", "sha1_file"),
    "8.4-24": ("trigger_error",),
    "8.5-08": ("define",),
    "8.5-10": ("str_increment",),
    "8.5-20": ("spl_autoload_unregister", "spl_autoload_call"),
    "8.5-21": ("settype",),
    "8.5-22": ("get_defined_functions",),
    "8.5-23": ("readdir", "rewinddir", "closedir"),
    "8.5-24": ("ord",),
    "8.5-25": ("chr",),
    "8.5-26": ("socket_set_timeout", "stream_set_timeout"),
    "8.5-29": ("filter_var", "filter_input", "filter_var_array", "filter_input_array"),
    "8.5-36": ("finfo_close",),
    "8.5-37": ("xml_parser_free",),
    "8.5-38": ("curl_close",),
    "8.5-39": ("curl_share_close",),
    "8.5-40": ("imagedestroy",),
    "8.5-41": ("openssl_pkey_derive",),
    "8.5-43": ("mysqli_execute", "mysqli_stmt_execute"),
    "8.5-44": ("ldap_connect",),
    "8.5-45": ("finfo_buffer",),
    "8.5-46": ("date",),
    "8.6-08": ("define",),
    "8.6-09": ("_", "gettext"),
    "8.6-10": ("array_walk", "array_walk_recursive"),
    "8.6-11": ("inflate_init", "deflate_init"),
    "8.6-12": ("stream_filter_append", "stream_filter_prepend"),
    "8.6-13": ("stream_filter_append", "stream_filter_prepend"),
    "8.6-14": ("mb_convert_variables",),
    "8.6-15": ("http_build_query",),
    "8.6-16": ("is_double", "is_float"),
    "8.6-17": ("is_integer", "is_int"),
    "8.6-18": ("is_long", "is_int"),
    "8.6-19": ("doubleval", "floatval"),
    "8.6-20": ("define",),
    "8.6-21": ("is_subclass_of",),
    "8.6-22": ("is_a",),
    "8.6-23": ("strcoll",),
    "8.6-24": ("sort",),
    "8.6-25": ("metaphone",),
    "8.6-26": ("stream_filter_append", "stream_filter_prepend"),
    "8.6-30": ("spl_classes",),
    "8.6-31": ("spl_object_hash", "spl_object_id"),
    "8.6-33": ("mysqli_stmt_init",),
    "8.6-34": ("mysqli_get_charset",),
    "8.6-35": ("session_set_save_handler",),
}

CSV_METHODS = ("SplFileObject::setCsvControl", "SplFileObject::getCsvControl",
               "SplFileObject::fputcsv", "SplFileObject::fgetcsv")
METHODS = {
    "8.4-02": ("DOMImplementation::getFeature",),
    "8.4-06": ("SplFixedArray::__wakeup", "SplFixedArray::__serialize", "SplFixedArray::__unserialize"),
    "8.4-11": CSV_METHODS,
    "8.4-17": ("mysqli::ping",),
    "8.4-18": ("mysqli::refresh",),
    "8.4-19": ("mysqli::kill",),
    "8.4-20": ("mysqli::store_result",),
    "8.4-26": ("SoapServer::addFunction",),
    "8.5-09": ("Closure::bind", "Closure::bindTo", "Closure::call", "Closure::fromCallable"),
    "8.5-14": ("ReflectionMethod::setAccessible", "ReflectionProperty::setAccessible"),
    "8.5-15": ("ReflectionParameter::allowsNull",),
    "8.5-16": ("ReflectionClass::getConstant", "ReflectionClass::hasConstant"),
    "8.5-17": ("ReflectionProperty::getDefaultValue", "ReflectionProperty::hasDefaultValue"),
    "8.5-18": ("ArrayObject::__construct", "ArrayIterator::__construct", "ArrayObject::exchangeArray"),
    "8.5-19": tuple("SplObjectStorage::" + member for member in
                    ("contains", "attach", "detach", "offsetExists", "offsetSet", "offsetUnset")),
    "8.5-32": ("PDO::__construct", "PDO::connect"),
    "8.5-33": ("PDO::setAttribute", "PDO::__construct"),
    "8.5-45": ("finfo::buffer",),
    "8.6-23": ("Collator::compare",),
    "8.6-27": ("ReflectionProperty::setValue", "ReflectionProperty::setRawValue"),
    "8.6-28": ("ReflectionMethod::invoke", "ReflectionMethod::invokeArgs"),
    "8.6-29": tuple("ArrayIterator::" + member for member in
                    ("getFlags", "setFlags", "asort", "ksort", "uasort", "uksort", "natsort",
                     "natcasesort", "unserialize", "serialize")),
    "8.6-32": CSV_METHODS,
    "8.6-33": ("mysqli::stmt_init", "mysqli_stmt::__construct"),
    "8.6-34": ("mysqli::get_charset",),
}

CONSTANTS = {
    "8.4-03": ("DOM_PHP_ERR",),
    "8.4-10": ("SUNFUNCS_RET_STRING", "SUNFUNCS_RET_DOUBLE", "SUNFUNCS_RET_TIMESTAMP"),
    "8.4-12": ("E_STRICT",),
    "8.4-20": ("MYSQLI_STORE_RESULT_COPY_DATA",),
    "8.4-24": ("E_USER_ERROR",),
    "8.4-26": ("SOAP_FUNCTIONS_ALL",),
    "8.5-28": ("FILTER_DEFAULT", "FILTER_UNSAFE_RAW"),
    "8.5-33": ("PDO::ERRMODE_WARNING", "PDO::ATTR_ERRMODE"),
    "8.5-35": tuple(prefix + "TRANSACTION_" + status
                    for prefix in ("PDO::PGSQL_", "Pdo\\Pgsql::")
                    for status in ("IDLE", "ACTIVE", "INTRANS", "INERROR", "UNKNOWN")),
    "8.5-46": ("DATE_RFC7231", "DateTimeInterface::RFC7231"),
    "8.6-24": ("SORT_LOCALE_STRING",),
}

ARGUMENT_CASES = (
    ("8.4-08", "dba_key_split", "key: false", "key", "bool", "false"),
    ("8.4-08", "dba_key_split", "key: 'key'", "key", "string", "multiple_bytes"),
    ("8.4-13", "strtok", "string: 'text', token: ','", "token", "string", "one_byte"),
    ("8.4-16", "file_put_contents", "filename: 'sink', data: []", "data", "array", None),
    ("8.4-22", "uniqid", "prefix: '', more_entropy: true", "prefix", "string", "zero_bytes"),
    ("8.4-23", "md5", "string: 'text', binary: true", "binary", "bool", "true"),
    ("8.5-22", "get_defined_functions", "exclude_disabled: false", "exclude_disabled", "bool", "false"),
    ("8.5-23", "readdir", "dir_handle: null", "dir_handle", "null", "null"),
    ("8.5-24", "ord", "character: ''", "character", "string", "zero_bytes"),
    ("8.5-24", "ord", "character: 'a'", "character", "string", "one_byte"),
    ("8.5-24", "ord", "character: 'abc'", "character", "string", "multiple_bytes"),
    ("8.5-25", "chr", "codepoint: -1", "codepoint", "int", "integer_negative"),
    ("8.5-25", "chr", "codepoint: 0", "codepoint", "int", "integer_zero"),
    ("8.5-25", "chr", "codepoint: 255", "codepoint", "int", "integer_1_255"),
    ("8.5-25", "chr", "codepoint: 256", "codepoint", "int", "integer_above_255"),
    ("8.5-41", "openssl_pkey_derive", "public_key: null, private_key: null, key_length: 0",
     "key_length", "int", "integer_zero"),
    ("8.5-41", "openssl_pkey_derive", "public_key: null, private_key: null, key_length: 32",
     "key_length", "int", "integer_1_255"),
    ("8.5-45", "finfo_buffer", "finfo: null, string: 'data', context: null", "context", "null", "null"),
    ("8.6-10", "array_walk", "array: (object) [], callback: null", "array", "object", None),
    ("8.6-10", "array_walk_recursive", "array: (object) [], callback: null", "array", "object", None),
    ("8.6-11", "deflate_init", "encoding: 1, options: (object) []", "options", "object", None),
    ("8.6-11", "inflate_init", "encoding: 1, options: []", "options", "array", None),
    ("8.6-15", "http_build_query", "data: (object) []", "data", "object", None),
    ("8.6-20", "define", "constant_name: 'PrivateConstantCanary', value: null, case_insensitive: true",
     "case_insensitive", "bool", "true"),
)


def require(condition, context):
    if not condition:
        raise AssertionError(context)


def census(php, *args):
    return json.loads(subprocess.check_output([php, "--census", *args]))


def required_arguments(parameters):
    return ", ".join("null" for parameter in parameters if not parameter["optional"])


def exercise(php):
    rules = census(php, "--build-rules")
    probes, checks, unavailable = [], [], set()
    for targets, family in ((FUNCTIONS, "functions"), (METHODS, "methods")):
        for name in sorted(set().union(*targets.values())):
            if name not in rules[family]:
                unavailable.add(name)
                continue
            parameters = rules[family][name] or []
            arguments = required_arguments(parameters)
            if family == "methods":
                cls, method = name.split("::", 1)
                constructor = f"new \\{cls}({required_arguments(rules[family].get(cls + '::__construct') or [])})"
                call = f"new \\{cls}({arguments})" if method == "__construct" else f"({constructor})->{method}({arguments})"
                if cls == "Closure":
                    call = f"(static function () {{}})->{method}({arguments})"
                    if method in ("bind", "fromCallable"):
                        call = f"\\Closure::{method}({arguments})"
                    else:
                        # The native receiver classifier covers direct construction and static lookup.
                        continue
                probes.append(f"{call};")
            else:
                probes.extend((f"\\{name}({arguments});", f"\\{name}(...);"))
            checks.append((family, name, parameters))

    symbols = []
    for name in sorted(set().union(*CONSTANTS.values())):
        family = "class_constants" if "::" in name else "constants"
        if name not in rules["symbols"][family]:
            unavailable.add(name)
            continue
        symbols.append((family, name))
        probes.append(f"\\{name};")
    for name in rules["symbols"]["properties"]:
        if name in ("DOMDocument::$actualEncoding", "DOMDocument::$config", "DOMEntity::$actualEncoding",
                    "DOMEntity::$encoding", "DOMEntity::$version"):
            cls, member = name.split("::$", 1)
            if cls == "DOMEntity":
                # Obtaining a DOMEntity needs runtime or return-type receiver inference.
                continue
            probes.append(f"(new \\{cls}())->{member};")
            symbols.append(("properties", name))

    arguments = []
    for identifier, name, expression, slot, kind, trait in ARGUMENT_CASES:
        if name not in rules["functions"]:
            continue
        require(any(parameter["name"] == slot for parameter in rules["functions"][name]), (identifier, name, slot))
        probes.append(f"\\{name}({expression});")
        arguments.append((identifier, name, slot, kind, trait))
    if "uniqid" in rules["functions"]:
        probes.append("$value = \\uniqid(prefix: '', more_entropy: true);")
    if "mb_convert_variables" in rules["functions"]:
        probes.append("\\mb_convert_variables('UTF-8', null, $value, $other);")

    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        for index, group in enumerate(range(0, len(probes), 30)):
            (root / f"case-{index}.php").write_text("<?php\n" + "\n".join(probes[group:group + 30]))
        report = census(php, "export", root)
    require(report["coverage"]["application"]["files_failed"] == "0", "A synthetic probe failed to parse")
    result = report["application"]
    for family, name, parameters in checks:
        calls = result[family].get(name)
        require(calls, (family, name))
        expected = {"parameter": [p["name"] for p in parameters if not p["variadic"]],
                    "form": ["omitted" if p["optional"] else "positional" for p in parameters if not p["variadic"]]}
        require(any(all([arg[key] for arg in row["arguments"]] == expected[key] for key in expected)
                    and all(arg.get("types") == ["null"] for arg in row["arguments"] if arg["form"] != "omitted")
                    for row in calls["calls"]), (family, name, expected))
        if family == "functions":
            require(bool(calls["other_uses"].get("first_class_callable")), (family, name, "callable use"))
    for family, name in symbols:
        require(result["symbols"].get(family, {}).get(name, {}).get("read"), (family, name))
    for identifier, name, slot, kind, trait in arguments:
        require(any(argument["parameter"] == slot and argument["form"] == "named" and argument["types"] == [kind]
                    and (trait is None or trait in argument["traits"])
                    for row in result["functions"][name]["calls"] for argument in row["arguments"]),
                (identifier, name, slot, kind, trait))
    if "uniqid" in rules["functions"]:
        require(any(row["result_use"] == "assigned" and row["arguments"][0]["traits"] == ["zero_bytes"]
                    and row["arguments"][1]["traits"] == ["true"]
                    for row in result["functions"]["uniqid"]["calls"]), "8.4-22 joint prefix and entropy")
    if "mb_convert_variables" in rules["functions"]:
        require(any(len(row["arguments"]) == 4 and row["arguments"][3].get("variadic_index") == 0
                    and row["arguments"][3]["types"] == ["unknown"]
                    for row in result["functions"]["mb_convert_variables"]["calls"]), "8.6-14 variadic position")
    for name in FUNCTIONS["8.5-29"]:
        if name in rules["functions"]:
            slot = "options" if name.endswith("_array") else "filter"
            require(any(parameter["name"] == slot and parameter["default_expression"] == "FILTER_DEFAULT"
                        for parameter in rules["functions"][name]), ("8.5-29", name, slot, "default"))
    require("PrivateConstantCanary" not in json.dumps(report), "Unapproved source spelling escaped")
    print(f"Verified {len(checks)} public call targets, {len(symbols)} symbol reads and {len(arguments)} named argument shapes")
    if unavailable:
        print("Unavailable in this build", ", ".join(sorted(unavailable)))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: python3 -B test_rfc_coverage.py /absolute/path/to/php")
    exercise(Path(sys.argv[1]).resolve(strict=True))
