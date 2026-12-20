"""Run the real wire JSON transport statements with a context stub.

Loads WriteWireJSONChunked and ReadWireJSON from scripts/3_Game/LFPG_WireHelper.c
and executes their statements through the offline scalar slice (not the Enforce
VM) against a ParamsWriteContext/ParamsReadContext stub. Covers the legacy
single-string layout for short payloads, the marker + count + chunk container
for long ones, the length boundary between both, legacy saves and truncated or
corrupt streams. Whether the engine really caps a string at ~1 KB, and whether
the chunked save survives a server restart, is only observable in DayZ.
"""
from pathlib import Path
import re
import unittest
from enforce_scalar_slice import method, scalar_function

ROOT = Path(__file__).resolve().parents[2]
WH = ROOT / "scripts/3_Game/LFPG_WireHelper.c"
DF = ROOT / "scripts/3_Game/LFPG_Defines.c"


def src(path):
    return path.read_text(encoding="utf-8")


def const_str(defines, name):
    match = re.search(r"\b" + name + r"\s*=\s*\"((?:\\.|[^\"\\])*)\"", defines)
    if not match:
        raise AssertionError("const missing: " + name)
    return match.group(1)


def const_int(defines, name):
    match = re.search(r"\b" + name + r"\s*=\s*(\d+)", defines)
    if not match:
        raise AssertionError("const missing: " + name)
    return int(match.group(1))


class EStr(str):
    """Enforce string: Length() and Substring(start, len)."""

    def Length(self):
        return len(self)

    def Substring(self, start, length):
        return EStr(self[start:start + length])

    def __add__(self, other):
        return EStr(str.__add__(self, str(other)))


class Ctx:
    """ParamsWriteContext / ParamsReadContext over a flat value list."""

    def __init__(self, items=None):
        self.items = list(items or [])
        self.pos = 0
        self.written = []

    def Write(self, value):
        self.written.append(value)
        return True

    def Read(self, _value=None):
        if self.pos >= len(self.items):
            return None
        value = self.items[self.pos]
        self.pos = self.pos + 1
        return value


def declarations(body):
    """Drop bare local declarations and `string` type tags for the slice."""
    body = re.sub(r"(?m)^[ \t]*(?:int|float|bool|string)\s+\w+\s*;[ \t]*\r?$", "", body)
    return re.sub(r"\bstring\s+(?=\w+\s*=)", "", body)


def compile_write(wh, env):
    body = declarations(method(wh, "WriteWireJSONChunked"))
    # Enforce divides ints as ints; the slice runs Python.
    body = re.sub(r"(?<![/*])/(?![/*=])", "//", body)
    code = scalar_function(body, ["ctx", "json"])
    exec(compile(code, "<slice:WriteWireJSONChunked>", "exec"), env)
    return env["run"]


def compile_read(wh, env):
    body = method(wh, "ReadWireJSON")
    # Enforce out-parameters are by reference; the slice rewrites the
    # `if (!ctx.Read(x))` guard into an assignment plus a failure check and
    # returns the out value next to the bool result.
    body = re.sub(r"if \(!ctx\.Read\((\w+)\)\)", r"\1 = ctx.Read();\nif (\1 == null)", body)
    body = declarations(body)
    body = re.sub(r"\breturn (true|false);", r"return \1, jsonOut;", body)
    code = scalar_function(body, ["ctx", "jsonOut"])
    exec(compile(code, "<slice:ReadWireJSON>", "exec"), env)
    return env["run"]


def payload(length):
    """JSON-shaped string of exactly `length` characters."""
    if length == 0:
        return ""
    if length < 8:
        return "x" * length
    return '{"d":"' + "a" * (length - 8) + '"}'


class WireJSONChunks(unittest.TestCase):
    def setUp(self):
        defines = src(DF)
        self.marker = const_str(defines, "LFPG_WIRE_CHUNK_MARKER")
        self.chunk_len = const_int(defines, "LFPG_WIRE_CHUNK_LEN")
        self.chunk_max = const_int(defines, "LFPG_WIRE_CHUNK_MAX")
        self.legacy_max = const_int(defines, "LFPG_WIRE_LEGACY_MAX")
        self.env = {
            "__builtins__": {"range": range},
            "EStr": EStr,
            "LFPG_WIRE_CHUNK_MARKER": self.marker,
            "LFPG_WIRE_CHUNK_LEN": self.chunk_len,
            "LFPG_WIRE_CHUNK_MAX": self.chunk_max,
            "LFPG_WIRE_LEGACY_MAX": self.legacy_max,
        }
        self.wh = src(WH)
        self.write = compile_write(self.wh, self.env)
        self.read = compile_read(self.wh, self.env)

    def written(self, text):
        ctx = Ctx()
        self.write(ctx, EStr(text))
        return ctx.written

    def read_back(self, items):
        ctx = Ctx(items)
        ok, out = self.read(ctx, EStr(""))
        return ok, str(out), ctx.pos

    def test_limits_stay_under_engine_cap(self):
        self.assertLess(self.chunk_len, 1000)
        self.assertLess(self.legacy_max, 1000)
        self.assertLessEqual(self.legacy_max, self.chunk_len)
        self.assertGreater(self.chunk_max, 0)

    def test_short_payload_keeps_legacy_single_string(self):
        for length in (0, 1, 8, 120, self.legacy_max - 1, self.legacy_max):
            text = payload(length)
            out = self.written(text)
            self.assertEqual(out, [text], length)
            self.assertNotIn(self.marker, out, length)
            self.assertTrue(all(isinstance(v, str) for v in out), length)

    def test_long_payload_uses_marker_count_and_chunks(self):
        for length in (self.legacy_max + 1, 1024, self.chunk_len * 2,
                       self.chunk_len * 2 + 1, 5000, 12345):
            text = payload(length)
            out = self.written(text)
            expected_count = (length + self.chunk_len - 1) // self.chunk_len
            self.assertEqual(out[0], self.marker, length)
            self.assertEqual(out[1], expected_count, length)
            chunks = out[2:]
            self.assertEqual(len(chunks), expected_count, length)
            self.assertEqual("".join(chunks), text, length)
            for chunk in chunks:
                self.assertIsInstance(chunk, str)
                self.assertLessEqual(len(chunk), self.chunk_len, length)
                self.assertLess(len(chunk), 1000, length)
            self.assertEqual(sum(len(c) for c in chunks), length)

    def test_round_trip(self):
        sizes = [0, 1, 8, 120, self.legacy_max - 1, self.legacy_max,
                 self.legacy_max + 1, 1024, self.chunk_len * 2,
                 self.chunk_len * 2 + 1, 5000, 9000]
        for length in sizes:
            text = payload(length)
            items = self.written(text)
            ok, out, consumed = self.read_back(items)
            self.assertTrue(ok, length)
            self.assertEqual(out, text, length)
            self.assertEqual(consumed, len(items), length)

    def test_legacy_single_string_save_still_loads(self):
        for length in (0, 8, 850, self.legacy_max):
            text = payload(length)
            ok, out, consumed = self.read_back([EStr(text)])
            self.assertTrue(ok, length)
            self.assertEqual(out, text, length)
            self.assertEqual(consumed, 1, length)

    def test_realistic_payload_over_1kb_round_trips(self):
        wire = '{"m_TargetDeviceId":"4294967295:123456","m_Port":1,"m_Index":%d},'
        body = "".join(wire % i for i in range(40))
        text = '{"ver":3,"wires":[' + body.rstrip(",") + "]}"
        self.assertGreater(len(text), 1024)
        items = self.written(text)
        self.assertEqual(items[0], self.marker)
        ok, out, _ = self.read_back(items)
        self.assertTrue(ok)
        self.assertEqual(out, text)

    def test_rollback_reader_keeps_short_payloads(self):
        # A build without chunk support reads exactly one string. Short
        # payloads must still arrive as that plain string.
        for length in (8, 400, self.legacy_max):
            items = self.written(payload(length))
            old_reader_out = items[0]
            self.assertEqual(old_reader_out, payload(length), length)
            self.assertNotEqual(old_reader_out, self.marker, length)
        # Long payloads are the documented rollback hazard: the old reader
        # receives the marker as if it were the JSON.
        items = self.written(payload(self.legacy_max + 1))
        self.assertEqual(items[0], self.marker)

    def test_empty_chunk_container_reads_empty(self):
        ok, out, _ = self.read_back([self.marker, 0])
        self.assertTrue(ok)
        self.assertEqual(out, "")

    def test_corrupt_or_short_streams_fail(self):
        cases = [
            [],
            [self.marker],
            [self.marker, -1],
            [self.marker, self.chunk_max + 1],
            [self.marker, 2, "a" * self.chunk_len],
            [self.marker, 2, "a" * self.chunk_len, None],
        ]
        for items in cases:
            ok, out, _ = self.read_back(items)
            self.assertFalse(ok, items[:2])
            self.assertEqual(out, "", items[:2])


if __name__ == "__main__":
    unittest.main()
