"""Stringtable capacity and Laser/Memory Cell description rows."""
from pathlib import Path
import csv
import io
import re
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
    'original': 'Passes power while a player or an occupied vehicle crosses the laser beam. 100 u/s capacity.',
    'english': 'Passes power while a player or an occupied vehicle crosses the laser beam. 100 u/s capacity.',
    'spanish': 'Transmite energía mientras un jugador o un vehículo ocupado cruza el rayo láser. 100 u/s.',
    'german': 'Leitet Strom, solange ein Spieler oder ein besetztes Fahrzeug den Laserstrahl kreuzt. 100 E/s.',
    'russian': 'Передаёт энергию, пока игрок или транспорт с людьми пересекает лазерный луч. 100 ед/с.',
    'chinesesimp': '玩家或有人乘坐的载具穿过激光束时通电。容量 100 u/s。',
    'portuguese': 'Transmite energia enquanto um jogador ou um veículo ocupado atravessa o feixe de laser. Capacidade de 100 u/s.',
    'french': "Laisse passer l'alimentation lorsqu'un joueur ou un véhicule occupé franchit le faisceau laser. Capacité de 100 u/s.",
    'italian': "Lascia passare l'alimentazione mentre un giocatore o un veicolo occupato attraversa il raggio laser. Capacità 100 u/s.",
    'czech': 'Propouští napájení, když hráč nebo obsazené vozidlo překročí laserový paprsek. Kapacita 100 u/s.',
    'polish': 'Przepuszcza zasilanie, gdy gracz lub zajęty pojazd przetnie wiązkę lasera. Pojemność 100 u/s.',
    'hungarian': 'Átengedi a tápellátást, miközben egy játékos vagy egy foglalt jármű áthalad a lézersugáron. 100 u/s kapacitás.',
    'chinese': '當玩家或載有乘員的載具穿越雷射光束時通過電力。容量 100 u/s。',
    'japanese': 'プレイヤーまたは搭乗者のいる車両がレーザービームを横切ると電力を通過させる。容量 100 u/s。',
}

MEMORY = {
    'original': 'Stateful latch: 4 inputs (power, toggle, reset, set) + 2 outputs (normal, inverted). Each Toggle pulse flips the state. 100 u/s capacity, 1 u/s self-consumption.',
    'english': 'Stateful latch: 4 inputs (power, toggle, reset, set) + 2 outputs (normal, inverted). Each Toggle pulse flips the state. 100 u/s capacity, 1 u/s self-consumption.',
    'spanish': 'Latch con estado: 4 entradas (alimentación, toggle, reset, set) + 2 salidas (normal, invertida). Cada pulso en Toggle invierte el estado. 100 u/s, 1 u/s de autoconsumo.',
    'german': 'Zustandsspeicher: 4 Eingänge (Strom, Toggle, Reset, Set) + 2 Ausgänge (normal, invertiert). Jeder Toggle-Impuls kehrt den Zustand um. 100 u/s, 1 u/s Eigenverbrauch.',
    'russian': 'Защёлка: 4 входа (питание, переключение, сброс, установка) + 2 выхода (нормальный, инвертированный). Каждый импульс на входе переключения меняет состояние. 100 ед/с, 1 ед/с потребление.',
    'chinesesimp': '有状态锁存器：4 输入（电源、切换、复位、置位）+ 2 输出（正常、反相）。切换输入每收到一个脉冲就翻转状态。容量 100 u/s，自耗 1 u/s。',
    'portuguese': 'Latch com estado: 4 entradas (energia, alternar, redefinir, definir) + 2 saídas (normal, invertida). Cada pulso em Alternar inverte o estado. Capacidade de 100 u/s, consumo próprio de 1 u/s.',
    'french': "Verrou à état: 4 entrées (alimentation, Toggle, Reset, Set) + 2 sorties (normale, inversée). Chaque impulsion Toggle inverse l'état. Capacité de 100 u/s, autoconsommation de 1 u/s.",
    'italian': 'Latch con stato: 4 ingressi (alimentazione, toggle, reset, set) + 2 uscite (normale, invertita). Ogni impulso Toggle inverte lo stato. Capacità 100 u/s, autoconsumo 1 u/s.',
    'czech': 'Stavový klopný obvod: 4 vstupy (napájení, přepínání, reset, nastavení) + 2 výstupy (normální, invertovaný). Každý pulz přepínání změní stav. Kapacita 100 u/s, vlastní spotřeba 1 u/s.',
    'polish': 'Zatrzask z pamięcią stanu: 4 wejścia (zasilanie, toggle, reset, set) + 2 wyjścia (normalne, odwrócone). Każdy impuls Toggle zmienia stan. Pojemność 100 u/s, pobór własny 1 u/s.',
    'hungarian': 'Állapottartó retesz: 4 bemenet (tápellátás, váltás, visszaállítás, beállítás) + 2 kimenet (normál, invertált). Minden Váltás impulzus átbillenti az állapotot. 100 u/s kapacitás, 1 u/s saját fogyasztás.',
    'chinese': '具狀態鎖存器：4 個輸入（電源、切換、重設、設定）+ 2 個輸出（正常、反相）。每次切換脈衝都會翻轉狀態。容量 100 u/s，自身耗電 1 u/s。',
    'japanese': '状態保持型ラッチ：4入力（電源、トグル、リセット、セット）＋2出力（通常、反転）。トグルパルスごとに状態が反転する。容量100 u/s、自己消費1 u/s。',
}

BANNED = ("20 u/s", "20 E/s", "20 ед/с")


HEADER = (
    'Language',
    'original',
    'english',
    'spanish',
    'german',
    'russian',
    'chinesesimp',
    'portuguese',
    'french',
    'italian',
    'czech',
    'polish',
    'hungarian',
    'chinese',
    'japanese',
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


def has_exact_capacity(text):
    for match in re.finditer(r'(?<![0-9.,])(?<!\d\s)(?<![-+−＋－])(?<![-+−＋－]\s)100 (?:u/s|E/s|ед/с)(?=$|[\s.,;:!?()\[\]{}…、。，；：！？（）【】「」『』・])', text):
        if text[:match.start()].rstrip()[-1:] in {'-', '+', '−', '＋', '－'}:
            continue
        return True
    return False


class ReadTableTests(unittest.TestCase):
    def read_rows(self, body):
        return read_table(io.StringIO(",".join(HEADER) + "\n" + body, newline=""))

    def test_bad_header(self):
        for text, message in (("", "missing stringtable header"), ("Language,english\n", "expected header")):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, message):
                read_table(io.StringIO(text))

    def test_missing_and_reordered_locale_headers(self):
        missing = HEADER[:-1]
        reordered = HEADER[:-2] + (HEADER[-1], HEADER[-2])
        for label, header in (("missing locale", missing), ("reordered locale", reordered)):
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, "expected header"):
                read_table(io.StringIO(",".join(header) + "\n", newline=""))

    def test_invalid_quoted_record_is_rejected(self):
        for body, line in (
            ('KEY,"a"x,' + ",".join(["b"] * 13) + "\n", 2),
            ('FIRST,"one\ntwo",' + ",".join(["b"] * 13) + '\nSECOND,"unterminated\n', 4),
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
        short_row = ",".join(["KEY"] + ["a"] * 13)
        long_row = ",".join(["KEY"] + ["a"] * 15)
        for row, width in ((short_row, 14), (long_row, 16)):
            with self.subTest(width=width), self.assertRaisesRegex(
                ValueError, f"line 2: expected 15 fields, got {width}"
            ):
                self.read_rows(row + "\n")

    def test_duplicate_key(self):
        first = 'KEY,"two\nlines",' + ",".join(["b"] * 13) + "\n"
        second = "KEY," + ",".join(["c"] * 14) + "\n"
        with self.assertRaisesRegex(ValueError, "line 4: duplicate Language key 'KEY' .*first at line 2"):
            self.read_rows(first + second)

    def test_empty_key(self):
        with self.assertRaisesRegex(ValueError, "line 2: empty Language key"):
            self.read_rows(",".join([""] + ["a"] * 14) + "\n")

    def test_blank_records_and_explicit_empty_translation(self):
        record = ",".join(["KEY", "a"] + [""] * 13)
        data = self.read_rows("\n" + record + "\n\n")
        self.assertEqual(len(data), 1)
        self.assertEqual(data[0]["Language"], "KEY")
        self.assertEqual(data[0]["original"], "a")
        self.assertEqual(data[0]["portuguese"], "")
        for col in HEADER[1:]:
            if col != "original":
                self.assertEqual(data[0][col], "", col)

    def test_quoted_commas_and_newlines_are_preserved(self):
        body = 'KEY,"a, b","one\ntwo",' + ",".join(["c"] * 12) + "\n"
        data = self.read_rows(body)
        self.assertEqual(data[0]["original"], "a, b")
        self.assertEqual(data[0]["english"], "one\ntwo")
        for col in HEADER[3:]:
            self.assertEqual(data[0][col], "c", col)


class StringtableCapacity(unittest.TestCase):
    def check_capacity(self, data):
        by_key = {row["Language"]: row for row in data}
        text_cols = HEADER[1:]
        self.assertEqual(len(text_cols), 14)
        for key in KEYS:
            self.assertIn(key, by_key)
            row = by_key[key]
            for col in text_cols:
                self.assertTrue(has_exact_capacity(row[col]), key + ' ' + col)
                for banned in BANNED:
                    self.assertNotIn(banned, row[col], key + " " + col)
        return by_key

    def check_literals(self, by_key):
        laser = by_key["STR_LFPG_LaserDetector_Desc"]
        memory = by_key["STR_LFPG_MemoryCell_Desc"]
        text_cols = HEADER[1:]
        self.assertEqual(set(LASER), set(text_cols))
        self.assertEqual(set(MEMORY), set(text_cols))
        for col, expected in LASER.items():
            self.assertEqual(laser[col], expected, col)
        for col, expected in MEMORY.items():
            self.assertEqual(memory[col], expected, col)

    def test_s4_rows(self):
        by_key = self.check_capacity(rows())
        self.check_literals(by_key)

    def test_capacity_marker_requires_exact_value_and_unit(self):
        positive = [
            '100 u/s',
            '容量100 u/s',
            '最大 100 u/s。',
            '100 E/s, max',
            '100 ед/с.',
            '100 u/s（最大）',
            'Memory Cell 100 u/s (self-consumption 1 u/s)',
        ]
        negative = [
            '1000 u/s',
            '1100 u/s',
            '100.5 u/s',
            '100,5 u/s',
            '1,100 u/s',
            '1.100 u/s',
            '1 100 u/s',
            '1\u00a0100 u/s',
            '100',
            '100 m/s',
            '100u/s',
            '100 u/sX',
            '100 u/s2',
            '-100 u/s',
            '−100 u/s',
            '－100 u/s',
            '+100 u/s',
            '＋100 u/s',
            '- 100 u/s',
            '− 100 u/s',
            '－ 100 u/s',
            '+ 100 u/s',
            '＋ 100 u/s',
            '-100 E/s',
            '−100 ед/с',
            '－100 E/s',
            '-  100 u/s',
            '+  100 u/s',
            '−  100 u/s',
            '＋  100 u/s',
            '－  100 u/s',
            '- \t 100 u/s',
            '+\t\t100 E/s',
            '− \xa0 100 ед/с',
            '＋\xa0\xa0100 u/s',
            '－  100 E/s',
        ]
        for value in positive:
            with self.subTest(positive=value):
                self.assertTrue(has_exact_capacity(value), value)
        for value in negative:
            with self.subTest(negative=value):
                self.assertFalse(has_exact_capacity(value), value)

    def test_negative_capacity_in_english_cell_is_rejected(self):
        records = [
            {'Language': key, **{col: '100 u/s' for col in HEADER[1:]}}
            for key in KEYS
        ]
        self.check_capacity(records)
        target = next(row for row in records if row['Language'] == 'STR_LFPG_AND_Gate_Desc')
        for signed in ('-100 u/s', '−100 u/s', '－100 u/s', '-  100 u/s', '−  100 u/s', '－  100 u/s'):
            with self.subTest(signed=signed):
                target['english'] = signed
                with self.assertRaisesRegex(AssertionError, r"STR_LFPG_AND_Gate_Desc english"):
                    self.check_capacity(records)

    def test_wrong_capacity_for_newly_added_locale_is_rejected(self):
        records = [
            {'Language': key, **{col: '100 u/s' for col in HEADER[1:]}}
            for key in KEYS
        ]
        self.check_capacity(records)
        japanese = records[0]
        japanese['japanese'] = 'WRONG'
        with self.assertRaises(AssertionError):
            self.check_capacity(records)


if __name__ == "__main__":
    unittest.main()
