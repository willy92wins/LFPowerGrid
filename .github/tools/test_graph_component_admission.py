"""FinishWiring's component precheck: Enforce slice, not a DayZ benchmark."""
from pathlib import Path
from types import SimpleNamespace
import re
import unittest

from enforce_scalar_slice import method, scalar_function

ROOT = Path(__file__).resolve().parents[2]
GRAPH = ROOT / "scripts/5_Mission/LFPG_ElecGraphImpl.c"
LIMIT = 256


class Network:
    def __init__(self, size):
        self.sizes = {0: size}
        self.nodes = {i: SimpleNamespace(m_ComponentId=0, m_Powered=True) for i in range(size)}
        self.links = {i: [] for i in self.nodes}
        for i in range(1, size):
            self.link(i - 1, i)
        self.visited = {}
        self.visits = 0

    def link(self, a, b):
        self.links[a].append(b)
        self.links[b].append(a)

    def bfs(self, start, limit):
        # CountComponentLimited walks both directions regardless of power.
        self.visited.clear()
        self.visited[start] = True
        queue = [start]
        for count, current in enumerate(queue, 1):
            self.visits += 1
            if count > limit:
                return count
            for neighbor in self.links[current]:
                if neighbor not in self.visited:
                    queue.append(neighbor)
                    self.visited[neighbor] = True
        return len(queue)

    def precheck(self, dirty=False, full=False):
        body = method(GRAPH.read_text(encoding="utf-8"), "WouldExceedComponentLimit")
        # Translate Find's out parameter. Fixture maps never store null.
        body = re.sub(r"ref LFPG_ElecNode (\w+);", r"\1 = null;", body)
        body = re.sub(r"(\w+)\.Find\((\w+), (\w+)\)", r"((\3 := \1.get(\2)) != null)", body)
        env = {"__builtins__": {}, "m_Nodes": self.nodes, "m_ComponentSizes": self.sizes,
               "m_ComponentsDirty": dirty, "m_WdgVisited": self.visited,
               "WouldExceedGlobalNodeLimit": lambda a, b: full,
               "CountComponentLimited": self.bfs, "LFPG_MAX_NODES_PER_COMPONENT": LIMIT}
        exec(scalar_function(body, ["sourceId", "targetId"]), env)
        return env["run"]


class ComponentAdmission(unittest.TestCase):
    def test_one_new_endpoint_matches_walk_without_visiting_the_component(self):
        for shape in ("chain", "tree"):
            net = Network(2)
            cold, warm = net.precheck(dirty=True), net.precheck()
            for size in range(2, LIMIT + 1):
                parent = size - 1 if shape == "chain" else (size - 1) // 2
                net.nodes[0].m_Powered = (size % 2 == 0)
                for pair in [(parent, size), (size, parent)]:
                    self.assertEqual(cold(*pair), size >= LIMIT)
                    before = net.visits
                    self.assertEqual(warm(*pair), size >= LIMIT)
                    self.assertEqual(net.visits, before)
                if size < LIMIT:
                    net.nodes[size] = SimpleNamespace(m_ComponentId=0, m_Powered=True)
                    net.links[size] = []
                    net.link(parent, size)
                    net.sizes[0] += 1
            self.assertEqual(net.visits, 2 * sum(range(2, LIMIT + 1)))

    def test_dirty_missing_and_invalid_sizes_still_walk(self):
        for dirty, component, sizes in [(True, 0, {0: 2}), (False, 0, {}),
                                        (False, 0, {0: 0}), (False, -1, {-1: 2})]:
            net = Network(LIMIT)
            net.nodes[0].m_ComponentId = component
            net.sizes = sizes
            check = net.precheck(dirty)
            self.assertTrue(check(0, "new"))
            self.assertTrue(check("new", 0))
            self.assertEqual(net.visits, LIMIT * 2)

    def test_existing_paths_and_global_cap(self):
        net = Network(LIMIT)
        check = net.precheck()
        self.assertFalse(check(0, 1))
        self.assertFalse(check("a", "b"))
        self.assertTrue(net.precheck(full=True)("a", "b"))
        net.nodes["other"] = SimpleNamespace(m_ComponentId=1)
        net.nodes["peer"] = SimpleNamespace(m_ComponentId=1)
        net.links.update(other=["peer"], peer=["other"])
        net.sizes[1] = 2
        self.assertTrue(check("other", 0))
        self.assertEqual(net.visits, 0)
        # Present but unlabelled is not a new endpoint; it may already be in A.
        net.link(0, 3)  # two paths to an existing node
        net.nodes[1].m_ComponentId = -1
        self.assertFalse(check(0, 1))
        self.assertEqual(net.visits, LIMIT)


if __name__ == "__main__":
    unittest.main()
