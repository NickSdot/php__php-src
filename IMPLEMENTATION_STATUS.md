# PHP Census implementation status

The source baseline is php-src
`45a58adc13ab7ce480865928d32a6244813bce7b` (`8.7.0-dev`).

## Local CLI proof

```sh
php --census /path/to/application
phpbuild php --census php-census-handoff/fixtures
```

Place `--census` first. The default target is the current directory. Census
writes the JSON report to stdout. It selects its startup mode before reading
PHP configuration and establishes parser state with fixed INI settings. The
CLI scanner uses directory-relative file descriptors to bound traversal and
Zend scanner events to retain original spellings during native AST parsing.
Names used to resolve imports are discarded with the file's AST.

The proof covers `(int)` and `(integer)` casts, `namespace` class-constant
declarations, joint argument shapes for registered internal functions, and
`::class` operand and import forms. Group imports and qualified namespace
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

Method facts cover public constructors, public static calls on a resolved
class, and calls on a directly constructed receiver. The key and receiver
use the registered receiver class, including when the public method is
inherited. Variable receivers contribute unresolved coverage. The scanner
records built-in class instantiation, inheritance and interface references,
type references, `instanceof`, public constant reads and built-in
attribute use. A `::class` name that resolves to a registered class is
marked known without exporting the operand. Properties, predefined
variables, stream wrappers and stream filters still need collectors.

The scanner reads regular `.php` files, skips nested symlinks and VCS
directories, and deduplicates hard-linked files. Limits include 4 MiB per
source, 8,192 lexer events per parse, AST depth 256, 100,000 directory
entries, and a 30-second deadline checked between entries. Counts are
bucketed. Coverage is partial and unimplemented fact families are null.
The local report uses null for period, deduplication ID and unmeasured
dependency coverage counters. The handoff's complete-report schema requires
values for those fields.

The environment reports the scanner's OS, architecture, SAPI and build
flags. Census reads a regular `php.ini` at the selected root in raw mode.
Nine directives have explicit encoders. Path and destination directives
retain only categories, and substitutions and defaults remain unknown.
Path- and host-scoped sections are excluded from this snapshot. Missing,
unreadable or malformed configuration yields unavailable INI data.

The build exports 66 syntax rules. The collector combines original cast
tokens with AST facts for constructor parentheses, switch terminators,
destructuring, references, declarations, calls, and control flow.
`return_in_finally` follows the current declaration scope. Grouped
attribute facts preserve the declaration kind and group-size bucket.
Array-offset tuples record source access context and bounded container and
key types, including confirmed `array_key_exists` calls. Unproven types and
omitted append indices are unknown. No PHPDoc facts are reported yet.

## Verification

- Build and serial PHPT tests on macOS arm64. All 57 selected tests passed,
  including the Census suite, ordinary CLI arguments, Zend constructor and
  `exit` behavior, and tokenizer parsing. Serial regeneration followed a
  parallel Bison output rename failure. The build's unrelated `dl_test`
  module was omitted after a Darwin libtool link failure.
- The startup test verifies that plain CLI runs configured preload and
  prepend code, and Census leaves both sentinel files absent. The source
  tests cover malformed followed by valid input, unsupported and
  unreadable files, symlinks, token limits, shadowing, and private canaries
  in source, JSON, and diagnostics.
- The handoff's offline validator passed. The synthetic and Laravel.io
  reports passed the example schema with the nullable local fields and the
  allowlists and signatures populated from the generated rules. The build
  exported 2,195 function names and 4,777 public method entries. The
  Laravel.io source-only check covered 22 public function names and one
  public method. It observed 29 syntax categories and eight offset tuples
  on `7136556cb30c6e214afe94d04efb755c5f73a637`, which declares
  `^8.3 || ^8.4`. Census reported zero parse failures and four manually
  sampled canonical casts fell into its `2-5` bucket. Dependency and
  unimplemented fact families still need verification.
- FPM passed a configuration smoke test, and the binary contained no Census
  symbols. The ordinary CLI still accepts `--census` as a script argument
  after the option separator. The initial Darwin CLI comparison measured
  2,112 additional file bytes. Ordinary CLI dispatch adds a first-argument
  comparison. Startup latency remains unmeasured.

## Remaining work

Next are rules for optional extensions absent from the build, wider source
and configuration coverage, native platform coverage, and the full
Laravel.io comparison.
The local proof uses POSIX APIs and has been tested on macOS. Composer
artifact verification, durable per-target state, deduplication,
scheduling and submission remain later milestones. The collector covers
the compiled grammar and its current bounded inference. A generated
contract and the full 107-proposal coverage audit remain pending.
