# Contributing

## Toolchain

- C11 compiler with OpenSSL and SQLite development headers
- Node.js 24 + pnpm 9 (only needed for the React UI under `frontend/`)
- Python 3 (test helpers, the privacy guard, the baseline tooling)

`make` builds `bin/lume`. `make check` type-checks every example;
`make test` runs the full end-to-end suite in `tests/run_all.sh` against a
real HTTP server. The test script exempts loopback requests from proxy
environment variables while leaving the external egress probe on the normal
network path, so a local proxy cannot turn the suite into a false red.

## Before opening a PR

`check-cross` is the aggregate for the gates that span both trees: the pin and
builtin parity against the sibling lume-core, the release version literals, and
the semantic baseline. They are not part of `make check` (they need a sibling
checkout), so a release once went to a tag with `make check` green and the
check-sync CI job red; run `make check-cross` before pushing anything and
before cutting a tag.

Run at minimum:

```
make check
make test
make check-cross       # = check-sync check-parity check-version check-baseline
make privacycheck treecheck
```

`make asan` adds ASan/UBSan plus the isolated warmup leak harness. Leak
assertions are Linux-only (LeakSanitizer); macOS runs the same rounds under
ASan/UBSan without them. CI runs the same gates on Ubuntu, macOS and
Windows. The Ubuntu/GCC lane also builds with `make WERROR=1 test`, so every
compiler warning is fatal there — run `make WERROR=1 all` (ideally in an
Ubuntu container) before pushing. The gate is GCC-only on purpose: clang
reports a different diagnostic set, and the ASan negative control keeps an
intentional unused `malloc()` result.

## The `lang/` tree is pinned

`lang/` is a pinned copy of the sibling `lume-core` language tree — see
`lang/PIN` and `PIN.manifest`. Files marked *synced* must stay byte-identical
to upstream: change them in `lume-core` first, then `make sync-lang`.
*Host-owned* files (for example `interp.c` and `builtins_http.c`) are edited
here and hand-merged upstream when needed. `make check-sync` fails on drift
and on a hand-edit of a synced file, and CI runs it. Editing a synced file in
place will be overwritten by the next sync.

After changing a version macro, rebuild from clean object files: the objects
are not keyed on the version value.

## This repository is public

Never commit absolute build-machine paths, developer usernames, tokens or
`.env` files; use placeholders and `.env.example` instead.
`make privacycheck` scans HEAD blobs, staged blobs and non-ignored worktree
files byte-for-byte, so running it locally now catches a leak *before*
`git add`. `make treecheck` is the older shell guard for build-machine paths.
For the whole object database, `make deepcheck` is a manual audit tool and is
deliberately not wired into CI.

## Cutting a release

Two repos ship in lockstep and the second one cannot be built without the
first, so the order is fixed:

1. `lume-core`: bump `LUME_CORE_VERSION` in its `Makefile`, add the
   `## [x.y.z]` section to its CHANGELOG, then `make check`,
   `make lib-backends` and a clean `make`. Tag `vX.Y.Z`, push `main` and the
   tag, and wait for `ci` + `Release` on the tag before touching the host.
2. Host: `make sync-lang` (moves `lang/PIN`), then
   `make release-version VERSION=x.y.z` — that rewrites the two machine
   literals (`Makefile`, `Dockerfile.scanner`) and refuses a no-op, a backward
   move, or literals that already disagree. Add the `## [x.y.z]` CHANGELOG
   section by hand (the script will not invent prose), rebuild, and run
   `make check`, `make test` and `make check-cross`. Only then tag.
3. After the tag is pushed, verify the release itself: both workflows green,
   asset count unchanged (host 12, core 8), the release body is the CHANGELOG
   section rather than a bare "Full Changelog", and `latest` points at the new
   tag. `make check-version` only proves the three literals agree locally; it
   cannot see a scanner image pointed at the previous tarball.
4. Download one artifact and run it: `--version` must print the new version and
   at least one real request against the new feature must work. A tarball is
   built from the pinned submodule commit, so this is also the only check that
   the pin and the working tree actually agree.
5. Move downstream pins (for example the image `ARG` in
   `work/knowledge/medical-stats`) explicitly, never by accident.

Steps 1-2 are what `make check-cross` exists for: it runs the four cross-tree
gates in one go. Skipping it is how 0.17.0 shipped a `Dockerfile.scanner`
pointing at `v0.16.7` and a parity allowlist listing eight builtins that had
already become shared.
