# .github/tools/test_canvas_producer_gate.py
import pathlib
import unittest

# Pinned source (c07e50973dc3515f5324c8babe36cfa256229d9f) lives at repo root.
ROOT = pathlib.Path(__file__).resolve().parents[2]
MISSION = ROOT / "scripts" / "5_Mission" / "LFPG_MissionInit.c"

OLD_LINE = "bool cableProducerActive = (renderer && renderer.HasRenderableWires());"
NEW_LINE = "bool cableProducerActive = (renderer && renderer.HasRenderableWires() && !LFPG_Cable3D.Is3D());"


def _source_lines():
    return MISSION.read_text(encoding="utf-8").splitlines()


def _extract_assignments(lines):
    """Return the three producer local declarations (stripped), found by their
    own line shapes, not by counting Is3D anywhere in the file."""
    out = {}
    for ln in lines:
        s = ln.strip()
        if s.startswith("bool cableProducerActive ="):
            out["cable"] = out.get("cable", []) + [s]
        elif s.startswith("bool laserProducerActive ="):
            out["laser"] = out.get("laser", []) + [s]
        elif s.startswith("bool canvasProducerActive ="):
            out["canvas"] = out.get("canvas", []) + [s]
    return out


def _gate_from_cable_line(cable_line):
    """Independent behavioral model of the one allowed cable gate form.
    Returns a callable (renderer, wires, is_3d) -> bool, or None if the line
    is not the exact expected form. The model is written from source semantics,
    not parsed from the line's punctuation."""
    if cable_line == NEW_LINE:
        def gate(renderer, wires, is_3d):
            return bool(renderer and wires and not is_3d)
        return gate
    if cable_line == OLD_LINE:
        def gate(renderer, wires, is_3d):
            return bool(renderer and wires)
        return gate
    return None


# Explicit expected truth table, independent of the gate formula.
# (renderer, wires, is_3d) -> expected cableProducerActive
CABLE_TRUTH = [
    (True, True, False, True),    # 2D, renderer + wires -> active producer
    (True, True, True, False),    # 3D -> must be false
    (True, False, False, False),  # no wires
    (True, False, True, False),   # no wires, 3D
    (False, True, False, False),  # no renderer
    (False, True, True, False),   # no renderer, 3D
    (False, False, False, False),
    (False, False, True, False),
]


class SourceGateTest(unittest.TestCase):
    def test_exact_cable_assignment_and_unchanged_producers(self):
        lines = _source_lines()
        assigns = _extract_assignments(lines)

        cable = assigns.get("cable", [])
        self.assertEqual(len(cable), 1, f"expected one cableProducerActive line, got {cable}")
        self.assertEqual(cable[0], NEW_LINE)

        laser = assigns.get("laser", [])
        self.assertEqual(len(laser), 1, f"expected one laserProducerActive line, got {laser}")
        self.assertEqual(
            laser[0],
            "bool laserProducerActive = (laserR && laserR.HasActiveBeams());",
        )

        canvas = assigns.get("canvas", [])
        self.assertEqual(len(canvas), 1, f"expected one canvasProducerActive line, got {canvas}")
        self.assertEqual(
            canvas[0],
            "bool canvasProducerActive = (!skipCameraOps && (cableProducerActive || laserProducerActive || isActive));",
        )

    def test_cable_truth_table_independent(self):
        lines = _source_lines()
        assigns = _extract_assignments(lines)
        cable = assigns.get("cable", [])
        self.assertEqual(len(cable), 1)
        gate = _gate_from_cable_line(cable[0])
        self.assertIsNotNone(gate, f"unexpected cableProducerActive line: {cable[0]!r}")
        for renderer, wires, is_3d, expected in CABLE_TRUTH:
            with self.subTest(renderer=renderer, wires=wires, is_3d=is_3d):
                self.assertIs(gate(renderer, wires, is_3d), expected)

    def test_transitions_around_mode_flip(self):
        """Independent transition check: with renderer+wires, leaving 3D for 2D
        flips false->true and entering 3D flips true->false; with no wires it
        stays false; unrelated booleans do not flip it back."""
        lines = _source_lines()
        assigns = _extract_assignments(lines)
        cable = assigns.get("cable", [])
        self.assertEqual(len(cable), 1)
        gate = _gate_from_cable_line(cable[0])
        self.assertIsNotNone(gate)

        cases = [
            (True, True, True, False),
            (True, False, False, False),
            (False, True, False, False),
            (False, False, False, False),
        ]
        for renderer, wires, expected_2d, expected_3d in cases:
            with self.subTest(renderer=renderer, wires=wires):
                self.assertIs(gate(renderer, wires, False), expected_2d)
                self.assertIs(gate(renderer, wires, True), expected_3d)
                self.assertIs(gate(renderer, wires, False), expected_2d)

        # Other producers keep canvas alive regardless of cable and mode:
        # canvas = (!skip && (cable || laser || isActive)); cable=false must not
        # force canvas false when laser or isActive is true.
        # This is a static check of the unchanged canvas expression.
        canvas_line = assigns["canvas"][0]
        self.assertIn("laserProducerActive || isActive", canvas_line)


class RejectedGatesTest(unittest.TestCase):
    """Prove the truth table rejects baseline, inverted, and overbroad gates
    by running the same CABLE_TRUTH table against alternative definitions."""

    def test_reject_baseline(self):
        gate = lambda r, w, is_3d: bool(r and w)
        self.assertTrue({(r, w, d) for r, w, d, e in CABLE_TRUTH if gate(r, w, d) != e})

    def test_reject_inverted_gate(self):
        gate = lambda r, w, is_3d: bool(r and w and is_3d)
        self.assertTrue(any(gate(r, w, d) != e for r, w, d, e in CABLE_TRUTH))

    def test_reject_overbroad_cable_or_3d(self):
        # Overbroad: keeps 2D producer alive in 3D when laser/isActive in play
        gate = lambda r, w, is_3d: bool(r and (w or is_3d))
        self.assertTrue(any(gate(r, w, d) != e for r, w, d, e in CABLE_TRUTH))
        # Overbroad: drops the Is3D condition
        gate2 = lambda r, w, is_3d: bool(r and w)
        self.assertTrue(any(gate2(r, w, d) != e for r, w, d, e in CABLE_TRUTH))


if __name__ == "__main__":
    unittest.main()
