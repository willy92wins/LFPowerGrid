"""Client-side battery LED writes from the actual scalar slice, not the DayZ VM."""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import load

SOURCE = (Path(__file__).resolve().parents[2] /
          "scripts/4_World/LFPG_Battery.c").read_text(encoding="utf-8")
TIERS = [("Medium", "MED", 720000), ("Large", "LRG", 3600000)]


def display(tier, tag, capacity):
    # The slice runner has neither strings nor implicit float -> int truncation.
    source = SOURCE.split(f"class LFPG_Battery{tier} :", 1)[1].split("\n};", 1)[0]
    source = re.sub(r'string (animSwOn|animSwOff) = "switch";', r'\1 = SWITCH;', source)
    source = source.replace("int numLit = litFloat;", "int numLit = int(litFloat);")
    source = source.replace("m_LastLitCount", "device.m_LastLitCount")
    source = source.replace("m_OutputEnabled", "device.m_OutputEnabled")
    prefix = f"LFPG_BAT_{tag}_LED_"
    initial = re.search(r"protected\s+int\s+m_LastLitCount\s*=\s*(-?\d+);", SOURCE)
    device = SimpleNamespace()
    if initial:
        device.m_LastLitCount = int(initial[1])
    args = ["device", "SetObjectMaterial", "SetAnimationPhase", "LFPG_GetStoredEnergy"]
    device.update = load(source, "LFPG_UpdateLEDs", args, {
        "LFPG_GetMaxStoredEnergy": lambda: capacity,
        "SWITCH": "switch", "int": int, "range": range,
        prefix + "COUNT": 7, prefix + "GREEN": "green", prefix + "OFF": "off",
    })
    return device


class BatteryLEDs(unittest.TestCase):
    def sync(self, device, energy, enabled, lit, repaint):
        materials, switches = [], []
        device.m_OutputEnabled = enabled
        device.update(device, lambda i, mat: materials.append((i, mat)),
                      lambda name, phase: switches.append((name, phase)), lambda: energy)
        self.assertEqual(switches, [("switch", float(enabled))])
        expected = list(enumerate(["green"] * lit + ["off"] * (7 - lit)))
        self.assertEqual(materials, expected if repaint else [])

    def test_first_sync_switch_and_charge_transitions(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                a, b = display(tier, tag, capacity), display(tier, tag, capacity)
                self.sync(a, 0, True, 0, True)
                self.sync(a, 0.1, False, 0, False)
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
