# PHP Census implementation status

The source baseline is php-src
`45a58adc13ab7ce480865928d32a6244813bce7b` (`8.7.0-dev`).

## Local CLI proof

```sh
php --census export /path/to/application
phpbuild php --census export php-census-handoff/fixtures
```

Place `--census` first. The default target is the current directory. An
explicit export writes the JSON report to stdout. Census selects its startup
mode before reading PHP configuration and establishes parser state with
fixed INI settings. The
CLI scanner uses directory-relative file descriptors to bound traversal and
Zend scanner events to retain original spellings during native AST parsing.
Names used to resolve imports are discarded with the file's AST.

The proof covers `(int)` and `(integer)` casts, candidate identifiers, joint
argument shapes for registered internal functions, and `::class` operand and
import forms. Group imports and qualified namespace
prefixes resolve against the same function registry. Output distinguishes
positional, named, omitted, and indexed variadic arguments, along with
first-class callable references. Omission preserves the distinction between
the two `allow_string` defaults. Possible namespace fallback and unresolved
unpacking contribute to coverage. Class existence and namespace intent
remain ambiguous where there is no evidence.

`php --census --build-rules` exports deterministic function, method, and
symbol rules from the isolated build. It uses the same public registry as
the scanner. Function aliases retain their registered names. The callable
rules include default expressions, arity and variadic metadata, so a
validator can reject unknown symbols and parameters without a duplicate
name list.

The source catalogue supplements the registry for removed DOM and
driver-specific PDO members. It covers `DOMImplementation::getFeature`,
42 legacy PDO constant pairs, and the PostgreSQL and SQLite driver methods
with their replacement spellings. Catalogue-only method calls use the
`possible` resolution category. The call row preserves the directly
constructed receiver and mapped arguments. First-class callables and
two-element method references supplied to known callable APIs have separate
counts. Known incompatible PDO DSN prefixes exclude a driver method, and
unknown connections remain unresolved. DSNs and source identifiers stay in
memory. The catalogue uses SQLite's registered `ATTR_OPEN_FLAGS` spelling.

Method facts cover public constructors, public static calls on a resolved
class, and calls on a directly constructed receiver. The key and receiver
use the registered receiver class, including when the public method is
inherited. Variable receivers contribute unresolved coverage. The scanner
records built-in class instantiation, inheritance and interface references,
type references, `instanceof`, public constant reads and built-in attribute
use. The `::class` collector recognizes registered classes, file-local
top-level declarations and declared namespace prefixes. Dual class and
namespace evidence remains ambiguous. The temporary index is limited to
1,024 class keys and 1,024 namespace keys per file. Each key is at most
1,024 bytes. Reports retain the resolution category without the operand.

Property facts use registered public members on directly constructed or
static receivers. Predefined variable facts count exact spellings and access
context. They express source occurrences. A variable's runtime definition
depends on scope and SAPI.

Reflection facts link the call to its member's existence, staticness,
default and the target object's class relation when the source supports it.
The scanner reads registered declarations or directly indexed file-local
declarations. It recognizes direct construction and adjacent reflector
assignments. For a simple `hasConstant` branch it checks the same reflector
and constant name at the first statement. It leaves later mutations and
dynamic targets unresolved. A file-local property inherited through an
unresolved parent or trait keeps unknown existence and defaults. A
fully qualified parent chain can prove subclass compatibility. Only
categories appear in the report.

Stream wrapper facts retain only the canonical scheme from literal path
operands in selected filesystem APIs and include expressions. The scanner
reads the registered scheme table without invoking wrappers. Stream filter
facts recognize concrete public selectors for `stream_filter_append` and
`stream_filter_prepend`. The call record keeps the selector with the option
type, including types established by a cast. The build rules export the
allowed selector values and their function and parameter bindings.

The scanner reads regular `.php` files, skips nested symlinks and VCS
directories, and deduplicates hard-linked files. Limits include 4 MiB per
source, 8,192 lexer events per parse, AST depth 256, 100,000 directory
entries, and a 30-second deadline checked between entries. Counts are
bucketed. Coverage is partial and unavailable observations use null.
Explicit exports use null for period and deduplication ID. Scheduled local
snapshots fill those fields. Unmeasured dependency coverage counters are
null. The handoff's complete-report schema requires values for those fields.

The environment reports the scanner's OS, architecture, SAPI and build
flags. Census reads a regular `php.ini` at the selected root in raw mode.
Nineteen directives have explicit encoders. Path and destination directives
retain only categories. Session ID options keep integers within their
supported ranges. Selected error masks and OPcache modes use finite
categories. Disable lists retain sorted public symbols from the scanner's
registry and a bucket for other entries. The receiver checks each symbol
against the corresponding build catalogue. Substitutions and comparisons
with the target's defaults remain unknown.
Path- and host-scoped sections are excluded from this snapshot. Missing,
unreadable or malformed configuration yields unavailable INI data.

The isolated scanner records approved bundled modules registered at startup
and the PDO drivers associated with built-in modules. It reports compile-time
ODBC provider, link mode and API level, plus the LDAP provider when known.
The macOS build reports unixODBC in manager mode with API 3.8 and OpenLDAP.
The minimal CLI leaves provider fields unavailable. Runtime library versions
and production-loaded modules remain unavailable.

The extension report records three sources separately. Recognized global INI
extension settings contribute public library names. Composer runtime and
development requirements contribute approved `ext-*` names from the project
manifest, lockfile and installed-package metadata. Confirmed source calls,
class references, constants and literal `extension_loaded()` probes contribute
names from successfully parsed files. A malformed INI, absent Composer
metadata or absence of parsed source leaves the corresponding observation
unavailable. The report contains no library paths, version constraints,
private extension names or callback operands.

The build exports 67 syntax rules. The collector combines original cast
tokens with AST facts for constructor parentheses, switch terminators,
destructuring, references, declarations, calls, and control flow.
`return_in_finally` follows the current declaration scope. Grouped
attribute facts preserve the declaration kind and group-size bucket.
Array-offset tuples record source access context and bounded container and
key types, including confirmed `array_key_exists` calls. Unproven types and
omitted append indices are unknown. No PHPDoc facts are reported yet.

Increment and decrement tuples record the operand type and, for a literal
string, its numeric or nonnumeric category. Type evidence comes from an
adjacent simple assignment to the same variable in a statement list.
The collector also handles a direct increment on the right of a simple
assignment. Intervening statements, compound expressions and dynamic
operands leave the operand type unknown. Both Laravel.io exports passed the
updated receiver contract and retained unknown operand types for the
application's increment and decrement observations.

Census reports recognized `if` predicates for PHP version checks,
`function_exists`, `extension_loaded` and `class_exists`. It adds the nearest
applicable guard category to a public call record. Function guards match the
called API, extension guards match the module and class guards match the
proved receiver. The scanner handles a single negation and the opposite arm
of a simple if/else. A nested declaration starts a new execution scope.
Compound predicates and dynamic targets remain unresolved. Files with a
`goto` token retain predicate counts and omit call-specific links.

The per-file constant index pairs global and class constant declarations
and confirmed literal `define` calls by their Zend spelling rules. Reports
retain declaration kinds, bucketed pair counts and the source overlap
category. Adjacent direct declarations provide same-path evidence. Separate
arms of a shared `if` give exclusive-path evidence outside loops and files
with jumps. Other pairs retain unknown overlap. The index holds at most 512
declarations per file and releases all private names after that file. Both
pinned Laravel.io exports passed the updated contract. The application
reported `function_exists` guards and installed dependencies reported all
four guard categories.

Confirmed `ob_start()` calls link inline closures, arrow functions and
uniquely indexed file-local functions to return and output categories. The
same call row retains the mapped callback argument and its body facts.
`echo` and `print` contribute direct output evidence. A resolved direct
call to a local helper or a selected built-in output function can contribute
transitive evidence. Nested declarations have their own execution scope.
Conditional bindings, unresolved calls and deeper call chains remain
unknown. An analysis walks at most 512 nodes per body, 4,096 per file and
48 AST levels. The report contains no callback names or literal values.

Confirmed `unserialize()` calls add an uppercase-S presence or absence
trait when the literal data argument matches the bounded serialization
grammar. The collector checks lengths, nested pairs and hexadecimal escapes
without decoding the data. It skips ordinary string contents and opaque
custom-object bodies by byte length. Dynamic, malformed and oversized data
keep the ordinary argument facts without a serialization trait. Limits are
64 KiB, 1,024 grammar nodes and 32 levels per literal. Object availability,
reference semantics and runtime deserialization effects remain unknown.

Architecture facts include physical lines and namespace counts for parsed
files, declaration shapes, and type histograms for parameters, returns,
properties and class constants. Property rows preserve visibility, static
and readonly state, explicit array and other defaults, implicit null,
promotion and hook presence. A promoted parameter's default belongs to
the parameter. A hooked property's default is unknown unless it has an
explicit initializer. Declaration rows link co-occurring magic methods,
directly resolved built-in ancestors and interfaces, and selected public
interface methods. Private names stay in memory. A declaration with an
unresolved ancestor has unknown inheritance depth.

Magic-method rows record explicit returns from that method's scope. An
empty body shows fallthrough, and a direct top-level return or throw rules
it out in files without jumps. Other control flow keeps fallthrough unknown.
The build-derived receiver validates each architecture shape. Each group
retains up to 2,048 distinct shapes per shape family and 4,096 distinct
namespace keys. Both pinned Laravel.io reports passed the contract. The
application retained the same 54 declaration, 33 property and four
magic-method body shapes after installation of its Composer dependencies.

The generated keyword rules cover `let`, `is`, `in`, `out`, `inout`,
`namespace`, `readonly` and `_`. The collector records declarations,
namespace components, explicit and implicit import aliases, and confirmed
`class_alias` calls with an identifiable literal target. It distinguishes
exact and case-variant spellings in each context. Constants in classes,
interfaces, traits and enums have separate contexts. A direct concatenation
of `__NAMESPACE__` with a backslash-prefixed literal contributes a syntax
fact and can supply a `class_alias` target. Only the approved candidate and
context appear in the report.

## Composer dependency collection

Census reads `composer.json`, `composer.lock`, and the selected vendor
directory's `composer/installed.json` as bounded JSON. It reports declared
autoload strategies and uses vendor and installed-package roots to separate
application facts from dependency facts. Custom relative installation paths
must resolve beneath the selected project without following symlinks.
Hard-linked source is counted once, with application paths taking precedence.
Package names outside the public allowlist contribute only to a bucket.

PSR-4 buckets compare each named class, interface, trait and enum with its
visited relative path. The scanner compares the configured prefix, remaining
namespace segments, declaration name and `.php` suffix byte for byte. It
considers all applicable in-root bases from the root manifest's autoload and
autoload-dev sections or from the owning installed package's autoload
metadata. A matching base establishes correspondence. A malformed or
out-of-package base, missing metadata or a capped map can leave an
observation unresolved. Each map is limited to 256 bases and 16 KiB of names
and paths. Installed metadata is considered for up to 256 package roots.
The comparison describes source placement. Effective loader order, custom
autoloaders and symlink aliases remain outside this observation. Reports
carry only the four count buckets.

The [public release manifest](sapi/cli/census_composer_releases.json)
defines five pinned public releases. It generates a 903-byte C header
that ships with the CLI. The [release procedure](docs/census/RELEASE_REVIEW.md#composer-release-catalogue)
checks the manifest, retained ZIPs, generated table and native rule output
offline. The rule fingerprints each relative file path and its exact bytes,
using bytewise path order and unsigned 64-bit big-endian lengths.
Verification uses the opened package directory, with bounds on entry
count, depth and total bytes. Exact matches substitute the public release
for standalone package facts. The integration test verifies local
measurement after a one-byte change or a generated PHP addition, and
`locked_only` after package removal.

## Local lifecycle

```sh
php --census /srv/app/current
php --census status /srv/app/current
php --census off /srv/app/current
php --census local /srv/app/current
```

Use the first command after deployment or from a monthly scheduler under the
same OS account. A deployment-only hook covers months with deployment activity.
Default local mode saves one sanitized snapshot per UTC month. The current
snapshot serves as the local due marker. The two newest snapshots are retained.
`status` shows consent, the last local and accepted periods, coverage, and
the next due period. `off` disables scheduled collection. `export` explicitly
scans on demand with no persistent-state access.

State lives under `~/Library/Application Support/php-census` on macOS and
`$XDG_STATE_HOME/php-census` or `~/.local/state/php-census` on other POSIX
systems. A supplied logical path is keyed before symlink traversal. The
per-target lock protects atomic, owner-only token and snapshot updates.
Release changes preserve a 256-bit random token whose domain-separated
digest appears in saved reports. The state lookup hash and token stay private.
`on` records permission for the target and its receiver and runs the
submission workflow. The default build uses the private local receiver
when available. `local` and `off` revoke permission. The destination's
current receipt suppresses a scan and a receiver connection.

## Pinned Laravel.io comparison

The source pin is `7136556cb30c6e214afe94d04efb755c5f73a637`. The
`8.7.0-dev` scanner measured both the source-only tree and a disposable
archive of the same commit containing all 166 locked runtime packages.
Composer used public distributions with scripts, plugins, autoload
generation and source fallback disabled. The install used
`--ignore-platform-req=php+` because several locked packages set PHP upper
bounds below the scanner version. This was a static source measurement.
The manifest and lockfile matched the original bytes.

Installing the packages left the application facts and application coverage
identical. The application's PSR-4 correspondence was `101-500`, with
zero observations in each of the other three buckets. The dependency scan
had observations in all four buckets. All five approved releases progressed
from `locked_only` to `verified_public`, covering five of the 166 locked
runtime packages. The five pinned distributions were 25,094 bytes total.
The other dependencies contributed 296 function names and 46 method
names on the build used for this check. Census recorded zero parse failures
in either group. Both reports passed receiver contract validation.
An independent PHP tokenizer counted 453 application PHP files and matched
all eight cast spelling buckets. The report remains partial and includes
unresolved calls and skipped files.

## Resource measurements

Measured the CLI from `cc9f54fad82` on macOS arm64. Each export used a
separate process. The OS file cache was left in place. Warm wall time and
peak RSS are medians of three runs after the first. Candidate bytes total
the staged PHP files. The read probe counts successful `read()` bytes under
the fixture root, including Composer and INI inputs and repeated reads.
It measures bytes delivered to the process. Physical disk traffic depends
on cache and filesystem behavior. The probe ran separately from the timings
and produced an identical report.

| Tree | PHP files | Candidate bytes | Fixture bytes read | First export | Warm export | Warm peak RSS | JSON bytes | Gzip bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Small procedural fixture | 30 | 2,050 | 2,050 | 0.090 s | 0.059 s | 28.05 MiB | 9,175 | 1,885 |
| Laravel.io source | 453 | 727,860 | 1,299,693 | 0.104 s | 0.082 s | 30.86 MiB | 85,593 | 4,515 |
| Laravel.io with dependencies | 16,105 | 80,236,523 | 81,284,576 | 4.014 s | 1.231 s | 39.28 MiB | 1,854,181 | 41,669 |
| Synthetic monorepo | 3,200 | 370,000 | 370,000 | 0.304 s | 0.125 s | 28.33 MiB | 8,900 | 1,835 |
| Generated-code boundaries | 4 | 9,156,446 | 767,827 | 0.061 s | 0.064 s | 28.98 MiB | 8,025 | 1,701 |

The generated-code sample included two parsed files, one file above the
lexer-event limit and one above the read-size limit. The monorepo sample
used 40 directories with 80 short class files each. The procedural control
read each source file once. A separate control with a 21-byte PHP file,
an oversized candidate, and a symlink reported exactly 21 bytes read.

The pinned upstream baseline and `cc9f54fad82` used the same configure
flags with separate installation prefixes. The unstripped CLI grew from
28,863,280 to 28,987,312 bytes. Across 120 alternating pairs of
`-n -r 'echo 42;'`, median times were 57.929 ms for the baseline and
57.623 ms for the feature, with a median paired difference of 0.016 ms.
Across 32 pairs with an eight-million-iteration PHP loop, the medians were
92.532 ms and 93.031 ms, with a median paired difference of −0.264 ms.
Both variants completed identical workloads. These are measurements on
one host.

## Reference submission receiver

The receiver in `scripts/dev/census` uses Python's standard library and a
private SQLite database for local protocol tests. Its trusted rules come
from `php --census --build-rules`. The native emitter exports the same
argument value categories, INI value domains, limits and public registries
that it uses to build reports. Admission checks the closed report shape in
both source groups, including selector and parameter bindings, duplicate
JSON keys and repeated fact tuples. The receiver can load several trusted
build contracts, including different configurations of the same PHP version.
It checks a report against one complete contract, including that build's
limits, environment profile and symbol rules.

Authenticated preflight derives the deduplication ID from the native 256-bit
token. The UTC month and 90-second lease come from the receiver. A write
transaction checks the lease and commits the first valid report with its
receipt under the unique monthly key. The next preflight can recover that
receipt after a lost response or receiver restart. Accepted reports and
receipts are retained. Preflight prunes expired leases when it grants a new
one. SQLite stores monthly keys, lease state, receipts and sanitized reports.

The reference admission limits are 4 MiB of decoded JSON, 1 MiB of gzip
input, 32 levels of nesting and a structural token limit. The Python test
suite drives the receiver directly with synthetic native snapshots.

```sh
python3 -B scripts/dev/census/test_receiver.py "$(phpbuild path php)"
```

All 18 receiver tests passed. They cover concurrent preflight and submission,
1,000 retries, expiry during validation, month rollover, transaction rollback,
response loss, private storage, malformed input, multiple build contracts,
and operator retention. Payload erasure preserves active receipts. Closed
month pruning advances a transactional bound that protects deduplication
after clock rollback. The pinned Laravel.io exports also passed the
build-derived report contract in memory.

## Native local submission

The native proof uses the owner-only `receiver.sock` in the Census state
directory. The CLI checks socket ownership and permissions and verifies the
peer UID before sending authorization. The SQLite store and the socket share
the private directory. The Unix-domain address is local to the OS account.
The local transport is implemented for macOS and Linux and exercised on
both. The default `local` mode and `off` run without a socket connection.

Preflight exchanges the protocol byte, operation byte, 32-byte token and
64-byte hex deduplication ID. A submission appends the 64-byte hex lease, a
four-byte big-endian length and that many UTF-8 JSON bytes. The reply contains
one status byte, the seven-byte UTC period, a 64-byte receipt or lease field
and a one-byte retry or lease delay. An invalid request gets an all-zero
reply. The socket protocol uses identity encoding. The reference admission
API also accepts bounded gzip reports.

Each exchange has a two-second deadline and one transport retry with jitter.
A successful preflight lease triggers a fresh scan. The target lock is
released while scanning so a consent change can cancel pending submission.
The CLI rechecks consent under the lock before sending the report. The
receiver issues its receipt after the database transaction commits. The CLI
atomically saves the receipt with owner-only permissions. A lost response
can be recovered by preflight, including after a receiver restart. Receiver
unavailability leaves the command successful and a later invocation can
retry.

Run the reference server with a trusted Census binary and a disposable
user-state directory for synthetic fixtures.

```sh
python3 -B scripts/dev/census/server.py --php "$(phpbuild path php)" --state-directory "$test_census_state"
python3 -B scripts/dev/census/test_transport.py "$(phpbuild path php)"
```

All eight transport tests passed in the regular and AddressSanitizer builds.
They use disposable Unix sockets, home directories and synthetic PHP source.
Both runs checked a standalone receiver with two distinct native builds of the
same PHP version. The [release review](docs/census/RELEASE_REVIEW.md)
records platform verification, operational integration, retention and the
choices for any future public transport and logging policy.

The optional `--with-census-upload=URL` build enables direct HTTPS from the
standalone CLI. The same bounded request, lease, consent recheck, receipt
and retry logic serves the Unix and HTTPS paths. Switching destinations
requires a fresh `on` for the new destination and its own receipt. The
loopback integration suite uses a disposable CA and synthetic projects.
All nine HTTPS tests passed on macOS arm64 and Ubuntu 24.04.5 arm64. They
covered endpoint changes, receipt recovery, certificate and hostname
rejection, TLS key logging, redirects, handshake deadlines and bounded
frames. The Ubuntu run tested `16dfe254167` with GCC 13.3.0 and libcurl
8.5.0. Its default CLI passed 28 PHPTs, with one optional-extension skip,
all 14 receiver tests and all eight Unix socket tests. The regular and
AddressSanitizer macOS runs each passed 29 PHPTs and eight Unix socket tests.
With HTTPS submission configured, FPM on both platforms and shared embed
on macOS showed no libcurl linkage in the minimal builds. Each FPM probe
passed 40 requests without Census state.
[HTTPS proof](docs/census/RELEASE_REVIEW.md#optional-https-client)

The ASGI receiver admits the same binary frames through a fixed HTTPS path.
In the seven-test ingress suite, the native CLI recovered its original
receipt after receiver restart and after operator payload erasure. The
loopback Uvicorn 0.55.0 launcher emitted no request logs, and the SQLite
database omitted the source canaries, raw token and client address. The
suite also exercised bounded frames, concurrent admission, cancellation and
request deadlines. On both macOS and Linux arm64, `0846716fc81` passed all
seven ingress, 18 receiver, eight Unix socket and nine native HTTPS tests.
[Receiver and retention commands](docs/census/RELEASE_REVIEW.md#https-receiver)

The loopback Nginx gateway verifies TLS on both hops, streams bounded
frames, filters incoming identity headers, and limits request rate and
concurrent work using a shared service key. The five gateway tests passed
on macOS arm64 with Nginx 1.31.8 and Ubuntu arm64 with Nginx 1.24.0. They
exercised native receipt recovery after restart, upstream hostname and CA
rejection, streaming without body spooling, aggregate limits, and empty
gateway and receiver process logs. The same offline Ubuntu run at
`049ad1b5047` passed the nine native HTTPS and seven ingress cases.
[Gateway configuration and test](docs/census/RELEASE_REVIEW.md#reference-gateway)

## Proposal audit

The [coverage audit](RFC_COVERAGE.md) maps all 107 proposal IDs to tested
observations and remaining limits. It records 46 verified subsets and
61 partial observations across the tested macOS builds.
The public probes exercised 143 call targets, 27 symbol reads and 24 named
argument shapes.

## Verification

- At `ea52423bafd`, the regular and AddressSanitizer CLI builds both passed
  all 29 selected PHPTs on macOS arm64. The PHPTs include
  candidate contexts, local class and namespace evidence, public properties,
  variable access contexts, stream selectors, increment tuples, guards,
  constant declaration pairs, declaration and property facts, consent
  changes, release switching, snapshot rotation, PSR-4 path and case checks, custom dependency roots,
  symlinks, hard-link deduplication and a non-execution sentinel.
  The catalogue integration also passed on both builds. AddressSanitizer
  used `USE_ZEND_ALLOC=0` and validated an export from an additional
  524-file corpus containing malformed, deeply nested and valid source.
  Duplicate class and function declarations retain unknown member and
  callback effects.
- At the same revision, the offline Ubuntu arm64 rerun rebuilt both Unix
  and HTTPS CLI profiles. The minimal Unix build passed 28 PHPTs and skipped
  the optional namespaced-function test. The run passed the catalogue test,
  18 receiver, eight Unix transport, nine native HTTPS, seven ASGI and
  five Nginx gateway tests. The ordinary FPM probe served 40 requests.
  An additional 180 invocations across 30 fresh homes left one monthly
  snapshot per target. An earlier 57-test run passed,
  including the Census suite, ordinary CLI arguments, Zend constructor and
  `exit` behavior, and tokenizer parsing. Serial regeneration followed a
  parallel Bison output rename failure. The build's unrelated `dl_test`
  module was omitted after a Darwin libtool link failure.
- A separate macOS CLI configured with `--disable-all --enable-cli
  --disable-cgi --disable-phpdbg` passed 21 PHPTs and all 12 receiver tests.
  Three PHPTs skipped because they need optional DOM or POSIX support.
  Census export and build rules also worked on that build. Its extension
  set excluded zlib and the optional sockets extension.
- The same minimal configuration with Bzip2 enabled passed 26 PHPTs and
  all 14 receiver tests. Three PHPTs skipped for their optional extension
  requirements. Both Bzip2 selectors were present in the generated rules,
  and the PHPT verified their joint option types through both stream APIs.
  The catalogue fixture exercised every approved PDO pair and DOM method
  form in that same build, which has neither DOM nor PDO registered.
- An offline Ubuntu 24.04.5 arm64 guest with Linux 6.8 tested
  `844d9f607d8` with GCC 13.3.0 and `CFLAGS='-O0 -g0'`. One build enabled
  CLI, FPM and POSIX with `--disable-all`. The second also enabled libxml,
  DOM and Bzip2. Each passed 28 of 29 PHPTs and all 14 receiver tests.
  The namespaced function test skipped in both builds because SimpleXML was
  disabled. It also requires DOM, which was present in the second build.
  The public probes checked 93 call targets, 8 or 11 symbol reads and 17
  named argument shapes. One receiver accepted both builds in the eight-test
  socket suite.
  The FPM binary had no Census symbols and served 40 requests without
  creating state. The read probe counted exactly 21 bytes for the control
  fixture on Linux.
- A scratch Composer install with plugins and scripts disabled produced
  the expected public archive. Census reported `verified_public`. Appending
  one byte to a package file changed the result to `locally_measured` and
  increased the dependency file coverage from `2-5` to `6-20`.
- The startup test verifies that plain CLI runs configured preload and
  prepend code, and Census leaves both sentinel files absent. The source
  tests cover malformed followed by valid input, unsupported and
  unreadable files, symlinks, token limits, shadowing, and private canaries
  in source, JSON, and diagnostics.
- The handoff's offline validator passed. The synthetic and both Laravel.io
  reports passed the example schema with the nullable local fields and the
  allowlists and signatures populated from the generated rules. The schema
  checks rejected private names in the four added symbol families, unknown
  selectors, known selectors on the wrong parameter or API, unknown candidate
  names and contexts, and unbucketed candidate counts. The build
  exported 2,195 function names and 4,777 public method entries.
- The FPM binary contained no Census symbols. A one-worker FPM pool served
  40 ordinary FastCGI requests without creating Census state in a disposable
  home directory. Run the probe with an FPM-enabled build using
  `python3 -B scripts/dev/census/test_fpm.py "$(phpbuild path fpm)"`.
  The ordinary CLI still accepts `--census` as a script argument after the
  option separator. Ordinary CLI dispatch adds a first-argument comparison.

## Remaining work

Native Linux testing has covered arm64. Linux on other CPU architectures
and other POSIX systems remain unverified. The proposal audit lists the
current limits on receiver, callback and value provenance, and on effective
configuration and build-provider observations. The public package catalogue
covers five pinned releases. Public rollout, durable archive storage,
operational logging and data retention policy remain release decisions.
