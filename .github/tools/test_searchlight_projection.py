"""Replay the client tier-selection slice with stub projections, not the DayZ VM."""
import itertools
import re
from pathlib import Path
import unittest

from enforce_scalar_slice import method, scalar_function


ROOT = Path(__file__).resolve().parents[2]
TICK = method((ROOT / "scripts/4_World/LFPG_SearchlightLight.c").read_text(
    encoding="utf-8-sig"), "Tick")


def selection():
    # Keep both loops through ApplyTier. Replace engine math with fixture
    # distances and remove only the following log-formatting statements.
    apply = "core.LFPG_ApplyTier(shadowActive, fullRigActive);"
    src = TICK[:TICK.index(apply) + len(apply)]
    src += " calls.append(core); } return (s_ShadowCore, visibleCount);"
    src = src.replace("Ensure();", "").replace("PlayerBase player = PlayerBase.Cast(g_Game.GetPlayer());", "")
    src = src.replace("int screenW = 0;", "").replace("int screenH = 0;", "")
    src = src.replace("GetScreenSize(screenW, screenH);", "calls.append('size');")
    src = src.replace("g_Game.GetCurrentCameraPosition()", "calls.append('camera')")
    src = src.replace("g_Game.GetScreenPos(ownerPos)", "project(ownerPos, calls)")
    src = src.replace("vector.DistanceSq(camPos, ", "square(")
    src = src.replace("LFPG_SearchlightBeamCore ", "").replace("vector ", "")
    src = src.replace("int i;", "").replace("return;", "return (s_ShadowCore, 0);")
    # The scalar runner needs braces for single-statement else branches.
    src = re.sub(r"\belse\s+((?:chosen|fullRigActive)\s*=[^;]+;)", r"else { \1 }", src)
    env = {"__builtins__": {}, "range": range, "square": lambda p: p[0] ** 2,
           "project": lambda p, calls: calls.append("project") or p[1],
           "LFPG_SEARCHLIGHT_SHADOW_MAX_M": 60, "LFPG_SEARCHLIGHT_FULL_M": 120,
           "LFPG_SEARCHLIGHT_TIER_HYSTERESIS_M": 3}
    args = ["s_Cores", "s_ShadowCore", "LFPG_PERFDIAG_ENABLED", "calls", "player", "screenW", "screenH"]
    exec(compile(scalar_function(src, args), "<searchlight-tick>", "exec"), env)
    return env["run"]


class Cores(list):
    Count = list.__len__


class Core:
    def __init__(self, distance, screen=(40, 30, 1), full=True, owned=True):
        self.pos, self.full, self.owned = (distance, screen), full, owned
        self.applied = []

    def LFPG_GetOwner(self):
        return self if self.owned else None

    def GetPosition(self):
        return self.pos

    def LFPG_IsFullRigActive(self):
        return self.full

    def LFPG_ApplyTier(self, shadow, full):
        self.applied.append((shadow, full))


class ProjectionTests(unittest.TestCase):
    tick = staticmethod(selection())

    def test_idle_without_diagnostics(self):
        calls = []
        self.assertEqual(self.tick(Cores(), Core(35), False, calls, True, 80, 60), (None, 0))
        self.assertEqual(calls, [])
        self.tick(Cores(), None, True, calls, True, 80, 60)
        self.assertEqual(calls, ["camera", "size"])

    def test_missing_player_does_not_change_selection(self):
        previous, calls = Core(57), []
        self.assertIs(self.tick(Cores([previous]), previous, False, calls, False, 80, 60)[0], previous)
        self.assertFalse(calls or previous.applied)

    def test_selection_order_boundaries_and_full_rig(self):
        # The previous tick projected every valid owner. Compare its
        # diagnostic path with normal rendering; a tie keeps the first core.
        for dist, full, width, pos in itertools.product(
                (56.99, 57, 57.01, 63, 63.01, 117, 117.01, 123, 123.01),
                (False, True), (0, 80), ((0, 60, 1), (12, 10, -1), (81, 5, 1))):
            moving = Core(dist, pos, full)
            tie1, tie2 = Core(57), Core(57)
            for order in itertools.permutations((moving, tie1, tie2)):
                cores = Cores([None, *order, Core(5, owned=False)])
                for previous in (None, moving, tie2):
                    ref_calls, calls = [], []
                    ref, visible = self.tick(cores, previous, True, ref_calls, True, width, 60)
                    chosen, _ = self.tick(cores, previous, False, calls, True, width, 60)
                    self.assertIs(chosen, ref)
                    self.assertEqual(tuple(calls[-3:]), order)
                    self.assertEqual(tuple(ref_calls[-3:]), order)
                    self.assertEqual(visible, (2 + int(pos[2] > 0 and pos[0] <= width)) if width else 0)
                    self.assertEqual(ref_calls.count("project"), 3)
                    limit = 63 if previous is moving else 57
                    self.assertEqual(calls.count("project"), 2 + int(dist <= limit))
                    for light in order:
                        full_limit = 123 if light.full else 117
                        expected = (light is ref, light.pos[0] <= full_limit)
                        self.assertEqual(light.applied[-2:], [expected, expected])
                    self.assertFalse(cores[-1].applied)

    def test_distant_cores_still_drop_their_full_rig(self):
        cores, calls = Cores(Core(200) for _ in range(64)), []
        self.assertEqual(self.tick(cores, cores[0], False, calls, True, 80, 60), (None, 0))
        self.assertEqual(calls.count("project"), 0)
        self.assertTrue(all(c.applied == [(False, False)] for c in cores))
