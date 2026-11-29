# Census coverage of the PHP 8.4–8.6 deprecation votes

This audit covers the 107 closed votes identified in the handoff. It records
source and configuration evidence from macOS arm64 Census builds of
`8.7.0-dev`. Each row retains the proposal ID from the handoff. Vote outcomes
and PHP runtime behavior are separate from the observations in this audit.

**Verified** means the required dimensions are tested for the stated source
forms. **Partial** means a tested observation covers some of the requested
dimensions. **Unavailable** means the required observation is missing from
this implementation or build. All three statuses are scoped to the collector
and its bounded analysis. The report preserves uncertainty for unresolved
values and incomplete scans.

The [public probes](scripts/dev/census/test_rfc_coverage.py) generate inert
sources from the current build's public registry. They check confirmed calls,
first-class function callables, omitted parameters, selected named-argument
categories, and public symbol reads. They also identify named probe targets
absent from the build.

| Evidence | Tested observations |
| --- | --- |
| [Call facts](sapi/cli/tests/census_call_facts.phpt), [registered functions](sapi/cli/tests/census_registered_functions.phpt), [namespaced functions](sapi/cli/tests/census_namespaced_functions.phpt) | Joint arguments, omission and differing defaults, aliases, variadics, shadowing, unresolved unpacking |
| [Methods and symbols](sapi/cli/tests/census_method_symbols.phpt), [additional symbols](sapi/cli/tests/census_additional_symbols.phpt) | Confirmed receivers, registered public members, access categories, literal stream schemes, same-call stream selector and options type |
| [Syntax](sapi/cli/tests/census_syntax.phpt), [source coverage](sapi/cli/tests/census_source.phpt), [array offsets](sapi/cli/tests/census_array_offsets.phpt), [increments](sapi/cli/tests/census_increments.phpt) | Original spellings, grouped attributes, lexical scope, malformed files, array-offset and increment tuples |
| [Guards](sapi/cli/tests/census_guards.phpt), [constant redeclarations](sapi/cli/tests/census_redeclarations.phpt) | Call-specific guard categories, same-name declaration kind pairs, adjacent declarations and mutually exclusive branches |
| [Architecture](sapi/cli/tests/census_architecture.phpt) | Bucketed parsed files, lines and namespaces, same-class magic-method presence, direct known inheritance and interface methods, property defaults and hooks, scoped return and fallthrough categories |
| [Keywords](sapi/cli/tests/census_keyword_candidates.phpt), [class name resolution](sapi/cli/tests/census_class_name_resolution.phpt) | Candidate contexts and case variants, direct aliases, file-local class and namespace evidence |
| [Configuration](sapi/cli/tests/census_configuration.phpt), [isolated startup](sapi/cli/tests/census_preload.phpt) | Allowlisted raw INI categories and unavailable observations, isolated startup with workload sentinels |
| [Build environment](sapi/cli/tests/census_build_environment.phpt) | Public registered modules, built-in PDO drivers, ODBC manager and LDAP provider evidence |
| [Output callbacks](sapi/cli/tests/census_output_callbacks.phpt) | Inline and named callback binding, aggregate return types, fallthrough, direct writes, one-hop output and unresolved effects |
| [Serialized payloads](sapi/cli/tests/census_serialized_payloads.phpt) | Same-call literal grammar, nested uppercase-S tokens, opaque data, malformed input and parser limits |
| [Source catalogue](sapi/cli/tests/census_method_catalogue.phpt) | Removed DOM method calls and callable references, legacy PDO constants and driver methods, replacement spellings and optional build coverage |
| [Reflected members](sapi/cli/tests/census_reflected_members.phpt) | Member existence, same-reflector constant guards, property defaults and proven target class relations |

Run the public probes with a built CLI.

```sh
python3 -B scripts/dev/census/test_rfc_coverage.py "$(phpbuild path php)"
```

## PHP 8.4

| ID | Proposal | Status | Tested observation and remaining limit |
| --- | --- | --- | --- |
| PHP-8.4-01 | DOM properties | Partial | Direct reads of `DOMDocument::$actualEncoding` and `::$config` on a constructed receiver. DOMEntity acquisition, variable receivers and their access contexts remain unresolved. |
| PHP-8.4-02 | DOM getFeature | Verified | The archived signature supports direct construction, named and positional arguments, first-class callables and literal method references. Catalogue-only calls preserve possible resolution. Variable receivers remain unresolved. |
| PHP-8.4-03 | DOM_PHP_ERR | Partial | Direct `DOM_PHP_ERR` read and `constant` call facts. A string argument is uncoupled from the named constant. |
| PHP-8.4-04 | Serialized uppercase S | Verified | The confirmed call retains uppercase-S presence or absence for recognized whole literal inputs. Quoted ordinary data and opaque bodies do not contribute tokens. Dynamic, malformed and capped literals remain unclassified. |
| PHP-8.4-05 | Session ID options | Partial | The raw INI snapshot retains both configured declarations and valid integer domains. Out-of-range values, target defaults and effective session configuration remain unknown. |
| PHP-8.4-06 | SplFixedArray wakeup | Partial | Direct calls of registered hooks on a constructed `SplFixedArray`. Declaration shapes link direct built-in ancestry to locally declared magic methods. Inherited hooks and transitive overrides remain unresolved. |
| PHP-8.4-07 | XML callbacks | Partial | The XML registration functions and null or literal argument shapes. Callback resolution and association with an `xml_set_object` registration are unavailable. |
| PHP-8.4-08 | dba_key_split | Verified | Required positional null and named false are reported by slot, with string length and unknown expression categories available from the same argument rules. Runtime variable values stay unknown. |
| PHP-8.4-09 | Hash options | Partial | The registered hash calls and their argument slots. Algorithm selectors, option keys and associated value types are unavailable. |
| PHP-8.4-10 | SUNFUNCS constants | Partial | The three allowlisted direct constant reads. Dynamic lookup and additional usage relations are unavailable. |
| PHP-8.4-11 | CSV escape | Partial | Omitted escape slots in the three global CSV functions and the tested `SplFileObject` methods. Same-object CSV control settings and their effects remain unresolved. |
| PHP-8.4-12 | E_STRICT | Partial | Direct `E_STRICT` reads and `error_reporting` call shapes. Masks, directive values and use as a specific argument are unavailable. |
| PHP-8.4-13 | strtok | Verified | One positional argument with an omitted token and two named slots with a one-byte token. Unresolved unpacking stays in coverage. |
| PHP-8.4-14 | Output callback returns | Partial | Confirmed `ob_start` calls retain return categories and fallthrough evidence for inline closures, arrow functions and uniquely indexed file-local functions. Dynamic bindings, branch outcomes and unresolved return expressions remain unknown. |
| PHP-8.4-15 | Output callback writes | Partial | The same call shape records direct `echo` and `print` and output through one resolved helper call. Dynamic calls, nested execution scopes and deeper effects remain unresolved. |
| PHP-8.4-16 | file_put_contents data | Partial | A named array data argument is distinguishable from a null sample. Array shape, element types and values remain unknown. |
| PHP-8.4-17 | MySQLi ping | Partial | Procedural call and first-class callable, plus method call on a proved receiver. Stored or dynamic callable targets remain unknown. |
| PHP-8.4-18 | MySQLi refresh | Partial | Procedural and method calls with individual option slots. Public refresh flags and their join with a call are unavailable. |
| PHP-8.4-19 | MySQLi kill | Partial | Procedural and confirmed method calls, and procedural first-class callable. Indirect and dynamically resolved uses remain unknown. |
| PHP-8.4-20 | MySQLi store_result | Partial | Procedural and method forms with an omitted mode slot, plus a direct `MYSQLI_STORE_RESULT_COPY_DATA` read. The constant read is uncoupled from the call argument. |
| PHP-8.4-21 | lcg_value | Partial | Direct and first-class callable uses of `lcg_value`. Dynamic callable resolution is unavailable. |
| PHP-8.4-22 | uniqid | Verified | Omitted slots and a named empty prefix with a boolean entropy flag, plus coarse use of the returned expression. Dynamic arguments remain unknown. |
| PHP-8.4-23 | MD5 and SHA-1 APIs | Partial | Separate digest API names and binary argument categories, including a named true flag. Algorithm identification via generic hashing APIs is unavailable. |
| PHP-8.4-24 | trigger_error level | Partial | `trigger_error` argument slots and a direct `E_USER_ERROR` read. Named public error levels in the argument vector remain unresolved. |
| PHP-8.4-25 | Underscore class-like names | Verified | Candidate contexts distinguish class-like declaration kinds, import aliases and direct literal class aliases. Dynamic alias targets remain unknown. |
| PHP-8.4-26 | SOAP registration | Partial | A direct `SOAP_FUNCTIONS_ALL` read and a confirmed `SoapServer::addFunction` slot. The constant is uncoupled from the call and variable receiver values remain unknown. |

## PHP 8.5

| ID | Proposal | Status | Tested observation and remaining limit |
| --- | --- | --- | --- |
| PHP-8.5-01 | Case terminators | Verified | Colon and semicolon are counted separately for `case` and `default`. |
| PHP-8.5-02 | Cast spellings | Verified | Canonical and alias spellings for int, bool, float and string are counted from lexer events. |
| PHP-8.5-03 | Grouped attributes | Verified | Attribute-bearing properties and class constants retain their declaration count bucket. |
| PHP-8.5-04 | Backtick expressions | Partial | Backticks are counted as their own syntax category. Interpolation and expression categories are unavailable. |
| PHP-8.5-05 | Serialization hooks | Partial | Declaration shapes link magic methods declared on the same class. Direct built-in ancestry is visible. Inherited hooks and transitive overrides remain unresolved. |
| PHP-8.5-06 | Null offsets | Verified | Known container type, key type and read/write/check/reference context stay in the same tuple. Dynamic operands remain unknown. |
| PHP-8.5-07 | Debug-info returns | Partial | Literal and simple expression returns in `__debugInfo` remain separate from nested closures. Empty and directly terminating bodies establish fallthrough categories. Other paths and runtime values remain unknown. |
| PHP-8.5-08 | Constant redeclaration | Verified | File-local same-name pairs retain global constant, class constant or literal `define` kinds. Adjacent declarations and exclusive arms of one `if` are distinguished. Separate execution scopes, loops and jumps remain unknown, and cross-file pairs are outside the index. |
| PHP-8.5-09 | Closure rebinding | Partial | Confirmed static `Closure::bind` and `::fromCallable` calls. Closure origin, staticness, `$this`, receiver relationship and scope expression are unavailable. |
| PHP-8.5-10 | String increment | Verified | `++` and `--` are grouped with operand type and numeric/nonnumeric string classification when the preceding simple assignment proves it. Other operands and string content without literal evidence retain unknown categories. |
| PHP-8.5-11 | report_memleaks | Partial | The raw INI boolean and observation provenance are represented. Effective runtime value and comparison with the default are unavailable. |
| PHP-8.5-12 | register_argc_argv | Partial | Raw INI boolean, CLI build and approved `$argc`/`$argv`/superglobal access categories. Proven effective values and variable bindings remain unavailable. |
| PHP-8.5-13 | disable_classes | Verified | A raw declaration distinguishes configured public class names, a bucket for other entries and unknown substitutions. Effectiveness on a particular PHP runtime remains outside the observation. |
| PHP-8.5-14 | Reflection accessibility | Partial | Direct `ReflectionMethod` and `ReflectionProperty` calls expose their argument slot. Cast types and literal booleans are representable. Receiver inference stays bounded to direct construction. |
| PHP-8.5-15 | Reflection nullability | Partial | `ReflectionParameter::allowsNull` on a proved receiver. Variable receiver and indirect use remain unknown. |
| PHP-8.5-16 | Reflection constant lookup | Verified | `getConstant` and `getReflectionConstant` retain existence for directly resolved native and file-local declarations. A simple `hasConstant` guard binds the same reflector and member at the first affected statement. Inherited file-local constants and dynamic operands can remain unknown. |
| PHP-8.5-17 | Reflection property defaults | Partial | Direct reflection default queries retain the reflected declaration and its explicit, implicit-null or absent default category. The tuple leaves type information for explicitly initialized properties and unresolved inheritance open. |
| PHP-8.5-18 | SPL object-backed arrays | Partial | Direct `ArrayObject` and `ArrayIterator` construction and `exchangeArray` argument slots. Types from runtime values and inferred receivers remain unknown. |
| PHP-8.5-19 | SplObjectStorage aliases | Partial | Tested legacy and replacement method names on a proved receiver. Override relationships and variable receivers are unavailable. |
| PHP-8.5-20 | Autoload unregistration | Partial | The two public autoload functions are recognized. Callback target classification and matching the prior registration are unavailable. |
| PHP-8.5-21 | settype names | Partial | `settype` reports the type argument slot and string traits. Exact public type-spelling selectors are unavailable. |
| PHP-8.5-22 | get_defined_functions argument | Verified | Omitted and named boolean `exclude_disabled` are distinguished. Runtime expressions and unresolved unpacking stay unknown. |
| PHP-8.5-23 | Directory handles | Partial | Explicit null and omitted arguments, including named null for `readdir`. Proved resource handles from stream-producing calls are unavailable. |
| PHP-8.5-24 | ord input | Verified | Type and zero-, one- and multiple-byte string categories in the character slot. Dynamic lengths stay unknown. |
| PHP-8.5-25 | chr input | Verified | The codepoint slot distinguishes negative, zero, 1–255 and larger integer literals. Runtime expressions and implicit conversion remain unknown. |
| PHP-8.5-26 | Socket timeout alias | Verified | Legacy `socket_set_timeout` and `stream_set_timeout` are distinct for direct and first-class callable use. Dynamic targets stay unknown. |
| PHP-8.5-27 | HTTP response variable | Partial | Named `$http_response_header` accesses and variable-variable syntax. Their relationship to a wrapper call and dynamic value provenance are unavailable. |
| PHP-8.5-28 | FILTER_DEFAULT | Partial | Direct reads of `FILTER_DEFAULT` and `FILTER_UNSAFE_RAW`. Selector and flags in the same filter call are unavailable. |
| PHP-8.5-29 | Filter omission | Partial | Omitted filter or array-options slots retain the registered `FILTER_DEFAULT` expression for all four APIs. Unresolved unpacking remains unknown. |
| PHP-8.5-30 | ODBC driver build | Partial | The macOS build reports unixODBC in manager mode. A build without ODBC leaves both fields unknown. Direct-provider builds remain untested. |
| PHP-8.5-31 | ODBC version assumptions | Partial | The compiled headers supply the ODBC API category (3.8 on the tested build) alongside the provider. Runtime library version stays unknown. |
| PHP-8.5-32 | PDO uri DSNs | Partial | Direct PDO construction and connection slots. DSN scheme classification and its relation to literalness are unavailable. |
| PHP-8.5-33 | PDO warning mode | Partial | Direct `PDO::ERRMODE_WARNING` and `PDO::ATTR_ERRMODE` reads and PDO call slots. The error-mode selector is uncoupled from each call. |
| PHP-8.5-34 | PDO driver members | Verified | Source rules link every legacy constant and driver method to its driver and replacement spelling. The collector retains exact spellings, rejects known incompatible literal DSNs and preserves uncertainty for unobserved runtime connections. The fixture also passes without PDO linked into the CLI. |
| PHP-8.5-35 | PDO transaction constants | Verified | Separate direct reads for all five legacy PDO constants and their five Pdo-Pgsql counterparts. Dynamic names remain unknown. |
| PHP-8.5-36 | finfo cleanup | Verified | Confirmed direct and first-class callable uses of `finfo_close`. |
| PHP-8.5-37 | XML cleanup | Verified | Confirmed direct and first-class callable uses of `xml_parser_free`. |
| PHP-8.5-38 | cURL cleanup | Verified | Confirmed direct and first-class callable uses of `curl_close`. |
| PHP-8.5-39 | cURL share cleanup | Verified | Confirmed direct and first-class callable uses of `curl_share_close`. |
| PHP-8.5-40 | GD cleanup | Verified | Confirmed direct and first-class callable uses of `imagedestroy`. |
| PHP-8.5-41 | OpenSSL derive length | Verified | Omitted and explicitly named zero length, with other integer ranges available from the argument classifier. Runtime expressions remain unknown. |
| PHP-8.5-42 | intl error level | Partial | The raw INI snapshot retains the approved `intl.error_level` categories and preserves unknown values. Source mutations of that directive remain unresolved. |
| PHP-8.5-43 | MySQLi execute alias | Verified | Direct and first-class callable uses retain the distinct `mysqli_execute` and `mysqli_stmt_execute` names. |
| PHP-8.5-44 | Oracle LDAP | Partial | The tested LDAP headers identify OpenLDAP, and the minimal build leaves the provider unknown. Oracle build verification and the historical Oracle-only symbol inventory are unavailable. |
| PHP-8.5-45 | finfo context | Verified | Omitted and named explicit null for `finfo_buffer`. Dynamic context values remain unknown. |
| PHP-8.5-46 | RFC7231 constants | Partial | Direct reads of both global and interface constants, and a `date` call shape. Format use is uncoupled from the constant read. |

## PHP 8.6

| ID | Proposal | Status | Tested observation and remaining limit |
| --- | --- | --- | --- |
| PHP-8.6-01 | List syntax | Verified | Long list and short destructuring forms retain assignment versus foreach context. |
| PHP-8.6-02 | Finally returns | Verified | A return counts within its function's finally ancestry. Nested closures and declarations get independent ownership. |
| PHP-8.6-03 | let candidate | Verified | The declaration, alias and case categories are emitted by the keyword rules. Literal class aliases are resolved locally. |
| PHP-8.6-04 | namespace constant candidate | Verified | Exact and case-variant constant declarations are distinct for classes, interfaces, traits and enums. Method and enum case contexts are separate. |
| PHP-8.6-05 | in/out/inout candidates | Verified | The three candidates retain separate context and case counts. Direct literal class alias targets and namespace concatenations are supported. |
| PHP-8.6-06 | is candidate | Verified | Function declaration, import alias and direct literal class alias contexts are tested. |
| PHP-8.6-07 | readonly function candidate | Verified | Function versus method declaration context is part of the finite candidate rules. Reserved forms rejected by the compiled grammar remain unavailable. |
| PHP-8.6-08 | Underscore constant/alias | Partial | Constant declarations and class-import aliases are distinct. A call to `define` lacks dynamic constant-name candidate classification. |
| PHP-8.6-09 | Underscore function | Verified | A user-function declaration context is distinct from a confirmed built-in `_` or `gettext` call. |
| PHP-8.6-10 | array_walk object input | Verified | The public names and first argument slot distinguish known object input. Runtime expression types stay unknown. |
| PHP-8.6-11 | Zlib option objects | Verified | Initializer and option presence, with a named object cast and a named array tested. |
| PHP-8.6-12 | Zlib filter options | Verified | The known Zlib selector, append/prepend API and options type occupy the same tuple. Dynamic selector or parameter values remain unknown. |
| PHP-8.6-13 | Bzip2 filter options | Verified | A Bzip2-enabled macOS CLI retains both concrete selectors, append and prepend API identities, and object, array and unknown options on the same calls. The standard build leaves selectors unavailable when the factory is absent. |
| PHP-8.6-14 | mb_convert_variables objects | Partial | Fixed and variadic positions use joint argument categories. Recursive object presence in arrays is unavailable. |
| PHP-8.6-15 | http_build_query objects | Partial | The top-level data slot distinguishes an object cast. Nested-object evidence is unavailable. |
| PHP-8.6-16 | is_double alias | Partial | `is_double` and `is_float` appear independently when used. Explicit canonical-target metadata is unavailable. |
| PHP-8.6-17 | is_integer alias | Partial | `is_integer` and `is_int` retain independent call and callable uses. Explicit canonical-target metadata is unavailable. |
| PHP-8.6-18 | is_long alias | Partial | `is_long` and `is_int` retain independent call and callable uses. Explicit canonical-target metadata is unavailable. |
| PHP-8.6-19 | doubleval alias | Partial | `doubleval` and `floatval` retain independent call and callable uses. Explicit canonical-target metadata is unavailable. |
| PHP-8.6-20 | define third argument | Verified | Omitted and explicit named boolean third arguments are distinct. Runtime expressions and unresolved unpacking remain unknown. |
| PHP-8.6-21 | is_subclass_of flags | Verified | First argument type stays with the boolean/omission category for `allow_string`. The generated build signature supplies the omitted default. |
| PHP-8.6-22 | is_a flags | Verified | First argument type stays with the boolean/omission category for `allow_string`. The generated default differs from `is_subclass_of`. |
| PHP-8.6-23 | strcoll | Partial | `strcoll` and a direct `Collator::compare` call are distinguishable. The collector makes no replacement or runtime-equivalence inference. |
| PHP-8.6-24 | Locale sort selector | Partial | Direct `SORT_LOCALE_STRING` reads and `sort` argument slots. The selector is uncoupled from the individual sort call. |
| PHP-8.6-25 | metaphone | Verified | Direct and first-class callable use and an omitted optional argument. Unresolved unpacking remains unknown. |
| PHP-8.6-26 | Dechunk filter | Partial | Literal `dechunk` attachment is distinguished from other registered filters. Filter selectors within `php://filter` URLs are unavailable. |
| PHP-8.6-27 | Reflected property receiver | Verified | The two setters retain staticness and same-class, subclass, unrelated or unknown relationships for supported object constructions. Dynamic operands and unresolved ancestry retain unknown. |
| PHP-8.6-28 | Reflected static invocation | Partial | Confirmed reflection invocation methods have first-argument categories. The reflected method's own staticness is unavailable. |
| PHP-8.6-29 | ArrayIterator members | Partial | The ten named members resolve on directly constructed ArrayIterator receivers. A variable's ArrayIterator/ArrayObject relationship stays unknown. |
| PHP-8.6-30 | spl_classes | Verified | Confirmed direct and first-class callable use of `spl_classes`. Dynamic references stay unknown. |
| PHP-8.6-31 | spl_object_hash | Partial | Both public APIs are distinct, with coarse result-use categories. Key, comparison and string-specific flows are unavailable. |
| PHP-8.6-32 | SplFileObject CSV | Partial | Confirmed calls of each CSV member are distinct. Override/inheritance and same-object CSV settings are unavailable. |
| PHP-8.6-33 | MySQLi statement init | Partial | Procedural and OO initializer IDs and omitted constructor query slot. Indirect construction and runtime query values stay unknown. |
| PHP-8.6-34 | MySQLi charset metadata | Partial | Procedural and OO charset calls are distinguishable. Reading properties of the returned value is unavailable. |
| PHP-8.6-35 | Session handler capability | Partial | The public registration call is recognized. The declaration collector links selected public methods to directly declared internal interfaces, including session interfaces. Association with registration and inherited implementations remains unresolved. |
