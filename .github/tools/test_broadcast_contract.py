"""Producer/consumer contracts and stubbed source slices, not DayZ or the Enforce VM."""
import re
import unittest
from pathlib import Path
from types import SimpleNamespace
from enforce_scalar_slice import load
ROOT = Path(__file__).resolve().parents[2]
def body(text, name):
    text = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/', '', text)
    start = re.search(r'\b' + name + r'\([^;\n]*\)\s*\{', text).end()
    pos, depth = start, 1
    while depth:
        depth += (text[pos] == '{') - (text[pos] == '}')
        pos += 1
    return text[start:pos-1]
def block(text, marker):
    start = text.index('{', text.index(marker)) + 1
    pos, depth = start, 1
    while depth:
        depth += (text[pos] == '{') - (text[pos] == '}')
        pos += 1
    return start, pos, text[start:pos-1]
class BroadcastContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = (ROOT/'scripts/5_Mission/LFPG_NetworkManagerImpl.c').read_text(encoding='utf-8')
        cls.client = (ROOT/'scripts/4_World/LFPG_RPCClientHandler.c').read_text(encoding='utf-8')
    def test_client_wire_contract(self):
        self.assertEqual(re.findall(r'ctx.Read\((\w+)\)', body(self.client, 'HandleSyncOwnerWiresV2')), ['ownerDeviceId','low','high','json','generation'])
        self.assertEqual(re.findall(r'ctx.Read\((\w+)\)', body(self.client, 'HandleSyncOwnerWiresDelta')), ['ownerDeviceId','low','high','generation','entryCount','operation','wireJson'])
    def test_producer_fields_and_explicit_recipient(self):
        payloads = {
            'BroadcastOwnerWires':['(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_V2','ownerId','low','high','json','snapshotGeneration'],
            'BroadcastOwnerSnapshot':['(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_V2','snapshot.m_OwnerDeviceId','snapshot.m_OwnerLow','snapshot.m_OwnerHigh','snapshot.m_JSON','snapshot.m_Generation'],
            'BroadcastOwnerWireDelta':['(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_DELTA','ownerId','low','high','generation','entryCount','operations[e]','entryJsons[e]'],
            'BroadcastVanillaWires':['(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_V2','ownerDeviceId','low','high','json','vanillaSnapshotGeneration'],
        }
        for name, fields in payloads.items():
            with self.subTest(name=name):
                code=body(self.server,name)
                self.assertEqual(re.findall(r'rpc.Write\((.*)\);',code),fields)
                self.assertRegex(code,r'PlayerIdentity recipient = \w+.GetIdentity\(\);\s*if \(!recipient\)\s*continue;')
                target='player' if name=='BroadcastOwnerSnapshot' else 'pb'
                self.assertRegex(code,rf'rpc.Send\({target}, LFPG_RPC_CHANNEL, (true|guaranteed|bRpcGuaranteed), recipient\);')
    def test_buffer_lifetime_is_one_broadcast_not_one_recipient(self):
        for name in ['BroadcastOwnerWires','BroadcastOwnerSnapshot','BroadcastOwnerWireDelta','BroadcastVanillaWires']:
            with self.subTest(name=name):
                code=body(self.server,name)
                self.assertIn('ScriptRPC rpc = null;', code)
                self.assertEqual(code.count('new ScriptRPC()'),1)
                start,end,serialization=block(code,'if (!rpc)')
                self.assertIn('new ScriptRPC()',serialization)
                self.assertNotIn('rpc.Write',code[:start]+code[end:])
                self.assertNotIn('rpc.Send',serialization)
                self.assertNotIn('rpc.Reset',code)
                self.assertNotIn('rpc = null;',code[code.index('m_ReusableBroadcastPlayers.Count()'):])
                self.assertLess(code.index('if (!recipient)'),start)

class Players(list):
    """An allocated Enforce array is non-null even when empty."""
    Clear = list.clear
    Insert = list.append

    def __bool__(self):
        return True

    def Find(self, target):
        return self.index(target) if target in self else -1

    def Copy(self, source):
        self[:] = source


class ReplayRoster(unittest.TestCase):
    def setUp(self):
        server = (ROOT / 'scripts/5_Mission/LFPG_NetworkManagerImpl.c').read_text(encoding='utf-8')
        self.roster = [object() for _ in range(64)]
        self.scans = 0
        self.state = SimpleNamespace(
            m_FullSyncReplayActive=False, m_FullSyncPlayer=self.roster[-1],
            m_ReusableBroadcastPlayers=Players(), m_ReusableBroadcastBatchPlayers=Players(),
            m_ActiveBroadcastBatchPlayers=None,
        )

        def get_players(dest):
            self.scans += 1
            dest.extend(self.roster)

        # Execute the loader and the synchronous replay scope up to selection
        # of the next player. Bind field assignments to the same manager stub.
        def bind(code, stubs):
            code = re.sub(r'\bm_', 'manager.m_', code)
            return load('void Run() {' + code + '}', 'Run', ['manager'], stubs)

        self.fetch = bind(body(server, 'LFPG_LoadBroadcastPlayers'),
                          {'g_Game': SimpleNamespace(GetPlayers=get_players)})
        scope = body(server, 'LFPG_StartNextFullSync').split('while (', 1)[0]
        self.start = bind(scope, {'FlushDeferredBroadcasts': self.flush})
        self.rows = []
        self.deferred = 24

    def flush(self):
        for _ in range(self.deferred):
            self.fetch(self.state)
            self.rows.append(list(self.state.m_ReusableBroadcastPlayers))
            # The vanilla distance filter may remove the player from this row.
            self.state.m_ReusableBroadcastPlayers.Clear()

    def test_only_joiner_is_considered_and_next_broadcast_is_normal(self):
        self.start(self.state)
        self.assertEqual(self.scans, 1)
        self.assertEqual(self.rows, [[self.roster[-1]]] * 24)
        self.assertIsNone(self.state.m_ActiveBroadcastBatchPlayers)
        self.assertEqual(self.state.m_ReusableBroadcastBatchPlayers, [])
        self.fetch(self.state)
        self.assertEqual(self.state.m_ReusableBroadcastPlayers, self.roster)
        self.assertEqual(self.scans, 2)

    def test_departed_player_is_not_reintroduced_or_requeried(self):
        self.roster.pop()
        self.start(self.state)
        self.assertEqual(self.scans, 1)
        self.assertEqual(self.rows, [[]] * 24)

    def test_empty_flush_does_not_enumerate_players(self):
        self.deferred = 0
        self.start(self.state)
        self.assertEqual(self.scans, 0)
        self.assertIsNone(self.state.m_ActiveBroadcastBatchPlayers)

    def test_missing_player_does_not_leak_into_next_replay(self):
        self.state.m_FullSyncPlayer = None
        self.start(self.state)
        self.assertEqual(self.scans, 0)
        self.assertEqual(self.rows, [[]] * 24)
        self.rows.clear()
        self.state.m_FullSyncPlayer = self.roster[0]
        self.start(self.state)
        self.assertEqual(self.scans, 1)
        self.assertEqual(self.rows, [[self.roster[0]]] * 24)

    def test_nested_replay_borrows_but_does_not_clear_normal_batch(self):
        batch = self.state.m_ReusableBroadcastBatchPlayers
        batch.extend(self.roster)
        self.state.m_ActiveBroadcastBatchPlayers = batch
        self.start(self.state)
        self.assertEqual(self.scans, 0)
        self.assertIs(self.state.m_ActiveBroadcastBatchPlayers, batch)
        self.assertEqual(batch, self.roster)


if __name__=='__main__':
    unittest.main()
