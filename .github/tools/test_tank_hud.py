"""Exercise the actual TankHUD tick/proximity statements, not DayZ or its UI."""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, Mock

from enforce_scalar_slice import load


SOURCE = (Path(__file__).resolve().parents[2] /
          "scripts/5_Mission/LFPG_TankHUD.c").read_text(encoding="utf-8")


class Position(tuple):
    def __sub__(self, other):
        return tuple(a - b for a, b in zip(self, other))


class TankHUDTest(unittest.TestCase):
    def setUp(self):
        # Bind Enforce members and types to local stubs. Keep the actual guards,
        # cache writes, loop, ray checks and SyncVar reads in the production slice.
        src = re.sub(r"\bm_", "hud.m_", SOURCE)
        src = re.sub(r"\b(?:vector|LFPG_WaterPump_T2|PlayerBase) (?=\w+ =)", "", src)
        src = src.replace("int i;", "i = 0;")
        self.player = Mock()
        self.player.GetPosition.return_value = Position((0, 0, 0))
        self.game = Mock()
        self.game.GetPlayer.return_value = self.player
        self.ray = Mock()
        self.bar = Mock()
        self.objects = MagicMock()  # non-null even when the query returns no T2
        self.objects.Count.return_value = 1
        hud = SimpleNamespace(m_Root=True, m_LastNearPumpCheckMs=-1,
                              m_LastNearPumpPlayer=None, m_NearT2Pump=False,
                              m_NearbyObjects=self.objects, m_NearbyCargo=Mock())
        cast = SimpleNamespace(Cast=lambda obj: obj)
        stubs = dict(hud=hud, g_Game=self.game, PlayerBase=cast, LFPG_WaterPump_T2=cast,
                     LFPG_ActionRaycast=self.ray, UpdateBar=self.bar, Show=Mock(), Hide=Mock(),
                     LFPG_INTERACT_DIST_M=5.0, range=range)
        for name in ("NEAR_PUMP_CHECK_MS", "NEGATIVE_PUMP_CHECK_MS"):
            stubs[name] = float(re.search(r"\b" + name + r"\s*=\s*([\d.]+);", src)[1])
        stubs["CanQueryTank"] = load(src[src.index("protected bool CanQueryTank"):],
                                     "CanQueryTank", ["player"], stubs)
        self.hide, self.show = stubs["Hide"], stubs["Show"]
        self.tick = load(src, "Tick", [], stubs)

    def at(self, ms):
        self.game.GetTime.return_value = ms
        self.tick()

    def test_idle_then_new_pump(self):
        self.objects.Count.return_value = 0
        for ms in range(0, 1000, 10):
            self.at(ms)
        self.game.GetObjectsAtPosition3D.assert_called_once()
        self.ray.GetCursorTargetDevice.assert_not_called()
        self.assertEqual(self.player.GetPosition.call_count, 76)
        self.objects.Count.return_value = 1
        self.at(1000)
        self.show.assert_called_once()

    def test_near_pump_still_checks_cursor_and_power_every_frame(self):
        for ms in range(0, 1000, 10):
            self.at(ms)
        self.assertEqual(self.game.GetObjectsAtPosition3D.call_count, 4)
        self.assertEqual(self.ray.GetCursorTargetDevice.call_count, 100)
        self.assertEqual(self.player.GetPosition.call_count, 4)
        cursor = self.ray.GetCursorTargetDevice
        pump = cursor.return_value
        cursor.return_value = None
        self.at(1001)
        self.hide.assert_called_once()
        cursor.return_value = pump
        for ms, powered in ((1002, True), (1003, False)):
            pump.LFPG_GetPoweredNet.return_value = powered
            self.at(ms)
            self.assertIs(self.bar.call_args.args[2], powered)
        self.assertEqual(self.show.call_count, 102)

    def test_movement_player_swap_and_clock_rewind(self):
        self.objects.Count.return_value = 0
        self.at(0)
        self.objects.Count.return_value = 1
        self.player.GetPosition.return_value = Position((0, 1, 0))
        self.at(249)
        self.game.GetObjectsAtPosition3D.assert_called_once()
        self.at(250)
        self.show.assert_called_once()
        self.game.GetPlayer.return_value = None
        self.at(251)
        self.game.GetPlayer.return_value = Mock()
        self.objects.Count.return_value = 0
        self.at(252)
        self.assertEqual(self.game.GetObjectsAtPosition3D.call_count, 3)
        self.assertEqual(self.hide.call_count, 4)
        self.objects.Count.return_value = 1
        self.at(1)
        self.assertEqual(self.show.call_count, 2)


if __name__ == "__main__":
    unittest.main()
