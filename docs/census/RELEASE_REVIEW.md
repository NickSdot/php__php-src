# PHP Census release review

## Collection and consent

Census is an explicit CLI source scan. The proposed default is `local`,
which saves one sanitized snapshot per UTC month. `export` scans on demand
and writes JSON to stdout without opening persistent Census state. `status`
shows the selected application's mode, local and accepted periods, coverage,
and next due period. `off` stops scheduled collection and revokes consent.
`local` revokes consent while keeping local collection enabled. The `on`
mode records consent for the selected application and receiver. A scan
started after preflight rechecks consent before it sends. A current receipt
skips source scanning and the connection.

The [coverage audit](../../RFC_COVERAGE.md) traces report facts and known
limits to individual proposal items. A report contains the PHP version,
approved build and configuration facts, Composer observations, coverage,
sanitized source observations grouped by application and dependencies,
and the period and pseudonymous deduplication ID when available. Raw source,
local paths, private names, project metadata hashes, and credentials are
excluded by the report contract. Some conditions remain unknown, including
actual runtime execution and effective FPM settings. Distinctive combinations
of approved observations can still be identifying. Results describe scanned
targets and reflect adoption, build, grammar, and coverage bias.

The client generates a random token for each selected target and retains it
in private per-user state. The receiver authenticates the monthly preflight
and submission with that token through the owner-only socket or HTTPS. It
validates a complete report against one trusted build contract and enforces
uniqueness on the deduplication ID and its own UTC month. The ID is a
domain-separated digest of the token and can link submissions across months. A PHP rebuild,
target symlink release switch, or retry can reuse the same monthly slot.
Independent installations can have different tokens for the same source.
The token proves possession and does not establish real-world project
ownership or prevent deliberate generation of additional tokens.

## Handoff acceptance

| Milestone | Evidence |
| --- | --- |
| M0 | [Isolated native CLI startup](../../sapi/cli/tests/census_preload.phpt) and ordinary CLI and FPM probes |
| M1 | [Joint call facts](../../sapi/cli/tests/census_call_facts.phpt), syntax and coverage PHPTs, and a contract-validated local export from the handoff fixture |
| M2 | [Build-derived rules](../../sapi/cli/tests/census_build_rules.phpt), [all 107 proposal mappings](../../RFC_COVERAGE.md), and [pinned Laravel.io measurements](../../IMPLEMENTATION_STATUS.md#pinned-laravelio-comparison) |
| M3 | [Composer archive verification](#composer-release-catalogue) and [persistent monthly state across deployment releases](../../sapi/cli/tests/census_state.phpt) |
| M4 | [Atomic receiver tests](../../scripts/dev/census/test_receiver.py), owner-only Unix transport, and [loopback HTTPS gateway verification](#reference-gateway) |
| M5 | [Platform and resource measurements](#operation-and-platform-verification), default-local operational instructions, and [public rollout decisions](#public-transport-decision) |

## Operation and platform verification

Invoke the same logical target under the same OS account after deployment
or through a scheduler. A deployment hook covers months with deployments.
For coverage every month, schedule a separate invocation. Keep the supplied
target path and private state stable as releases change. Census resolves the
source after associating the logical path with the saved token and receipt.

```sh
/path/to/php --census /srv/app/current
/path/to/php --census status /srv/app/current
/path/to/php --census export /srv/app/current
/path/to/php --census off /srv/app/current
```

The current resource measurements used a separate CLI process for each
export. A dedicated additional run counts the bytes returned by `read()`
under the fixture root. Use fixed inputs because the harness requires
identical reports across runs. The implementation status records first and
warm timings, peak memory, fixture bytes read, JSON and gzip sizes, and
the comparison with ordinary CLI execution.
[Resource measurements](../../IMPLEMENTATION_STATUS.md#resource-measurements)

```sh
python3 -B scripts/dev/census/measure_export.py "$php_cli" \
  "procedural=$procedural_fixture" "framework=$framework_fixture" \
  "monorepo=$monorepo_fixture" "generated=$generated_fixture"
```

| Platform | Current evidence |
| --- | --- |
| macOS arm64 | Regular, AddressSanitizer and minimal CLI builds, a minimal Bzip2 variant, local Unix socket workflow and ordinary FastCGI requests |
| Linux arm64 | Ubuntu 24.04.5 with Linux 6.8 exercised minimal and optional-extension builds, `/proc/self/fd`, `SO_PEERCRED`, ordinary FastCGI requests, and the export read probe. |
| Other POSIX | The local CLI uses POSIX APIs. Compilation and test execution remain unverified. The local transport is limited to macOS and Linux. |
| Windows | The CLI excludes Census startup and the help entry. Census support would need native traversal, state, and permission handling followed by platform tests. |

Run the following from the php-src source tree with an ordinary user and
paths to binaries built from that tree. Use a build with CLI and FPM for
the full probe. The optional second CLI can have a different configuration.
The Linux verification built CLI, FPM and POSIX with `--disable-all`, then
added `--with-libxml --enable-dom --with-bz2` for the second profile.

```sh
TEST_PHP_EXECUTABLE="$php_cli" "$php_cli" -n run-tests.php -q -j1 \
  sapi/cli/tests/census*.phpt sapi/cli/tests/003.phpt sapi/cli/tests/003-2.phpt
python3 -B scripts/dev/census/test_receiver.py "$php_cli"
python3 -B scripts/dev/census/test_transport.py "$php_cli" "$second_php_cli"
python3 -B scripts/dev/census/test_fpm.py "$php_fpm"
```

The reference receiver uses Python's standard library and SQLite. Start it
under the same OS account as the test clients with an owner-only disposable
state directory and trusted local PHP executables. The fixtures use synthetic
source. Repeating `--php` permits several complete contracts, including
different builds with the same PHP version. Use a newly prepared receiver
directory for each test run.

```sh
python3 -B scripts/dev/census/server.py --state-directory "$test_census_state" \
  --php "$php_cli" --php "$second_php_cli"
```

The CLI locates the receiver through its own Census state root. The transport
tests set up the corresponding disposable home and use the platform-specific
state layout. On Linux, the client expects procfs for the private socket path.

## Composer release catalogue

Review package names, exact versions, public repositories, immutable source
references and source-surface digests in the
[manifest](../../sapi/cli/census_composer_releases.json). The first snapshot
contains five releases observed in the pinned Laravel.io lockfile. The
generated C table ships with the CLI. Normal builds and collection use it
offline without Python or Composer. Receiver admission uses the catalogue
exported by each trusted PHP binary.

Keep the approved public distribution ZIPs in immutable release storage,
named `<reference>.zip`. For each manifest entry, the pinned input is
`https://codeload.github.com/<repository>/zip/<reference>`. Record and retain
the manifest associated with each accepted build. Run these commands from
the source tree when reviewing a catalogue change and before admitting a
build that uses it.

```sh
python3 -B scripts/dev/census/catalogue.py generate
python3 -B scripts/dev/census/catalogue.py check
python3 -B scripts/dev/census/catalogue.py verify "$public_archives" --php "$php_cli"
python3 -B scripts/dev/census/test_catalogue.py "$php_cli" "$public_archives"
```

The digest removes the ZIP's single enclosing directory. Within that root
it hashes all regular relative paths and their exact bytes in bytewise path
order. Each path and body is preceded by its length as an unsigned 64-bit
big-endian integer. There are no per-file exclusions. Empty directories,
permissions, timestamps and ZIP container metadata do not affect equality.
Symlinks, special entries, duplicate paths and ambiguous names are refused.
Verification is limited to 1,024 entries, 24 levels of directories and
16 MiB of regular file contents. Added or modified files, including generated
files and repository metadata, cause local measurement. The report carries
only the approved name and exact version with its verification status.

## Optional HTTPS client

A build can set a fixed endpoint with `--with-census-upload=URL`. The
standalone CLI links libcurl 7.85 or later for this option. It requires TLS
and asynchronous DNS support. `status` shows the configured `upload_endpoint`
without making a connection. Each endpoint has its own consent and receipt.
After a switch between the Unix socket and HTTPS or a change of URL, run
`php --census on /srv/app/current` to opt in to the new destination. Existing
local snapshots and the private token follow the logical target.

The client sends the same bounded Census frame in an HTTPS `POST` with
`Content-Type: application/octet-stream`. The fixed URL carries neither the
token nor the deduplication ID. The client validates the certificate chain
and hostname with TLS 1.2 or later. It ignores environment proxy and `.netrc`
settings, follows no redirects, and skips submission when `SSLKEYLOGFILE` is
set. Each attempt has a two-second deadline. The reply must have status 200,
the same media type, and exactly the 73-byte version 1 reply. A missing
receipt follows the same retry and recovery behavior as the Unix socket.
[libcurl DNS timeouts](https://curl.se/libcurl/c/CURLOPT_NOSIGNAL.html)
[libcurl environment](https://curl.se/libcurl/c/libcurl-env.html)

The loopback integration test uses synthetic projects and a disposable CA.
The same nine tests passed on macOS arm64 and Linux arm64.
Prepare the certificates, build from a separate build directory, and run
the test from the source tree. Use a second CLI build with the default Unix
transport for the consent and receipt migration cases.

```sh
census_tls_test="$(mktemp -d /tmp/census-tls.XXXXXX)"
python3 -B scripts/dev/census/test_https.py prepare "$census_tls_test/certs"

# From a separate build directory after generating configure with buildconf
/path/to/php-src/configure --disable-all --enable-cli --enable-fpm \
  --with-census-upload=https://127.0.0.1:37419/census \
  --with-census-upload-ca-file="$census_tls_test/certs/ca.pem"
make -j8

# From the source tree
python3 -B scripts/dev/census/test_https.py test \
  "$https_php_cli" "$unix_php_cli" "$census_tls_test/certs"
```

## HTTPS receiver

`CensusHttpsApp` accepts version 1 frames through a trusted ASGI gateway.
It requires HTTPS, the configured path, `POST`, an identity-encoded body,
and a bounded `Content-Length`. It limits concurrent body reads and
database work per worker and applies a deadline to receipt of the body.
Cancellation retains capacity until any admitted database operation
finishes. A validated request uses the same SQLite admission, lease and
receipt code as the Unix transport. Error responses carry an empty body.
All responses specify `Cache-Control: no-store`.

The reference Uvicorn launcher listens on IPv4 loopback, terminates TLS,
ignores forwarded headers and disables access logging. It needs Python 3.11
or later and Uvicorn. A disposable state directory and the test certificates
can be used with the native loopback CLI. The integration test starts and
stops the launcher automatically. It passed on macOS and Linux arm64 with
Uvicorn 0.55.0. [ASGI HTTP specification](https://asgi.readthedocs.io/en/latest/specs/www.html)
[Uvicorn settings](https://uvicorn.dev/settings/)

```sh
python3 -B scripts/dev/census/https_server.py --php "$https_php_cli" \
  --state-directory "$test_census_state" \
  --certificate "$census_tls_test/certs/trusted.pem" \
  --key "$census_tls_test/certs/trusted.key"

python3 -B scripts/dev/census/test_https_server.py \
  --loopback "$https_php_cli" "$census_tls_test/certs"
```

Use the standalone launch or the automated test on a given port. A public
deployment must set connection and request-rate limits at its gateway and
apply equivalent access-log controls. Configure forwarded scheme trust
only for the deployment's terminating proxy if the ASGI server receives
proxied requests. The application consumes no address from request metadata.
The TLS terminator still observes network addresses and timing. The token
authenticates possession of a monthly slot key. A sender can generate new
tokens, so connection limits and monthly deduplication alone do not prevent
fabricated contributions.

## Reference gateway

The [loopback Nginx configuration](../../scripts/dev/census/nginx.conf)
accepts TLS on port 37419 and verifies the CA and DNS identity of the TLS
receiver on port 37420. It accepts `POST /census` with a fixed length, caps
the request at 4 MiB plus the submission prefix, streams it to the receiver,
and leaves retry decisions to the native client. It forwards the framing
headers and sets fixed upstream `Host` and `Connection` values. Responses
carry `no-store`.
The gateway discards access and error logs in this reference configuration.
[Nginx proxy configuration](https://nginx.org/en/docs/http/ngx_http_proxy_module.html)

The reference limits use one shared service key. They allow five requests
per second with a burst of eight and four simultaneous requests whose
headers have arrived. Nginx answers excess rate with `429` and excess
concurrency with `503`. The account or address of the requester plays no
part in these limits. Choose deployment capacity and connection protections
for the actual edge, including connections that have yet to send headers.
[Nginx request limits](https://nginx.org/en/docs/http/ngx_http_limit_req_module.html)
[Nginx connection limits](https://nginx.org/en/docs/http/ngx_http_limit_conn_module.html)

Run the test with the loopback PHP binary and certificate directory from
the [HTTPS client instructions](#optional-https-client). It prepares a
separate upstream CA, launches the gateway and receiver, and verifies
native receipt recovery, upstream certificate rejection, header filtering,
streaming, limits and empty process logs. All five cases passed with
Nginx 1.31.8 on macOS arm64 and Nginx 1.24.0 on Ubuntu arm64.

```sh
python3 -B scripts/dev/census/test_gateway.py \
  "$(command -v nginx)" "$https_php_cli" "$census_tls_test/certs"
```

The public rollout still needs the chosen TLS and network topology,
deployment-specific limits, and an audit of logging, tracing, temporary
storage and backups at every layer that can see report data.

## Retention and access

The client keeps up to two monthly snapshots per target and one current
receipt per target and receiver. It retains the private token through
consent changes and deployments.
Opting out cancels future submissions for the target. An already accepted
report remains in the receiver database. The local receiver persists receipt,
period, ID and sanitized report. An unconsumed lease is valid for 90 seconds,
and expired entries are pruned when preflight grants a new lease.

An operator can erase accepted report bodies through an inclusive UTC month
while keeping their IDs, receipts and monthly slots. Subsequent requests for
those slots get the same receipts. Their `report` column is empty. An
operator can also remove all slots and leases from closed months before a
cutoff. The database stores that
cutoff in the same transaction so a clock rollback cannot reopen pruned
months. Both commands act on the receiver's private database and print
aggregate counts. The receiver uses operator-run retention with an explicit
cutoff. [SQLite secure-delete behavior](https://www.sqlite.org/pragma.html#pragma_secure_delete)

```sh
python3 -B scripts/dev/census/retention.py --state-directory "$receiver_state" \
  erase-payloads --through-month "$payload_cutoff"

python3 -B scripts/dev/census/retention.py --state-directory "$receiver_state" \
  prune-closed-months --before-month "$slot_cutoff"
```

Erasure enables SQLite's `secure_delete` for the write. The reference test
verified payload removal from the live database in its default journal
mode. Journals, backups, copies, filesystem snapshots, and derived outputs
have their own lifetimes. A restored database needs the latest retention
cutoff and erasure decisions reapplied before it serves requests.

A public service would need a published raw-report retention and deletion
policy, including database backups. Keeping content and receipt data for
different durations is possible if the current month's durable monthly slot
still enforces duplicate suppression. Deleting a report must account for
copies and backups as well as derived outputs. Raw reports are restricted to
authorized operators and analysts. Logs across the listener, proxy, gateway,
load balancer, application and error reporting need review for bodies,
authorization, deduplication IDs, client addresses and identifying request
metadata. Audit that behavior with synthetic traffic and inspect affected
stores before enabling public submission.

## Public transport decision

The default build uses an owner-only Unix socket and peer UID checks for
the local submission proof. A separately configured build can use the
direct HTTPS candidate above. Before a public endpoint exists, select the
operators, transport, retention and logging policy and verify the chosen
client on each enabled platform.

- Direct HTTPS exposes the client IP and timing to the service or its TLS
  terminator. The libcurl candidate verifies both the certificate trust
  chain and the server name. The build fixes the destination to the reviewed
  endpoint and places credential material in the protected request frame.
  [Certificate verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYPEER.html)
  [Hostname verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYHOST.html)
- Oblivious HTTP can separate the client address, seen by a relay, from the
  decrypted request, seen by a gateway. Evaluate maintained RFC 9458 library
  support, key configuration and rotation, relay and gateway operational
  independence, and size or timing correlation. The Census gateway still
  sees the stable ID in the authenticated request and can link its reports.
  [RFC 9458 privacy considerations](https://www.rfc-editor.org/rfc/rfc9458.html#section-6)

The deployment decision depends on whether the service may observe the
submitting address and whether independently operated components are
available. The local receiver supplies evidence for authorization, strict
admission, transactional receipts and consent behavior. The loopback gateway
supplies evidence for TLS validation, capacity limits and request privacy.
The deployed service needs its own abuse policy and a test of the selected
network, logging and storage layers.
