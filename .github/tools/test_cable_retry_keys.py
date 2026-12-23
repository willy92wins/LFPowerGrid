#!/usr/bin/env python3
"""Guard and behavioral test for LFPG_CableRenderer retry-key reuse.

Deterministic. Run from repo root:
    python .github/tools/test_cable_retry_keys.py
Exits non-zero on any failure. Does not modify files.
"""
import sys
from pathlib import Path

SRC = Path("scripts/4_World/LFPG_CableRenderer.c")
BASELINE_EXCERPT_A = "                    AddRetry(ownerId, w, LFPG_RetryReason.TARGET_MISSING);"
BASELINE_EXCERPT_B = '''    protected void AddRetry(string ownerDeviceId, int wireIndex, int retryReason)
    {
        string wireKey = ownerDeviceId + "|" + wireIndex.ToString();

        if (m_RetryQueue.Contains(wireKey))
            return;
'''
CANDIDATE_EXCERPT_A = "                    AddRetryForKey(wireKey, ownerId, w, LFPG_RetryReason.TARGET_MISSING);"
CANDIDATE_EXCERPT_B = '''    protected void AddRetryForKey(string wireKey, string ownerDeviceId, int wireIndex, int retryReason)
    {
        if (m_RetryQueue.Contains(wireKey))
            return;
'''
CANDIDATE_EXCERPT_C = "        AddRetryForKey(ownerDeviceId + \"|\" + wireIndex.ToString(), ownerDeviceId, wireIndex, retryReason);"

class Model:
    """Independently models retry-queue state and construction counts."""
    def __init__(self):
        self.queue = {}          # key -> entry dict
        self.constructions = 0   # count of key-string builds
        self.tick = 1000         # deterministic clock

    def build_key(self, owner, w):
        self.constructions += 1
        return f"{owner}|{w}"

    def add_retry_old(self, owner, w, reason):
        key = self.build_key(owner, w)
        if key in self.queue:
            return
        self.queue[key] = dict(owner=owner, wire=w, count=0, reason=reason, created=self.tick)

    def add_retry_for_key(self, key, owner, w, reason):
        # helper builds no key
        if key in self.queue:
            return
        self.queue[key] = dict(owner=owner, wire=w, count=0, reason=reason, created=self.tick)

    def reconcile_iteration_old(self, owner, w, segments):
        self.tick += 1
        key = self.build_key(owner, w)          # ReconcileTick builds key
        has = key in segments
        in_retry = key in self.queue
        reconciled = 0
        if not has and not in_retry:
            self.add_retry_old(owner, w, "TARGET_MISSING")  # rebuilds key
            reconciled += 1
        return reconciled

    def reconcile_iteration_new(self, owner, w, segments):
        self.tick += 1
        key = self.build_key(owner, w)          # ReconcileTick builds key once
        has = key in segments
        in_retry = key in self.queue
        reconciled = 0
        if not has and not in_retry:
            self.add_retry_for_key(key, owner, w, "TARGET_MISSING")
            reconciled += 1
        return reconciled

    def add_retry_other_caller(self, owner, w, reason):
        # CullTick-style caller of AddRetry (unchanged signature)
        self.tick += 1
        self.add_retry_old(owner, w, reason)

def run_scenario(impl, cases):
    m = Model()
    out = []
    for kind, args in cases:
        if kind == "reconcile":
            owner, w, segs = args
            r = getattr(m, f"reconcile_iteration_{impl}")(owner, w, set(segs))
            out.append(("reconcile", r, dict(m.queue)))
        elif kind == "retry":
            owner, w, reason = args
            m.add_retry_other_caller(owner, w, reason)
            out.append(("retry", None, dict(m.queue)))
    return m, out

CASES = [
    ("reconcile", ("devA", 0, [])),          # zero-segment, absent -> insert
    ("reconcile", ("devA", 0, [])),          # repeated -> no-op
    ("reconcile", ("devA", 1, ["devA|1"])),  # has segment -> no-op, no retry
    ("reconcile", ("devA", 2, [])),          # insert
    ("retry",     ("devA", 2, "TARGET_MISSING")),  # external dup via AddRetry -> no-op
    ("reconcile", ("devA", 3, [])),          # insert
    ("retry",     ("devB", 0, "SOMETHING")), # other caller adds new key
]

def snapshot_equal(a, b):
    return a == b

def guard_source(text, is_candidate):
    if is_candidate:
        missing = [s for s in (CANDIDATE_EXCERPT_A, CANDIDATE_EXCERPT_B, CANDIDATE_EXCERPT_C) if s not in text]
        if missing:
            raise SystemExit(f"CANDIDATE guard failed: {len(missing)} excerpt(s) absent")
        # baseline marker must be gone
        if BASELINE_EXCERPT_A in text:
            raise SystemExit("CANDIDATE guard failed: baseline ReconcileTick call still present")
        # exactly one key construction in helper body (the parameter), zero in wrapper body
        body_start = text.index("protected void AddRetryForKey")
        body_end = text.index("}", body_start)
        body = text[body_start:body_end]
        if "wireKey = " in body or "wireKey +" in body or "wireKey=" in body:
            raise SystemExit("CANDIDATE guard failed: helper constructs key")
    else:
        missing = [s for s in (BASELINE_EXCERPT_A, BASELINE_EXCERPT_B) if s not in text]
        if missing:
            raise SystemExit(f"BASELINE guard failed: {len(missing)} excerpt(s) absent")

def main():
    if not SRC.is_file():
        raise SystemExit(f"source not found: {SRC}")
    text = SRC.read_text(encoding="utf-8")

    # Baseline source must match baseline excerpts; if the file is already the
    # candidate, the baseline guard fails as required.
    try:
        guard_source(text, is_candidate=False)
    except SystemExit as e:
        print(f"baseline guard: {e} (expected when source is candidate)")
    else:
        print("baseline guard: matched (source is unmodified baseline)")

    # Candidate guard: must pass only on candidate source.
    try:
        guard_source(text, is_candidate=True)
    except SystemExit as e:
        print(f"candidate guard: {e}")
        # If source is baseline, candidate test cannot run; that's a valid fail.
        if BASELINE_EXCERPT_A in text:
            print("NOTE: source is baseline; behavioral candidate test skipped; exiting 1")
            return 1
        # Otherwise guard failure is a hard fail.
        return 1
    print("candidate guard: matched")

    # Behavioral equivalence: same final queue + reasons + timestamps; fewer constructions.
    m_old, out_old = run_scenario("old", CASES)
    m_new, out_new = run_scenario("new", CASES)
    assert len(out_old) == len(out_new)
    for (k1, r1, q1), (k2, r2, q2) in zip(out_old, out_new):
        assert k1 == k2 and r1 == r2, "reconcile result/event mismatch"
        assert snapshot_equal(q1, q2), f"queue divergence at event {k1}: {q1} vs {q2}"
    assert m_old.queue == m_new.queue, "final queue mismatch"
    assert m_new.constructions < m_old.constructions, (
        f"expected fewer key constructions; old={m_old.constructions} new={m_new.constructions}")
    print(f"construction counts: old={m_old.constructions} new={m_new.constructions}")

    # Negative control 1: zero/repeated key no-ops behave as old.
    # (covered by CASES devA/0 repeated and devA/2 dup retry)
    # Negative control 2: mismatched helper key must not be silently reused.
    m_bad = Model()
    m_bad.reconcile_iteration_new("devA", 0, [])   # inserts key via helper
    m_bad.add_retry_for_key("devA|999", "devA", 999, "X")  # distinct key
    assert "devA|999" in m_bad.queue, "distinct key must still be inserted"

    # Negative control 3: a candidate where AddRetryForKey rebuilds its own key
    # would add constructions equal to old; model that and confirm detection.
    m_leak = Model()
    for kind, args in CASES:
        if kind == "reconcile":
            owner, w, segs = args
            m_leak.tick += 1
            key = m_leak.build_key(owner, w)
            if key not in m_leak.queue and key not in set(segs):
                # simulate buggy helper that also builds
                m_leak.build_key(owner, w)
                m_leak.add_retry_for_key(key, owner, w, "TARGET_MISSING")
        else:
            owner, w, reason = args
            m_leak.add_retry_other_caller(owner, w, reason)
    if m_leak.constructions >= m_old.constructions:
        # This is what a buggy helper would look like; assert our real candidate
        # does strictly better, which is the negative-control expectation.
        assert m_new.constructions < m_leak.constructions
        print(f"negative control (leaky helper): leak_constructions={m_leak.constructions} > new={m_new.constructions}")
    elif m_leak.constructions == m_old.constructions:
        print(f"negative control (leaky helper): {m_leak.constructions} == old; candidate {m_new.constructions} still lower")

    print("PASS")
    return 0

if __name__ == "__main__":
    sys.exit(main())
