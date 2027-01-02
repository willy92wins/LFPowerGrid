"""Offline source-slice test for LFPG_CalcFuelRecursive (issue #173).

Runs the real function body from scripts/4_World/LFPG_Furnace.c against a stub
item/inventory model. Two things are pinned:

- parity: the same fuel total and the same cargo-before-attachments walk as a
  plain Python model, including null cargo/attachment entries, items with no
  inventory, the same object reachable twice and an engine that hands out a
  fresh inventory wrapper on every lookup;
- lookups: one item.GetInventory() per inventory-bearing visit, both for dense
  and sparse shapes. The previous shape (one lookup before cargo, then one per
  AttachmentCount plus one per attachment edge) is reproduced by textual
  mutation of the same slice and must stay strictly above it.

Does not execute Enforce: native call cost, refcounting and handle lifetime
belong to DayZ. The vanilla entity script caches the handle the same way
(EntityAI.GetAttachmentByType: `GameInventory inventory = GetInventory();` then
`inventory.AttachmentCount()` / `inventory.GetAttachmentFromIndex(i)`), which is
the idiom this function now follows.
"""
from pathlib import Path
import unittest

from enforce_scalar_slice import method, scalar_function

ROOT = Path(__file__).resolve().parents[2]
FURNACE = ROOT / "scripts/4_World/LFPG_Furnace.c"

# Declarations whose types the scalar slice does not know. Dropping only the
# type keeps the assignment and the receiver, so the statements are the real
# ones.
REWRITES = [
    ("LFPG_FurnaceFuelConfig fuelConfig =", "fuelConfig ="),
    ("GameInventory inv =", "inv ="),
    ("CargoBase cargo =", "cargo ="),
]

# The two lines this issue touches, put back the way they were.
BASELINE = [
    ("inv.AttachmentCount()", "item.GetInventory().AttachmentCount()"),
    ("inv.GetAttachmentFromIndex(ai)", "item.GetInventory().GetAttachmentFromIndex(ai)"),
]

# itemSize w*h (area) and canBeSplit, as LFPG_GetFuelConfig reads them.
AREAS = {
    "Container": (9, False),
    "Crate": (16, False),
    "Vest": (6, False),
    "Apple": (1, False),
    "Ammo": (1, True),
    "Stone": (1, True),
}


class Cargo:
    def __init__(self, items):
        self.items = list(items)
        self.get_item_calls = 0

    def GetItemCount(self):
        return len(self.items)

    def GetItem(self, index):
        self.get_item_calls = self.get_item_calls + 1
        return self.items[index]


class Inventory:
    def __init__(self, cargo, attachments):
        self.cargo = cargo
        self.attachments = list(attachments)
        self.attachment_count_calls = 0
        self.attachment_get_calls = 0

    def GetCargo(self):
        return self.cargo

    def AttachmentCount(self):
        self.attachment_count_calls = self.attachment_count_calls + 1
        return len(self.attachments)

    def GetAttachmentFromIndex(self, index):
        self.attachment_get_calls = self.attachment_get_calls + 1
        return self.attachments[index]


class View:
    """Fresh wrapper per lookup, same underlying data."""

    def __init__(self, data):
        self.data = data

    def GetCargo(self):
        return self.data.cargo

    def AttachmentCount(self):
        return len(self.data.attachments)

    def GetAttachmentFromIndex(self, index):
        return self.data.attachments[index]


class Item:
    def __init__(self, type_name, quantity, data, churn):
        self.type_name = type_name
        self.quantity = quantity
        self.data = data
        self.churn = churn
        self.lookups = 0
        self.quantity_reads = 0
        self.log = None

    def GetType(self):
        return self.type_name

    def GetQuantity(self):
        self.quantity_reads = self.quantity_reads + 1
        return self.quantity

    def GetInventory(self):
        self.lookups = self.lookups + 1
        if self.log is not None:
            self.log.append(self.type_name)
        if self.data is None:
            return None
        if self.churn:
            return View(self.data)
        return self.data


def node(type_name, quantity=1, cargo=None, attachments=None, churn=False):
    data = None
    if cargo is not None or attachments is not None:
        data = Inventory(Cargo(cargo or []), attachments or [])
    return Item(type_name, quantity, data, churn)


class Config:
    """Stands in for LFPG_FurnaceFuelConfig as LFPG_GetFuelConfig returns it."""

    def __init__(self, type_name):
        area, split = AREAS.get(type_name, (0, False))
        self.m_Area = area
        self.m_CanBeSplit = split


def slice_run(rewrites=None):
    source = FURNACE.read_text(encoding="utf-8")
    body = method(source, "LFPG_CalcFuelRecursive")
    for old, new in REWRITES:
        body = body.replace(old, new)
    for old, new in rewrites or []:
        body = body.replace(old, new)
    environment = {
        "__builtins__": {},
        "range": range,
        "LFPG_GetFuelConfig": Config,
    }
    compiled = scalar_function(body, ["item"])
    exec(compile(compiled, "<source-slice:LFPG_CalcFuelRecursive>", "exec"), environment)
    environment["LFPG_CalcFuelRecursive"] = environment["run"]
    return environment["run"]


def oracle(item):
    """Plain Python model of the documented arithmetic and walk order."""
    if item is None:
        return 0
    area, split = AREAS.get(item.type_name, (0, False))
    qty = 1
    if split and item.quantity > 1:
        qty = item.quantity
    fuel = area * qty
    data = item.data
    if data is None:
        return fuel
    if data.cargo is not None:
        for child in data.cargo.items:
            fuel = fuel + oracle(child)
    for attachment in data.attachments:
        fuel = fuel + oracle(attachment)
    return fuel


def walk_log(item, log):
    """Type names in the order the documented walk visits them."""
    if item is None:
        return
    log.append(item.type_name)
    data = item.data
    if data is None:
        return
    if data.cargo is not None:
        for child in data.cargo.items:
            walk_log(child, log)
    for attachment in data.attachments:
        walk_log(attachment, log)


def census(item, totals):
    """Count visits, inventory-bearing visits and attachment edges."""
    if item is None:
        return
    totals["visits"] = totals["visits"] + 1
    data = item.data
    if data is None:
        return
    totals["inventory_nodes"] = totals["inventory_nodes"] + 1
    totals["edges"] = totals["edges"] + len(data.attachments)
    if data.cargo is not None:
        for child in data.cargo.items:
            census(child, totals)
    for attachment in data.attachments:
        census(attachment, totals)


def items(root):
    found = []
    pending = [root]
    while pending:
        item = pending.pop(0)
        if item is None or item in found:
            continue
        found.append(item)
        if item.data is None:
            continue
        if item.data.cargo is not None:
            pending.extend(item.data.cargo.items)
        pending.extend(item.data.attachments)
    return found


def lookups(root):
    return sum(item.lookups for item in items(root))


def reset(root):
    for item in items(root):
        item.lookups = 0
        item.quantity_reads = 0


def sparse_tree(churn=False):
    """Few containers, no cargo: the shape where attachments dominate."""
    apple = node("Apple", 1, churn=churn)
    ammo = node("Ammo", 5, churn=churn)
    vest = node("Vest", 1, attachments=[apple, None, ammo], churn=churn)
    stone = node("Stone", 3, churn=churn)
    root = node("Container", 1, attachments=[vest, stone, None], churn=churn)
    return root


def dense_tree(churn=False):
    """Nested cargo and attachments, many edges per inventory."""
    leaf_a = node("Apple", 1, churn=churn)
    leaf_b = node("Stone", 2, churn=churn)
    inner = node("Crate", 1, cargo=[leaf_a, None, leaf_b],
                 attachments=[node("Ammo", 10, churn=churn)], churn=churn)
    mid_crate = node("Crate", 1, cargo=[inner, leaf_a], attachments=[None], churn=churn)
    vest = node("Vest", 1, cargo=[], attachments=[leaf_b, node("Apple", 1, churn=churn)], churn=churn)
    box = node("Container", 1, cargo=[mid_crate, vest], attachments=[vest], churn=churn)
    return box


class FurnaceFuelLookup(unittest.TestCase):
    def check_parity(self, root):
        expected = oracle(root)
        run = slice_run()
        reset(root)
        self.assertEqual(run(root), expected)

    def test_sparse_parity(self):
        self.check_parity(sparse_tree())

    def test_dense_parity(self):
        self.check_parity(dense_tree())

    def test_walk_order_cargo_before_attachments(self):
        for tree in (dense_tree, sparse_tree):
            root = tree()
            log = []
            for item in items(root):
                item.log = log
            expected = []
            walk_log(root, expected)
            self.assertEqual(slice_run()(root), oracle(root))
            self.assertEqual(log, expected)

    def test_churning_handle_parity(self):
        # An engine that hands out a new wrapper per lookup still yields the
        # same total: the slice reads one live handle for the whole visit.
        self.check_parity(sparse_tree(churn=True))
        self.check_parity(dense_tree(churn=True))

    def test_null_root_is_zero(self):
        self.assertEqual(slice_run()(None), 0)

    def test_item_without_inventory_returns_own_fuel_only(self):
        item = node("Apple", 1)
        self.assertIsNone(item.data)
        run = slice_run()
        self.assertEqual(run(item), 1)
        self.assertEqual(item.lookups, 1)

    def test_shared_object_is_visited_twice(self):
        # No memoisation: the same item reachable from cargo and attachment
        # counts twice, as before.
        leaf = node("Ammo", 4)
        root = node("Container", 1, cargo=[leaf], attachments=[leaf])
        self.assertEqual(slice_run()(root), oracle(root))
        self.assertEqual(leaf.lookups, 2)

    def test_quantity_read_only_for_splittable_types(self):
        run = slice_run()
        ammo = node("Ammo", 7)
        apple = node("Apple", 1)
        root = node("Container", 1, cargo=[ammo, apple])
        run(root)
        self.assertGreaterEqual(ammo.quantity_reads, 1)
        self.assertEqual(apple.quantity_reads, 0)

    def test_one_inventory_lookup_per_inventory_node_dense(self):
        root = dense_tree()
        totals = {"visits": 0, "inventory_nodes": 0, "edges": 0}
        census(root, totals)
        run = slice_run()
        reset(root)
        run(root)
        self.assertEqual(lookups(root), totals["visits"])
        self.assertLess(lookups(root), totals["visits"] + totals["inventory_nodes"] + totals["edges"])

    def test_one_inventory_lookup_per_inventory_node_sparse(self):
        root = sparse_tree()
        totals = {"visits": 0, "inventory_nodes": 0, "edges": 0}
        census(root, totals)
        run = slice_run()
        reset(root)
        run(root)
        self.assertEqual(lookups(root), totals["visits"])

    def test_baseline_shape_performs_more_lookups(self):
        # The previous text is rebuilt from the current one by mutation, so
        # this proves the reduction comes from dropping the extra lookups and
        # not from the model.
        for tree in (dense_tree, sparse_tree):
            root = tree()
            totals = {"visits": 0, "inventory_nodes": 0, "edges": 0}
            census(root, totals)
            baseline = slice_run(BASELINE)
            reset(root)
            self.assertEqual(baseline(root), oracle(root))
            measured = lookups(root)
            self.assertEqual(measured, totals["inventory_nodes"] + totals["edges"] + totals["visits"])
            reset(root)
            slice_run()(root)
            self.assertEqual(lookups(root), totals["visits"])
            self.assertGreater(measured, totals["visits"])

    def test_negative_reintroduced_lookup_is_caught(self):
        mutant = [("inv.AttachmentCount()", "item.GetInventory().AttachmentCount()")]
        root = dense_tree()
        totals = {"visits": 0, "inventory_nodes": 0, "edges": 0}
        census(root, totals)
        reset(root)
        slice_run(mutant)(root)
        self.assertGreater(lookups(root), totals["visits"])
        self.assertEqual(lookups(root), totals["visits"] + totals["inventory_nodes"])


if __name__ == "__main__":
    unittest.main()
