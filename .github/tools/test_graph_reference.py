"""Independent graph oracle: positives, negatives, and fixture hand-calcs."""
from pathlib import Path
import json
import sys
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from graph_reference import Oracle, load_graph
import graph_reference.oracle as oracle_mod
from graph_reference.model import Edge, Graph, Node

FIX = HERE / "graph_reference" / "fixtures"


def _fixture(name):
    return load_graph(FIX / name)


def _h2_graph():
    g = Graph()
    for n in [
        Node("src", "SOURCE", available=30),
        Node("bat", "PASSTHROUGH", pass_limit=100, soft_demand=20, soft_fraction=1.0),
        Node("l1", "CONSUMER", hard_demand=10),
        Node("l2", "CONSUMER", hard_demand=25),
    ]:
        g.nodes[n.id] = n
    for e in [Edge("a", "src", "bat"), Edge("b", "bat", "l1"), Edge("c", "src", "l2")]:
        g.edges[e.id] = e
    return g


class CombinerG01(unittest.TestCase):
    def setUp(self):
        self.g = _fixture("combiner_20_50_hard50.json")
        self.o = Oracle()

    def test_equal_split_overload_is_violation(self):
        # Today's solver: source 20 overloads on equal 25, assigns 0;
        # source 50 assigns 25; consumer gets 25 although 20+30 is feasible.
        report = self.o.verify(
            self.g, {"e_s20": 0.0, "e_s50": 25.0, "e_out": 25.0}
        )
        rules = [v.rule for v in report.violations]
        self.assertFalse(report.ok)
        self.assertIn("hard_unmet", rules)
        self.assertIn("partial_allocation", rules)
        self.assertIn("feasible_but_underfed", rules)

    def test_accepts_20_plus_30(self):
        report = self.o.verify(
            self.g, {"e_s20": 20.0, "e_s50": 30.0, "e_out": 50.0}
        )
        self.assertTrue(report.ok, [v.detail for v in report.violations])

    def test_non_conservation_is_violation(self):
        report = self.o.verify(
            self.g, {"e_s20": 20.0, "e_s50": 30.0, "e_out": 80.0}
        )
        self.assertFalse(report.ok)
        self.assertIn("conservation", [v.rule for v in report.violations])

    def test_source_limit_exceeded_is_violation(self):
        report = self.o.verify(
            self.g, {"e_s20": 40.0, "e_s50": 10.0, "e_out": 50.0}
        )
        self.assertFalse(report.ok)
        self.assertIn("source_limit", [v.rule for v in report.violations])
        self.assertEqual(
            [v.where for v in report.violations if v.rule == "source_limit"],
            ["s20"],
        )


class H1ReachableDemand(unittest.TestCase):
    def test_closed_gate_correct_assignment_is_ok(self):
        # Reproductor H1: serving reachable hard + soft, ignoring blocked.
        g = _fixture("gates_hard_soft.json")
        report = Oracle().verify(
            g, {"e_open": 10.0, "e_hard": 10.0, "e_bat_in": 20.0}
        )
        rules = [v.rule for v in report.violations]
        self.assertTrue(report.ok, [(v.rule, v.where, v.detail) for v in report.violations])
        self.assertNotIn("hard_unmet", rules)
        self.assertNotIn("hard_priority", rules)


class H2SoftAbsorption(unittest.TestCase):
    def test_passthrough_battery_does_not_absorb_when_in_equals_out(self):
        # Reproductor H2: bat in 10 out 10; l2 underfed 20/25. No hard_priority.
        report = Oracle().verify(_h2_graph(), {"a": 10.0, "b": 10.0, "c": 20.0})
        rules = [v.rule for v in report.violations]
        self.assertFalse(report.ok)
        self.assertNotIn("hard_priority", rules)
        self.assertIn("hard_unmet", rules)
        self.assertIn("partial_allocation", rules)
        self.assertEqual(
            [v.where for v in report.violations if v.rule == "partial_allocation"],
            ["l2"],
        )


class H3TwoSidedConservation(unittest.TestCase):
    def test_combiner_waste_is_conservation(self):
        g = _fixture("combiner_20_50_hard50.json")
        report = Oracle().verify(g, {"e_s20": 20.0, "e_s50": 50.0, "e_out": 50.0})
        self.assertFalse(report.ok)
        self.assertIn("conservation", [v.rule for v in report.violations])
        self.assertEqual(
            [v.where for v in report.violations if v.rule == "conservation"],
            ["comb"],
        )

    def test_consumer_over_allocation(self):
        g = _fixture("combiner_20_50_hard50.json")
        report = Oracle().verify(g, {"e_s20": 20.0, "e_s50": 50.0, "e_out": 70.0})
        self.assertFalse(report.ok)
        self.assertIn("over_allocation", [v.rule for v in report.violations])
        self.assertEqual(
            [v.where for v in report.violations if v.rule == "over_allocation"],
            ["load"],
        )


class H4BinaryConsumers(unittest.TestCase):
    def test_heterogeneous_integer_measure_is_zero(self):
        g = _fixture("heterogeneous_deficit.json")
        o = Oracle()
        self.assertAlmostEqual(o.max_hard_servable(g), 0.0, places=6)
        self.assertAlmostEqual(o.max_hard_flow_bound(g), 25.0, places=6)
        self.assertFalse(o.hard_feasible(g))

    def test_partial_allocation_negative(self):
        g = _fixture("heterogeneous_deficit.json")
        report = Oracle().verify(
            g, {"e_s10": 10.0, "e_s15": 15.0, "e_out": 25.0}
        )
        self.assertFalse(report.ok)
        self.assertIn("partial_allocation", [v.rule for v in report.violations])
        self.assertIn("hard_unmet", [v.rule for v in report.violations])

    def test_full_feed_is_not_partial(self):
        g = _fixture("combiner_20_50_hard50.json")
        report = Oracle().verify(
            g, {"e_s20": 20.0, "e_s50": 30.0, "e_out": 50.0}
        )
        self.assertTrue(report.ok, [v.detail for v in report.violations])
        self.assertNotIn("partial_allocation", [v.rule for v in report.violations])


class H5ForcedSharedSource(unittest.TestCase):
    def test_unique_feasible_assignment(self):
        g = _fixture("shared_source_forced_split.json")
        report = Oracle().verify(
            g,
            {
                "e_s50_split": 50.0,
                "e_split_comb": 30.0,
                "e_split_l2": 20.0,
                "e_s20_comb": 20.0,
                "e_comb_l1": 50.0,
            },
        )
        self.assertTrue(report.ok, [(v.rule, v.detail) for v in report.violations])
        self.assertAlmostEqual(Oracle().max_hard_servable(g), 70.0, places=6)

    def test_equal_split_at_comb_leaves_l1_unfed(self):
        g = _fixture("shared_source_forced_split.json")
        report = Oracle().verify(
            g,
            {
                "e_s50_split": 45.0,
                "e_split_comb": 25.0,
                "e_split_l2": 20.0,
                "e_s20_comb": 0.0,
                "e_comb_l1": 25.0,
            },
        )
        rules = [v.rule for v in report.violations]
        self.assertFalse(report.ok)
        self.assertIn("hard_unmet", rules)
        self.assertIn("partial_allocation", rules)
        self.assertIn("feasible_but_underfed", rules)
        self.assertIn("l1", [v.where for v in report.violations if v.rule == "hard_unmet"])


def _fast_star_graph(demands, available):
    g = Graph()
    g.nodes["src"] = Node("src", "SOURCE", available=available)
    for index, demand in enumerate(demands):
        nid = "c%d" % index
        g.nodes[nid] = Node(nid, "CONSUMER", hard_demand=demand)
        eid = "e%d" % index
        g.edges[eid] = Edge(eid, "src", nid, capacity=available)
    return g


def _exhaustive_max_hard_servable(oracle, graph):
    from itertools import combinations

    consumers = oracle.reachable_consumers(graph)
    if len(consumers) > oracle_mod.MAX_BINARY_CONSUMERS:
        raise ValueError(
            "max_hard_servable exhaustive search capped at %s reachable consumers, got %s"
            % (oracle_mod.MAX_BINARY_CONSUMERS, len(consumers))
        )
    self_need = oracle._reachable_self_need(graph)
    best = 0.0
    n = len(consumers)
    reach = oracle_mod.reachable_ids(graph) if type(graph) is Graph and n > 1 else None
    for k in range(0, n + 1):
        for combo in combinations(consumers, k):
            ids = set()
            consumer_need = 0.0
            for c in combo:
                ids.add(c.id)
                consumer_need = consumer_need + c.hard_demand
            flow = oracle_mod._build_hard_residual(graph, ids, reach).max_flow(
                oracle_mod.SUPER_SRC, oracle_mod.SUPER_SNK
            )
            if flow + oracle_mod.EPS >= consumer_need + self_need and consumer_need > best:
                best = consumer_need
    return best


class MaxHardServableFastPath(unittest.TestCase):
    def test_dominated_subsets_reduce_flow_work(self):
        g = _fast_star_graph([10, 10, 10, 10], 100)
        oracle = Oracle()
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            self.assertAlmostEqual(oracle.max_hard_servable(g), 40.0, places=6)
            self.assertEqual(build.call_count, 5)
            self.assertLess(build.call_count, 2 ** 4)

    def test_k0_is_always_evaluated(self):
        g = _fast_star_graph([0], 10)
        oracle = Oracle()
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            self.assertEqual(oracle.max_hard_servable(g), 0.0)
            self.assertEqual(build.call_count, 1)

    def test_parity_equal_and_heterogeneous_demand(self):
        oracle = Oracle()
        for demands, available in [
            ([10, 10, 10, 10], 100),
            ([10, 25, 15], 30),
            ([12, 12, 12], 24),
            ([7, 3, 11, 13], 25),
        ]:
            with self.subTest(demands=demands, available=available):
                g = _fast_star_graph(demands, available)
                self.assertAlmostEqual(
                    oracle.max_hard_servable(g),
                    _exhaustive_max_hard_servable(oracle, g),
                    places=6,
                )

    def test_tie_keeps_first_feasible_best(self):
        oracle = Oracle()
        g = _fast_star_graph([10, 10], 10)
        self.assertAlmostEqual(oracle.max_hard_servable(g), 10.0, places=6)
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

    def test_low_capacity_evaluates_all_contenders(self):
        oracle = Oracle()
        g = _fast_star_graph([10, 10, 10], 5)
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            self.assertEqual(oracle.max_hard_servable(g), 0.0)
            self.assertEqual(build.call_count, 2 ** 3)
        self.assertEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
        )

    def test_repeated_calls_and_mutation_are_fresh(self):
        oracle = Oracle()
        g = _fast_star_graph([10, 20], 25)
        self.assertAlmostEqual(oracle.max_hard_servable(g), 20.0, places=6)
        self.assertAlmostEqual(oracle.max_hard_servable(g), 20.0, places=6)
        g.nodes["c0"].hard_demand = 5
        self.assertAlmostEqual(oracle.max_hard_servable(g), 25.0, places=6)
        g.edges["e0"].capacity = 4
        self.assertAlmostEqual(oracle.max_hard_servable(g), 20.0, places=6)
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

    def test_nonfinite_and_unusual_values_match_exhaustive(self):
        oracle = Oracle()
        g = _fast_star_graph([float("nan"), 10], 10)
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

        g = _fast_star_graph([10, 10], 10)
        g.nodes["src"].available = float("inf")
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

        class ScaledFloat(float):
            pass

        g = _fast_star_graph([ScaledFloat(10.0), ScaledFloat(15.0)], 25)
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

        class NodeSubclass(Node):
            pass

        g = _fast_star_graph([10, 10], 10)
        normal = g.nodes["c0"]
        g.nodes["c0"] = NodeSubclass(
            normal.id,
            normal.type,
            hard_demand=normal.hard_demand,
        )
        g.edges["e0"].dst = normal.id
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

    def test_custom_containers_and_graph_hooks_match_exhaustive(self):
        oracle = Oracle()

        class DictSubclass(dict):
            pass

        g = _fast_star_graph([10, 20], 25)
        g.nodes = DictSubclass(g.nodes)
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )

        g = _fast_star_graph([10, 20], 25)
        base_outgoing = g.outgoing
        calls = []

        def outgoing(nid):
            calls.append(nid)
            return base_outgoing(nid)

        g.outgoing = outgoing
        self.assertAlmostEqual(
            oracle.max_hard_servable(g),
            _exhaustive_max_hard_servable(oracle, g),
            places=6,
        )
        self.assertTrue(calls)

    def test_class_and_instance_outgoing_hooks_fall_back(self):
        original = Graph.outgoing
        calls = []

        def hooked(self, nid):
            calls.append(nid)
            return original(self, nid)

        with patch.object(Graph, "outgoing", hooked):
            hooked_result = Oracle().max_hard_servable(
                _fast_star_graph([10, 10], 15)
            )
        independent = _fast_star_graph([10, 10], 15)
        self.assertAlmostEqual(
            hooked_result,
            _exhaustive_max_hard_servable(Oracle(), independent),
            places=6,
        )
        self.assertTrue(calls)

        g = _fast_star_graph([10, 10], 15)
        base_outgoing = g.outgoing
        instance_calls = []

        def outgoing(nid):
            instance_calls.append(nid)
            return base_outgoing(nid)

        g.outgoing = outgoing
        self.assertAlmostEqual(
            Oracle().max_hard_servable(g),
            _exhaustive_max_hard_servable(
                Oracle(), _fast_star_graph([10, 10], 15)
            ),
            places=6,
        )
        self.assertTrue(instance_calls)

    def test_class_outgoing_hook_exception_is_not_skipped(self):
        g = _fast_star_graph([0], 10)
        original = Graph.outgoing
        src_calls = []

        def hooked(self, nid):
            if nid == "src":
                src_calls.append(nid)
                if len(src_calls) >= 4:
                    raise RuntimeError("later reachability")
            return original(self, nid)

        with patch.object(Graph, "outgoing", hooked):
            with self.assertRaises(RuntimeError):
                Oracle().max_hard_servable(g)

    def test_class_hook_keeps_existing_multi_consumer_reach_cache(self):
        g = _fast_star_graph([10, 5], 10)
        original = Graph.outgoing
        source_calls = []

        def hooked(graph, nid):
            if nid == "src":
                source_calls.append(nid)
                if len(source_calls) == 4:
                    raise RuntimeError("unexpected recomputation")
            return original(graph, nid)

        with patch.object(Graph, "outgoing", hooked):
            self.assertEqual(Oracle().max_hard_servable(g), 10.0)
        self.assertEqual(len(source_calls), 3)

    def test_custom_self_need_mutation_is_not_fast_path(self):
        g = Graph()
        g.nodes["src"] = Node("src", "SOURCE", available=10)
        g.nodes["bat"] = Node("bat", "PASSTHROUGH", pass_limit=100)
        g.nodes["c10"] = Node("c10", "CONSUMER", hard_demand=10)
        g.nodes["c5"] = Node("c5", "CONSUMER", hard_demand=5)
        g.edges["e_src"] = Edge("e_src", "src", "bat")
        g.edges["e_10"] = Edge("e_10", "bat", "c10")
        g.edges["e_5"] = Edge("e_5", "bat", "c5")
        bat = g.nodes["bat"]

        class SelfNeed:
            def __radd__(self, other):
                bat.self_consumption = 0.0
                if other in (0, 10):
                    return self
                raise RuntimeError("unexpected self-need add")

            def __le__(self, other):
                return True

        bat.self_consumption = SelfNeed()
        with self.assertRaises(RuntimeError):
            Oracle().max_hard_servable(g)
        self.assertEqual(bat.self_consumption, 0.0)

    def test_edge_capacity_descriptor_is_not_read_by_guard(self):
        g = _fast_star_graph([10, 10], 10)
        accesses = []

        def capacity_getter(edge):
            accesses.append(edge.id)
            if len(accesses) == 1:
                raise RuntimeError("first capacity access")
            return vars(edge)["capacity"]

        with patch.object(Edge, "capacity", property(capacity_getter)):
            with self.assertRaises(RuntimeError):
                Oracle().max_hard_servable(g)
        self.assertEqual(len(accesses), 1)

    def test_quarter_eps_legal_demands_exact_parity(self):
        oracle = Oracle()
        demand = 10.0
        larger = demand + oracle_mod.EPS / 4.0
        g = _fast_star_graph([demand, larger], larger)
        got = oracle.max_hard_servable(g)
        expected = _exhaustive_max_hard_servable(oracle, g)
        self.assertEqual(got, expected)
        self.assertEqual(expected, larger)

    def test_custom_reachable_consumers_iterables_preserve_errors(self):
        class ExplodingOnce:
            def __init__(self, items):
                self.items = items
                self.used = False

            def __len__(self):
                return len(self.items)

            def __iter__(self):
                if not self.used:
                    self.used = True
                    raise RuntimeError("first iteration")
                return iter(self.items)

        stock = Oracle.reachable_consumers

        def exploding_class(self, graph):
            return ExplodingOnce(list(stock(self, graph)))

        g = _fast_star_graph([10], 10)
        with patch.object(Oracle, "reachable_consumers", exploding_class):
            with self.assertRaises(RuntimeError):
                Oracle().max_hard_servable(g)

        g = _fast_star_graph([10], 10)
        oracle = Oracle()
        oracle.reachable_consumers = lambda graph: ExplodingOnce(
            list(stock(oracle, g))
        )
        with self.assertRaises(RuntimeError):
            oracle.max_hard_servable(g)

    def test_node_key_alias_forces_full_search(self):
        oracle = Oracle()
        g = _fast_star_graph([10, 10], 10)
        g.nodes["alias"] = Node("other", "PASSTHROUGH")
        independent = _fast_star_graph([10, 10], 10)
        independent.nodes["alias"] = Node("other", "PASSTHROUGH")
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            got = oracle.max_hard_servable(g)
            self.assertEqual(build.call_count, 4)
        self.assertAlmostEqual(
            got,
            _exhaustive_max_hard_servable(Oracle(), independent),
            places=6,
        )

    def test_numeric_type_identity_and_irrelevant_fields(self):
        equality_calls = []

        class NoCompareMeta(type):
            def __eq__(cls, other):
                if other is int or other is float:
                    equality_calls.append(other)
                    raise AssertionError("type equality used")
                return cls is other

            __hash__ = type.__hash__

        class OddNumber(metaclass=NoCompareMeta):
            pass

        g = _fast_star_graph([OddNumber(), 10], 10)
        with self.assertRaises(TypeError):
            Oracle().max_hard_servable(g)
        self.assertEqual(equality_calls, [])

        g = _fast_star_graph([10, 10], 10)
        g.nodes["src"].soft_demand = OddNumber()
        g.nodes["src"].soft_fraction = OddNumber()
        g.edges["e0"].id = OddNumber()
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            self.assertEqual(Oracle().max_hard_servable(g), 10.0)
            self.assertEqual(build.call_count, 3)
        self.assertEqual(equality_calls, [])

    def test_large_int_overflow_and_empty_graph_work(self):
        g = Graph()
        g.nodes["src"] = Node("src", "SOURCE", available=10 ** 400)
        with self.assertRaises(OverflowError):
            Oracle().max_hard_servable(g)

        g = _fast_star_graph([10 ** 400, 10], 10)
        with self.assertRaises(OverflowError):
            Oracle().max_hard_servable(g)

        g = _fast_star_graph([], 10)
        with patch.object(
            oracle_mod,
            "_build_hard_residual",
            wraps=oracle_mod._build_hard_residual,
        ) as build:
            self.assertEqual(Oracle().max_hard_servable(g), 0.0)
            self.assertEqual(build.call_count, 1)


class FixtureExpectations(unittest.TestCase):
    def test_every_fixture_matches_hand_calc_expected(self):
        oracle = Oracle()
        files = sorted(FIX.glob("*.json"))
        self.assertGreaterEqual(len(files), 7)
        for path in files:
            with self.subTest(fixture=path.name):
                payload = json.loads(path.read_text(encoding="utf-8"))
                expected = payload["expected"]
                self.assertIn("hand_calc", expected)
                self.assertTrue(expected["hand_calc"].strip())
                g = load_graph(payload)
                max_hard = oracle.max_hard_servable(g)
                bound = oracle.max_hard_flow_bound(g)
                feasible = oracle.hard_feasible(g)
                self.assertAlmostEqual(
                    oracle.reachable_hard_demand(g),
                    float(expected["total_hard_demand"]),
                    places=6,
                )
                self.assertAlmostEqual(
                    max_hard, float(expected["max_hard_servable"]), places=6
                )
                self.assertEqual(feasible, bool(expected["hard_feasible"]))
                if "max_hard_flow_bound" in expected:
                    self.assertAlmostEqual(
                        bound, float(expected["max_hard_flow_bound"]), places=6
                    )


class P1HardPriorityIslands(unittest.TestCase):
    def test_disjoint_islands_do_not_raise_hard_priority(self):
        g = Graph()
        for n in [
            Node("srcA", "SOURCE", available=30),
            Node("bat", "PASSTHROUGH", pass_limit=100, soft_demand=20, soft_fraction=1.0),
            Node("srcB", "SOURCE", available=10),
            Node("l", "CONSUMER", hard_demand=25),
        ]:
            g.nodes[n.id] = n
        for e in [Edge("a", "srcA", "bat"), Edge("b", "srcB", "l")]:
            g.edges[e.id] = e
        report = Oracle().verify(g, {"a": 20.0, "b": 0.0})
        rules = [v.rule for v in report.violations]
        self.assertEqual(set(rules), {"hard_unmet"})
        self.assertEqual(
            [v.where for v in report.violations],
            ["l"],
        )

    def test_shared_source_raises_hard_priority_on_battery(self):
        g = Graph()
        for n in [
            Node("src", "SOURCE", available=30),
            Node("bat", "PASSTHROUGH", pass_limit=100, soft_demand=20, soft_fraction=1.0),
            Node("l2", "CONSUMER", hard_demand=25),
        ]:
            g.nodes[n.id] = n
        for e in [Edge("a", "src", "bat"), Edge("b", "src", "l2")]:
            g.edges[e.id] = e
        report = Oracle().verify(g, {"a": 20.0, "b": 0.0})
        rules = [v.rule for v in report.violations]
        self.assertFalse(report.ok)
        self.assertIn("hard_unmet", rules)
        self.assertIn("feasible_but_underfed", rules)
        self.assertIn("hard_priority", rules)
        pri = [v for v in report.violations if v.rule == "hard_priority"]
        self.assertEqual(len(pri), 1)
        self.assertEqual(pri[0].where, "bat")
        self.assertIn("l2", pri[0].detail)
        self.assertIn("src", pri[0].detail)


class ExtraNegatives(unittest.TestCase):
    def test_cut_edge_flow_is_violation(self):
        g = _fixture("cut_edge.json")
        report = Oracle().verify(g, {"e_cut": 40.0})
        self.assertFalse(report.ok)
        self.assertIn("edge_disabled", [v.rule for v in report.violations])

    def test_hard_priority_soft_while_unmet(self):
        g = _fixture("gates_hard_soft.json")
        report = Oracle().verify(
            g,
            {
                "e_closed": 0.0,
                "e_blocked": 0.0,
                "e_open": 0.0,
                "e_hard": 0.0,
                "e_bat_in": 20.0,
            },
        )
        self.assertFalse(report.ok)
        self.assertIn("hard_priority", [v.rule for v in report.violations])
        self.assertEqual(
            [v.where for v in report.violations if v.rule == "hard_priority"],
            ["battery"],
        )
        self.assertIn("hard_unmet", [v.rule for v in report.violations])
        self.assertIn(
            "hard_load",
            [v.where for v in report.violations if v.rule == "hard_unmet"],
        )
        self.assertNotIn(
            "blocked",
            [v.where for v in report.violations if v.rule == "hard_unmet"],
        )

    def test_battery_full_accepts_hard_only(self):
        g = _fixture("battery_full.json")
        report = Oracle().verify(g, {"e_load": 10.0, "e_bat": 0.0})
        self.assertTrue(report.ok, [v.detail for v in report.violations])

    def test_shared_source_starves_one_island(self):
        g = _fixture("shared_source_two_islands.json")
        report = Oracle().verify(g, {"e_a": 40.0, "e_b": 0.0})
        self.assertFalse(report.ok)
        self.assertIn("hard_unmet", [v.rule for v in report.violations])
        self.assertIn("over_allocation", [v.rule for v in report.violations])
        self.assertIn("feasible_but_underfed", [v.rule for v in report.violations])



class ReachabilityReuse(unittest.TestCase):
    @staticmethod
    def branch_graph(graph_cls=Graph):
        g = graph_cls()
        for n in [
            Node("src", "SOURCE", available=100),
            Node("bat", "PASSTHROUGH", pass_limit=100, self_consumption=5),
            Node("gate", "PASSTHROUGH", pass_limit=100, gate_closed=True),
            Node("a", "CONSUMER", hard_demand=10),
            Node("b", "CONSUMER", hard_demand=20),
            Node("blocked", "CONSUMER", hard_demand=40),
            Node("cut", "CONSUMER", hard_demand=30),
        ]:
            g.nodes[n.id] = n
        for e in [
            Edge("src_bat", "src", "bat"), Edge("bat_a", "bat", "a"),
            Edge("bat_b", "bat", "b"), Edge("bat_gate", "bat", "gate"),
            Edge("gate_blocked", "gate", "blocked"),
            Edge("bat_cut", "bat", "cut", enabled=False),
        ]:
            g.edges[e.id] = e
        return g

    def test_exact_graph_reuses_reach_for_all_subsets(self):
        g = self.branch_graph()
        with patch.object(oracle_mod, "reachable_ids", wraps=oracle_mod.reachable_ids) as counted:
            self.assertAlmostEqual(Oracle().max_hard_servable(g), 30.0, places=6)
        self.assertEqual(counted.call_count, 3)

    def test_exact_graph_single_consumer_keeps_fresh_reach(self):
        g = Graph()
        g.nodes["src"] = Node("src", "SOURCE", available=100)
        g.nodes["only"] = Node("only", "CONSUMER", hard_demand=10)
        g.edges["e"] = Edge("e", "src", "only")
        with patch.object(oracle_mod, "reachable_ids", wraps=oracle_mod.reachable_ids) as counted:
            self.assertAlmostEqual(Oracle().max_hard_servable(g), 10.0, places=6)
        self.assertEqual(counted.call_count, 4)

    def test_graph_subclass_keeps_per_build_reach(self):
        class SubGraph(Graph):
            pass

        g = self.branch_graph(SubGraph)
        with patch.object(oracle_mod, "reachable_ids", wraps=oracle_mod.reachable_ids) as counted:
            self.assertAlmostEqual(Oracle().max_hard_servable(g), 30.0, places=6)
        self.assertEqual(counted.call_count, 6)

    def test_mutation_between_calls_is_recomputed(self):
        g = self.branch_graph()
        oracle = Oracle()
        with patch.object(oracle_mod, "reachable_ids", wraps=oracle_mod.reachable_ids) as counted:
            self.assertAlmostEqual(oracle.max_hard_servable(g), 30.0, places=6)
            self.assertEqual(counted.call_count, 3)
            g.edges["bat_cut"].enabled = True
            self.assertAlmostEqual(oracle.max_hard_servable(g), 60.0, places=6)
        self.assertEqual(counted.call_count, 6)

    def test_consumer_cap_limit_and_precheck_unchanged(self):
        g = Graph()
        g.nodes["src"] = Node("src", "SOURCE", available=13)
        for i in range(13):
            cid = "c%s" % i
            g.nodes[cid] = Node(cid, "CONSUMER", hard_demand=1)
            g.edges["e%s" % i] = Edge("e%s" % i, "src", cid)
        with patch.object(oracle_mod, "reachable_ids", wraps=oracle_mod.reachable_ids) as counted:
            with self.assertRaises(ValueError) as ctx:
                Oracle().max_hard_servable(g)
        self.assertEqual(str(ctx.exception),
                         "max_hard_servable exhaustive search capped at 12 reachable consumers, got 13")
        self.assertEqual(counted.call_count, 1)

if __name__ == "__main__":
    unittest.main()
