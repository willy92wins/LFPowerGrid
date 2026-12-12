"""Stringtable capacity and Laser/Memory Cell description rows."""
from pathlib import Path
import csv
import io
import unittest

ROOT = Path(__file__).resolve().parents[2]
TABLE = ROOT / "stringtable.csv"

KEYS = [
    "STR_LFPG_AND_Gate_Desc",
    "STR_LFPG_OR_Gate_Desc",
    "STR_LFPG_XOR_Gate_Desc",
    "STR_LFPG_PressurePad_Desc",
    "STR_LFPG_LaserDetector_Desc",
    "STR_LFPG_MemoryCell_Desc",
]

LASER = {
    "original": "Passes power while a player or an occupied vehicle crosses the laser beam. 100 u/s capacity.",
    "english": "Passes power while a player or an occupied vehicle crosses the laser beam. 100 u/s capacity.",
    "spanish": "Transmite energía mientras un jugador o un vehículo ocupado cruza el rayo láser. 100 u/s.",
    "german": "Leitet Strom, solange ein Spieler oder ein besetztes Fahrzeug den Laserstrahl kreuzt. 100 E/s.",
    "russian": "Передаёт энергию, пока игрок или транспорт с людьми пересекает лазерный луч. 100 ед/с.",
    "chinesesimp": "玩家或有人乘坐的载具穿过激光束时通电。容量 100 u/s。",
    "portuguese": "Transmite energia enquanto um jogador ou um veículo ocupado atravessa o feixe de laser. Capacidade de 100 u/s.",
}

MEMORY = {
    "original": "Stateful latch: 4 inputs (power, toggle, reset, set) + 2 outputs (normal, inverted). Each Toggle pulse flips the state. 100 u/s capacity, 1 u/s self-consumption.",
    "english": "Stateful latch: 4 inputs (power, toggle, reset, set) + 2 outputs (normal, inverted). Each Toggle pulse flips the state. 100 u/s capacity, 1 u/s self-consumption.",
    "spanish": "Latch con estado: 4 entradas (alimentación, toggle, reset, set) + 2 salidas (normal, invertida). Cada pulso en Toggle invierte el estado. 100 u/s, 1 u/s de autoconsumo.",
    "german": "Zustandsspeicher: 4 Eingänge (Strom, Toggle, Reset, Set) + 2 Ausgänge (normal, invertiert). Jeder Toggle-Impuls kehrt den Zustand um. 100 u/s, 1 u/s Eigenverbrauch.",
    "russian": "Защёлка: 4 входа (питание, переключение, сброс, установка) + 2 выхода (нормальный, инвертированный). Каждый импульс на входе переключения меняет состояние. 100 ед/с, 1 ед/с потребление.",
    "chinesesimp": "有状态锁存器：4 输入（电源、切换、复位、置位）+ 2 输出（正常、反相）。切换输入每收到一个脉冲就翻转状态。容量 100 u/s，自耗 1 u/s。",
    "portuguese": "Latch com estado: 4 entradas (energia, alternar, redefinir, definir) + 2 saídas (normal, invertida). Cada pulso em Alternar inverte o estado. Capacidade de 100 u/s, consumo próprio de 1 u/s.",
}

BANNED = ("20 u/s", "20 E/s", "20 ед/с")


HEADER = (
    "Language", "original", "english", "spanish", "german",
    "russian", "chinesesimp", "portuguese",
)


def read_table(handle):
    """Check record shape and unique keys without altering translation cells."""
    reader = csv.reader(handle, strict=True)

    def next_record():
        line = reader.line_num + 1
        try:
            return line, next(reader, None)
        except csv.Error as exc:
            raise ValueError(f"line {line}: invalid CSV: {exc}") from exc

    _, header = next_record()
    if header is None:
        raise ValueError("missing stringtable header")
    if tuple(header) != HEADER:
        raise ValueError(f"line 1: expected header {HEADER!r}, got {header!r}")

    records = []
    first_lines = {}
    while True:
        line, row = next_record()
        if row is None:
            break
        if not row:
            continue
        if len(row) != len(HEADER):
            raise ValueError(f"line {line}: expected {len(HEADER)} fields, got {len(row)}")
        key = row[0]
        if not key.strip():
            raise ValueError(f"line {line}: empty Language key")
        if key in first_lines:
            raise ValueError(f"line {line}: duplicate Language key {key!r} (first at line {first_lines[key]})")
        first_lines[key] = line
        records.append(dict(zip(HEADER, row)))
    return records


def rows():
    with TABLE.open(encoding="utf-8", newline="") as handle:
        return read_table(handle)


class ReadTableTests(unittest.TestCase):
    def read_rows(self, body):
        return read_table(io.StringIO(",".join(HEADER) + "\n" + body, newline=""))

    def test_bad_header(self):
        for text, message in (("", "missing stringtable header"), ("Language,english\n", "expected header")):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, message):
                read_table(io.StringIO(text))

    def test_invalid_quoted_record_is_rejected(self):
        for body, line in (
            ('KEY,"a"x,b,c,d,e,f,g\n', 2),
            ('FIRST,"one\ntwo",b,c,d,e,f,g\nSECOND,"unterminated\n', 4),
        ):
            with self.subTest(line=line), self.assertRaisesRegex(
                ValueError, f"line {line}: invalid CSV"
            ):
                self.read_rows(body)

    def test_invalid_quoted_header_is_rejected(self):
        header = '"Language"x,' + ",".join(HEADER[1:]) + "\n"
        with self.assertRaisesRegex(ValueError, "line 1: invalid CSV"):
            read_table(io.StringIO(header, newline=""))

    def test_short_and_long_records(self):
        for row, width in (("KEY,a,b,c", 4), ("KEY,a,b,c,d,e,f,g,h", 9)):
            with self.subTest(width=width), self.assertRaisesRegex(ValueError, f"line 2: expected 8 fields, got {width}"):
                self.read_rows(row + "\n")

    def test_duplicate_key(self):
        with self.assertRaisesRegex(ValueError, "line 4: duplicate Language key 'KEY' .*first at line 2"):
            self.read_rows('KEY,"two\nlines",b,c,d,e,f,g\nKEY,h,i,j,k,l,m,n\n')

    def test_empty_key(self):
        with self.assertRaisesRegex(ValueError, "line 2: empty Language key"):
            self.read_rows(",a,b,c,d,e,f,g\n")

    def test_blank_records_and_explicit_empty_translation(self):
        data = self.read_rows("\nKEY,a,,,,,,\n\n")
        self.assertEqual(len(data), 1)
        self.assertEqual(data[0]["Language"], "KEY")
        self.assertEqual(data[0]["portuguese"], "")

    def test_quoted_commas_and_newlines_are_preserved(self):
        data = self.read_rows('KEY,"a, b","one\ntwo",c,d,e,f,g\n')
        self.assertEqual(data[0]["original"], "a, b")
        self.assertEqual(data[0]["english"], "one\ntwo")


class StringtableCapacity(unittest.TestCase):
    def test_s4_rows(self):
        data = rows()
        by_key = {row["Language"]: row for row in data}
        text_cols = HEADER[1:]
        for key in KEYS:
            self.assertIn(key, by_key)
            row = by_key[key]
            for col in text_cols:
                self.assertIn("100", row[col], key + " " + col)
                for banned in BANNED:
                    self.assertNotIn(banned, row[col])
        laser = by_key["STR_LFPG_LaserDetector_Desc"]
        memory = by_key["STR_LFPG_MemoryCell_Desc"]
        for col, expected in LASER.items():
            self.assertEqual(laser[col], expected, col)
        for col, expected in MEMORY.items():
            self.assertEqual(memory[col], expected, col)


if __name__ == "__main__":
    unittest.main()
