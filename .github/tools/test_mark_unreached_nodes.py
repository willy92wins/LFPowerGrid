"""MarkUnreachedNodes budget from the actual scalar slice, not the DayZ VM.

A rebuild queues the nodes power never reached once per rebuild. The budget has
to bound what each call inspects, not only what it queues: a run of already
reached nodes in the way must not turn one call into a walk over the graph.
"""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import load

ROOT = Path(__file__).resolve().parents[2]
GRAPH = ROOT / "scripts/5_Mission/LFPG_ElecGraphImpl.c"


class NodeList(list):
    def __init__(self, nodes):
        list.__init__(self, nodes)
        self.reads = 0

    def Count(self):
        return len(self)

    def __getitem__(self, index):
        self.reads = self.reads + 1
        return list.__getitem__(self, index)


class Source(str):
    """Scalar source with member accesses on a stub `state`."""

    def scalar(self):
        text = re.sub(r"\bm_UnreachedCursor\b", "state.cursor", str(self))
        text = re.sub(r"\bm_NodeList\b", "state.nodes", text)
        return re.sub(r"\bLFPG_ElecNode (\w+ =)", r"\1", text)


def marker(source):
    state = SimpleNamespace(cursor=-1, nodes=None)
    marked = []
    stubs = {
        "state": state,
        "MarkNodeDirty": lambda device_id, mask: marked.append(device_id),
        "LFPG_DIRTY_INPUT": 1,
        "range": range,
    }
    run = load(Source(source).scalar(), "MarkUnreachedNodes", ["nodeBudget"], stubs)
    return state, marked, run


class MarkUnreachedNodes(unittest.TestCase):
    def source(self):
        return GRAPH.read_text(encoding="utf-8")

    def builder(self, source, reached, unreached):
        nodes = [SimpleNamespace(m_DeviceId="u%d" % i, m_LastEpoch=0) for i in range(unreached)]
        nodes += [SimpleNamespace(m_DeviceId="r%d" % i, m_LastEpoch=1) for i in range(reached)]
        return NodeList(nodes)

    def test_budget_bounds_what_one_call_inspects(self):
        state, marked, run = marker(self.source())
        state.nodes = self.builder(self.source(), reached=3076, unreached=64)
        state.cursor = len(state.nodes) - 1
        run(64)
        self.assertLessEqual(state.nodes.reads, 64)
        self.assertEqual(marked, [])

    def test_every_unreached_node_is_queued_once_within_the_budget(self):
        state, marked, run = marker(self.source())
        state.nodes = self.builder(self.source(), reached=3076, unreached=64)
        state.cursor = len(state.nodes) - 1
        calls = 0
        while state.cursor >= 0 and calls < 500:
            reads = state.nodes.reads
            run(64)
            self.assertLessEqual(state.nodes.reads - reads, 64)
            calls = calls + 1
        self.assertEqual(state.cursor, -1)
        self.assertEqual(len(marked), 64)
        self.assertEqual(sorted(marked), sorted("u%d" % i for i in range(64)))
        self.assertEqual(state.nodes.reads, 3140)
        self.assertEqual(calls, 50)

    def test_unreached_nodes_at_the_end_are_queued_on_the_first_call(self):
        state, marked, run = marker(self.source())
        state.nodes = self.builder(self.source(), reached=3076, unreached=64)
        # El constructor deja los no alcanzados al principio; el cursor empieza al
        # final, donde DropNode deja los huecos.
        state.nodes = NodeList(list(reversed(state.nodes)))
        state.cursor = len(state.nodes) - 1
        run(64)
        self.assertEqual(len(marked), 64)
        self.assertLessEqual(state.nodes.reads, 64)

    def test_cursor_beyond_a_shrunk_list_is_clamped(self):
        state, marked, run = marker(self.source())
        state.nodes = self.builder(self.source(), reached=0, unreached=4)
        state.cursor = 99
        run(10)
        self.assertEqual(len(marked), 4)
        self.assertEqual(state.cursor, -1)

    def test_negative_control_without_scan_budget(self):
        source = self.source()
        header = "for (scanned = 0; scanned < nodeBudget; scanned = scanned + 1)"
        self.assertEqual(source.count(header), 1)
        mutated = source.replace(header, header.replace("scanned < nodeBudget",
                                                        "scanned < 100000"))
        state, marked, run = marker(mutated)
        state.nodes = self.builder(mutated, reached=3076, unreached=64)
        state.cursor = len(state.nodes) - 1
        run(64)
        self.assertEqual(len(marked), 64)
        self.assertEqual(state.nodes.reads, 3140)


if __name__ == "__main__":
    unittest.main()
