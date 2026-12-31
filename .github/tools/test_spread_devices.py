"""LFPG_TickSpreadDevices schedule from the actual scalar slice, not the DayZ VM.

Intercoms every 1 s, door controllers every 2 s, furnaces every 5 s, and one
battery slice every 500 ms. Each device is stubbed to record when it was
called; the engine and the devices' own work are out of this test.
"""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import method, scalar_function

ROOT = Path(__file__).resolve().parents[2]
MANAGER = ROOT / "scripts/5_Mission/LFPG_NetworkManagerImpl.c"
TICK_MS = 100


def _constant(name, text):
    return float(re.search(r"\b" + name + r"\s*=\s*(-?[\d.]+)\s*;", text)[1])


class Array(list):
    def Count(self):
        return len(self)


class Device:
    def __init__(self, name, calls):
        self.name = name
        self.calls = calls


class Spread:
    def __init__(self, source):
        self.source = source
        self.state = SimpleNamespace(
            m_SpreadTick=0,
            m_RegisteredIntercoms=Array(),
            m_RegisteredDoorControllers=Array(),
            m_RegisteredFurnaces=Array())
        self.batteryCalls = []
        self.intercoms = []
        self.doors = []
        self.furnaces = []
        self.now = 0
        stubs = {
            "state": self.state,
            "LFPG_Intercom": SimpleNamespace(Cast=lambda obj: obj),
            "LFPG_DoorController": SimpleNamespace(Cast=lambda obj: obj),
            "LFPG_Furnace": SimpleNamespace(Cast=lambda obj: obj),
            "LFPG_TickBatteriesInternal": lambda slice_id: self.batteryCalls.append(slice_id),
            "LFPG_BATTERY_SLICES": int(_constant("LFPG_BATTERY_SLICES", source)),
            "range": range,
        }
        body = method(source, "LFPG_TickSpreadDevices")
        body = re.sub(r"\b(LFPG_Intercom|LFPG_DoorController|LFPG_Furnace) (\w+);",
                      r"\2 = 0;", body)
        body = re.sub(r"\bint (\w+);", r"\1 = 0;", body)
        body = re.sub(r"\bm_SpreadTick\b", "state.m_SpreadTick", body)
        body = re.sub(r"\bm_RegisteredIntercoms\b", "state.m_RegisteredIntercoms", body)
        body = re.sub(r"\bm_RegisteredDoorControllers\b", "state.m_RegisteredDoorControllers", body)
        body = re.sub(r"\bm_RegisteredFurnaces\b", "state.m_RegisteredFurnaces", body)
        environment = {"__builtins__": {}, **stubs}
        exec(compile(scalar_function(body, []),
                     "<source-slice:LFPG_TickSpreadDevices>", "exec"), environment)
        self.tick = environment["run"]

    def add(self, kind, name, at_ms=0):
        calls = []
        device = Device(name, calls)
        if kind == "intercom":
            device.LFPG_EvaluateToggleInput = lambda: calls.append(self.now)
            self.state.m_RegisteredIntercoms.append(device)
            self.intercoms.append(device)
        elif kind == "door":
            device.LFPG_OnDoorPoll = lambda: calls.append(self.now)
            self.state.m_RegisteredDoorControllers.append(device)
            self.doors.append(device)
        else:
            device.LFPG_BurnTick = lambda: calls.append(self.now)
            self.state.m_RegisteredFurnaces.append(device)
            self.furnaces.append(device)
        return device

    def run(self, ticks):
        for _ in range(ticks):
            self.tick()


class SpreadSchedule(unittest.TestCase):
    now = 0

    def source(self):
        return MANAGER.read_text(encoding="utf-8")

    def make(self):
        spread = Spread(self.source())
        spread.now = 0
        return spread

    def test_each_kind_keeps_its_period(self):
        spread = self.make()
        for index in range(3):
            spread.add("intercom", "i%d" % index)
        for index in range(5):
            spread.add("door", "d%d" % index)
        for index in range(7):
            spread.add("furnace", "f%d" % index)
        for tick in range(100):
            spread.now = (tick + 1) * TICK_MS
            spread.run(1)
        for device in spread.intercoms:
            self.assertEqual(len(device.calls), 10, device.name)
        for device in spread.doors:
            self.assertEqual(len(device.calls), 5, device.name)
        for device in spread.furnaces:
            self.assertEqual(len(device.calls), 2, device.name)
        self.assertEqual(len(spread.batteryCalls), 20)
        # El contador suma 1 antes de mirar: 5, 10, ..., 50 -> slices 1..9 y 0.
        for slice_id in range(10):
            self.assertEqual(spread.batteryCalls.count(slice_id), 2)
        self.assertEqual([int(s) for s in spread.batteryCalls[:10]],
                         [1, 2, 3, 4, 5, 6, 7, 8, 9, 0])

    def test_list_size_changes_do_not_lose_a_device(self):
        spread = self.make()
        devices = [spread.add("intercom", "i%d" % index) for index in range(4)]
        door = spread.add("door", "d0")
        furnace = spread.add("furnace", "f0")
        for tick in range(30):
            spread.now = (tick + 1) * TICK_MS
            spread.run(1)
        # La lista mengua y crece a mitad de ciclo.
        spread.state.m_RegisteredIntercoms.pop(1)
        devices.pop(1)
        later = [spread.add("intercom", "i4"), spread.add("intercom", "i5")]
        for tick in range(30, 150):
            spread.now = (tick + 1) * TICK_MS
            spread.run(1)
        for device in devices:
            self.assertGreaterEqual(len(device.calls), 14, device.name)
            self.assertLessEqual(len(device.calls), 15, device.name)
            gaps = [b - a for a, b in zip(device.calls, device.calls[1:])]
            self.assertLessEqual(max(gaps), 1100, device.name)
        for device in later:
            self.assertGreaterEqual(len(device.calls), 11, device.name)
            self.assertLessEqual(len(device.calls), 12, device.name)
            gaps = [b - a for a, b in zip(device.calls, device.calls[1:])]
            self.assertLessEqual(max(gaps), 1100, device.name)
        self.assertLessEqual(len(door.calls), 8)
        self.assertGreaterEqual(len(door.calls), 7)
        gaps = [b - a for a, b in zip(door.calls, door.calls[1:])]
        self.assertLessEqual(max(gaps), 2100)
        self.assertLessEqual(len(furnace.calls), 4)
        self.assertGreaterEqual(len(furnace.calls), 3)
        gaps = [b - a for a, b in zip(furnace.calls, furnace.calls[1:])]
        self.assertLessEqual(max(gaps), 5100)

    def test_tick_counter_wraps_at_hundred(self):
        spread = self.make()
        spread.state.m_SpreadTick = 98
        spread.now = 100
        spread.run(4)
        self.assertEqual(spread.state.m_SpreadTick, 2)


if __name__ == "__main__":
    unittest.main()
