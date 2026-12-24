"""Client-side battery LED writes from the actual scalar slice, not the DayZ VM."""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import load

SOURCE = (Path(__file__).resolve().parents[2] /
          "scripts/4_World/LFPG_Battery.c").read_text(encoding="utf-8")
TIERS = [("Medium", "MED", 720000), ("Large", "LRG", 3600000)]


class Material(str):
    IndexOf = str.find


def scalar(source):
    # The slice runner has neither strings nor implicit float -> int truncation,
    # and it takes the word "switch" for a statement even inside a string.
    source = re.sub(r"\bstring (\w+ = )", r"\1", source)
    source = source.replace('"switch"', "SWITCH")
    source = source.replace("int numLit = litFloat;", "int numLit = int(litFloat);")
    return re.sub(r"\b(m_LastLitCount|m_OutputEnabled)\b", r"device.\1", source)


def display(tier, tag, capacity):
    prefix = f"LFPG_BAT_{tag}_LED_"
    green, off = (re.search(prefix + state + r'\s*=\s*"(.+)";', SOURCE)[1]
                  for state in ("GREEN", "OFF"))
    device = SimpleNamespace(green=green, off=off, shown=[off] * 7)
    initial = re.search(r"protected\s+int\s+m_LastLitCount\s*=\s*(-?\d+);", SOURCE)
    if initial:
        device.m_LastLitCount = int(initial[1])
    stubs = {
        "LFPG_GetMaxStoredEnergy": lambda: capacity,
        "SWITCH": "switch", "int": int, "range": range,
        prefix + "COUNT": 7, prefix + "GREEN": green, prefix + "OFF": off,
    }
    guard = "LFPG_AreLEDsPainted"
    if guard in SOURCE:
        painted = load(scalar(SOURCE), guard, ["device", "numLit"], {
            "GetObjectMaterial": lambda index: Material(device.shown[index]),
        })
        stubs[guard] = lambda count: painted(device, count)
    body = SOURCE.split(f"class LFPG_Battery{tier} :", 1)[1].split("\n};", 1)[0]
    args = ["device", "SetObjectMaterial", "SetAnimationPhase", "LFPG_GetStoredEnergy"]
    device.update = load(scalar(body), "LFPG_UpdateLEDs", args, stubs)
    return device


class BatteryLEDs(unittest.TestCase):
    def sync(self, device, energy, enabled, lit, repaint):
        materials, switches = [], []

        def paint(index, material):
            materials.append((index, material))
            device.shown[index] = material

        device.m_OutputEnabled = enabled
        device.update(device, paint,
                      lambda name, phase: switches.append((name, phase)), lambda: energy)
        self.assertEqual(switches, [("switch", float(enabled))])
        expected = list(enumerate([device.green] * lit + [device.off] * (7 - lit)))
        self.assertEqual(materials, expected if repaint else [])

    def test_first_sync_switch_and_charge_transitions(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                a, b = display(tier, tag, capacity), display(tier, tag, capacity)
                self.sync(a, 0, True, 0, True)
                # Nothing lit, no green to tell the paint by: painted every time.
                self.sync(a, 0.1, False, 0, True)
                self.sync(a, 0.2, False, 1, True)
                self.sync(a, capacity / 2, False, 3, True)
                self.sync(b, capacity / 2, True, 3, True)
                self.sync(a, capacity / 2 + 200, True, 3, False)
                self.sync(a, capacity, True, 7, True)
                self.sync(a, capacity + 1, False, 7, False)
                self.sync(a, capacity / 2, True, 3, True)
                self.sync(a, 0, True, 0, True)

    def test_steady_charging_does_not_repaint_each_sync(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = display(tier, tag, capacity)
                # 200..144000 units stays in the one-LED band on both tiers.
                for tick in range(1, 721):
                    self.sync(device, tick * 200, True, 1, tick == 1)

    def test_same_count_is_repainted_after_the_engine_resets_it(self):
        # Seen in game: right after a battery streams in, its config materials come
        # back over the ones we painted, and the count to show is still the same.
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = display(tier, tag, capacity)
                for energy, lit in ((capacity / 100, 1), (capacity / 2, 3), (capacity, 7)):
                    self.sync(device, energy, True, lit, True)
                    device.shown = [device.off] * 7
                    self.sync(device, energy, True, lit, True)
                    self.sync(device, energy, True, lit, False)


if __name__ == "__main__":
    unittest.main()
