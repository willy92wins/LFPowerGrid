"""Battery settlement window from the actual scalar slice, not the DayZ VM.

LFPG_TickBatteriesInternal is cut from the manager and run with stub batteries
and a stub graph. The scheduler below only decides which slice is visited on
each 100 ms step, with the constants read from the source. Flows are constants
of the scenario: the graph's propagation is not part of this test.
"""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import method, scalar_function

ROOT = Path(__file__).resolve().parents[2]
MANAGER = ROOT / "scripts/5_Mission/LFPG_NetworkManagerImpl.c"
DEFINES = ROOT / "scripts/3_Game/LFPG_Defines.c"
TICK_MS = 100


class Array(list):
    def Count(self):
        return len(self)

    def Insert(self, value):
        self.append(value)

    def Clear(self):
        list.clear(self)


class FieldMap(dict):
    def Get(self, key):
        return self.get(key)

    def Contains(self, key):
        return key in self

    def Set(self, key, value):
        self[key] = value

    def Clear(self):
        dict.clear(self)


class Battery:
    def __init__(self, device_id, energy, maximum=2000.0, max_rate=50.0, efficiency=0.9):
        self.device_id = device_id
        self.energy = energy
        self.maximum = maximum
        self.max_rate = max_rate
        self.efficiency = efficiency
        self.self_discharge = 0.0
        self.discharge_enabled = True
        self.output_enabled = True
        self.charge_rate = 0.0

    def GetMaxHealth(self, zone, part):
        return 100.0

    def GetHealth(self, zone, part):
        return 100.0

    def LFPG_GetStoredEnergy(self):
        return self.energy

    def LFPG_GetMaxStoredEnergy(self):
        return self.maximum

    def LFPG_GetMaxChargeRate(self):
        return self.max_rate

    def LFPG_GetMaxDischargeRate(self):
        return self.max_rate

    def LFPG_GetEfficiency(self):
        return self.efficiency

    def LFPG_GetSelfDischargeRate(self):
        return self.self_discharge

    def LFPG_IsDischargeEnabled(self):
        return self.discharge_enabled

    def LFPG_IsOutputEnabled(self):
        return self.output_enabled

    def LFPG_SetStoredEnergy(self, value):
        self.energy = value

    def LFPG_SetDischargeEnabled(self, value):
        self.discharge_enabled = value

    def LFPG_SetChargeRateCurrent(self, value):
        self.charge_rate = value


class Graph:
    def __init__(self):
        self.nodes = {}
        self.outgoing = {}
        self.dirty = []

    def GetNode(self, device_id):
        return self.nodes.get(device_id)

    def SumOutgoingAllocations(self, device_id):
        return self.outgoing.get(device_id, 0.0)

    def MarkNodeDirty(self, device_id, mask):
        self.dirty.append(device_id)


def _constant(name, text, default=None):
    match = re.search(r"\b" + name + r"\s*=\s*(-?[\d.]+)\s*;", text)
    return float(match[1]) if match else default


class World:
    def __init__(self, source):
        self.source = source
        self.clock = {"now": 0}
        self.batteries = Array()
        self.settled_ms = Array()
        self.graph = Graph()
        self.slices = int(_constant("LFPG_BATTERY_SLICES", source))
        self.spread = 0
        defines = DEFINES.read_text(encoding="utf-8")
        stubs = {
            "m_RegisteredBatteries": self.batteries,
            "m_RegisteredBatteryMs": self.settled_ms,
            "m_BatterySliceIndices": Array(),
            "m_BatterySettleMs": FieldMap(),
            "m_Graph": self.graph,
            "g_Game": SimpleNamespace(GetTime=lambda: self.clock["now"]),
            "LFPG_DeviceAPI": SimpleNamespace(GetDeviceId=lambda bat: bat.device_id),
            "LFPG_BatteryBase": SimpleNamespace(
                Cast=lambda ent: ent if isinstance(ent, Battery) else None),
            "LFPG_BatteryAdapter": SimpleNamespace(Cast=lambda ent: None),
            "LFPG_ZeroEmptyBatteryContribution": lambda device_id, ent: False,
            "LFPG_PROPAGATION_EPSILON": _constant("LFPG_PROPAGATION_EPSILON", defines),
            "LFPG_BATTERY_SLICES": self.slices,
            "LFPG_BATTERY_PERIOD_SEC": _constant("LFPG_BATTERY_PERIOD_SEC", source),
            "LFPG_BATTERY_DISCHARGE_OFF_PCT": _constant(
                "LFPG_BATTERY_DISCHARGE_OFF_PCT", defines),
            "LFPG_BATTERY_DISCHARGE_ON_PCT": _constant(
                "LFPG_BATTERY_DISCHARGE_ON_PCT", defines),
            "LFPG_DIRTY_INPUT": 1,
            "LFPG_LOG_LEVEL": 0,
            "LFPG_Util": SimpleNamespace(Debug=lambda msg: None),
            "range": range,
        }
        self.settle = self._load(source, stubs)

    def _load(self, source, stubs):
        # The slice runner has no strings and no typed locals beyond its short list.
        body = method(source, "LFPG_TickBatteriesInternal")
        body = re.sub(r"\bstring (\w+)", r"\1", body)
        body = re.sub(r"\b(LFPG_BatteryBase|LFPG_BatteryAdapter) (\w+)", r"\2", body)
        body = re.sub(r"\b(int|float|bool) (\w+);", r"\2 = 0;", body)
        environment = {"__builtins__": {}, **stubs}
        exec(compile(scalar_function(body, ["slice"]),
                     "<source-slice:LFPG_TickBatteriesInternal>", "exec"), environment)
        return environment["run"]

    def add(self, battery, component, registered_ms, energy):
        battery.energy = energy
        self.batteries.Insert(battery)
        self.settled_ms.Insert(registered_ms)
        self.graph.nodes[battery.device_id] = SimpleNamespace(
            m_ComponentId=component, m_InputPower=0.0, m_Consumption=0.0,
            m_VirtualGeneration=0.0, m_SoftDemand=0.0)

    def node(self, battery):
        return self.graph.nodes[battery.device_id]

    def flow(self, source, target, watts):
        self.node(source).m_InputPower = 0.0
        self.graph.outgoing[source.device_id] = watts * (1.0 if target else 0.0)
        if target is not None:
            self.node(target).m_InputPower = watts

    def run(self, until_ms):
        # LFPG_TickSpreadDevices: every 100 ms one slice, ten of them round robin.
        while self.clock["now"] < until_ms:
            self.clock["now"] = self.clock["now"] + TICK_MS
            self.spread = self.spread + 1
            if self.spread >= 100:
                self.spread = 0
            if self.spread % 5 == 0:
                self.settle((self.spread // 5) % self.slices)


class BatterySettlement(unittest.TestCase):
    def source(self):
        return MANAGER.read_text(encoding="utf-8")

    def joined_networks(self, order):
        world = World(self.source())
        a = Battery("A", 0.0)
        b = Battery("B", 0.0)
        # Red A: componente 2 (slice 2). Red B: componente 7 (slice 7), 2,5 s
        # despues en el reparto. BatA se liquida en t=1000 y t=6000; BatB en
        # t=3500; el cable BatA -> BatB se une en t=6000 y la red unida hereda el
        # componente 7, que liquida en t=8500.
        for battery, component in [(a, 2), (b, 7)] if order == "AB" else [(b, 7), (a, 2)]:
            world.add(battery, component, 0, 0.0)
        world.run(6000)
        a.energy = 1125.0
        b.energy = 0.0
        before = a.energy + b.energy
        # Union de las dos redes: las dos baterias pasan al componente 7.
        world.node(a).m_ComponentId = 7
        world.flow(a, b, 50.0)
        world.run(8500)
        return world, a, b, before

    def test_joined_networks_settle_over_one_interval(self):
        for order in ("AB", "BA"):
            with self.subTest(registry_order=order):
                world, a, b, before = self.joined_networks(order)
                # La energia total no sube: las dos pagan y cobran el mismo tramo.
                self.assertLessEqual(a.energy + b.energy, before + 1e-9)
                # BatA liquida desde t=6000 y BatB no puede hacerlo desde t=3500:
                # los dos usan el intervalo comun de 2,5 s.
                self.assertAlmostEqual(a.energy, 1125.0 - 50.0 * 2.5)
                self.assertAlmostEqual(b.energy, 50.0 * 0.9 * 2.5)
                self.assertEqual(world.settled_ms[world.batteries.index(a)], 8500)
                self.assertEqual(world.settled_ms[world.batteries.index(b)], 8500)

    def test_fresh_battery_joining_a_network_does_not_gain_energy(self):
        world = World(self.source())
        x = Battery("X", 0.0)
        y = Battery("Y", 0.0)
        world.add(x, 5, 0, 0.0)
        world.run(7400)
        x.energy = 0.0
        y.energy = 1000.0
        world.batteries.Insert(y)
        world.settled_ms.Insert(7400)
        world.graph.nodes["Y"] = SimpleNamespace(
            m_ComponentId=5, m_InputPower=0.0, m_Consumption=0.0,
            m_VirtualGeneration=0.0, m_SoftDemand=0.0)
        before = x.energy + y.energy
        world.flow(y, x, 50.0)
        world.run(7500)
        self.assertLessEqual(x.energy + y.energy, before + 1e-9)
        self.assertAlmostEqual(x.energy, 50.0 * 0.9 * 0.1)
        self.assertAlmostEqual(y.energy, 1000.0 - 50.0 * 0.1)
        world.run(12500)
        self.assertLessEqual(x.energy + y.energy, before + 1e-9)
        self.assertAlmostEqual(x.energy, 50.0 * 0.9 * (0.1 + 5.0))
        self.assertAlmostEqual(y.energy, 1000.0 - 50.0 * (0.1 + 5.0))

    def test_steady_network_keeps_its_five_second_interval(self):
        world = World(self.source())
        a = Battery("A", 0.0)
        b = Battery("B", 0.0)
        world.add(a, 3, 0, 1500.0)
        world.add(b, 3, 0, 0.0)
        world.flow(a, b, 50.0)
        world.run(1500)
        self.assertAlmostEqual(a.energy, 1500.0 - 50.0 * 1.5)
        self.assertAlmostEqual(b.energy, 50.0 * 0.9 * 1.5)
        world.run(6500)
        self.assertAlmostEqual(a.energy, 1500.0 - 50.0 * 6.5)
        self.assertAlmostEqual(b.energy, 50.0 * 0.9 * 6.5)
        world.run(16500)
        self.assertAlmostEqual(a.energy, 1500.0 - 50.0 * 16.5)
        self.assertAlmostEqual(b.energy, 50.0 * 0.9 * 16.5)

    def test_network_split_between_two_parts_does_not_gain_energy(self):
        world = World(self.source())
        a = Battery("A", 0.0)
        b = Battery("B", 0.0)
        world.add(a, 4, 0, 500.0)
        world.add(b, 4, 0, 0.0)
        world.run(4000)
        before = a.energy + b.energy
        # Se corta el cable: cada parte se queda con su componente y su slice.
        world.node(a).m_ComponentId = 4
        world.node(b).m_ComponentId = 8
        world.graph.outgoing.pop(a.device_id, None)
        world.node(a).m_InputPower = 0.0
        world.node(b).m_InputPower = 0.0
        world.run(20000)
        self.assertLessEqual(a.energy + b.energy, before + 1e-9)


if __name__ == "__main__":
    unittest.main()
