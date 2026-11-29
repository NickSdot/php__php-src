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
declarations, joint argument shapes for confirmed `is_a` and
`is_subclass_of` calls, and `::class` operand and import forms. Signatures
come from this build. Omitted arguments remain explicit so the two
`allow_string` defaults can be interpreted correctly. Possible namespace
fallback and unresolved unpacking contribute to coverage. Class existence
and namespace intent remain ambiguous where there is no evidence.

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

## Verification

- Build and serial PHPT tests on macOS arm64. Five Census tests and the
  existing CLI argument test passed. An earlier run also included the
  Windows-only argument test, which was skipped. The build's unrelated
  `dl_test` module was omitted after a Darwin libtool link failure.
- The startup test verifies that plain CLI runs configured preload and
  prepend code, and Census leaves both sentinel files absent. The source
  tests cover malformed followed by valid input, unsupported and
  unreadable files, symlinks, token limits, shadowing, and private canaries
  in source, JSON, and diagnostics.
- The handoff's offline validator passed. The synthetic and Laravel.io
  reports also passed the example schema and semantic checks with the
  documented nullable local fields. The Laravel.io source-only check used
  `7136556cb30c6e214afe94d04efb755c5f73a637`, which declares
  `^8.3 || ^8.4`. Census reported zero parse failures and four manually
  sampled canonical casts fell into its `2-5` bucket. Dependency and
  unimplemented fact families still need verification.
- FPM passed a configuration smoke test, and the binary contained no Census
  symbols. The ordinary CLI still accepts `--census` as a script argument
  after the option separator. The initial Darwin CLI comparison measured
  2,112 additional file bytes. Ordinary CLI dispatch adds a first-argument
  comparison. Startup latency remains unmeasured.

## Remaining work

Next are generated build vocabularies, wider source and configuration
coverage, native platform coverage, and the full Laravel.io comparison.
The local proof uses POSIX APIs and has been tested on macOS. Composer
artifact verification, durable per-target state, deduplication,
scheduling and submission remain later milestones. The collector covers
the compiled grammar and its current bounded inference. A generated
contract and the full 107-proposal coverage audit remain pending.
