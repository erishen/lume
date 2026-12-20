#!/usr/bin/env python3
"""Negative controls for scripts/set-release-version.py.

The script exists so a release cannot move the Makefile version without moving
`Dockerfile.scanner`'s ARG (that mismatch shipped the previous release's tarball
once). A gate that only tests the happy path would not catch the interesting
half, so every refusal is asserted here as well.

Each case runs against a throwaway tree: the script resolves its repo root from
`__file__`, so copying it under `<tmp>/scripts/` next to two minimal literals
gives a self-contained fixture without touching the real files.
"""
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "set-release-version.py"

MAKE_OK = "LUME_VERSION ?= 0.17.2\n"
SCANNER_OK = "ARG LUME_VERSION=v0.17.2\n"

failures = []
checks = 0


def fixture(make=MAKE_OK, scanner=SCANNER_OK):
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="relver-"))
    (tmp / "scripts").mkdir()
    shutil.copy2(SCRIPT, tmp / "scripts" / "set-release-version.py")
    (tmp / "Makefile").write_text(make)
    (tmp / "Dockerfile.scanner").write_text(scanner)
    return tmp


def run(tmp, *args):
    return subprocess.run(
        [sys.executable, str(tmp / "scripts" / "set-release-version.py"), *args],
        capture_output=True,
        text=True,
    )


def check(name, cond, detail=""):
    global checks
    checks += 1
    if not cond:
        failures.append(f"{name}{(': ' + detail) if detail else ''}")
        return
    print(f"ok   {name}")


def refuses(name, args, needle, make=MAKE_OK, scanner=SCANNER_OK):
    tmp = fixture(make, scanner)
    r = run(tmp, *args)
    check(
        name,
        r.returncode != 0 and needle in r.stderr,
        f"rc={r.returncode} stderr={r.stderr.strip()!r}",
    )
    check(
        f"{name} (tree untouched)",
        (tmp / "Makefile").read_text() == make
        and (tmp / "Dockerfile.scanner").read_text() == scanner,
    )
    shutil.rmtree(tmp)


def main():
    refuses("refuses no version", [""], "is not X.Y.Z")
    refuses("refuses a two-part version", ["0.18"], "is not X.Y.Z")
    refuses("refuses a no-op", ["0.17.2"], "already at 0.17.2")
    refuses("refuses a backward move", ["0.16.9"], "refusing to go backwards")
    refuses(
        "refuses literals that already disagree",
        ["0.17.3"],
        "already disagree",
        scanner="ARG LUME_VERSION=v0.17.1\n",
    )
    refuses(
        "refuses a tree with no literal to move",
        ["0.17.3"],
        "no 'LUME_VERSION ?=",
        make="VERSION ?= 0.17.2\n",
    )

    tmp = fixture()
    r = run(tmp, "0.17.3")
    check("rewrites both literals", r.returncode == 0, r.stderr.strip())
    check(
        "Makefile carries the new version",
        (tmp / "Makefile").read_text() == "LUME_VERSION ?= 0.17.3\n",
        (tmp / "Makefile").read_text(),
    )
    check(
        "scanner ARG carries the new version",
        (tmp / "Dockerfile.scanner").read_text() == "ARG LUME_VERSION=v0.17.3\n",
        (tmp / "Dockerfile.scanner").read_text(),
    )
    check(
        "reminds about the manual CHANGELOG heading",
        "CHANGELOG.md" in r.stdout and "check-version" in r.stdout,
    )
    shutil.rmtree(tmp)

    # Multi-digit components must compare numerically, not as strings: 0.9.0 is
    # older than 0.17.0 but sorts after it.
    refuses(
        "compares components numerically",
        ["0.9.0"],
        "refusing to go backwards",
        make="LUME_VERSION ?= 0.17.2\n",
        scanner="ARG LUME_VERSION=v0.17.2\n",
    )

    if failures:
        print(f"\nFAIL {len(failures)} case(s):")
        for f in failures:
            print(f"  - {f}")
        return 1
    print(f"\nset-release-version: {checks} assertions ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
