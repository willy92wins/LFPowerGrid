"""Client-side battery LED and switch writes from the actual scalar slice, not the DayZ VM.

Covers the #102 repaint guard and the #167 follow-up (settled switch writes and
empty batteries whose selections already read back as the tier's off material)
against an independent synthetic baseline: initial state, partial reset,
same-state sync, failed writes, both directions, separate instances and
switch-only state changes. Engine callbacks, numeric precision and native
getter/setter costs need DayZ; this slice only proves the source logic.
"""
from pathlib import Path
import random
import re
import unittest

from enforce_scalar_slice import load

SOURCE = (Path(__file__).resolve().parents[2] /
          "scripts/4_World/LFPG_Battery.c").read_text(encoding="utf-8")
TIERS = [("Medium", "MED", 720000), ("Large", "LRG", 3600000)]
LED_COUNT = 7


class Material(str):
    IndexOf = str.find


def scalar(source):
    # The slice runner has neither strings nor implicit float -> int truncation,
    # and it takes the word "switch" for a statement even inside a string.
    source = re.sub(r"\bstring (\w+ = )", r"\1", source)
    source = source.replace('"switch"', "SWITCH")
    source = source.replace("int numLit = litFloat;", "int numLit = int(litFloat);")
    return re.sub(
        r"\b(m_LastLitCount|m_LastSwitchPhase|m_OutputEnabled)\b",
        r"device.\1", source)


def tier_constants(tag):
    prefix = f"LFPG_BAT_{tag}_LED_"
    green, off = (re.search(prefix + state + r'\s*=\s*"(.+)";', SOURCE)[1]
                  for state in ("GREEN", "OFF"))
    count = int(re.search(prefix + r"COUNT\s*=\s*(\d+);", SOURCE)[1])
    return green, off, count


class Display:
    """Synthetic client battery that runs the real LFPG_UpdateLEDs source slice."""

    def __init__(self, tier, tag, capacity):
        self.green, self.off, self.led_count = tier_constants(tag)
        self.capacity = capacity
        self.shown = [self.off] * self.led_count
        self.phase = 0.0
        self.energy = 0.0
        self.m_OutputEnabled = True
        self.fail_material = False
        self.fail_switch = False
        self.material_writes = []
        self.material_reads = []
        self.switch_writes = []
        self.switch_reads = []
        # Cache sentinels come from the source declarations, not from a guess.
        initial = re.search(r"protected\s+int\s+m_LastLitCount\s*=\s*(-?\d+);", SOURCE)
        if initial:
            self.m_LastLitCount = int(initial[1])
        initial = re.search(r"protected\s+float\s+m_LastSwitchPhase\s*=\s*(-?[\d.]+);", SOURCE)
        if initial:
            self.m_LastSwitchPhase = float(initial[1])

        source = scalar(SOURCE)
        prefix = f"LFPG_BAT_{tag}_LED_"
        stubs = {
            "LFPG_GetMaxStoredEnergy": lambda: self.capacity,
            "SWITCH": "switch", "int": int, "range": range,
            prefix + "COUNT": self.led_count,
            prefix + "GREEN": self.green,
            prefix + "OFF": self.off,
        }
        painted = load(source, "LFPG_AreLEDsPainted",
                       ["device", "numLit", "offMat", "ledCount"],
                       {"GetObjectMaterial": self._read_material, "range": range})
        stubs["LFPG_AreLEDsPainted"] = lambda count, offmat, ledcount: painted(
            self, count, offmat, ledcount)
        swapped = load(source, "LFPG_ApplySwitchPhase",
                       ["device", "SetAnimationPhase", "GetAnimationPhase",
                        "switchOn"], {"SWITCH": "switch"})
        stubs["LFPG_ApplySwitchPhase"] = lambda on: swapped(
            self, self._write_phase, self._read_phase, on)
        body = SOURCE.split(f"class LFPG_Battery{tier} :", 1)[1].split("\n};\n", 1)[0]
        self.update = load(scalar(body), "LFPG_UpdateLEDs",
                           ["device", "SetObjectMaterial", "SetAnimationPhase",
                            "LFPG_GetStoredEnergy"], stubs)

    def _read_material(self, index):
        self.material_reads.append(index)
        return Material(self.shown[index])

    def _set_object_material(self, index, material):
        self.material_writes.append((index, material))
        if not self.fail_material:
            self.shown[index] = material

    def _write_phase(self, name, phase):
        self.switch_writes.append((name, phase))
        if not self.fail_switch:
            self.phase = phase

    def _read_phase(self, name):
        self.switch_reads.append(name)
        return self.phase

    def sync(self, energy, enabled):
        self.material_writes = []
        self.material_reads = []
        self.switch_writes = []
        self.switch_reads = []
        self.energy = energy
        self.m_OutputEnabled = enabled
        self.update(self, self._set_object_material, self._write_phase,
                    lambda: self.energy)
        return list(self.material_writes), list(self.switch_writes)

    def pattern(self, lit):
        return [self.green] * lit + [self.off] * (self.led_count - lit)


def expected_lit(energy, capacity):
    """Independent restatement of the tier's LED band, not the source slice."""
    ratio = 0.0
    if capacity > 0.1:
        ratio = energy / capacity
    if ratio > 1.0:
        ratio = 1.0
    if ratio < 0.0:
        ratio = 0.0
    lit = int(ratio * 7.0)
    if lit < 1 and energy > 0.1:
        lit = 1
    if lit > LED_COUNT:
        lit = LED_COUNT
    return lit


class Baseline:
    """Pre-#167 client visual code: every sync writes the switch and all LEDs."""

    def __init__(self, tier, tag, capacity):
        self.green, self.off, self.led_count = tier_constants(tag)
        self.capacity = capacity
        self.shown = [self.off] * self.led_count
        self.phase = 0.0
        self.fail_material = False
        self.fail_switch = False

    def sync(self, energy, enabled):
        wanted = 0.0
        if enabled:
            wanted = 1.0
        if not self.fail_switch:
            self.phase = wanted
        if not self.fail_material:
            lit = expected_lit(energy, self.capacity)
            for i in range(self.led_count):
                self.shown[i] = self.green if i < lit else self.off
        return self.led_count + 1


class BatteryLEDs(unittest.TestCase):
    def pattern_writes(self, display, lit):
        return list(enumerate(display.pattern(lit)))

    def reset_to_config(self, display):
        # Streaming in puts the config materials and initPhase back on the instance.
        display.shown = [display.off] * display.led_count
        display.phase = 0.0

    def assert_settled(self, display, energy, enabled, lit):
        writes, switches = display.sync(energy, enabled)
        self.assertEqual(writes, [])
        self.assertEqual(switches, [])
        self.assertEqual(display.shown, display.pattern(lit))
        self.assertEqual(display.phase, float(enabled))

    def test_first_sync_switch_and_charge_transitions(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                a = Display(tier, tag, capacity)
                b = Display(tier, tag, capacity)

                writes, switches = a.sync(0, True)
                self.assertEqual(writes, self.pattern_writes(a, 0))
                self.assertEqual(switches, [("switch", 1.0)])

                # Still empty and now all selections read back as off: no repaint.
                # The switch flip is still written.
                writes, switches = a.sync(0.1, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(a.shown, a.pattern(0))

                writes, switches = a.sync(0.2, False)
                self.assertEqual(writes, self.pattern_writes(a, 1))
                self.assertEqual(switches, [])
                self.assertEqual(a.shown, a.pattern(1))

                writes, switches = a.sync(capacity / 2, False)
                self.assertEqual(writes, self.pattern_writes(a, 3))
                self.assertEqual(switches, [])
                self.assertEqual(a.shown, a.pattern(3))

                # A separate instance keeps its own caches and starts by painting.
                writes, switches = b.sync(capacity / 2, True)
                self.assertEqual(writes, self.pattern_writes(b, 3))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(b.shown, b.pattern(3))

                writes, switches = a.sync(capacity / 2 + 200, True)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(a.shown, a.pattern(3))

                writes, switches = a.sync(capacity, True)
                self.assertEqual(writes, self.pattern_writes(a, 7))
                self.assertEqual(switches, [])
                self.assertEqual(a.shown, a.pattern(7))

                writes, switches = a.sync(capacity + 1, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(a.shown, a.pattern(7))

                writes, switches = a.sync(capacity / 2, True)
                self.assertEqual(writes, self.pattern_writes(a, 3))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(a.shown, a.pattern(3))

                writes, switches = a.sync(0, True)
                self.assertEqual(writes, self.pattern_writes(a, 0))
                self.assertEqual(switches, [])
                self.assertEqual(a.shown, a.pattern(0))

    def test_steady_charging_does_not_repaint_each_sync(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                # 200..144000 units stays in the one-LED band on both tiers.
                writes, switches = device.sync(200, True)
                self.assertEqual(writes, self.pattern_writes(device, 1))
                self.assertEqual(switches, [("switch", 1.0)])
                for tick in range(2, 721):
                    writes, switches = device.sync(tick * 200, True)
                    self.assertEqual(writes, [], tick)
                    self.assertEqual(switches, [], tick)
                    # Settled syncs still read live state: LED 0 and the phase.
                    self.assertEqual(device.material_reads, [0], tick)
                    self.assertEqual(device.switch_reads, ["switch"], tick)
                self.assertEqual(device.shown, device.pattern(1))

    def test_same_count_is_repainted_after_the_engine_resets_it(self):
        # Seen in game: right after a battery streams in, its config materials come
        # back over the ones we painted, and the count to show is still the same.
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                for energy, lit in ((capacity / 100, 1), (capacity / 2, 3), (capacity, 7)):
                    device.sync(energy, True)
                    self.assertEqual(device.shown, device.pattern(lit))
                    self.reset_to_config(device)
                    writes, switches = device.sync(energy, True)
                    self.assertEqual(writes, self.pattern_writes(device, lit))
                    self.assertEqual(switches, [("switch", 1.0)])
                    self.assertEqual(device.shown, device.pattern(lit))
                    self.assert_settled(device, energy, True, lit)

    def test_initial_state_and_stable_empty_syncs(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                # Fresh empty battery, output disabled. The engine starts at
                # initPhase 0.0 with the config off materials, but the first sync
                # still paints and commands the switch, exactly like the baseline.
                device = Display(tier, tag, capacity)
                self.assertEqual(device.m_LastLitCount, -1)
                self.assertEqual(device.m_LastSwitchPhase, -1.0)
                writes, switches = device.sync(0, False)
                self.assertEqual(writes, self.pattern_writes(device, 0))
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(device.shown, device.pattern(0))

                # 99 more identical callbacks. The baseline would request 99*7
                # material writes and 99 switch writes; here there are none.
                material_total = len(writes)
                switch_total = len(switches)
                for i in range(99):
                    writes, switches = device.sync(0, False)
                    material_total += len(writes)
                    switch_total += len(switches)
                self.assertEqual(material_total, LED_COUNT)
                self.assertEqual(switch_total, 1)
                # Each settled empty sync costs seven material reads and one
                # phase read, and nothing is written.
                self.assertEqual(device.material_reads, list(range(LED_COUNT)))
                self.assertEqual(device.switch_reads, ["switch"])
                self.assert_settled(device, 0, False, 0)

                # Empty but enabled: same once the phase is commanded.
                enabled = Display(tier, tag, capacity)
                writes, switches = enabled.sync(0, True)
                self.assertEqual(writes, self.pattern_writes(enabled, 0))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assert_settled(enabled, 0, True, 0)

    def test_empty_battery_partial_reset_and_unknown_materials_repaint(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                device.sync(0, False)
                # An engine reset puts the config materials back, and those are
                # already the tier's off rvmat: the look is correct, so no repaint.
                self.reset_to_config(device)
                writes, switches = device.sync(0, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [])
                self.assertEqual(device.shown, device.pattern(0))

                # One selection left green, set to any other material, empty or
                # even a non-normalised variant of the off path: "not green" is
                # not enough, every selection must read back as the exact off
                # material, so the whole pattern repaints.
                bad_values = (device.green, "LFPowerGrid\\data\\other.rvmat", "",
                              "\\" + device.off, device.off.upper())
                for index in (0, 3, device.led_count - 2):
                    for bad in bad_values:
                        device.shown = device.pattern(0)
                        device.shown[index] = bad
                        writes, switches = device.sync(0, False)
                        self.assertEqual(writes, self.pattern_writes(device, 0),
                                         (index, bad))
                        self.assertEqual(switches, [])
                        self.assertEqual(device.shown, device.pattern(0),
                                         (index, bad))
                        self.assert_settled(device, 0, False, 0)

    def test_failed_material_writes_recover_on_the_next_sync(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                # Discharge whose paint fails: the old greens stay. The cache has
                # moved to 0, so the next sync has to trust the readback and
                # repaint instead of believing the failed write worked.
                device = Display(tier, tag, capacity)
                device.sync(capacity / 2, True)
                self.assertEqual(device.shown, device.pattern(3))
                device.fail_material = True
                writes, switches = device.sync(0, True)
                self.assertEqual(len(writes), LED_COUNT)
                self.assertEqual(device.shown, device.pattern(3))
                self.assertEqual(switches, [])
                device.fail_material = False
                writes, switches = device.sync(0, True)
                self.assertEqual(writes, self.pattern_writes(device, 0))
                self.assertEqual(switches, [])
                self.assertEqual(device.shown, device.pattern(0))
                self.assert_settled(device, 0, True, 0)

                # Charge whose paint fails: LED 0 stays without green, which the
                # retained nonempty check also catches and repaints.
                other = Display(tier, tag, capacity)
                other.sync(0, True)
                other.fail_material = True
                other.sync(capacity / 2, True)
                self.assertEqual(other.shown, other.pattern(0))
                other.fail_material = False
                writes, switches = other.sync(capacity / 2, True)
                self.assertEqual(writes, self.pattern_writes(other, 3))
                self.assertEqual(switches, [])
                self.assertEqual(other.shown, other.pattern(3))

    def test_failed_switch_writes_recover_on_the_next_sync(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                energy = capacity / 2
                device.fail_switch = True
                writes, switches = device.sync(energy, True)
                self.assertEqual(writes, self.pattern_writes(device, 3))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(device.phase, 0.0)
                device.fail_switch = False
                writes, switches = device.sync(energy, True)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(device.phase, 1.0)
                self.assert_settled(device, energy, True, 3)

                # Same in the other direction: the switch reads 1.0, the failed
                # 0.0 write must be retried until the live phase reads 0.0.
                device.fail_switch = True
                writes, switches = device.sync(energy, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(device.phase, 1.0)
                device.fail_switch = False
                writes, switches = device.sync(energy, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(device.phase, 0.0)
                self.assert_settled(device, energy, False, 3)

    def test_switch_only_state_changes_write_only_the_settled_switch(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                energy = capacity / 2
                writes, switches = device.sync(energy, True)
                self.assertEqual(writes, self.pattern_writes(device, 3))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(device.switch_reads, [])
                self.assert_settled(device, energy, True, 3)

                # On -> off with the charge untouched: only the switch is written.
                writes, switches = device.sync(energy, False)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(device.phase, 0.0)
                self.assert_settled(device, energy, False, 3)

                # Off -> on again.
                writes, switches = device.sync(energy, True)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [("switch", 1.0)])
                self.assertEqual(device.phase, 1.0)
                self.assert_settled(device, energy, True, 3)

    def test_switch_readback_must_be_exactly_settled(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                energy = capacity / 2
                device.sync(energy, True)
                # Mid-transition (animPeriod 0.3), near-target and unknown live
                # phases are not at the intended 1.0, so the write repeats.
                for live in (0.5, 0.999, 0.999999, -1.0, 2.0):
                    device.phase = live
                    writes, switches = device.sync(energy, True)
                    self.assertEqual(writes, [], live)
                    self.assertEqual(switches, [("switch", 1.0)], live)
                    self.assertEqual(device.phase, 1.0, live)
                    self.assert_settled(device, energy, True, 3)

                # Stream-in reset restores initPhase 0.0: the enabled battery
                # rewrites the switch and, because LED 0 lost its green, repaints.
                self.reset_to_config(device)
                writes, switches = device.sync(energy, True)
                self.assertEqual(writes, self.pattern_writes(device, 3))
                self.assertEqual(switches, [("switch", 1.0)])
                self.assert_settled(device, energy, True, 3)

                # Disabled settled: a transitional or unknown readback writes 0.0.
                off = Display(tier, tag, capacity)
                off.sync(energy, False)
                self.assertEqual(off.phase, 0.0)
                for live in (0.5, -1.0, 2.0):
                    off.phase = live
                    writes, switches = off.sync(energy, False)
                    self.assertEqual(writes, [], live)
                    self.assertEqual(switches, [("switch", 0.0)], live)
                    self.assertEqual(off.phase, 0.0, live)
                    self.assert_settled(off, energy, False, 3)
                # Reset restores initPhase 0.0, which is already the intended
                # disabled value: the switch is not written. The config materials
                # reset LED 0 to off, so the nonempty LED pattern still repaints.
                self.reset_to_config(off)
                writes, switches = off.sync(energy, False)
                self.assertEqual(writes, self.pattern_writes(off, 3))
                self.assertEqual(switches, [])
                self.assertEqual(off.phase, 0.0)
                self.assert_settled(off, energy, False, 3)

                # A readback stuck at 0.0 cannot hide an on -> off flip: the
                # cached phase differs, so the write goes out without reading.
                flipped = Display(tier, tag, capacity)
                flipped.sync(energy, True)
                flipped.phase = 0.0
                writes, switches = flipped.sync(energy, False)
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(flipped.switch_reads, [])
                self.assertEqual(flipped.phase, 0.0)
                self.assertEqual(flipped.shown, flipped.pattern(3))

    def test_separate_instances_keep_their_own_state(self):
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                a = Display(tier, tag, capacity)
                b = Display(tier, tag, capacity)
                a.sync(0, True)
                self.assertEqual(b.m_LastLitCount, -1)
                self.assertEqual(b.m_LastSwitchPhase, -1.0)
                self.assertEqual(b.shown, b.pattern(0))
                self.assertEqual(b.phase, 0.0)

                writes, switches = b.sync(capacity, False)
                self.assertEqual(writes, self.pattern_writes(b, 7))
                self.assertEqual(switches, [("switch", 0.0)])
                self.assertEqual(a.shown, a.pattern(0))
                self.assertEqual(a.phase, 1.0)
                self.assertEqual(a.m_LastLitCount, 0)
                self.assertEqual(a.m_LastSwitchPhase, 1.0)
                self.assertEqual(b.m_LastLitCount, 7)
                self.assertEqual(b.m_LastSwitchPhase, 0.0)

                # a is still settled in its own empty/on state.
                self.assert_settled(a, 0, True, 0)
                self.assert_settled(b, capacity, False, 7)

    def test_client_caches_are_instance_fields_not_static(self):
        for name in ("m_LastLitCount", "m_LastSwitchPhase"):
            self.assertRegex(SOURCE, r"protected\s+(int|float)\s+" + name + r"\s*=")
        self.assertIsNone(re.search(r"\bstatic\b[^\n;]*\bm_Last(LitCount|SwitchPhase)\b",
                                    SOURCE))

    def test_nonempty_keeps_the_102_led0_check_unchanged(self):
        # #167 leaves the nonempty behaviour verified in #102 untouched: same
        # count plus green on LED 0 skips, even if a later selection was reset.
        # Only the empty battery (no green to look for) got the stricter
        # all-off readback.
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                device = Display(tier, tag, capacity)
                device.sync(capacity / 2, True)
                self.assertEqual(device.shown, device.pattern(3))
                device.shown[1] = device.off
                writes, switches = device.sync(capacity / 2, True)
                self.assertEqual(writes, [])
                self.assertEqual(switches, [])
                self.assertEqual(device.shown[1], device.off)
                self.assertEqual(device.material_reads, [0])
                self.assertEqual(device.switch_reads, ["switch"])

    def test_independent_synthetic_baseline_comparison(self):
        rng = random.Random(167)
        for tier, tag, capacity in TIERS:
            with self.subTest(tier=tier):
                display = Display(tier, tag, capacity)
                baseline = Baseline(tier, tag, capacity)
                energies = [0, 0.1, 0.2, capacity / 100, capacity / 7,
                            capacity / 3, capacity / 2, capacity * 0.99,
                            capacity, capacity + 1]
                energy = 0.0
                enabled = False
                optimized_requests = 0
                baseline_requests = 0
                actions = ["sync", "sync", "energy", "energy", "toggle", "toggle",
                           "reset", "partial", "partial", "failmat", "failphase",
                           "transition", "unknown"]
                for step in range(400):
                    action = rng.choice(actions)
                    if action == "energy":
                        energy = rng.choice(energies)
                    elif action == "toggle":
                        enabled = not enabled
                    elif action == "reset":
                        display.shown = [display.off] * display.led_count
                        display.phase = 0.0
                        baseline.shown = [baseline.off] * baseline.led_count
                        baseline.phase = 0.0
                    elif action == "partial":
                        lit = expected_lit(energy, capacity)
                        if lit == 0:
                            # Any selection other than LED 0 can be left green or
                            # unknown on an empty battery.
                            index = rng.randrange(1, display.led_count)
                            bad = rng.choice([display.green, "",
                                              "LFPowerGrid\\data\\other.rvmat",
                                              "\\" + display.off])
                        else:
                            # Nonempty keeps the #102 LED 0 check, so only LED 0
                            # is covered by the differential comparison here.
                            index = 0
                            bad = display.off
                        display.shown[index] = bad
                        baseline.shown[index] = bad
                    elif action == "failmat":
                        # Material write faults only while LED 0 is not green;
                        # the retained nonempty LED 0 check is not a recovery
                        # promise for a failed write behind a still-green LED 0.
                        fail = baseline.shown[0] != baseline.green
                        display.fail_material = fail
                        baseline.fail_material = fail
                    elif action == "failphase":
                        fail = rng.choice([True, False])
                        display.fail_switch = fail
                        baseline.fail_switch = fail
                    elif action == "transition":
                        live = rng.choice([0.5, 0.25, 0.75, 0.999999])
                        display.phase = live
                        baseline.phase = live
                    elif action == "unknown":
                        live = rng.choice([-1.0, 2.0])
                        display.phase = live
                        baseline.phase = live
                    self.assertEqual(display.shown, baseline.shown, (step, action))
                    self.assertEqual(display.phase, baseline.phase, (step, action))
                    writes, switches = display.sync(energy, enabled)
                    baseline_requests += baseline.sync(energy, enabled)
                    optimized_requests += len(writes) + len(switches)
                    self.assertEqual(display.shown, baseline.shown, (step, action))
                    self.assertEqual(display.phase, baseline.phase, (step, action))
                # The comparison proves equal appearance; this proves the
                # optimised path actually skipped requests the baseline made.
                self.assertLess(optimized_requests, baseline_requests)


if __name__ == "__main__":
    unittest.main()
