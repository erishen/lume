#!/usr/bin/env python3
"""Read a lume-core source the way this host needs to see it: expanded.

lume-core splits its big translation units into an index plus fragments --
src/parser_expr.c is a banner over six `#include "parser_expr_*.inc"` lines and
the body lives beside it -- while lang/ keeps one file per translation unit.
Everything here that reads an upstream source therefore goes through
core_source(): the index with its fragments inlined, which is the same
statements in the same order the pre-split file had.

Not composing is not a cosmetic mistake, and it is not hypothetical: with the
raw index, sync-lang saw DRIFT on a file whose body had not changed and would
have written the 28-line index into lang/ (breaking the host build on a missing
fragment), and check-builtin-parity read the interpreter registry out of a hub
that no longer contains it, so every host builtin looked host-only.

Only includes naming a file in the same upstream directory are inlined; system
headers and every sibling header stay byte-for-byte as written. A cycle, a
missing fragment or an unreadable file exits loudly -- a silent partial
expansion is the failure mode this module exists to prevent.
"""
import hashlib
import os
import re
import sys

FRAGMENT_INCLUDE = re.compile(
    r'^[ \t]*#[ \t]*include[ \t]+"([^"/]+\.inc)"[ \t]*$', re.M)


def core_source(name, core, _stack=()):
    """Upstream bytes of <core>/src/<name> with its .inc fragments inlined.

    None when upstream has no such file (the caller decides whether that is
    "host-only" or an error).
    """
    srcdir = os.path.join(core, "src")
    path = os.path.join(srcdir, name)
    if not os.path.isfile(path):
        return None
    if name in _stack:
        sys.exit("lang_upstream: fragment include cycle: %s"
                 % " -> ".join(list(_stack) + [name]))
    try:
        with open(path, "rb") as fh:
            text = fh.read().decode("utf-8", "surrogateescape")
    except OSError as exc:
        sys.exit("lang_upstream: cannot read upstream %s: %s" % (path, exc))

    def inline(match):
        frag = match.group(1)
        if not os.path.isfile(os.path.join(srcdir, frag)):
            # A fragment upstream names but does not have is a broken upstream
            # tree, not something to pass through: leaving the line verbatim
            # would surface as drift (or as lag on a pinned file) and the real
            # cause would never show up.
            sys.exit("lang_upstream: %s includes %s, which is not in %s"
                     % (name, frag, srcdir))
        body = core_source(frag, core, _stack + (name,))
        # Strip exactly the newline the include line itself still supplies.
        # rstrip() would eat the blank line that ends most fragments and
        # silently delete every separator at a cut point -- six of them in
        # builtins.c alone, which reads as diff noise in a file whose body
        # never changed.
        text = body.decode("utf-8", "surrogateescape")
        return text[:-1] if text.endswith("\n") else text

    return FRAGMENT_INCLUDE.sub(inline, text).encode("utf-8", "surrogateescape")


def core_text(name, core):
    """Expanded upstream source as text, or None when upstream lacks it."""
    data = core_source(name, core)
    return None if data is None else data.decode("utf-8", "replace")


def core_md5(name, core):
    """md5 of the expanded upstream source, or None when upstream lacks it."""
    data = core_source(name, core)
    return None if data is None else hashlib.md5(data).hexdigest()