#!/usr/bin/env python3
"""Offline pre-compile sweeps for the LFPowerGrid addon.

Enforce Script only compiles inside DayZ, so a real build gate is impossible in
CI. What this catches instead are failure classes that otherwise cost a server
boot to discover, plus the file-corruption modes this tree is exposed to by
living on a synced drive.

Checks
  BOM              EF BB BF at byte 0. The Enforce parser reports an unclosed
                   quoted string on line 1, pointing at a quote that does not
                   exist, which sends debugging in the wrong direction.
  NUL_BYTES        NUL inside a text file: an interrupted or racing write.
  READ_ERROR       A text file could not be read; continue to check its siblings.
  UTF8             Invalid UTF-8 bytes in Enforce source; report the first
                   invalid byte offset instead of analyzing replaced text.
  LINE_ENDING      Bare CR in Enforce source; use LF or CRLF. Reports the
                   first offending byte because the scanner assumes LF.
  BALANCE          Unbalanced {} () [] after removing strings and comments.
                   Detects truncation, which is silent otherwise.
  DUP_CLASS        The same class declared twice under conditions that can
                   hold at once. Exclusive branches (#ifdef SERVER / #else,
                   or #ifndef SERVER vs #ifdef SERVER) are the client/server
                   split and are legitimate. Two #ifdef SERVER blocks, or an
                   unconditional declaration plus one inside #ifdef SERVER,
                   are duplicates: both compile when SERVER is defined.
                   #define and #undef are not modelled, so a nested #ifndef X
                   inside #ifdef X is still compared and can report a duplicate
                   that never compiles (dead code; fails closed).
  PREPROC-BALANCE  #else/#elif/#endif with no open #if* before it, or an #if*
                   still open at end of file. A stray #endif after an edit
                   silently reshapes which code each side compiles; the brace
                   BALANCE check does not see it.
  PREPROC-CONTRA   (warning) #ifndef X nested inside #ifdef X: dead code,
                   never compiled. Skipped when the file #defines or #undefs X.
  FILEHANDLE_INIT  FileHandle initialized to a numeric literal; diag rejects it.
  CHAINED_REPLACE  Replace is not chainable in Enforce.

LFCOM's script also warns on identifiers beginning with keyword+digit. That is
not carried over: LFPG_LogicGate.c uses in0/in1 as parameter names throughout a
shipped, working build, so the rule is too broad here. Whatever narrower
condition produced it upstream has not been established, so the check is dropped
rather than kept as permanent noise.

Only .c files are treated as Enforce Script. config.cpp is a config, not a
script: the same class name legitimately recurs there (one AnimationSources per
vehicle class), and a config class and a script class of the same name are
different namespaces.

Ported from LFCOM_dev/tools/enforce-checks.ps1. Scan comments and strings
in source order so markers inside either token are not read as code.

Usage: python enforce_checks.py [--root DIR] [--strict]
Exit: 0 clean, 1 failures, 2 bad invocation. --strict also fails on warnings.
"""

import argparse
import os
import re
import sys

ENFORCE_EXT = {".c"}
TEXT_EXT = ENFORCE_EXT | {".cpp", ".layout", ".rvmat", ".csv", ".txt", ".xml", ".cfg"}

BOM = b"\xef\xbb\xbf"

BARE_CR = re.compile(rb"\r(?!\n)")
NONCODE_TOKEN = re.compile(
    r'"(?:[^"\\\n]|\\.)*"'
    r'|//[^\r\n]*'
    r'|/\*(?s:.*?)\*/'
)
LINE_ENDING = re.compile(r"\r\n|\n")
CLASS_DECL = re.compile(r"^[^\S\n]*(modded\s+)?class\s+([A-Za-z0-9_]+)", re.M)
PREPROC = re.compile(r"^\s*#\s*(if|ifdef|ifndef|else|elif|endif)\b\s*(\w*)", re.M)
PREPROC_ANY = re.compile(r"^\s*#\s*(if|ifdef|ifndef|else|elif|endif|define|undef)\b\s*(\w*)")
FILEHANDLE_NUM_INIT = re.compile(r"^\s*FileHandle\s+\w+\s*=\s*\d", re.M)
CHAINED_REPLACE = re.compile(r"\.\s*Replace\s*\([^)]*\)\s*\.\s*Replace\s*\(")
_OPAQUE_IF = object()
_IMPOSSIBLE_ARM = object()
SIMPLE_ELIF = re.compile(r"^\s*#\s*elif\s+(!\s*)?defined\s*\(\s*([A-Za-z_]\w*)\s*\)\s*$")


class Report:
    def __init__(self):
        self.fails = []
        self.warns = []

    def fail(self, kind, where, detail):
        self.fails.append((kind, where, detail))
        print("FAIL | %-16s | %s | %s" % (kind, where, detail))

    def warn(self, kind, where, detail):
        self.warns.append((kind, where, detail))
        print("WARN | %-16s | %s | %s" % (kind, where, detail))


def strip_noncode(raw):
    """Mask non-code tokens in source order without losing line endings."""
    def mask(match):
        token = match.group()
        if token.startswith('"'):
            return '""'
        if token.startswith("//"):
            return ""
        # A block comment is a separator, even when it has no newlines.
        return " " + "".join(LINE_ENDING.findall(token))

    return NONCODE_TOKEN.sub(mask, raw)


def _is_literal(item):
    """True when item is a (symbol, defined) preprocessor literal."""
    return isinstance(item, tuple) and len(item) == 2 and isinstance(item[1], bool)


def _is_literal_path(path):
    for item in path:
        if not _is_literal(item):
            return False
    return True


def conditions_compatible(branch_a, branch_b):
    """True when both preprocessor conditions can hold at the same time.

    A symbol defined on one side and undefined on the other makes the pair
    exclusive. If either path contains an opaque arm, use the unexpanded
    legacy keys for the old exact-path comparison.
    """
    path_a, legacy_a = branch_a
    path_b, legacy_b = branch_b
    if _IMPOSSIBLE_ARM in path_a or _IMPOSSIBLE_ARM in path_b:
        return False
    if not _is_literal_path(path_a) or not _is_literal_path(path_b):
        return legacy_a == legacy_b
    polar_a = {}
    polar_b = {}
    for sym, defined in path_a:
        polar_a.setdefault(sym, set()).add(defined)
    for sym, defined in path_b:
        polar_b.setdefault(sym, set()).add(defined)
    for sym in polar_a:
        if sym not in polar_b:
            continue
        if True in polar_a[sym] and False in polar_b[sym]:
            return False
        if False in polar_a[sym] and True in polar_b[sym]:
            return False
    return True


def _negate(literal):
    return literal[0], not literal[1]


def branch_at_line(code):
    """Map each source line to its simplified preprocessor conditions.

    Evaluate only #ifdef / #ifndef and #elif defined(NAME) / !defined(NAME)
    in those chains. Bare #if and unrecognized #elif keep the existing
    opaque policy. Alternatives in a known chain require previous arms
    to have been false; nested frames remain independent.
    """
    lines = code.split("\n")
    redefined = set()
    for line in lines:
        directive = PREPROC_ANY.match(line) if type(line) is not str or "#" in line else None
        if directive and directive.group(1) in ("define", "undef"):
            redefined.add(directive.group(2))

    path = []
    # Keep a legacy path alongside the recognized frames. If we encounter
    # an unsupported expression, its branch must retain the old treatment.
    known = []
    out = {}
    # Only matched directives change the immutable branch result.
    cached = ((), ())
    for lineno, line in enumerate(lines, 1):
        m = PREPROC.match(line) if type(line) is not str or "#" in line else None
        if m:
            kind, sym = m.group(1), m.group(2)
            if kind == "if":
                path.append(_OPAQUE_IF)
                known.append(None)
            elif kind in ("ifdef", "ifndef"):
                literal = (sym, kind == "ifdef")
                path.append(literal)
                known.append(((), literal) if sym and sym not in redefined else None)
            elif kind in ("else", "elif") and path and path[-1] is not _OPAQUE_IF:
                last = path[-1]
                if kind == "else" and _is_literal(last):
                    path[-1] = _negate(last)
                else:
                    path[-1] = str(last) + "|" + kind

                frame = known[-1]
                if frame is not None:
                    failed, current = frame
                    next_literal = None
                    if kind == "elif":
                        term = SIMPLE_ELIF.fullmatch(line)
                        if term and term.group(2) not in redefined:
                            next_literal = (term.group(2), not bool(term.group(1)))
                    if current is None or (kind == "elif" and next_literal is None):
                        known[-1] = None
                    else:
                        known[-1] = (failed + (_negate(current),), next_literal)
            elif kind == "endif" and path:
                path.pop()
                known.pop()
        else:
            out[lineno] = cached
            continue

        active = []
        stable = set()
        elif_terms = set()
        for legacy, frame in zip(path, known):
            if legacy is _OPAQUE_IF:
                continue
            if frame is None:
                active.append(legacy)
                continue
            failed, current = frame
            literals = failed + ((current,) if current is not None else ())
            active.extend(literals)
            stable.update(literals)
            if not _is_literal(legacy):
                # A recognized arm whose legacy form is opaque is one that
                # followed a modeled #elif, not a plain ifdef/else.
                elif_terms.update(literals)
        # Only contradictions involving new elif terms justify suppressing
        # a declaration. Preserve preexisting treatment of other paths and
        # do not infer constraints from redefined symbols or opaque frames.
        if any(_negate(term) in stable for term in elif_terms):
            active.append(_IMPOSSIBLE_ARM)
        legacy_key = tuple(item for item in path if item is not _OPAQUE_IF)
        cached = (tuple(active), legacy_key)
        out[lineno] = cached
    return out


def preproc_balance(code):
    """Return (errors, contradictions) as lists of (lineno, detail).

    errors: orphan #else/#elif/#endif, and #if* left open at end of file.
    contradictions: #ifndef X opened while an enclosing #ifdef X is still in
    its true branch, unless the file #defines or #undefs X anywhere.
    """
    errors = []
    contra = []
    stack = []
    redefined = set()
    lines = code.split("\n")
    for line in lines:
        m = PREPROC_ANY.match(line) if type(line) is not str or "#" in line else None
        if m and m.group(1) in ("define", "undef"):
            redefined.add(m.group(2))
    for lineno, line in enumerate(lines, 1):
        m = PREPROC_ANY.match(line) if type(line) is not str or "#" in line else None
        if not m:
            continue
        kind, sym = m.group(1), m.group(2)
        if kind in ("if", "ifdef", "ifndef"):
            if kind == "ifndef" and sym not in redefined:
                for entry in stack:
                    if entry[0] == "ifdef" and entry[1] == sym and not entry[3]:
                        contra.append((lineno, "#ifndef %s inside #ifdef %s at line %d"
                                       % (sym, sym, entry[2])))
                        break
            stack.append([kind, sym, lineno, False, False])
        elif kind in ("else", "elif"):
            if not stack:
                errors.append((lineno, "#%s with no open #if*" % kind))
            else:
                frame = stack[-1]
                if frame[4]:
                    errors.append((lineno, "#%s after #else in the same conditional block" % kind))
                if kind == "else":
                    frame[4] = True
                frame[3] = True
        elif kind == "endif":
            if not stack:
                errors.append((lineno, "#endif with no open #if*"))
            else:
                stack.pop()
    for entry in stack:
        errors.append((entry[2], "#%s %s not closed before end of file"
                       % (entry[0], entry[1])))
    return errors, contra


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(
        os.path.dirname(os.path.abspath(__file__)))))
    ap.add_argument("--strict", action="store_true", help="treat warnings as failures")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    if not os.path.isdir(root):
        print("bad --root: %s" % root)
        return 2

    rep = Report()
    declarations = {}
    n_text = n_enforce = 0

    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in (".git", ".github")]
        for fn in sorted(filenames):
            path = os.path.join(dirpath, fn)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            ext = os.path.splitext(fn)[1].lower()
            if ext not in TEXT_EXT:
                continue

            try:
                with open(path, "rb") as fh:
                    data = fh.read()
            except OSError as exc:
                detail = "could not read file"
                if exc.errno is not None:
                    detail += " (errno %d)" % exc.errno
                rep.fail("READ_ERROR", rel, detail)
                continue
            n_text += 1

            if ext in ENFORCE_EXT and data.startswith(BOM):
                rep.fail("BOM", rel, "EF BB BF at byte 0 breaks CParser")
            if b"\x00" in data:
                rep.fail("NUL_BYTES", rel,
                         "%d NUL bytes: interrupted write" % data.count(b"\x00"))

            if ext not in ENFORCE_EXT:
                continue
            n_enforce += 1

            try:
                decoded = data.decode("utf-8")
            except UnicodeDecodeError as exc:
                rep.fail("UTF8", rel, "invalid UTF-8 at byte offset %d" % exc.start)
                continue
            bad_eol = BARE_CR.search(data)
            if bad_eol:
                rep.fail("LINE_ENDING", rel, "bare CR at byte offset %d; use LF or CRLF"
                         % bad_eol.start())
                continue
            code = strip_noncode(decoded)

            for opener, closer in (("{", "}"), ("(", ")"), ("[", "]")):
                n_open, n_close = code.count(opener), code.count(closer)
                if n_open != n_close:
                    rep.fail("BALANCE", rel, "%s=%d %s=%d (truncated or unclosed)"
                             % (opener, n_open, closer, n_close))

            pp_errors, pp_contra = preproc_balance(code)
            for lineno, detail in pp_errors:
                rep.fail("PREPROC-BALANCE", "%s:%d" % (rel, lineno), detail)
            for lineno, detail in pp_contra:
                rep.warn("PREPROC-CONTRA", "%s:%d" % (rel, lineno), detail)

            branches = branch_at_line(code)
            for m in CLASS_DECL.finditer(code):
                lineno = code.count("\n", 0, m.start()) + 1
                path = branches.get(lineno, ((), ()))
                key = (m.group(2), bool(m.group(1)))
                site = "%s:%d" % (rel, lineno)
                declarations.setdefault(key, []).append((path, site))

            if FILEHANDLE_NUM_INIT.search(code):
                rep.fail("FILEHANDLE_INIT", rel,
                         "FileHandle = <num> is rejected by diag; declare it uninitialized")
            if CHAINED_REPLACE.search(code):
                rep.fail("CHAINED_REPLACE", rel, "Replace is not chainable in Enforce")

    for (name, is_modded), entries in sorted(declarations.items()):
        n = len(entries)
        used = [False] * n
        for i in range(n):
            for j in range(i + 1, n):
                if conditions_compatible(entries[i][0], entries[j][0]):
                    used[i] = True
                    used[j] = True
        sites = []
        for k in range(n):
            if used[k]:
                sites.append(entries[k][1])
        if len(sites) > 1:
            rep.fail("DUP_CLASS", name, "%sclass declared at: %s"
                     % ("modded " if is_modded else "", ", ".join(sites)))

    print()
    print("checked %d text files (%d Enforce) under %s" % (n_text, n_enforce, root))
    print("FAIL=%d  WARN=%d" % (len(rep.fails), len(rep.warns)))
    if rep.fails or (args.strict and rep.warns):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
