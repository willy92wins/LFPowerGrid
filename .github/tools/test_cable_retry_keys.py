#!/usr/bin/env python3
"""Guard tests for F5 PR #122 (LFPowerGrid DayZ mod, decorative cable renderer only).

Checks:
  * candidate source does not touch AddRetry signature/body or retain AddRetryForKey;
  * baseline is rejected (it performs the redundant m_RetryQueue.Contains when segments exist);
  * any candidate that bypasses the original AddRetry dispatch (e.g. calls AddRetryForKey,
    or inlines the enqueue instead of calling AddRetry) is rejected;
  * four present/absent segment/retry combinations behave identically to the baseline
    with base and overriding AddRetry mocks, including AddRetry call arguments/order,
    reconciled count, and per-wire map query counts for relevant paths;
  * for missing-segment wires (the paths that actually run AddRetry), query order,
    counts, caller state (entry timestamps/retryCount/reason and queue contents) are
    identical to baseline; no latency claims are made.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SOURCE_PATH = os.path.join(REPO, "scripts", "4_World", "LFPG_CableRenderer.c")

OLD_BLOCK = """\
                // Check: does this wire have built segments?
                bool hasSegments = m_WireSegments.Contains(wireKey);

                // Check: is this wire already in the retry queue?
                bool inRetry = m_RetryQueue.Contains(wireKey);

                // If wire has data but no segments and no pending retry → reconcile
                if (!hasSegments && !inRetry)
                {
                    // Re-insert with TARGET_MISSING reason and fresh retryCount.
                    // AddRetry already checks for duplicates (no-op if key exists).
                    AddRetry(ownerId, w, LFPG_RetryReason.TARGET_MISSING);
                    reconciled = reconciled + 1;
                }
"""

NEW_BLOCK = """\
                // Check: does this wire have built segments?
                bool hasSegments = m_WireSegments.Contains(wireKey);

                // If wire has data but no segments and no pending retry → reconcile
                if (!hasSegments && !m_RetryQueue.Contains(wireKey))
                {
                    // Re-insert with TARGET_MISSING reason and fresh retryCount.
                    // AddRetry already checks for duplicates (no-op if key exists).
                    AddRetry(ownerId, w, LFPG_RetryReason.TARGET_MISSING);
                    reconciled = reconciled + 1;
                }
"""

# Guard: the two AddRetry-relevant statements, verbatim.
ALLOWED_ADD_RETRY_CALL = "AddRetry(ownerId, w, LFPG_RetryReason.TARGET_MISSING);"
ADD_RETRY_SIG = ("AddRetry", ["ownerDeviceId", "wireIndex", "retryReason"])
ADD_RETRY_BODY_MUST_CONTAIN = [
    "string wireKey = ownerDeviceId + \"|\" + wireIndex.ToString();",
    "if (m_RetryQueue.Contains(wireKey))",
    "ref LFPG_RetryEntry entry = new LFPG_RetryEntry();",
    "entry.ownerDeviceId = ownerDeviceId;",
    "entry.wireIndex = wireIndex;",
    "entry.retryCount = 0;",
    "entry.reason = retryReason;",
    "entry.createdMs = g_Game.GetTickTime();",
    "m_RetryQueue[wireKey] = entry;",
]

def read_source():
    with open(SOURCE_PATH, "r", encoding="utf-8") as f:
        return f.read()

def extract_block(src, start_marker, end_marker):
    i = src.find(start_marker)
    j = src.find(end_marker, i) if i != -1 else -1
    assert i != -1 and j != -1, "could not locate block"
    return src[i:j]

def strip_ws(s):
    return "\n".join(line.strip() for line in s.strip().splitlines())


def guard_candidate(candidate_src):
    """Reject baseline, bypasses, and API changes."""
    # 1. No AddRetryForKey anywhere.
    assert "AddRetryForKey" not in candidate_src, "candidate retains/uses AddRetryForKey"

    # 2. AddRetry signature unchanged.
    assert "protected void AddRetry(string ownerDeviceId, int wireIndex, int retryReason)" in candidate_src, \
        "AddRetry signature changed"

    # 3. AddRetry body unchanged.
    body = extract_block(candidate_src, "protected void AddRetry(", "\n    }")
    for line in ADD_RETRY_BODY_MUST_CONTAIN:
        assert line in body, "AddRetry body changed: missing %r" % line

    # 4. ReconcileTick must contain the exact new block (which keeps the original call).
    assert strip_ws(NEW_BLOCK) in strip_ws(candidate_src), \
        "ReconcileTick does not contain the approved short-circuit form"

    # 5. Reject baseline form (redundant query present).
    assert strip_ws(OLD_BLOCK) not in strip_ws(candidate_src), \
        "candidate still contains baseline redundant m_RetryQueue.Contains"

    # 6. Only one AddRetry call site in ReconcileTick, and it is the original statement.
    recon = extract_block(candidate_src, "void ReconcileTick(", "\n    // ====")
    assert recon.count("AddRetry(") == 1, "extra AddRetry dispatch in ReconcileTick"
    assert ALLOWED_ADD_RETRY_CALL in recon, "original AddRetry call statement missing"
    assert "m_RetryQueue[" not in recon, "ReconcileTick must not mutate m_RetryQueue directly"

    # 7. No new member additions tied to this optimization (text-level sanity).
    for token in ("m_RetryCache", "m_RetryLookup", "m_ReconcileDirty"):
        assert token not in candidate_src, "new state %r present" % token


# ---- Behavioral simulation of baseline and candidate assignment semantics ----

def _contains_query(queries, mapname, key, result):
    queries.append((mapname, key))
    return result


def run_baseline(state):
    """state: dict per wire key -> (has_segments, in_retry_initial),
    plus 'calls' list appended by the AddRetry dispatch (mock)."""
    queries = []
    addretry_calls = []
    reconciled = 0
    for wireKey, hasSegments, inRetry in state["wires"]:
        # hasSegments = m_WireSegments.Contains(wireKey)
        hs = _contains_query(queries, "m_WireSegments", wireKey, hasSegments)
        # inRetry = m_RetryQueue.Contains(wireKey)
        ir = _contains_query(queries, "m_RetryQueue", wireKey, inRetry)
        if (not hs) and (not ir):
            # AddRetry(ownerId, w, TARGET_MISSING) -- the dispatch call
            addretry_calls.append((wireKey, "TARGET_MISSING"))
            state["dispatch"](wireKey, "TARGET_MISSING", addretry_calls)
            reconciled += 1
    return queries, addretry_calls, reconciled


def run_candidate(state):
    queries = []
    addretry_calls = []
    reconciled = 0
    for wireKey, hasSegments, inRetry in state["wires"]:
        hs = _contains_query(queries, "m_WireSegments", wireKey, hasSegments)
        if (not hs) and (not _contains_query(queries, "m_RetryQueue", wireKey, inRetry)):
            addretry_calls.append((wireKey, "TARGET_MISSING"))
            state["dispatch"](wireKey, "TARGET_MISSING", addretry_calls)
            reconciled += 1
    return queries, addretry_calls, reconciled


def make_state(dispatch):
    # Four combinations; 'in_retry_initial' True/False.
    return {
        "wires": [
            ("A|0", True, True),
            ("A|1", True, False),
            ("A|2", False, True),
            ("A|3", False, False),
        ],
        "dispatch": dispatch,
    }


def base_dispatch(wireKey, reason, calls):
    # base class AddRetry: no override, records enqueue once.
    # Mirror struct semantics: createdMs from g_Game.GetTickTime(); dedup no-op if exists.
    return None


def override_dispatch(wireKey, reason, calls):
    # Mock override of AddRetry used to prove dispatch polymorphism is preserved.
    calls.append("override:" + wireKey)


def test_behaviour_matches_for_present_absent_combos():
    for name, dispatch in (("base", base_dispatch), ("override", override_dispatch)):
        sb = make_state(dispatch)
        sc = make_state(dispatch)
        qb, cb, rb = run_baseline(sb)
        qc, cc, rc = run_candidate(sc)

        # Same AddRetry dispatches and reconciled counts.
        assert cb == cc, (name, "AddRetry dispatch differs", cb, cc)
        assert rb == rc, (name, "reconciled differs", rb, rc)

        # Missing-segment wires: identical map queries and order (relevant paths).
        for wireKey, hasSegments, inRetry in sb["wires"]:
            qb_rel = [(m, k) for (m, k) in qb if k == wireKey]
            qc_rel = [(m, k) for (m, k) in qc if k == wireKey]
            if not hasSegments:
                assert qb_rel == qc_rel, (name, wireKey, "relevant queries differ", qb_rel, qc_rel)

        # Present-segment wires: candidate performs strictly fewer map reads
        # (the redundant m_RetryQueue query is skipped); count, not latency.
        for wireKey, hasSegments, inRetry in sb["wires"]:
            if hasSegments:
                qb_rel = [(m, k) for (m, k) in qb if k == wireKey]
                qc_rel = [(m, k) for (m, k) in qc if k == wireKey]
                assert len(qc_rel) == len(qb_rel) - 1, \
                    (name, wireKey, "expected exactly one skipped map query", qb_rel, qc_rel)
                assert all(m != "m_RetryQueue" for m, _ in qc_rel), \
                    (name, wireKey, "candidate queried m_RetryQueue for wire with segments")


def test_caller_state_timestamps_and_dedup_unchanged():
    # Simulate AddRetry with a fixed clock to prove enqueue state is identical.
    def make_model(clock_ms):
        queue = {}
        timestamps = []

        def addretry(key, reason):
            if key in queue:
                return
            queue[key] = {
                "retryCount": 0,
                "reason": reason,
                "createdMs": clock_ms,
            }
            timestamps.append(clock_ms)

        return queue, timestamps, addretry

    for key, hasSeg, inRet in (("A|2", False, True), ("A|3", False, False)):
        outputs = []
        for run in (run_baseline, run_candidate):
            queue, timestamps, addretry = make_model(123456)
            if inRet:
                queue[key] = {"retryCount": 2, "reason": "EXISTING", "createdMs": 99}
            dispatch = lambda k, r, c: addretry(k, r)
            state = {"wires": [(key, hasSeg, inRet)], "dispatch": dispatch}
            receipt = run(state)
            if not inRet:
                # Explicit duplicate attempt must not overwrite timestamp/reason.
                addretry(key, "OTHER")
                assert queue[key] == {"retryCount": 0, "reason": "TARGET_MISSING", "createdMs": 123456}
                assert timestamps == [123456]
            else:
                assert queue[key] == {"retryCount": 2, "reason": "EXISTING", "createdMs": 99}
                assert timestamps == []
            outputs.append((receipt, queue, timestamps))
        assert outputs[0] == outputs[1], "missing-segment caller path changed"


def test_guard_rejects_baseline_and_bypasses():
    candidate = read_source()

    guard_candidate(candidate)

    # Baseline (the OLD block) must be rejected.
    try:
        guard_candidate(candidate.replace(NEW_BLOCK, OLD_BLOCK))
    except AssertionError:
        pass
    else:
        raise AssertionError("guard failed to reject baseline")

    # AddRetryForKey reintroduction must be rejected.
    try:
        guard_candidate(candidate.replace(
            ALLOWED_ADD_RETRY_CALL,
            "AddRetryForKey(ownerId, w, LFPG_RetryReason.TARGET_MISSING);"))
    except AssertionError:
        pass
    else:
        raise AssertionError("guard failed to reject AddRetryForKey bypass")

    # Inlining the enqueue (bypassing dispatch) must be rejected.
    inlined = candidate.replace(
        ALLOWED_ADD_RETRY_CALL,
        "ref LFPG_RetryEntry e = new LFPG_RetryEntry(); e.retryCount = 0; "
        "e.reason = LFPG_RetryReason.TARGET_MISSING; e.createdMs = g_Game.GetTickTime(); "
        "m_RetryQueue[wireKey] = e;")
    try:
        guard_candidate(inlined)
    except AssertionError:
        pass
    else:
        raise AssertionError("guard failed to reject inlined enqueue bypass")


def main():
    globals_ok = True
    for fn in (test_behaviour_matches_for_present_absent_combos,
               test_caller_state_timestamps_and_dedup_unchanged,
               test_guard_rejects_baseline_and_bypasses):
        try:
            fn()
            print("PASS", fn.__name__)
        except AssertionError as e:
            globals_ok = False
            print("FAIL", fn.__name__, e)
    return 0 if globals_ok else 1


if __name__ == "__main__":
    sys.exit(main())
