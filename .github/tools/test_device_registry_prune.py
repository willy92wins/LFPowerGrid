"""PruneNullEntries compacts the registered safety array without ordered removals.

PruneNullEntries used to walk m_AllRegistered backwards and call RemoveOrdered
for every invalid reference. An ordered removal shifts every surviving
reference behind it, so stale references in front of live ones pay for the live
tail once per stale entry. The array is now compacted forward in place and
truncated once. Live order, membership, duplicated refs, the pruned count, the
log line and the return value are unchanged.

The slice runs the shipped CompactRegistered statements against an array model
that accounts the native work: element reads, element writes, positions shifted
by RemoveOrdered and slots dropped by Resize (which destroys them).
"""
from pathlib import Path
import re
from types import SimpleNamespace
import unittest

from enforce_scalar_slice import load, method

ROOT = Path(__file__).resolve().parents[2]
REGISTRY = ROOT / "scripts/4_World/LFPG_DeviceRegistry.c"

# The previous shape, kept as a negative control: the cost assertions below
# must fail against it, and it is the parity oracle for the layout sweep.
QUADRATIC = """
class QuadraticOracle
{
	int CompactRegistered()
	{
		int pruned = 0;
		int safetyIndex = m_AllRegistered.Count() - 1;
		for (safetyIndex = m_AllRegistered.Count() - 1; safetyIndex >= 0; safetyIndex = safetyIndex - 1)
		{
			if (!m_AllRegistered[safetyIndex])
			{
				m_AllRegistered.RemoveOrdered(safetyIndex);
				pruned = pruned + 1;
			}
		}
		return pruned;
	}
};
"""


class Live(object):
    """A live entity reference. None in the layout models a stale one."""

    def __init__(self, name):
        self.name = name

    def __repr__(self):
        return self.name


class EntityArray(list):
    """array<EntityAI> model that accounts the native work per operation.

    RemoveOrdered(index) shifts every element behind index down one slot.
    Set(index, value) (arr[index] = value) writes one slot.
    Resize(n) destroys the overflowing slots when n is lower than Count().
    """

    def __init__(self, items):
        list.__init__(self, items)
        self.reads = 0
        self.writes = 0
        self.shifted = 0
        self.ordered_removals = 0
        self.resizes = 0
        self.truncated = 0
        self.live_losses = []

    def Count(self):
        return len(self)

    def __getitem__(self, index):
        self.reads = self.reads + 1
        return list.__getitem__(self, index)

    def __setitem__(self, index, value):
        self.writes = self.writes + 1
        replaced = list.__getitem__(self, index)
        list.__setitem__(self, index, value)
        if replaced is not None and not any(x is replaced for x in self):
            self.live_losses.append(replaced)

    def RemoveOrdered(self, index):
        self.ordered_removals = self.ordered_removals + 1
        self.shifted = self.shifted + len(self) - 1 - index
        list.__delitem__(self, index)

    def Resize(self, new_size):
        self.resizes = self.resizes + 1
        if new_size >= len(self):
            self.extend([None] * (new_size - len(self)))
            return
        kept = list.__getitem__(self, slice(0, new_size))
        for dropped in list.__getitem__(self, slice(new_size, None)):
            if dropped is not None and not any(x is dropped for x in kept):
                self.live_losses.append(dropped)
        self.truncated = self.truncated + len(self) - new_size
        del self[new_size:]


def runner(source):
    state = SimpleNamespace(registered=None)
    text = re.sub(r"\bm_AllRegistered\b", "state.registered", source)
    run = load(text, "CompactRegistered", [], {"state": state, "range": range})

    def prune(items):
        state.registered = EntityArray(items)
        pruned = run()
        return state.registered, pruned

    return prune


def ordered_removal_oracle(items):
    oracle = list(items)
    pruned = 0
    index = len(oracle) - 1
    while index >= 0:
        if oracle[index] is None:
            del oracle[index]
            pruned = pruned + 1
        index = index - 1
    return oracle, pruned


class CompactRegistered(unittest.TestCase):
    def source(self):
        return REGISTRY.read_text(encoding="utf-8")

    def test_compaction_uses_one_resize_and_no_ordered_removal(self):
        body = method(self.source(), "CompactRegistered")
        self.assertNotIn("RemoveOrdered", body)
        self.assertEqual(body.count("Resize("), 1)
        self.assertEqual(body.count("Count()"), 1)

    def test_prune_null_entries_keeps_counts_log_and_return(self):
        body = method(self.source(), "PruneNullEntries")
        self.assertEqual(body.count("CompactRegistered()"), 1)
        self.assertEqual(body.count("RemoveOrdered"), 0)
        self.assertIn("[DeviceRegistry] Pruned ", body)
        self.assertIn("null canonical entries and ", body)
        self.assertIn("safety refs", body)
        self.assertIn("return nullKeys.Count();", body)

    def test_exhaustive_parity_on_all_null_live_layouts_up_to_12(self):
        prune = runner(self.source())
        oracle_prune = runner(QUADRATIC)
        checked = 0
        for length in range(13):
            for mask in range(1 << length):
                items = [Live("e%d" % i) if (mask >> i) & 1 else None
                         for i in range(length)]
                kept, pruned = prune(items)
                oracle, expected_pruned = ordered_removal_oracle(items)
                self.assertEqual([id(x) for x in kept], [id(x) for x in oracle])
                self.assertEqual(pruned, expected_pruned)
                self.assertEqual(kept.live_losses, [])
                self.assertEqual(kept.ordered_removals, 0)
                self.assertEqual(kept.reads, length)
                self.assertLessEqual(kept.writes, len(oracle))
                self.assertEqual(kept.resizes, 1 if expected_pruned else 0)
                self.assertEqual(kept.truncated, expected_pruned)
                old, old_pruned = oracle_prune(items)
                self.assertEqual(old_pruned, expected_pruned)
                self.assertEqual([id(x) for x in old], [id(x) for x in oracle])
                checked = checked + 1
        self.assertEqual(checked, 8191)

    def test_duplicated_live_references_keep_membership_and_order(self):
        a = Live("a")
        b = Live("b")
        c = Live("c")
        cases = [
            [a, None, a, b, None, c, a],
            [a, a, None, a],
            [None, None, b],
            [a, None, None],
            [a, b, c],
            [None, None],
            [],
        ]
        prune = runner(self.source())
        for items in cases:
            kept, pruned = prune(list(items))
            oracle, expected_pruned = ordered_removal_oracle(items)
            self.assertEqual([id(x) for x in kept], [id(x) for x in oracle])
            self.assertEqual(pruned, expected_pruned)
            self.assertEqual(kept.live_losses, [])
            self.assertEqual(kept.ordered_removals, 0)
            self.assertLessEqual(kept.writes, len(oracle))

    def test_all_live_does_no_extra_work(self):
        items = [Live("live%d" % i) for i in range(1024)]
        kept, pruned = runner(self.source())(items)
        self.assertEqual(pruned, 0)
        self.assertEqual([id(x) for x in kept], [id(x) for x in items])
        self.assertEqual(kept.live_losses, [])
        self.assertEqual(kept.reads, 1024)
        self.assertEqual(kept.writes, 0)
        self.assertEqual(kept.resizes, 0)
        self.assertEqual(kept.truncated, 0)
        self.assertEqual(kept.ordered_removals, 0)

    def test_all_stale_truncates_once_instead_of_one_removal_each(self):
        items = [None] * 1024
        kept, pruned = runner(self.source())(items)
        old, old_pruned = runner(QUADRATIC)(items)
        self.assertEqual(pruned, 1024)
        self.assertEqual(old_pruned, 1024)
        self.assertEqual(len(kept), 0)
        self.assertEqual(kept.writes, 0)
        self.assertEqual(kept.resizes, 1)
        self.assertEqual(kept.truncated, 1024)
        self.assertEqual(kept.ordered_removals, 0)
        self.assertEqual(old.ordered_removals, 1024)
        self.assertEqual(old.shifted, 0)

    def test_stale_front_burst_moves_the_live_tail_once(self):
        items = [None] * 512 + [Live("live%d" % i) for i in range(512)]
        kept, pruned = runner(self.source())(items)
        old, old_pruned = runner(QUADRATIC)(items)
        self.assertEqual(pruned, 512)
        self.assertEqual(old_pruned, 512)
        self.assertEqual([x.name for x in kept], ["live%d" % i for i in range(512)])
        self.assertEqual([x.name for x in old], [x.name for x in kept])
        self.assertEqual(kept.live_losses, [])
        self.assertEqual(kept.shifted, 0)
        self.assertEqual(kept.ordered_removals, 0)
        self.assertEqual(kept.writes, 512)
        self.assertEqual(kept.resizes, 1)
        self.assertEqual(kept.truncated, 512)
        # Negative control: the previous shape shifts the live tail once per stale ref.
        self.assertEqual(old.ordered_removals, 512)
        self.assertEqual(old.shifted, 262144)

    def test_alternating_stale_live(self):
        items = []
        for i in range(512):
            items.append(None)
            items.append(Live("live%d" % i))
        kept, pruned = runner(self.source())(items)
        old, old_pruned = runner(QUADRATIC)(items)
        self.assertEqual(pruned, 512)
        self.assertEqual(old_pruned, 512)
        self.assertEqual([x.name for x in kept], ["live%d" % i for i in range(512)])
        self.assertEqual([x.name for x in old], [x.name for x in kept])
        self.assertEqual(kept.ordered_removals, 0)
        self.assertEqual(kept.writes, 512)
        self.assertEqual(kept.resizes, 1)
        self.assertEqual(kept.truncated, 512)
        self.assertEqual(old.ordered_removals, 512)
        self.assertEqual(old.shifted, 131328)

    def test_stale_tail_moves_nothing_and_truncates_once(self):
        items = [Live("live%d" % i) for i in range(512)] + [None] * 512
        kept, pruned = runner(self.source())(items)
        old, old_pruned = runner(QUADRATIC)(items)
        self.assertEqual(pruned, 512)
        self.assertEqual(old_pruned, 512)
        self.assertEqual([x.name for x in kept], ["live%d" % i for i in range(512)])
        self.assertEqual(kept.live_losses, [])
        self.assertEqual(kept.writes, 0)
        self.assertEqual(kept.resizes, 1)
        self.assertEqual(kept.truncated, 512)
        self.assertEqual(kept.ordered_removals, 0)
        self.assertEqual(old.shifted, 0)
        self.assertEqual(old.ordered_removals, 512)

    def test_sparse_stale_refs(self):
        stale = [0, 1, 100, 700, 1022, 1023]
        items = [None if i in stale else Live("live%d" % i) for i in range(1024)]
        kept, pruned = runner(self.source())(items)
        old, old_pruned = runner(QUADRATIC)(items)
        expected = ["live%d" % i for i in range(1024) if i not in stale]
        self.assertEqual(pruned, len(stale))
        self.assertEqual(old_pruned, len(stale))
        self.assertEqual([x.name for x in kept], expected)
        self.assertEqual([x.name for x in old], expected)
        self.assertEqual(kept.live_losses, [])
        self.assertEqual(kept.ordered_removals, 0)
        self.assertEqual(kept.resizes, 1)
        self.assertEqual(kept.truncated, len(stale))
        self.assertLessEqual(kept.writes, len(expected))
        self.assertEqual(old.ordered_removals, len(stale))


if __name__ == "__main__":
    unittest.main()
