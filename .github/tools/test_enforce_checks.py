#!/usr/bin/env python3
"""Negative controls for enforce_checks.py.

A checker reporting zero failures proves nothing until it is shown to fire. Each
test plants one defect and asserts the corresponding code appears; the last two
assert the checker stays quiet on constructs that are legitimate here and were
false positives in earlier revisions.

Run: python test_enforce_checks.py
"""

import os
import subprocess
import sys
import tempfile
import unittest

CHECKER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "enforce_checks.py")

CLEAN = b"""class LFPG_Thing
{
    void LFPG_Thing()
    {
        int x = 1;
    }
};
"""


def run_on(files):
    """Write {relative path: bytes} into a temp tree and run the checker on it."""
    with tempfile.TemporaryDirectory() as tmp:
        for rel, data in files.items():
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as fh:
                fh.write(data)
        proc = subprocess.run([sys.executable, CHECKER, "--root", tmp],
                              capture_output=True, text=True)
        return proc.returncode, proc.stdout


class BranchPathCache(unittest.TestCase):
    def test_non_directive_lines_do_not_repeat_path_classification(self):
        import enforce_checks as checker
        from unittest.mock import patch

        def measure(body):
            code = "#ifdef A\n" + body + "\n#else\n" + body + "\n#endif\n"
            with patch.object(checker, "_is_literal", wraps=checker._is_literal) as spy:
                paths = checker.branch_at_line(code)
            self.assertEqual(len(paths), len(code.split("\n")))
            return paths, spy.call_count

        short, short_calls = measure("body")
        long, long_calls = measure("\n".join(["body"] * 100))
        positive = (("A", True),)
        negative = (("A", False),)
        for line in range(1, 102):
            self.assertEqual(long[line], (positive, positive))
        for line in range(102, 203):
            self.assertEqual(long[line], (negative, negative))
        self.assertEqual(long[203], ((), ()))
        self.assertEqual(long[204], ((), ()))
        self.assertGreater(short_calls, 0)
        self.assertEqual(long_calls, short_calls)

    def test_cached_paths_preserve_sentinels_and_reset_between_calls(self):
        import enforce_checks as checker

        paths = checker.branch_at_line(
            "#ifdef A\n#elif defined(A)\nbody\nbody2\n#endif\n"
        )
        for line in (2, 3, 4):
            self.assertIs(paths[line][0][-1], checker._IMPOSSIBLE_ARM)
            self.assertEqual(paths[line], paths[2])
        self.assertEqual(paths[5], ((), ()))
        self.assertEqual(paths[6], ((), ()))
        open_paths = checker.branch_at_line("#ifdef A\nbody")
        self.assertEqual(open_paths[2], ((("A", True),), (("A", True),)))
        self.assertEqual(checker.branch_at_line("plain"), {1: ((), ())})
        self.assertEqual(checker.branch_at_line(""), {1: ((), ())})


class _PreprocRegexCounter:
    def __init__(self, pattern):
        self._pattern = pattern
        self.calls = 0

    def match(self, line):
        self.calls += 1
        return self._pattern.match(line)


class _NonExactSplitLine(str):
    def __contains__(self, item):
        return False


class _NonExactSplitSource(str):
    def split(self, sep=None, maxsplit=-1):
        return [_NonExactSplitLine(part)
                for part in str.split(self, sep, maxsplit)]


class PreprocessorMatchGateTests(unittest.TestCase):
    def test_hashless_lines_skip_regex_and_directives_keep_results(self):
        import enforce_checks as checker
        from unittest.mock import patch

        source = "\n".join([
            "#ifdef A",
            "plain",
            "value # not directive",
            "#define OTHER 1",
            "#else",
            "plain else",
            "#endif",
            "tail",
        ])
        any_pattern = _PreprocRegexCounter(checker.PREPROC_ANY)
        preproc_pattern = _PreprocRegexCounter(checker.PREPROC)
        with patch.object(checker, "PREPROC_ANY", any_pattern):
            with patch.object(checker, "PREPROC", preproc_pattern):
                paths = checker.branch_at_line(source)
        self.assertEqual(any_pattern.calls, 5)
        self.assertEqual(preproc_pattern.calls, 5)
        positive = ((("A", True),), (("A", True),))
        negative = ((("A", False),), (("A", False),))
        for line in (1, 2, 3, 4):
            self.assertEqual(paths[line], positive)
        for line in (5, 6):
            self.assertEqual(paths[line], negative)
        self.assertEqual(paths[7], ((), ()))
        self.assertEqual(paths[8], ((), ()))

        balance_any = _PreprocRegexCounter(checker.PREPROC_ANY)
        with patch.object(checker, "PREPROC_ANY", balance_any):
            errors, contra = checker.preproc_balance(source)
        self.assertEqual(balance_any.calls, 10)
        self.assertEqual(errors, [])
        self.assertEqual(contra, [])

    def test_malformed_directives_keep_errors_and_skip_hashless_lines(self):
        import enforce_checks as checker
        from unittest.mock import patch

        source = "\n".join([
            "#else",
            "#ifdef A",
            "#ifndef A",
            "#else",
            "#elif defined(A)",
            "#endif",
            "#endif",
            "#endif",
            "#ifndef B",
            "plain",
        ])
        any_pattern = _PreprocRegexCounter(checker.PREPROC_ANY)
        with patch.object(checker, "PREPROC_ANY", any_pattern):
            errors, contra = checker.preproc_balance(source)
        self.assertEqual(any_pattern.calls, 18)
        self.assertEqual(errors, [
            (1, "#else with no open #if*"),
            (5, "#elif after #else in the same conditional block"),
            (8, "#endif with no open #if*"),
            (9, "#ifndef B not closed before end of file"),
        ])
        self.assertEqual(contra, [
            (3, "#ifndef A inside #ifdef A at line 2"),
        ])

    def test_nonexact_split_lines_use_matcher_fallback(self):
        import enforce_checks as checker
        from unittest.mock import patch

        source = _NonExactSplitSource("#ifdef A\nbody\n#endif")
        split_lines = source.split("\n")
        self.assertTrue(all(type(line) is not str for line in split_lines))
        self.assertFalse("#" in split_lines[0])

        any_pattern = _PreprocRegexCounter(checker.PREPROC_ANY)
        preproc_pattern = _PreprocRegexCounter(checker.PREPROC)
        with patch.object(checker, "PREPROC_ANY", any_pattern):
            with patch.object(checker, "PREPROC", preproc_pattern):
                paths = checker.branch_at_line(source)
        self.assertEqual(any_pattern.calls, 3)
        self.assertEqual(preproc_pattern.calls, 3)
        positive = ((("A", True),), (("A", True),))
        self.assertEqual(paths, {
            1: positive,
            2: positive,
            3: ((), ()),
        })

        balance_any = _PreprocRegexCounter(checker.PREPROC_ANY)
        with patch.object(checker, "PREPROC_ANY", balance_any):
            errors, contra = checker.preproc_balance(source)
        self.assertEqual(balance_any.calls, 6)
        self.assertEqual(errors, [])
        self.assertEqual(contra, [])


class DetectsDefects(unittest.TestCase):
    def assert_fires(self, code, files):
        rc, out = run_on(files)
        self.assertIn(code, out, "expected %s in:\n%s" % (code, out))
        self.assertEqual(rc, 1, "a planted defect must fail the run")

    def test_file_io_error_fails_and_checks_readable_siblings(self):
        import contextlib
        import errno
        import io
        from unittest.mock import patch, mock_open

        import enforce_checks as checker

        actual_open = open
        filename_from_os = "placeholder-absolute-error-path"
        for stage in ("open", "read"):
            with self.subTest(stage=stage), tempfile.TemporaryDirectory() as root:
                for name, payload in (("blocked.c", CLEAN), ("damaged.c", b"\xff"),
                                      ("ok.c", CLEAN)):
                    with actual_open(os.path.join(root, name), "wb") as fh:
                        fh.write(payload)

                def mocked_open(path, mode):
                    if os.path.basename(path) != "blocked.c":
                        return actual_open(path, mode)
                    if stage == "open":
                        raise PermissionError(errno.EACCES, "cannot open", filename_from_os)
                    handle = mock_open()()
                    handle.read.side_effect = OSError(errno.EIO, "cannot read", filename_from_os)
                    return handle

                out = io.StringIO()
                with patch.object(checker, "open", mocked_open, create=True), \
                     patch.object(sys, "argv", [CHECKER, "--root", root]), \
                     contextlib.redirect_stdout(out):
                    rc = checker.main()
                output = out.getvalue()
                self.assertEqual(rc, 1, output)
                self.assertRegex(output, r"READ_ERROR\s+\| blocked\.c \| could not read file")
                self.assertRegex(output, r"UTF8\s+\| damaged\.c \|")
                self.assertIn("checked 2 text files (2 Enforce)", output)
                self.assertIn("FAIL=2  WARN=0", output)
                self.assertNotIn(filename_from_os, output)

    def test_bom(self):
        self.assert_fires("BOM", {"a.c": b"\xef\xbb\xbf" + CLEAN})

    def test_nul_bytes(self):
        self.assert_fires("NUL_BYTES", {"a.c": CLEAN + b"\x00\x00"})

    def test_malformed_enforce_utf8_reports_file_and_byte_offset(self):
        rc, out = run_on({"damaged.c": b"// \x80\n" + CLEAN})
        self.assertEqual(rc, 1, out)
        self.assertRegex(out, r"UTF8\s+\| damaged\.c \| invalid UTF-8 at byte offset 3")
        self.assertNotIn("\ufffd", out)

    def test_bad_encoding_does_not_skip_other_files_or_byte_checks(self):
        bad = b"\xef\xbb\xbf// \x80\x00\n" + CLEAN
        rc, out = run_on({"a.c": bad, "b.c": b"class Other {\n"})
        self.assertEqual(rc, 1, out)
        for kind, filename in (("BOM", "a.c"), ("NUL_BYTES", "a.c"),
                               ("UTF8", "a.c"), ("BALANCE", "b.c")):
            self.assertIn(f"{kind:<16} | {filename} |", out)

    def test_valid_utf8_and_non_enforce_input_behavior_remains(self):
        rc, out = run_on({"a.c": "// energía 日本語\n".encode("utf-8") + CLEAN,
                          "config.cpp": b"// legacy text \x80\n"})
        self.assertEqual(rc, 0, out)
        self.assertNotIn("UTF8", out)

    def test_unbalanced_braces(self):
        self.assert_fires("BALANCE", {"a.c": b"class A\n{\n    void f()\n    {\n};\n"})

    def test_truncated_file(self):
        self.assert_fires("BALANCE", {"a.c": CLEAN[:len(CLEAN) // 2]})

    def test_duplicate_class_same_branch(self):
        self.assert_fires("DUP_CLASS", {"a.c": CLEAN, "b.c": CLEAN})

    def test_duplicate_class_reports_declaration_not_preceding_blank_lines(self):
        rc, out = run_on({"a.c": b"// decl below\r\nclass Anchor {};\r\n\r\n"
                                 b"/* another comment */\r\nclass Anchor {};\r\n"})
        self.assertEqual(rc, 1, out)
        self.assertIn("DUP_CLASS", out)
        self.assertIn("a.c:2, a.c:5", out)

    def test_duplicate_modded_class_reports_modded_keyword_on_multiline_declaration(self):
        rc, out = run_on({"a.c": b"\n    modded\n    class Anchor {};\n"
                                 b"\n    modded class\n        Anchor {};\n"})
        self.assertEqual(rc, 1, out)
        self.assertIn("DUP_CLASS", out)
        self.assertIn("a.c:2, a.c:5", out)

    def test_duplicate_class_twice_in_one_file(self):
        self.assert_fires("DUP_CLASS", {"a.c": CLEAN + CLEAN})

    def test_duplicate_class_outside_and_inside_server(self):
        """Unconditional class plus the same name under #ifdef SERVER.

        Both compile when SERVER is defined. Fixture:
        checker-counterexamples.json negative_duplicate_outside_and_inside_server.
        """
        self.assert_fires(
            "DUP_CLASS",
            {"a.c": b"class AuditSame { void F() {} };\n"
                    b"#ifdef SERVER\n"
                    b"class AuditSame { void F() {} };\n"
                    b"#endif\n"})

    def test_duplicate_class_separate_server_blocks(self):
        """Two #ifdef SERVER blocks declaring the same class.

        Fixture: checker-counterexamples.json
        negative_duplicate_separate_server_blocks.
        """
        self.assert_fires(
            "DUP_CLASS",
            {"a.c": b"#ifdef SERVER\n"
                    b"class AuditSame { void F() {} };\n"
                    b"#endif\n"
                    b"#ifdef SERVER\n"
                    b"class AuditSame { void F() {} };\n"
                    b"#endif\n"})

    def test_duplicate_class_after_define_in_nested_path(self):
        """A #define in nested #ifndef/#ifdef can compile a second class."""
        self.assert_fires(
            "DUP_CLASS",
            {"a.c": b"class AuditSame {};\n"
                    b"#ifndef LFPG_SWITCH\n"
                    b"#define LFPG_SWITCH\n"
                    b"#ifdef LFPG_SWITCH\n"
                    b"class AuditSame {};\n"
                    b"#endif\n"
                    b"#endif\n"})

    def test_bare_if_does_not_consume_enclosing_server_branch(self):
        rc, out = run_on({"a.c": b"#ifdef SERVER\n"
                                 b"#if 1\nclass Other {};\n#endif\n"
                                 b"class AuditSame {};\n"
                                 b"#else\nclass AuditSame {};\n#endif\n"})
        self.assertNotIn("DUP_CLASS", out)
        self.assertEqual(rc, 0, out)

    def test_bare_if_else_does_not_flip_enclosing_server_branch(self):
        self.assert_fires(
            "DUP_CLASS",
            {"a.c": b"#ifdef SERVER\n#if 0\n#else\n"
                    b"class AuditSame {};\n#endif\n#endif\n",
             "b.c": b"#ifdef SERVER\nclass AuditSame {};\n#endif\n"})

    def test_block_markers_inside_line_comments_do_not_hide_code(self):
        rc, out = run_on({"a.c": b"class AuditSame {};\r\n"
                                 b"// Block-looking opener /*\r\n"
                                 b"class AuditSame {};\r\n"
                                 b"// Block-looking closer */\r\n"})
        self.assertEqual(rc, 1, out)
        self.assertIn("DUP_CLASS", out)
        self.assertIn("AuditSame", out)

    def test_block_comment_between_class_keyword_and_name_keeps_boundary(self):
        rc, out = run_on({"a.c": b"class/* inline */AuditSame {};\n"
                                 b"class AuditSame {};\n"})
        self.assertEqual(rc, 1, out)
        self.assertIn("DUP_CLASS", out)
        self.assertIn("a.c:1, a.c:2", out)

    def test_strip_noncode_preserves_line_endings_and_quoted_markers(self):
        # Check lexical line preservation separately from class attribution.
        from enforce_checks import strip_noncode
        raw = 'class A {}; // /*\r\n/* two\nlines */\r\n"//"\r\n'
        result = strip_noncode(raw)
        self.assertEqual(["\r\n", "\n", "\r\n", "\r\n"],
                         ["\r\n" if line.endswith("\r\n") else "\n"
                          for line in result.splitlines(keepends=True)])
        self.assertEqual('""', result.splitlines()[-1].strip(), result)

    def test_orphan_endif(self):
        self.assert_fires("PREPROC-BALANCE",
                          {"a.c": b"#ifdef SERVER\n" + CLEAN + b"#endif\n#endif\n"})

    def test_orphan_else(self):
        self.assert_fires("PREPROC-BALANCE", {"a.c": CLEAN + b"#else\n"})

    def test_unclosed_ifdef_server(self):
        self.assert_fires("PREPROC-BALANCE", {"a.c": b"#ifdef SERVER\n" + CLEAN})

    def test_contradictory_guard_is_warning_only(self):
        """#ifndef X inside #ifdef X is dead code: WARN, not FAIL (yet)."""
        rc, out = run_on({"a.c": b"#ifdef SERVER\n#ifndef SERVER\n" + CLEAN
                                 + b"#endif\n#endif\n"})
        self.assertIn("WARN | PREPROC-CONTRA", out)
        self.assertNotIn("FAIL |", out)
        self.assertEqual(rc, 0)

    def test_filehandle_numeric_init(self):
        self.assert_fires("FILEHANDLE_INIT",
                          {"a.c": b"class A\n{\n    FileHandle h = 0;\n};\n"})

    def test_chained_replace(self):
        self.assert_fires(
            "CHAINED_REPLACE",
            {"a.c": b'class A\n{\n    void f()\n    {\n'
                    b'        string s = t.Replace("a", "b").Replace("c", "d");\n'
                    b"    }\n};\n"})

    def test_chained_replace_with_inline_comment_separator(self):
        for chain in (
            b't.Replace/* first */("a", "b").Replace("c", "d")',
            b't./* dot */Replace("a", "b").Replace/* second */("c", "d")',
        ):
            with self.subTest(chain=chain):
                self.assert_fires(
                    "CHAINED_REPLACE",
                    {"a.c": b"class A { void f() { " + chain + b"; } }\n"})

    def test_lfpg_preproc_balance_double_else_fires(self):
        code = (
            b"#if X\n"
            b"a\n"
            b"#else\n"
            b"#else\n"
            b"#endif\n"
        )
        rc, out = run_on({"a.c": code})
        self.assertEqual(rc, 1, out)
        self.assertIn("PREPROC-BALANCE", out)
        self.assertIn("a.c:4", out)
        self.assertIn("#else after #else", out)

    def test_lfpg_preproc_balance_elif_after_else_fires(self):
        code = (
            b"#if X\n"
            b"a\n"
            b"#else\n"
            b"#elif Y\n"
            b"#endif\n"
        )
        rc, out = run_on({"a.c": code})
        self.assertEqual(rc, 1, out)
        self.assertIn("PREPROC-BALANCE", out)
        self.assertIn("a.c:4", out)
        self.assertIn("#elif after #else", out)


    def test_literal_elif_can_duplicate_an_unconditional_class(self):
        rc, out = run_on({
            "a.c": b"class AuditElif {};\n",
            "b.c": b"#ifdef SERVER\n#elif defined(CLIENT)\nclass AuditElif {};\n#endif\n",
        })
        self.assertEqual(rc, 1, out)
        self.assertIn("DUP_CLASS", out)
        self.assertIn("a.c:1, b.c:3", out)

    def test_later_literal_elif_can_duplicate_a_matching_guard(self):
        self.assert_fires("DUP_CLASS", {
            "a.c": b"#ifdef SERVER\n#elif defined(CLIENT)\n#elif defined(TOOLS)\n"
                   b"class AuditElif {};\n#endif\n",
            "b.c": b"#ifdef TOOLS\nclass AuditElif {};\n#endif\n",
        })


    def test_literal_elif_preserves_opaque_legacy_duplicate_key(self):
        def guarded(outer):
            return (f"#ifdef SERVER\n#elif defined({outer})\n"
                    "#ifdef PLATFORM\n#elif defined(ENV) && defined(ENV2)\n"
                    "class AuditElif {};\n#endif\n#endif\n").encode()
        self.assert_fires("DUP_CLASS", {"a.c": guarded("CLIENT"), "b.c": guarded("TOOLS")})


class StaysQuiet(unittest.TestCase):
    def assert_clean(self, files):
        rc, out = run_on(files)
        self.assertEqual(rc, 0, "unexpected failure:\n%s" % out)
        # "FAIL |" is the finding prefix; the summary line always says "FAIL=0".
        self.assertNotIn("FAIL |", out, "unexpected finding:\n%s" % out)
        self.assertIn("FAIL=0", out)

    def test_clean_file(self):
        self.assert_clean({"a.c": CLEAN})

    def test_separate_replace_calls_do_not_look_chained(self):
        rc, out = run_on({"a.c": b'class A { void f() { t.Replace("a", "b"); '
                                 b't.Replace/* comment */("c", "d"); } }\n'})
        self.assertEqual(rc, 0, out)
        self.assertNotIn("CHAINED_REPLACE", out)

    def test_url_in_string_does_not_break_brace_counting(self):
        """Regression: stripping // before string literals truncated any line
        holding a URL at the scheme separator, dropping the closing quote and
        corrupting every subsequent count. Cost: a false BALANCE failure on
        LFPG_BTCConfig.c, whose only sin was "https://api.binance.com"."""
        self.assert_clean({"a.c": b'class A\n{\n    void f()\n    {\n'
                                  b'        string u = "https://api.example.com";\n'
                                  b"    }\n};\n"})

    def test_same_class_in_exclusive_preprocessor_branches(self):
        """The client/server split declares one class per side. Legitimate."""
        self.assert_clean({"a.c": b"#ifndef SERVER\n" + CLEAN + b"#endif\n"
                                  b"#ifdef SERVER\n" + CLEAN + b"#endif\n"})

    def test_same_class_ifdef_server_else(self):
        """#ifdef SERVER / #else is exclusive. Fixture:
        checker-counterexamples.json positive_exclusive_server_client.
        """
        self.assert_clean(
            {"a.c": b"#ifdef SERVER\n"
                    b"class AuditSame { void F() {} };\n"
                    b"#else\n"
                    b"class AuditSame { void F() {} };\n"
                    b"#endif\n"})

    def test_preproc_in_comment_or_else_branch_is_quiet(self):
        """Directives inside comments are not counted; #ifndef X in the #else
        of #ifdef X is redundant, not contradictory."""
        rc, out = run_on({"a.c": b"// #endif\n/* #ifdef SERVER */\n"
                                 b"#ifdef SERVER\n#else\n#ifndef SERVER\n"
                                 + CLEAN + b"#endif\n#endif\n"})
        self.assertEqual(rc, 0, out)
        self.assertIn("FAIL=0  WARN=0", out)

    def test_config_cpp_is_not_enforce_script(self):
        """config.cpp repeats nested class names by design (one per entity)."""
        self.assert_clean({"config.cpp": b"class CfgVehicles\n{\n"
                                         b"    class A { class Health {}; };\n"
                                         b"    class B { class Health {}; };\n};\n"})

    def test_lfpg_preproc_balance_elif_chain_and_nested_else_ok(self):
        code = (
            b"#if X\n"
            b"a\n"
            b"#elif Y\n"
            b"#elif Z\n"
            b"#else\n"
            b"#if Z\n"
            b"b\n"
            b"#else\n"
            b"c\n"
            b"#endif\n"
            b"#endif\n"
        )
        rc, out = run_on({"a.c": code})
        self.assertEqual(rc, 0, out)
        self.assertNotIn("PREPROC-BALANCE", out)


    def test_literal_elif_chain_siblings_remain_exclusive(self):
        self.assert_clean({
            "a.c": b"#ifdef SERVER\nclass AuditElif {};\n#elif defined(CLIENT)\n"
                   b"class AuditElif {};\n#else\nclass AuditElif {};\n#endif\n",
        })

    def test_later_literal_elif_excludes_an_earlier_taken_term(self):
        self.assert_clean({
            "a.c": b"#ifdef SERVER\n#elif defined(CLIENT)\n#elif defined(TOOLS)\n"
                   b"class AuditElif {};\n#endif\n",
            "b.c": b"#ifdef CLIENT\nclass AuditElif {};\n#endif\n",
        })

    def test_same_frame_unreachable_elif_does_not_duplicate(self):
        self.assert_clean({
            "a.c": b"class AuditElif {};\n",
            "b.c": b"#ifdef SERVER\n#elif defined(SERVER)\nclass AuditElif {};\n#endif\n",
        })

    def test_constant_false_elif_remains_opaque(self):
        self.assert_clean({
            "a.c": b"class AuditElif {};\n",
            "b.c": b"#ifdef SERVER\n#elif 0\nclass AuditElif {};\n#endif\n",
        })

    def test_redefined_term_keeps_previous_opaque_policy(self):
        self.assert_clean({
            "a.c": b"class AuditElif {};\n",
            "b.c": b"#define CLIENT\n#ifdef SERVER\n#elif defined(CLIENT)\n"
                   b"class AuditElif {};\n#endif\n",
        })


    def test_nested_literal_elif_contradiction_does_not_duplicate(self):
        self.assert_clean({
            "a.c": b"class AuditElif {};\n",
            "b.c": b"#ifdef SERVER\n#elif defined(CLIENT)\n#ifdef SERVER\n"
                   b"class AuditElif {};\n#endif\n#endif\n",
        })


    def test_bare_cr_hiding_duplicate_is_rejected(self):
        rc, out = run_on({"dummy.c": b"// comment\rclass Anchor {};\rclass Anchor {};\r"})
        self.assertEqual(rc, 1, out)
        self.assertIn("LINE_ENDING", out)
        self.assertIn("bare CR at byte offset 10", out)
        self.assertNotIn("DUP_CLASS", out)

    def test_bare_cr_offset_after_multibyte_text_and_crlf(self):
        prefix = "// café\r\n// thé".encode("utf-8")
        rc, out = run_on({"dummy.c": prefix + b"\r"})
        self.assertEqual(rc, 1, out)
        self.assertIn("bare CR at byte offset %d" % len(prefix), out)

    def test_supported_line_endings_still_find_duplicate(self):
        for first, second in [(b"\n", b"\n"), (b"\r\n", b"\r\n"),
                              (b"\r\n", b"\n"), (b"\n", b"\r\n")]:
            with self.subTest(first=first, second=second):
                rc, out = run_on({"dummy.c": b"// comment" + first
                                  + b"class Anchor {};" + second + b"class Anchor {};"})
                self.assertEqual(rc, 1, out)
                self.assertIn("dummy.c:2, dummy.c:3", out)
                self.assertNotIn("LINE_ENDING", out)

    def test_bare_cr_check_is_limited_to_enforce_sources(self):
        self.assert_clean({"config.cpp": b"// comment\r"})


if __name__ == "__main__":
    unittest.main(verbosity=2)
