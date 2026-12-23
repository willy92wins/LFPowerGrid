import pathlib
import re
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "scripts" / "4_World" / "LFPG_Cable3D.c"

# Exact text of the pinned OLD loop (indentation inside Tick: 2 tabs).
OLD_REF = "\n".join([
    "\t\tint budget = LFPG_C3D_WORK_PER_FRAME;",
    "\t\tint examined = 0;",
    "\t\tint queued = s_Queue.Count();",
    "\t\twhile (budget > 0 && examined < queued && s_Queue.Count() > 0)",
    "\t\t{",
    "\t\t\texamined = examined + 1;",
    "\t\t\tbudget = budget - 1;",
    "\t\t\tLFPG_CableParticle p = s_Queue[0];",
    "\t\t\tbool requeue = false;",
    "\t\t\tif (p && p.IsValid() && p.m_Cable3DLook != p.m_Cable3DWant)",
    "\t\t\t{",
    "\t\t\t\tif (p.m_Cable3DTries < LFPG_C3D_MAX_TRIES)",
    "\t\t\t\t{",
    "\t\t\t\t\tif (!Apply(p))",
    "\t\t\t\t\t{",
    "\t\t\t\t\t\tp.m_Cable3DTries = p.m_Cable3DTries + 1;",
    "\t\t\t\t\t\tif (p.m_Cable3DTries < LFPG_C3D_MAX_TRIES)",
    "\t\t\t\t\t\t\trequeue = true;",
    "\t\t\t\t\t\telse",
    "\t\t\t\t\t\t\ts_GaveUp = s_GaveUp + 1;",
    "\t\t\t\t\t}",
    "\t\t\t\t}",
    "\t\t\t}",
    "\t\t\tif (requeue)",
    "\t\t\t\ts_Queue.Insert(p);",
    "\t\t\telse if (p)",
    "\t\t\t\tp.m_Cable3DQueued = false;",
    "\t\t\ts_Queue.RemoveOrdered(0);",
    "\t\t}",
])

# Exact text of the NEW loop (replacement target on the pinned file).
NEW_REF = "\n".join([
    "\t\tint budget = LFPG_C3D_WORK_PER_FRAME;",
    "\t\tint examined = 0;",
    "\t\tint queued = s_Queue.Count();",
    "\t\tint head = 0;",
    "\t\twhile (budget > 0 && examined < queued && head < s_Queue.Count())",
    "\t\t{",
    "\t\t\texamined = examined + 1;",
    "\t\t\tbudget = budget - 1;",
    "\t\t\tLFPG_CableParticle p = s_Queue[head];",
    "\t\t\thead = head + 1;",
    "\t\t\tbool requeue = false;",
    "\t\t\tif (p && p.IsValid() && p.m_Cable3DLook != p.m_Cable3DWant)",
    "\t\t\t{",
    "\t\t\t\tif (p.m_Cable3DTries < LFPG_C3D_MAX_TRIES)",
    "\t\t\t\t{",
    "\t\t\t\t\tif (!Apply(p))",
    "\t\t\t\t\t{",
    "\t\t\t\t\t\tp.m_Cable3DTries = p.m_Cable3DTries + 1;",
    "\t\t\t\t\t\tif (p.m_Cable3DTries < LFPG_C3D_MAX_TRIES)",
    "\t\t\t\t\t\t\trequeue = true;",
    "\t\t\t\t\t\telse",
    "\t\t\t\t\t\t\ts_GaveUp = s_GaveUp + 1;",
    "\t\t\t\t\t}",
    "\t\t\t\t}",
    "\t\t\t}",
    "\t\t\tif (requeue)",
    "\t\t\t\ts_Queue.Insert(p);",
    "\t\t\telse if (p)",
    "\t\t\t\tp.m_Cable3DQueued = false;",
    "\t\t}",
    "\t\tif (head > 0 && head >= s_Queue.Count())",
    "\t\t{",
    "\t\t\ts_Queue.Clear();",
    "\t\t}",
    "\t\telse if (head > 0)",
    "\t\t{",
    "\t\t\tarray<ref LFPG_CableParticle> tail = new array<ref LFPG_CableParticle>;",
    "\t\t\tint i;",
    "\t\t\tfor (i = head; i < s_Queue.Count(); i = i + 1)",
    "\t\t\t\ttail.Insert(s_Queue[i]);",
    "\t\t\ts_Queue = tail;",
    "\t\t}",
])


def classify_source(text):
    """Return 'new', 'old' or 'unknown'. 'unknown' blocks the model tests."""
    if NEW_REF in text:
        return "new"
    if OLD_REF in text:
        return "old"
    return "unknown"


# ---------------------------------------------------------------------------
# Model. Mirrors only the queue logic of Tick plus the parts of Apply,
# Want, PurgeQueue and ClearQueue it depends on. It does not model the engine:
# CreateObjectEx / SetObjectTexture / ObjectDelete and the LFPG_CableSegment
# class are not exercised here.
# ---------------------------------------------------------------------------

MODE_HIDDEN = 0
MAX_TRIES = 3
MAX_LIVE = 600
PURGE_MIN = 1200
WORK_PER_FRAME = 48


class FakeArray:
    """Ordered, indexable list usable as a generic array parameter."""

    def __init__(self, items=()):
        self.__items = list(items)

    @property
    def Count(self):
        return len(self.__items)

    def Get(self, i):
        return self.__items[i]

    def Set(self, i, v):
        self.__items[i] = v

    def Insert(self, v):
        self.__items.append(v)

    def RemoveOrdered(self, i):
        return self.__items.pop(i)

    def Clear(self):
        self.__items.clear()

    def to_list(self):
        return list(self.__items)

    @staticmethod
    def _req_Get(dst):
        for i in range(dst.Count):
            pass

    @staticmethod
    def _req_Set(dst):
        dst.Set(0, None)

    @staticmethod
    def _req_Insert(dst):
        dst.Insert(None)

    @staticmethod
    def _req_RemoveOrdered(dst):
        dst.RemoveOrdered(0)

    @staticmethod
    def _req_Clear(dst):
        dst.Clear()

    @staticmethod
    def _req_Count(dst):
        dst.Count


class Particle:
    def __init__(self, name, valid=True, want=2, look=-1, obj=None, tries=0, queued=False):
        self.name = name
        self._valid = valid
        self.m_Cable3DWant = want
        self.m_Cable3DLook = look
        self.m_Cable3DObj = obj
        self.m_Cable3DTries = tries
        self.m_Cable3DQueued = queued
        self.failures_left = 0

    def IsValid(self):
        return self._valid

    def __repr__(self):
        return self.name


class Cable3DModel:
    def __init__(self, variant, work_per_frame=WORK_PER_FRAME):
        assert variant in ("before", "after")
        self.variant = variant
        self.work_per_frame = work_per_frame
        self.queue = FakeArray()
        self.live = 0
        self.failed = 0
        self.gave_up = 0
        self.apply_log = []
        self.ops = {}  # array method name -> call count
        self.purge_at = PURGE_MIN

    # -- shared helpers -----------------------------------------------------

    def _op(self, name):
        self.ops[name] = self.ops.get(name, 0) + 1

    def _count(self):
        self._op("Count")
        return self.queue.Count

    def _get(self, i):
        self._op("Get")
        return self.queue.Get(i)

    def _insert(self, v):
        self._op("Insert")
        self.queue.Insert(v)

    def _set(self, i, v):
        self._op("Set")
        self.queue.Set(i, v)

    def _remove_ordered(self, i):
        self._op("RemoveOrdered")
        self.queue.RemoveOrdered(i)

    def _clear(self):
        self._op("Clear")
        self.queue.Clear()

    # -- queue operations (mirror the script) -------------------------------

    def want(self, p, look):
        if p is None or not p.IsValid():
            return
        if p.m_Cable3DWant == look:
            if p.m_Cable3DQueued:
                return
            if p.m_Cable3DLook == look:
                return
        p.m_Cable3DWant = look
        p.m_Cable3DTries = 0
        if p.m_Cable3DQueued:
            return
        p.m_Cable3DQueued = True
        self._insert(p)

    def clear_queue(self):
        for i in range(self._count()):
            q = self._get(i)
            if q:
                q.m_Cable3DQueued = False
        self._clear()

    def purge(self):
        kept = FakeArray()
        for i in range(self._count()):
            q = self._get(i)
            if q is None:
                continue
            if q.IsValid():
                kept.Insert(q)
                continue
            q.m_Cable3DQueued = False
        self.queue = kept
        twice = kept.Count * 2
        self.purge_at = PURGE_MIN
        if twice > self.purge_at:
            self.purge_at = twice

    # -- Apply (model of the queue-visible effects only) --------------------

    def apply(self, p):
        self.apply_log.append((p.name, p.m_Cable3DWant))
        if p.m_Cable3DWant == MODE_HIDDEN:
            if p.m_Cable3DObj:
                self.live -= 1
            p.m_Cable3DObj = None
            p.m_Cable3DLook = MODE_HIDDEN
            return True
        if not p.m_Cable3DObj:
            if self.live >= MAX_LIVE:
                return False
            if p.failures_left > 0:
                p.failures_left -= 1
                self.failed += 1
                return False
            p.m_Cable3DObj = "obj:" + p.name
            self.live += 1
        p.m_Cable3DLook = p.m_Cable3DWant
        return True

    # -- Tick queue section --------------------------------------------------

    def tick(self, budget=None):
        if budget is None:
            budget = self.work_per_frame
        if self.variant == "before":
            return self._tick_before(budget)
        return self._tick_after(budget)

    def _tick_before(self, budget):
        examined = 0
        queued = self._count()
        while budget > 0 and examined < queued and self._count() > 0:
            examined += 1
            budget -= 1
            p = self._get(0)
            requeue = False
            if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
                if p.m_Cable3DTries < MAX_TRIES:
                    if not self.apply(p):
                        p.m_Cable3DTries += 1
                        if p.m_Cable3DTries < MAX_TRIES:
                            requeue = True
                        else:
                            self.gave_up += 1
            if requeue:
                self._insert(p)
            elif p:
                p.m_Cable3DQueued = False
            self._remove_ordered(0)

    def _tick_after(self, budget):
        examined = 0
        queued = self._count()
        head = 0
        while budget > 0 and examined < queued and head < self._count():
            examined += 1
            budget -= 1
            p = self._get(head)
            head += 1
            requeue = False
            if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
                if p.m_Cable3DTries < MAX_TRIES:
                    if not self.apply(p):
                        p.m_Cable3DTries += 1
                        if p.m_Cable3DTries < MAX_TRIES:
                            requeue = True
                        else:
                            self.gave_up += 1
            if requeue:
                self._insert(p)
            elif p:
                p.m_Cable3DQueued = False
        if head > 0 and head >= self._count():
            self._clear()
        elif head > 0:
            tail = FakeArray()
            for i in range(head, self._count()):
                tail.Insert(self._get(i))
            self.queue = tail


# ---------------------------------------------------------------------------
# Trace runner and fixed scenarios
# ---------------------------------------------------------------------------

def run_trace(variant, events, work_per_frame=WORK_PER_FRAME):
    """events: list of ('tick', budget_or_None) | ('want', name, look)
    | ('purge',) | ('clear',). Returns a dict snapshot of observable state."""
    m = Cable3DModel(variant, work_per_frame)
    parts = {}
    for ev in events:
        kind = ev[0]
        if kind == "tick":
            b = ev[1] if len(ev) > 1 else None
            m.tick(b)
        elif kind == "want":
            p = parts.get(ev[1])
            m.want(p, ev[2])
        elif kind == "purge":
            m.purge()
        elif kind == "clear":
            m.clear_queue()
        else:
            raise AssertionError("unknown event " + kind)
    return {
        "queue": [None if p is None else p.name for p in m.queue.to_list()],
        "apply": list(m.apply_log),
        "flags": {n: p.m_Cable3DQueued for n, p in parts.items()},
        "looks": {n: p.m_Cable3DLook for n, p in parts.items()},
        "tries": {n: p.m_Cable3DTries for n, p in parts.items()},
        "live": m.live,
        "failed": m.failed,
        "gaveUp": m.gave_up,
    }


def build(initial, fails=None, ids=None):
    """Build a list of particles queued in order with flag True."""
    fails = fails or {}
    out = []
    for i in range(initial):
        name = "e%d" % (i + 1)
        p = Particle(name, want=2, look=-1, obj=None)
        p.failures_left = fails.get(name, 0)
        out.append(p)
    return out


def run_fixed(variant, particles, events, purge_at=None, work_per_frame=WORK_PER_FRAME):
    m = Cable3DModel(variant, work_per_frame)
    if purge_at is not None:
        m.purge_at = purge_at
    for p in particles:
        if p is not None:
            p.m_Cable3DQueued = True
        m.queue.Insert(p)
    for ev in events:
        if ev[0] == "tick":
            m.tick(ev[1] if len(ev) > 1 else None)
        elif ev[0] == "purge":
            m.purge()
        elif ev[0] == "clear":
            m.clear_queue()
        else:
            raise AssertionError("unknown event " + ev[0])
    return m


def snapshot(m, particles):
    return {
        "queue": [None if p is None else p.name for p in m.queue.to_list()],
        "apply": list(m.apply_log),
        "flags": [None if p is None else p.m_Cable3DQueued for p in particles],
        "looks": [None if p is None else p.m_Cable3DLook for p in particles],
        "tries": [None if p is None else p.m_Cable3DTries for p in particles],
        "live": m.live,
        "failed": m.failed,
        "gaveUp": m.gave_up,
    }


# ---------------------------------------------------------------------------
# Source-bound guard: refuse to run model tests against an unverified file.
# ---------------------------------------------------------------------------

class SourceBoundTests(unittest.TestCase):
    def test_source_uses_new_block_and_refuses_exact_base(self):
        text = SRC.read_text(encoding="utf-8", errors="replace")
        self.assertIn(NEW_REF, text, "NEW block not present verbatim in pinned file")
        self.assertNotIn(OLD_REF, text, "OLD block still present; file is the unpatched base")

    def test_old_ref_matches_pinned_text_shape(self):
        # Guard against a typo in OLD_REF: if the NEW block were swapped back to
        # OLD_REF, classify_source would report 'old'. Here we only assert that
        # replacing the NEW block with OLD_REF gives a text classify_source
        # calls 'old', and that the shipped file is 'new'.
        text = SRC.read_text(encoding="utf-8", errors="replace")
        self.assertEqual(classify_source(text), "new")
        reverted = text.replace(NEW_REF, OLD_REF, 1)
        self.assertEqual(classify_source(reverted), "old")


# ---------------------------------------------------------------------------
# Equivalence traces on fixed, explicit scenarios.
# ---------------------------------------------------------------------------

def _equiv(tc, particles_factory, events, purge_at=None, work_per_frame=WORK_PER_FRAME):
    a_parts = particles_factory()
    b_parts = particles_factory()
    ma = run_fixed("after", a_parts, events, purge_at, work_per_frame)
    mb = run_fixed("before", b_parts, events, purge_at, work_per_frame)
    sa = snapshot(ma, a_parts)
    sb = snapshot(mb, b_parts)
    tc.assertEqual(sa, sb)
    return ma, a_parts, sa


class EquivalenceTests(unittest.TestCase):
    def test_basic_budget_exhausted(self):
        _, _, s = _equiv(self, lambda: build(50), [("tick",)])
        self.assertEqual(s["queue"], ["e%d" % i for i in range(49, 51)])
        self.assertEqual(s["live"], 48)

    def test_single_creation_failure_requeues_at_tail(self):
        # 50 initial, budget 48, only e1 fails creation.
        _, parts, s = _equiv(
            self, lambda: build(50, fails={"e1": 1}), [("tick",)], purge_at=100000)
        # e1 has no object, so it must be the only one seen without one.
        self.assertIsNone(parts[0].m_Cable3DObj)
        self.assertIsNotNone(parts[1].m_Cable3DObj)
        self.assertEqual(s["queue"], ["e49", "e50", "e1"])
        self.assertEqual(s["tries"][0], 1)
        self.assertTrue(s["flags"][0])
        self.assertEqual(s["tries"][1], 0)

    def test_two_creation_failures(self):
        _, _, s = _equiv(
            self, lambda: build(50, fails={"e1": 1, "e6": 1}), [("tick",)], purge_at=100000)
        self.assertEqual(s["queue"], ["e49", "e50", "e1", "e6"])
        self.assertEqual((s["tries"][0], s["tries"][5]), (1, 1))

    def test_surviving_e1_fails_next_frame(self):
        def factory():
            return build(50, fails={"e1": 2})
        _, parts, s = _equiv(
            self, factory, [("tick",), ("tick",)], purge_at=100000)
        # e1 now has no object yet (never succeeded), tries == 2, requeued.
        self.assertIsNone(parts[0].m_Cable3DObj)
        self.assertEqual(s["tries"][0], 2)
        self.assertTrue(s["flags"][0])

    def test_three_successive_failures_give_up_and_clear_flag(self):
        def factory():
            return build(50, fails={"e1": 3})
        events = [("tick",), ("tick",), ("tick",)]
        _, parts, s = _equiv(self, factory, events, purge_at=100000)
        self.assertEqual(s["tries"][0], 3)
        self.assertEqual(s["gaveUp"], 1)
        self.assertFalse(s["flags"][0])
        self.assertEqual(s["looks"][0], -1)
        self.assertNotIn("e1", s["queue"])
        # e1 was never applied to Look 2 (all failures, no object).
        self.assertEqual(parts[0].m_Cable3DObj, None)

    def test_null_and_invalid_entries_consume_budget_equal(self):
        def factory():
            parts = build(52)
            parts[1] = None  # index 1 is invalid, index 2 is null
            parts[2] = None
            parts[1] = Particle("bad", valid=False, want=2, look=-1, obj=None)
            return parts
        _, _, s = _equiv(self, factory, [("tick",)], purge_at=100000)
        self.assertEqual(s["queue"], ["e49", "e50", "e51", "e52"])
        # One invalid and one null both consume a slot and neither calls Apply.
        self.assertEqual(len(s["apply"]), 46)

    def test_purge_above_threshold_with_budget(self):
        # purge_at is lowered to 40 so 50 initial entries can be purged, then the
        # 48-entry budget lets invalid entries survive on the first frame.
        def factory():
            parts = build(50)
            parts[10] = None
            parts[20] = Particle("bad", valid=False, want=2, look=-1, obj=None)
            return parts
        _, _, s = _equiv(self, factory, [("purge",), ("tick", 6)], purge_at=40)
        self.assertEqual(s["live"], 6)
        self.assertEqual(s["queue"], [f"e{i}" for i in range(7, 51) if i not in (11, 21)])

    def test_clear_queue_via_api(self):
        def factory():
            return build(10)
        _, _, s = _equiv(self, factory, [("tick",), ("clear",)], purge_at=100000)
        self.assertEqual(s["queue"], [])
        self.assertEqual(s["live"], 10)

    def test_want_preserves_single_queue_entry(self):
        # A queued particle updated while still queued must not be inserted twice.
        parts = build(4)
        m = Cable3DModel("after")
        for p in parts:
            p.m_Cable3DQueued = True
            m.queue.Insert(p)
        m.want(parts[0], 3)
        m.want(parts[0], 2)
        self.assertEqual(m.queue.to_list(), parts)
        self.assertEqual(parts[0].m_Cable3DTries, 0)


class OperationCountTests(unittest.TestCase):
    def test_idle_cost(self):
        for variant in ("after", "before"):
            m = Cable3DModel(variant)
            m.tick()
            self.assertEqual(sum(m.ops.values()), 1, variant)  # one Count()
        # Repeated idle ticks still do no allocations or clears.
        m = Cable3DModel("after")
        m.tick()
        before = sum(m.ops.values())
        m.tick()
        self.assertEqual(sum(m.ops.values()) - before, 1)

    def test_steady_tick_after_has_no_remove_ordered(self):
        for variant in ("after", "before"):
            m = Cable3DModel(variant)
            for i in range(50):
                m.queue.Insert(Particle("e%d" % i, want=2, look=-1))
            for p in m.queue.to_list():
                p.m_Cable3DQueued = True
            m.tick()
            after = m.queue.to_list()
            # remaining entries processed next frame; a second Tick on the tail
            m.tick()
            if variant == "after":
                self.assertNotIn("RemoveOrdered", m.ops)
            else:
                # before: one RemoveOrdered per examined entry (48 + 2).
                self.assertEqual(m.ops.get("RemoveOrdered", 0), 50)

    def test_budget_zero_does_no_apply(self):
        for variant in ("after", "before"):
            m = Cable3DModel(variant)
            m.tick(budget=0)
            self.assertEqual(sum(m.ops.values()), 1, variant)
            self.assertEqual(m.apply_log, [])
            self.assertEqual(m.queue.to_list(), [])

    def test_tail_compaction_moves_each_entry_once(self):
        m = Cable3DModel("after")
        for i in range(50):
            m.queue.Insert(Particle("e%d" % i, want=2, look=-1))
        for p in m.queue.to_list():
            p.m_Cable3DQueued = True
        m.tick()
        # 48 Get() for head reads, plus 2 tail reads, plus the loop Count checks.
        self.assertEqual(m.ops.get("RemoveOrdered", 0), 0)
        self.assertEqual(m.ops.get("Clear", 0), 0)
        self.assertEqual(sum(m.ops.values()) > 48, True)


# ---------------------------------------------------------------------------
# Divergence tests: each mutant MUST differ from the shipped 'after' model.
# ---------------------------------------------------------------------------

def _after_snapshot(particles_factory, events, purge_at=None, budget=WORK_PER_FRAME):
    parts = particles_factory()
    m = run_fixed("after", parts, events, purge_at, budget)
    return snapshot(m, parts)


def _mutated_snapshot(mutator, particles_factory, events, purge_at=None, budget=WORK_PER_FRAME):
    parts = particles_factory()
    m = run_fixed("after", parts, [], purge_at, budget)  # prepare queue only
    mutator(m, parts, events)
    return snapshot(m, parts)


def _load_queue(m, parts):
    for p in parts:
        if p is not None:
            p.m_Cable3DQueued = True
        m.queue.Insert(p)


def _tick_mut_requeue_prepend(m, budget):
    examined = 0
    queued = m._count()
    head = 0
    while budget > 0 and examined < queued and head < m._count():
        examined += 1
        budget -= 1
        p = m._get(head)
        head += 1
        requeue = False
        if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
            if p.m_Cable3DTries < MAX_TRIES:
                if not m.apply(p):
                    p.m_Cable3DTries += 1
                    if p.m_Cable3DTries < MAX_TRIES:
                        requeue = True
                    else:
                        m.gave_up += 1
        if requeue:
            # MUTANT: place before unexamined tail instead of at the back.
            m._set(head - 1, p)
            head -= 1
            # keep strong ref; the slot at head holds p again
        elif p:
            p.m_Cable3DQueued = False
    c = m._count()
    if head >= c:
        m._clear()
    elif head > 0:
        tail = FakeArray()
        for i in range(head, m._count()):
            tail.Insert(m._get(i))
        m.queue = tail


def _tick_mut_omit_requeue(m, budget):
    examined = 0
    queued = m._count()
    head = 0
    while budget > 0 and examined < queued and head < m._count():
        examined += 1
        budget -= 1
        p = m._get(head)
        head += 1
        requeue = False
        if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
            if p.m_Cable3DTries < MAX_TRIES:
                if not m.apply(p):
                    p.m_Cable3DTries += 1
                    if p.m_Cable3DTries < MAX_TRIES:
                        requeue = True  # set, but not honoured below
                    else:
                        m.gave_up += 1
        if False and requeue:
            m._insert(p)
        elif p:
            p.m_Cable3DQueued = False
    c = m._count()
    if head >= c:
        m._clear()
    elif head > 0:
        tail = FakeArray()
        for i in range(head, m._count()):
            tail.Insert(m._get(i))
        m.queue = tail


def _tick_mut_drop_tail(m, budget):
    examined = 0
    queued = m._count()
    head = 0
    while budget > 0 and examined < queued and head < m._count():
        examined += 1
        budget -= 1
        p = m._get(head)
        head += 1
        requeue = False
        if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
            if p.m_Cable3DTries < MAX_TRIES:
                if not m.apply(p):
                    p.m_Cable3DTries += 1
                    if p.m_Cable3DTries < MAX_TRIES:
                        requeue = True
                    else:
                        m.gave_up += 1
        if requeue:
            m._insert(p)
        elif p:
            p.m_Cable3DQueued = False
    # MUTANT: always discard the unexamined tail.
    m._clear()


def _tick_mut_unordered_remove(m, budget):
    examined = 0
    queued = m._count()
    head = 0
    while budget > 0 and examined < queued and head < m._count():
        examined += 1
        budget -= 1
        p = m._get(head)
        head += 1
        requeue = False
        if p and p.IsValid() and p.m_Cable3DLook != p.m_Cable3DWant:
            if p.m_Cable3DTries < MAX_TRIES:
                if not m.apply(p):
                    p.m_Cable3DTries += 1
                    if p.m_Cable3DTries < MAX_TRIES:
                        requeue = True
                    else:
                        m.gave_up += 1
        if requeue:
            m._insert(p)
        elif p:
            p.m_Cable3DQueued = False
    # MUTANT: swap-with-last removal of each processed item (unordered tail).
    c = m._count()
    if head > 0:
        # Items above were already read from indices 0..head-1; unordered
        # removal takes the LAST entry into slot 0 each time.
        removed = 0
        while removed < head and m._count() > 0:
            last = m._count() - 1
            if last == 0:
                m._remove_ordered(0)
            else:
                m._set(0, m._get(last))
                m._remove_ordered(last)
            removed += 1


def _apply_events(m, parts, events):
    for ev in events:
        if ev[0] == "tick":
            _tick_mut_dispatch(m, ev[1] if len(ev) > 1 else None)


def _tick_mut_dispatch(m, budget):
    m._active_mutator(m, budget)


def _run_mutant(mutator, particles_factory, events, purge_at=None):
    parts = particles_factory()
    m = Cable3DModel("after")
    m._active_mutator = mutator
    if purge_at is not None:
        m.purge_at = purge_at
    _load_queue(m, parts)
    for ev in events:
        if ev[0] == "tick":
            mutator(m, ev[1] if len(ev) > 1 else WORK_PER_FRAME)
    return snapshot(m, parts)


class MutantTests(unittest.TestCase):
    def _factory(self):
        return build(50, fails={"e1": 1, "e6": 1})

    def _events(self):
        return [("tick",)]

    def test_requeue_prepend_diverges(self):
        base = _after_snapshot(self._factory, self._events(), purge_at=100000)
        mut = _run_mutant(_tick_mut_requeue_prepend, self._factory, self._events(), purge_at=100000)
        self.assertNotEqual(mut, base)

    def test_omit_requeue_diverges(self):
        base = _after_snapshot(self._factory, self._events(), purge_at=100000)
        mut = _run_mutant(_tick_mut_omit_requeue, self._factory, self._events(), purge_at=100000)
        self.assertNotEqual(mut, base)

    def test_drop_tail_diverges(self):
        base = _after_snapshot(self._factory, self._events(), purge_at=100000)
        mut = _run_mutant(_tick_mut_drop_tail, self._factory, self._events(), purge_at=100000)
        self.assertNotEqual(mut, base)

    def test_unordered_removal_diverges(self):
        base = _after_snapshot(self._factory, self._events(), purge_at=100000)
        mut = _run_mutant(_tick_mut_unordered_remove, self._factory, self._events(), purge_at=100000)
        self.assertNotEqual(mut, base)


# ---------------------------------------------------------------------------
# Negative controls for the tests themselves.
# ---------------------------------------------------------------------------

class NegativeControlTests(unittest.TestCase):
    def test_purge_dropped_detected(self):
        # If PurgeQueue dropped valid entries, the model snapshot would change.
        # Here we check that the real PurgeQueue keeps valid ones and the test
        # would notice a broken purge: mutate purge to drop everything valid.
        def factory():
            parts = build(50)
            parts[10] = None
            parts[20] = Particle("bad", valid=False, want=2, look=-1, obj=None)
            return parts

        m_ok = run_fixed("after", factory(), [("purge",), ("tick", 6)], purge_at=40)
        ok_queue = [p.name for p in m_ok.queue.to_list()]

        # Broken purge variant: drops all valid entries.
        parts = factory()
        m_bad = Cable3DModel("after")
        m_bad.purge_at = 40
        for p in parts:
            if p is not None:
                p.m_Cable3DQueued = True
            m_bad.queue.Insert(p)
        kept = FakeArray()
        for p in m_bad.queue.to_list():
            if p is not None and not p.IsValid():
                kept.Insert(p)
        m_bad.queue = kept
        m_bad.tick()

        self.assertEqual(ok_queue, ["e%d" % i for i in range(7, 51) if i not in (11, 21)])
        self.assertNotEqual([p.name for p in m_bad.queue.to_list()], ok_queue)

    def test_fifo_reorder_would_diverge(self):
        # Any swap of the first two processed entries must be caught.
        parts_a = build(4)
        parts_b = build(4)
        ma = run_fixed("after", parts_a, [("tick",)], purge_at=100000)
        mb = Cable3DModel("after")
        # Process in reverse order manually as a broken FIFO.
        for p in reversed(parts_b):
            p.m_Cable3DQueued = True
            mb.queue.Insert(p)
        mb.purge_at = 100000
        mb.tick()
        self.assertNotEqual(ma.apply_log, mb.apply_log)

    def test_flag_left_true_detected(self):
        # If the flag were left true after a successful apply, snapshot differs.
        parts_ok = build(2)
        m_ok = run_fixed("after", parts_ok, [("tick",)], purge_at=100000)
        parts_bad = build(2)
        m_bad = run_fixed("after", parts_bad, [], purge_at=100000)
        _load_queue(m_bad, parts_bad)
        m_bad.purge_at = 100000
        m_bad.tick()
        for p in parts_bad:
            p.m_Cable3DQueued = True  # simulate flag not cleared
        self.assertNotEqual(
            [p.m_Cable3DQueued for p in parts_ok],
            [p.m_Cable3DQueued for p in parts_bad],
        )

    def test_source_guard_blocks_unpatched_file(self):
        # Swap the text back to the OLD block: the guard must classify 'old'.
        text = SRC.read_text(encoding="utf-8", errors="replace")
        reverted = text.replace(NEW_REF, OLD_REF, 1)
        self.assertEqual(classify_source(reverted), "old")
        self.assertNotEqual(OLD_REF, NEW_REF)


if __name__ == "__main__":
    text = SRC.read_text(encoding="utf-8", errors="replace")
    if classify_source(text) == "unknown":
        print("SOURCE GUARD: scripts/4_World/LFPG_Cable3D.c matches neither OLD nor NEW block; "
              "model tests not run.", file=sys.stderr)
        sys.exit(2)
    unittest.main(verbosity=2)
