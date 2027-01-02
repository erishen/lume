# Lume

[English](README.md) | [简体中文](README.zh.md)

> Pronounced **lu-MÉ** — `/luˈmeɪ/`, two syllables, stress on the second.

![CI](https://github.com/erishen/lume/actions/workflows/ci.yml/badge.svg)

A single-binary **C11 backend framework**: business logic lives in `.lume`
scripts, and one self-contained executable (12.5 MB static binary, 5.0 MB
release tarball on linux/amd64) serves static sites + JSON APIs + SSE chat +
LLM agent tools + SSR pages with native SQLite. No Node runtime, no
nginx, no separate React backend — static pages are copied straight beside
the binary, chat runs in-process SSE, tools are registered in-process.

> ℹ️ **Not related to** [lumeland/lume](https://github.com/lumeland/lume) (the
> Deno static site generator) or [lume/lume](https://github.com/lume/lume)
> (the CSS3D/WebGL UI toolkit) — different projects that happen to share the
> name.

Lume is the DSL layer; HTTP / chat / MCP / sessions come from the
[agent-httpd](agent-httpd/) submodule, statically linked as
`libagenthttpd.a`. The agent-httpd version is pinned by gitlink (see
`.gitmodules`) — clone with `git clone --recurse-submodules`, or run
`git submodule update --init` after cloning.

## ⚠️ Security — read before exposing the port

Lume's HTTP server has **no built-in authentication**. The chat endpoint
(`/react/api/chat`) can drive `fs` tools that read and write files, so **anyone
who can reach the port can use `/chat` and read local files**. Treat the port as
a trusted, loopback-only surface:

- **Bind to loopback** (`127.0.0.1`) or put it behind a reverse proxy that adds
  auth. Never expose the port to an untrusted LAN/WAN.
- **Enable Basic Auth** for any non-loopback bind. Container deployments do this
  via the bundled `htpasswd` + `.env`; **local `make dev` / `make invest` do
  _not_ enable auth by default** — keep them on `localhost` only.
- **The Basic-Auth gate is global** — it fronts built-in routes and custom
  routes declared in the `.lume` script alike (the `http.c`/`event.c` auth
  check runs before any routing). Hash formats: bcrypt (`$2a$/$2b$/$2y$`)
  verifies through the bundled portable implementation on every platform;
  `$5$`/`$6$` go through libcrypt, which Linux (glibc/musl) supports but
  **macOS/BSD libcrypt is DES-only** — there those entries always deny, and
  lume prints a loud warning at startup. For portable files prefer
  `htpasswd -bnB` (bcrypt).
- **Data egress.** When `LLM_API_KEY` is set, chat content, session memory and
  the SQLite schema are sent to `LLM_API_URL`. For a public/third-party provider
  this is "providing personal data to a third party" under PIPL — the in-app
  settings/discovery pages disclose this, but running it for *others'* data
  needs your own privacy notice and consent flow.
- **Same-origin guard.** `/api/reports` and `/api/settings` (iquest) reject
  cross-origin reads/writes, and the native chat endpoint (`/react/api/chat`)
  also enforces a same-origin + POST-only check in agent-httpd
  (`chat_origin_ok`) — a cross-site browser request is rejected with 403 before
  any generation or session write. Requests with no `Origin` (non-browser
  clients, the test harness) are still allowed, so the network boundary above
  remains the primary control.

## Quick start

```bash
make dev          # demo, full example            → http://localhost:8081
make dev-minimal  # hello, minimal intro          → http://localhost:8082
make invest       # invest, portfolio assistant   → http://localhost:8082
make hub          # hub, gateway capability hub   → http://localhost:8083
make react-ssr   # React SSR via resident node backend → http://localhost:8085
make abac        # ABAC demo: attributes → PERMIT/DENY  → http://localhost:8086
make modules     # multi-file import/export demo (no server)
make modules-ui  # import/export demo + React UI  → http://localhost:8090

make test         # full suite: C unit + tool dispatch + real HTTP/SSE + GC stress
make check        # type-check only, no server
make clean        # remove build/ and bin/
```

`make dev` serves `examples/demo.lume`; open `/` (home), `/counter`
(server state), `/chat` (agent chat) and `/hello` (pure API) in a browser.

### Verifying the "single binary" claim

The headline feature is that one C11 binary (language runtime + `agent-httpd`)
serves static assets, JSON APIs, SSE chat, LLM tools and SQLite — no Node
runtime, no nginx, no separate backend. How to check it:

| Claim | How to check it |
|---|---|
| One self-contained binary, zero dynamic deps | release tarball is **statically linked** (`-static -Wl,--gc-sections`); drop it on `scratch`/`alpine` and it runs — see `Containers` |
| Feature set in that binary | `make test` — C unit + tool dispatch + **real HTTP/SSE** + GC stress (the e2e leg `tests/run_all.sh` exercises the live server) |
| Deployed size in production | `https://lume-crm.erishen.cn` — a live deployment; every release asset (6 tarballs: 4 Linux dynamic+static, 2 macOS dynamic only) sums to about 13.2 MB |

> Sizes are release assets, not the dev build (`bin/lume` is ~0.6 MB, dynamic,
> `-g`). Measured against v0.16.1's GitHub release: `lume-linux-x64-static.tar.gz`
> is 5.1 MB (the static binary plus `install.sh`) and `lume-linux-x64.tar.gz` is
> 1.3 MB (dynamic binary + `www/` + `examples/` + `docs/`); `lume-darwin-arm64.tar.gz`
> is 0.8 MB and `lume-linux-arm64-static.tar.gz` 3.9 MB — macOS cannot statically
> link, so the two darwin assets are dynamic only and there is no
> `darwin-*-static` tarball to count. Reproduce via a tag build
> (`.github/workflows/release.yml`), or read the sizes off
> `gh release view v0.16.1 --json assets`.

Dependencies: a C compiler (`cc`), plus `node` + `pnpm` (only for `make ui`
which builds the frontend). Frontend source lives in `frontend/src/`, output
goes to `www/` — `*.js` / `*.css` under `www/` are build artifacts (ignored
in `.gitignore`), while hand-written HTML shells like `www/*/index.html` are
source.

## Install

Prebuilt binaries are attached to every GitHub Release. One command:

```bash
curl -sSfL https://raw.githubusercontent.com/erishen/lume/main/install.sh | sh
```

Installs the matching platform tarball (`lume-<os>-<arch>.tar.gz`,
macOS arm64/x64, Linux arm64/x64; needs `curl`/`wget` + `tar`): the binary
lands in `~/.local/bin/lume`, and the web UI (`www`), `examples/` and
`docs/` in `~/.local/share/lume` — the bundled /chat /dsl demo pages need
those files because the docroot resolves `./www` from the working
directory. Run the demo with:

```bash
cd ~/.local/share/lume && ~/.local/bin/lume examples/sqlite-write.lume
# then open http://127.0.0.1:8084/chat (or /dsl)
```

The React SSR demo (`examples/react-ssr.lume`, :8085) is also bundled:
`bin/react-ssr-server` (a resident node backend, in the tarball since
v0.3.0) plus the hydration bundle under `www/js/`. It needs `node`:

```bash
cd ~/.local/share/lume && node bin/react-ssr-server .data/react-ssr.sock &
~/.local/bin/lume examples/react-ssr.lume
# then open http://127.0.0.1:8085/react
```

Overrides:

- `LUME_VERSION=v0.1.0` — pin a specific release instead of `latest`
- `LUME_PREFIX=/opt/lume` — install root (binary lands in `$PREFIX/bin`)
- `LUME_SHA256=<hex>` — verify the downloaded tarball's checksum

The installer and the binaries live on GitHub Releases — no npm registry, no
package manager. To build from source or run containers instead, see the
Quick start and Containers sections.

## Layout

| Path | Contents |
|---|---|
| `lang/` | Lexer / parser / type-checker / tree-walking interpreter + agent-httpd bridge, ~11.3k lines of C11 across 36 files. A **pinned copy** of the sibling lume-core language tree - see `lang/PIN`. Three buckets: 21 *synced* (byte-identical to upstream), 14 *host-owned* (never overwritten, deliberately kept here - the host's own bridge/build layer), 6 *host-only* (never existed upstream). `make sync-lang` bumps the pin, `make check-sync` fails on a synced-file drift; host-owned files that fall behind upstream are only *reported*, not failed (CI runs `check-sync`, so it always has a baseline to compare against via `lang/PIN.manifest`) |
| `examples/` | 12 `.lume` entry files (plus 5 reusable libs they `import`; the test entry `http-live-test` is not counted above): `hello` / `lang-basics` / `demo` / `react-ssr` / `invest` / `abac` / `modules-server` / `query-demo` / `hub` / `sqlite-write` / `rea-demo` / `serena-demo`, plus libs `invest/ledger.lume` (portfolio tools), `abac/policy.lume` (ABAC policy engine), `demo/ui.lume` (SSR page components), `modules/app.lume`, `modules/tax.lume` |
| `frontend/` | React 18 + TS + Tailwind 4 client (`src/`, esbuild `--splitting`) + React SSR page sources (`react-ssr/`, built by `scripts/build-react-ssr.sh`) |
| `www/` | docroot: hand-written HTML shells + build artifacts (mixed; don't delete wholesale) |
| `tests/` | C unit tests (`smoke.c`) + tool dispatch (`tools_driver.c`) + end-to-end (`run_all.sh`) |
| `docker/` | Two-stage Dockerfile (C rebuilt in-container) + compose (invest / hub services) + dedicated `rea-demo` (ubuntu:24.04 + node 24 + rea-agents + Ghidra) and `serena-demo` (ubuntu:24.04 + python3 + clangd + serena-agent) images — `docker/rea-demo.Dockerfile`, `docker/serena-demo.Dockerfile` |
| `editor/lume-vscode/` | VS Code extension — search "Lume DSL" (`erishen.lume`) in the Extensions view |
| `docs/` | Full docs, see below |

## Documentation

> Docs are currently written in Chinese; the user guide and developer guide
> below are the canonical sources.

- [docs/LUME.md](docs/LUME.md) — **User guide**: language quick tour
  (types / control flow / Result), built-ins, route & tool registration, the
  `el()` / `html()` page APIs, SSR serialization details, agent chat wiring
  and the `/react/api/chat` SSE event envelope, server-state rules, multi-file modules (`import` / `export`).
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) — **Developer guide**: layout,
  interpreter core conventions (read before changing code), how to add
  built-ins / statements / types, testing conventions, UI layering,
  agent / LLM wiring, known conventions and pitfalls.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — **Architecture**: system
  overview and design decisions, process / memory model, layering, request
  lifecycles, deployment topology and the security boundary.
- [docs/STYLE.md](docs/STYLE.md) — **Style guide**: how to write `.lume`
  with the current feature set (arrow expression bodies, `try` fixed keys,
  string-key map literals, `spa`, write-path discipline), with a pre-commit
  self-check list.
- [docs/PITFALLS.md](docs/PITFALLS.md) — **Pitfall ledger**: real-world
  traps with their fix status; read before writing business `.lume`.
- [docs/TIMESERIES.md](docs/TIMESERIES.md) — **Storage decision**: why there
  is no time-series backend and no linked client, with the measured write /
  read numbers, the batching + materialized-rollup recipe, and the reversal
  criteria.

## Ops endpoints

The binary serves two operations endpoints itself; both sit behind the same
rate-limit and auth gates as every other route, and neither needs a `.lume`
route of its own.

- **`/metrics`** — Prometheus text exposition (v0.0.4), served inline like
  `/health`. The counters live in one shared mapping created before any worker
  forks, so the master loop and every pool worker increment the same cells:
  `agenthttpd_requests_total{path="fast|slow"}`,
  `agenthttpd_responses_total{status="1xx".."5xx"}`,
  `agenthttpd_workers_busy` / `_total`, `agenthttpd_slow_queue_depth`,
  `agenthttpd_slow_wait_ms_max`, `agenthttpd_agent_slots_taken` / `_max`,
  `agenthttpd_chat_upstream_retries_total`, `agenthttpd_cgi_errors_total`,
  `agenthttpd_pool_rejected_total`, `agenthttpd_uptime_seconds`. If the shared
  mapping cannot be created the endpoint still answers 200 and says so —
  the server runs unmetered rather than failing.
- **`/evidence`** — read-only Verified Execution audit trail over the directory
  in `LUME_EVIDENCE_DIR`. `GET /evidence` answers an index
  (`"schema":"lume-evidence-index/1"`) with `configured`, `dir_name`,
  `truncated`, `records[]` (`run_id` / `mtime` / `size`, newest first, at most
  128) and `verify`; `GET /evidence/<run_id>` returns one record verbatim
  (1 MiB cap). Details that matter when you scrape it: `dir_name` is only the
  leaf name of the mount — the configured path is never echoed back;
  `truncated` is true when more than 128 records exist, so an empty answer never
  masquerades as the whole trail; `run_id` must be a single path segment of
  `[A-Za-z0-9._-]`; unset `LUME_EVIDENCE_DIR` still answers 200 with
  `configured:false`, and a missing directory answers an empty index. GET/HEAD
  only — a writer method gets 405. Only regular files count: a `<run_id>.json`
  that is a symlink or a directory is neither listed nor served, because the tree
  is written by pipelines and a planted link must not become a file read. Both
  `/metrics` and `/evidence` answer `Cache-Control: no-store` — an audit trail is
  a snapshot, not a document a cache may replay.

## Containers

```bash
cd lume && docker compose -f docker/docker-compose.yml up -d --build
```

One image `lume:latest`; the compose `invest` (host `127.0.0.1:18082`) and
`hub` (`127.0.0.1:18083`) services each only swap
`examples/<name>.lume` + ports + allow-list env, sharing one docroot. The
build context is the `lume/` repo root (agent-httpd is a submodule inside the
repo), so `cd lume && docker build -f docker/Dockerfile` works — Lume
statically links agent-httpd's `libagenthttpd.a`, and the host-built archive
is Mach-O, so it must be rebuilt inside the Linux container.

There is also a `rea-demo` service (`127.0.0.1:18084`) built from a dedicated
image (`docker/rea-demo.Dockerfile`, ubuntu:24.04 + node 24 +
`rea-agents@6.4.0` + Ghidra 12.1.4) that shows the REA reverse-engineering
MCP (`rea__*` tools, 170 of them) plugged into agent-httpd as a resident
stdio server. It is kept separate from the scratch-minimized main image
because rea needs a node runtime — see `examples/rea-demo.lume` and the
Dockerfile header for the wiring and build notes (incl. the source-built
arm64 Ghidra decompiler).

Complementing it, a `serena-demo` service (`127.0.0.1:18085`) built from
`docker/serena-demo.Dockerfile` (ubuntu:24.04 + python3 + clangd +
serena-agent from the host checkout at `docker/serena-src/`) shows Serena
(oraios/serena, Oraios AI) — the LSP/symbol-level *source* MCP
(`serena__*` tools, `agent_interface: tools`) — plugged in the same way.
The two demos cover both sides of "function analysis": **rea = binaries
without source, Serena = source with symbols**. The analysis target is
lume's C core (`lang/`), mounted read-only at `/app/projects/lume` (editing
tools fail by design there). See `examples/serena-demo.lume` and the
Dockerfile header for wiring notes.

The image carries no `.env` (injected by compose `env_file`) and no `.data/`
sessions; the `skills/router/` sync copy **does** ship in the image — it is a
fallback cache written by `llm-router` at startup so the container keeps the
last skill definitions if sync fails; it is not a reproducible artifact and
stays git-ignored.

## Security notes

- **Two-layer access control**: the Lume server itself has no auth module —
  `/api/reports`, `/react/api/chat`, `/discovery` are all plain endpoints, and
  chat can read/write files via the `fs` tool. So (1) compose binds host ports
  to `127.0.0.1` rather than `0.0.0.0` to keep the service off the LAN, and
  (2) containers (invest / hub / rea-demo / serena-demo alike) enable Basic
  Auth — the password lives only in `.env`
  (`LUME_AUTH_USER` / `LUME_AUTH_PASSWORD`, git-ignored); the image entrypoint
  converts it to `/app/auth/htpasswd` (bcrypt) at startup and `server{}`
  reads it via `htpasswd = env("HTPASSWD_FILE")`. Verified: no credentials →
  `401 + WWW-Authenticate: Basic realm="lume"`. The framework only loads
  `$5$` / `$6$` / bcrypt strong hashes; plaintext and weak hashes abort
  startup. After editing `.env`, `docker compose up -d` applies; local
  `make invest` does not inject these envs → they resolve to null → auth
  stays off. Keep passwords alphanumeric — `#` / `$` and friends are parsed
  inconsistently between compose's env parser and `llm_env_init()` and can be
  silently truncated.
- **Logout & account switching** (optional envs): `AUTH_REALM_FILE` enables
  `/logout` — it rotates the 401 challenge realm (`<realm>#N`) so the browser
  re-prompts instead of silently reusing cached credentials, plus an optional
  one-shot 30s deny for the logged-out user. `AUTH_PUBLIC_PATHS` (a `;`-
  separated prefix list) exempts credential-free frontend resources (e.g. an
  `/accounts` switch page) from the 401 gate with a segment-boundary prefix
  match (`/accounts` covers `/accounts/list`, not `/accounting`) — without it
  the switch page itself prompts after logout.
- **Access logs never record query strings** (explicitly truncated in
  `http_log.c`); log files are 0600; request bodies are never logged.
- **Narrowed model reach**: `read_file` is jailed to the web root via
  `resolve_within`; `MCP_FS_ROOT` points at `.sandbox`, and startup warns if
  that root would scan into `.env` / `.data`; MCP children `unsetenv` the
  `LLM_API_KEY/URL/MODEL` before spawning.
- **Sessions have a 30-day TTL by default** (configurable via
  `SESSION_TTL_DAYS`, `0` disables the sweep; memory.json is never pruned)
  and 0600 file permissions.
- `GET /discovery` `endpoints` report only config state and model names, never
  internal URLs; MCP entries publish `args` (which may carry local absolute
  paths) as `<redacted>`.
- Sensitive directories never enter git: `.data/` (sessions), `.sandbox/`
  (fs-MCP sandbox root), `.env` (secrets; the `.env.example` template is
  committed).
- **Chat data goes upstream**: with `LLM_API_KEY` set, user messages, session
  memory and the configured SQLite database's schema ride along in the model
  request (`LLM_SYSTEM_EXTRA` appends deployment guidance). Point
  `LLM_API_URL` only at endpoints you trust with that data (a public provider
  is a PIPL-style "provision to a third party" — disclose and minimize).
- **Scripts are trusted code**: `.lume` files can read any file and any env
  var, so only run scripts you authored or audited. Credential-named env vars
  (`*API_KEY`, `*TOKEN`, `*SECRET`, `*PASSWORD`, ...) are masked (null) from
  the script surface; the runtime still reads them itself. **The DSL does
  have outbound HTTP builtins** (`http_get` / `http_post` / `http_put` /
  `http_patch` / `http_delete`), so an untrusted script can exfiltrate what
  it reads to a public endpoint (private/reserved addresses are refused by
  default) — audit scripts before running them; `--no-net` (or
  `LUME_NO_NET=1`) refuses every outbound socket for a network-off run.
- **Startup guard**: binding a non-loopback address with Basic Auth off prints
  a one-time WARNING (stderr) that /chat, /dsl and the SQL data behind them
  are reachable by any host that can reach the port.
- `examples/invest.lume` must be started via `make invest` — the allow-list
  env is only injected there; running `./bin/lume` directly prints a warning
  and exposes the full capability catalog.
- To make the invest settings page actually gate the paid review models, point
  `IQUEST_ENV_FILE` at the same `autogen-pse/.env` file `pse-review` reads
  (unset → settings writes are refused with HTTP 500, read-only display still
  works).
- The invest account ledger (`.data/portfolio.json`) is written with a
  per-process flock + atomic rename: concurrent workers cannot lose an update,
  and a crash mid-write never leaves a truncated file.
- **Same-origin guard on the product API**: `/api/reports*` and `/api/settings`
  (GET and POST) reject cross-origin browser requests with 403 — a page from
  another site cannot read your reports off `localhost:8082`
  (DNS-rebinding style theft). Origin-less callers (curl, local scripts) keep
  working.

## SQLite support (native)

SQLite is built into the server: `agent-httpd` links libsqlite3 directly
(`agent-httpd/src/agent/sqlite_tool.c`) and registers three native tools
whenever `SQLITE_DB` points at a database - no Python, no MCP stdio process,
and the static container image works too:

- `sql_query` — a single read-only SELECT; the DB is opened
  `SQLITE_OPEN_READONLY`, so writes/DDL are physically refused even if a
  statement slips past the text check. Guardrails mirror the old MCP server's:
  single statement, SELECT-only after stripping comments, prepare-time syntax
  validation, 200-row cap.
- Both tools accept optional `?` bind parameters — `sql_query(sql[, params])`
  / `sql_write(path, sql[, params])` — where `params` is a list of scalars
  bound via `sqlite3_bind_*`. Values never enter the SQL text, so guardrail
  checks see only the statement skeleton and injection through a parameter
  value is impossible (quotes, `;`, `--`, DDL keywords in a value are
  inert). Prefer this over string interpolation whenever a value is not a
  compile-time constant.
- `sql_write` — *opt-in, off by default*: a single write statement —
  `INSERT` / `UPDATE` / `DELETE` (UPDATE/DELETE must carry a WHERE clause) or
  `CREATE TABLE` for a new table. `DROP` / `ALTER` / `TRUNCATE` / `VACUUM` /
  `ATTACH` / `PRAGMA` / `GRANT` / `REVOKE` and any statement mentioning the
  `portfolio` mirror table are rejected. It is compiled into the server but
  **not** in the default whitelist; add `sql_write` to `HARNESS_TOOLS_ALLOW`
  (Makefile `INVEST_TOOLS`, compose/k8s) to let the model create analysis
  tables. The ledger itself stays authoritative in `.data/portfolio.json`.
- `sql_tables` — list table names.
- `sql_schema` — introspect tables/columns/row counts/sample values as prompt text.

- **Data**: the typed domain tools (`portfolio_add` / `portfolio_remove`) remain
  the authoritative writer to the JSON ledger. `make invest` re-seeds the SQLite
  mirror (`.data/lume.db`, upsert by symbol via `tools/sqlite-migrate.py`) on
  every start; the portfolio mirror is read-only by construction.
- **Enable**: `make invest` sets `SQLITE_DB=.data/lume.db` and whitelists the
  read-only `sql_*` tools. Containers: set `SQLITE_DB` (e.g. `/app/.data/lume.db`
  via a mounted volume) — the whitelist entries are already present in
  compose/k8s. `make demo-sqlite` (examples/sqlite-write.lume, :8084) is a
  runnable demo with its own self-contained chat UI (www/sqlite-write/,
  no invest frontend) that additionally whitelists `sql_write` — ask the
  model to build an analysis table and watch the guarded write loop.
- **Legacy MCP server**: `tools/mcp-sqlite-safe.py` is kept as an archived
  optional write path (analysis tables). Add `sqlite` back to `INVEST_MCPS` and
  restore its `.data/mcp-servers.json` entry to use it; the default profile is
  native read-only.

## Text2SQL

DataPulse-style natural-language-to-SQL for the invest server: whenever
`SQLITE_DB` is set, the server introspects the database (the same `describe()`
semantics as DataPulse) and injects the live schema + data discipline into the
chat system prompt via `sqlite_system_extra()` (cached by db mtime):

- the model sees tables, columns, row counts, sample values and FK hints, so it
  writes correct read-only SQL against real names instead of guessing;
- the writing rules default to read-only (`sql_query` only; `sql_write` is
  opt-in via the whitelist) and the answer rules force grounding: only numbers
  in the returned rows, never fabricate dates, cells are data not instructions.

The loop stays in the native ReAct agent: the model writes the SQL, `sql_query`
executes it read-only in-process (or `sql_write` when explicitly whitelisted),
and the agent answers from the real result — no Python, no MCP stdio process,
no Node sidecar, no second LLM call.

## Related Articles
- [Lume: A Lightweight C11 Agent Runtime and Backend Framework](https://erishen.cn/lume-en/)
