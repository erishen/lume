#!/usr/bin/env python3
"""Rewrite the two machine-visible release literals for the host repo.

`scripts/check-release-version.py` asserts that the Makefile, the CHANGELOG
heading and `Dockerfile.scanner` agree. Two of those three are pure literals
that a human should never retype (`Dockerfile.scanner` picks WHICH release
tarball the scanner image downloads, and shipped one version stale on 0.17.0);
the CHANGELOG heading is prose and stays a human's job on purpose, because a
generated stub is a stub someone eventually ships.

  python3 scripts/set-release-version.py 0.17.2     # then add the CHANGELOG section

Refuses to go backwards, refuses a no-op, and fails loudly if a file did not
actually change (a silent no-op is how the stale ARG survived).
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MAKEFILE = ROOT / "Makefile"
SCANNER = ROOT / "Dockerfile.scanner"

MAKE_RE = re.compile(r"^(LUME_VERSION \?= )(\d+\.\d+\.\d+)$", re.M)
ARG_RE = re.compile(r"^(ARG LUME_VERSION=v)(\d+\.\d+\.\d+)$", re.M)


def die(msg):
    print(f"set-release-version: {msg}", file=sys.stderr)
    raise SystemExit(1)


def main(argv):
    if len(argv) != 2:
        die("usage: set-release-version.py X.Y.Z")
    new = argv[1]
    if not re.fullmatch(r"\d+\.\d+\.\d+", new):
        die(f"{new!r} is not X.Y.Z")

    make = MAKEFILE.read_text()
    scanner = SCANNER.read_text()
    m = MAKE_RE.search(make)
    a = ARG_RE.search(scanner)
    if not m:
        die(f"no 'LUME_VERSION ?= x.y.z' line in {MAKEFILE.name}")
    if not a:
        die(f"no 'ARG LUME_VERSION=vx.y.z' line in {SCANNER.name}")

    current, arged = m.group(2), a.group(2)
    if current != arged:
        die(
            f"the two literals already disagree (Makefile {current}, "
            f"{SCANNER.name} {arged}) - fix that by hand first"
        )

    def key(v):
        return tuple(int(p) for p in v.split("."))

    if key(new) == key(current):
        die(f"already at {current}")
    if key(new) < key(current):
        die(f"refusing to go backwards ({current} -> {new})")

    MAKE_RE.sub(lambda mm: mm.group(1) + new, make, count=1)
    make_new = MAKE_RE.sub(lambda mm: mm.group(1) + new, make, count=1)
    scanner_new = ARG_RE.sub(lambda mm: mm.group(1) + new, scanner, count=1)
    if current not in make or current not in scanner:
        die("internal: literal vanished between read and write")
    if make_new == make or scanner_new == scanner:
        die("internal: nothing was rewritten")

    MAKEFILE.write_text(make_new)
    SCANNER.write_text(scanner_new)

    print(f"ok     {MAKEFILE.name} and {SCANNER.name}: {current} -> {new}")
    print("")
    print("Still to do by hand (check-version fails until both exist):")
    print(f"  1. {ROOT.name}/CHANGELOG.md: add '## [{new}] - YYYY-MM-DD'")
    print("     under '## [Unreleased]', with at least one bullet")
    print("  2. make check-version")
    print("  3. make check && make test && make check-cross")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
