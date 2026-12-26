"""Producer/consumer contracts and stubbed source slices, not DayZ or the Enforce VM."""
import re
import unittest
from pathlib import Path
from types import SimpleNamespace
from enforce_scalar_slice import load
from test_wire_json_chunks import (
    Ctx, EStr, compile_read, compile_write, const_int, const_str, declarations, payload)
ROOT = Path(__file__).resolve().parents[2]
V2 = '(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_V2'
DELTA = '(int)LFPG_RPC_SubId.SYNC_OWNER_WIRES_DELTA'
# 'chunked x': x goes through LFPG_WireHelper.WriteWireJSONChunked / ReadWireJSON.
BROADCASTS = {
    'BroadcastOwnerWires':[V2,'ownerId','low','high','chunked json','snapshotGeneration'],
    'BroadcastOwnerSnapshot':[V2,'snapshot.m_OwnerDeviceId','snapshot.m_OwnerLow','snapshot.m_OwnerHigh','chunked snapshot.m_JSON','snapshot.m_Generation'],
    'BroadcastOwnerWireDelta':[DELTA,'ownerId','low','high','generation','entryCount','operations[e]','chunked entryJsons[e]'],
    'BroadcastVanillaWires':[V2,'ownerDeviceId','low','high','chunked json','vanillaSnapshotGeneration'],
}
UNICASTS = {
    'SendVanillaWiresTo':[V2,'ownerDeviceId','low','high','chunked json','vanillaUnicastGeneration'],
    'LFPG_SendFullSyncOwner':[V2,'devId','low','high','chunked json','generation'],
    'SendEmptyDeviceCableStateTo':[V2,'deviceId','low','high','chunked json','emptyGeneration'],
    'SendOwnerBlobTo':[V2,'ownerId','low','high','chunked json','ownerGeneration'],
}
PRODUCERS = {**BROADCASTS, **UNICASTS}
WRITE = r'(rpc\.Write|LFPG_WireHelper\.WriteWireJSONChunked)\((?:rpc, )?(.*)\);'
READ = r'(ctx\.Read|LFPG_WireHelper\.ReadWireJSON)\((?:ctx, )?(\w+)\)'
def fields(pattern, code):
    """Serialized fields in order; the plain string and the chunked one never look alike."""
    return [('chunked ' if 'WireHelper' in call else '') + field for call, field in re.findall(pattern, code)]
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
        self.assertEqual(fields(READ, body(self.client, 'HandleSyncOwnerWires')), ['ownerDeviceId','low','high','chunked json'])
        self.assertEqual(fields(READ, body(self.client, 'HandleSyncOwnerWiresV2')), ['ownerDeviceId','low','high','chunked json','generation'])
        self.assertEqual(fields(READ, body(self.client, 'HandleSyncOwnerWiresDelta')), ['ownerDeviceId','low','high','generation','entryCount','operation','chunked wireJson'])
    def test_unicast_producer_fields(self):
        for name, expected in UNICASTS.items():
            with self.subTest(name=name):
                self.assertEqual(fields(WRITE, body(self.server, name)), expected)
    def test_no_wire_sync_producer_is_unlisted(self):
        source = ''.join(path.read_text(encoding='utf-8') for path in sorted((ROOT/'scripts').rglob('*.c')))
        written = re.findall(r'\.Write\((\(int\)LFPG_RPC_SubId\.SYNC_OWNER_WIRES\w*)\)', source)
        self.assertEqual(sorted(written), sorted(expected[0] for expected in PRODUCERS.values()))
    def test_producer_fields_and_explicit_recipient(self):
        for name, expected in BROADCASTS.items():
            with self.subTest(name=name):
                code=body(self.server,name)
                self.assertEqual(fields(WRITE, code),expected)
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
                self.assertEqual(fields(WRITE, code[:start]+code[end:]),[])
                self.assertNotIn('rpc.Send',serialization)
                self.assertNotIn('rpc.Reset',code)
                self.assertNotIn('rpc = null;',code[code.index('m_ReusableBroadcastPlayers.Count()'):])
                self.assertLess(code.index('if (!recipient)'),start)

class CappedCtx(Ctx):
    """Client read context: DayZDiag 1.30 reads a 1023-byte string and rejects a 1024-byte one."""

    def Read(self, _value=None):
        value = super().Read()
        if isinstance(value, str) and len(value.encode('utf-8')) > 1023:
            return None
        return value


class WireSyncRoundTrip(unittest.TestCase):
    """Real serialization of every sender into the real client handler, across the string cap."""
    OWNER = ('1977740227:1762644511', 4021, 3)

    @classmethod
    def setUpClass(cls):
        cls.server = (ROOT/'scripts/5_Mission/LFPG_NetworkManagerImpl.c').read_text(encoding='utf-8')
        cls.client = (ROOT/'scripts/4_World/LFPG_RPCClientHandler.c').read_text(encoding='utf-8')
        helper = (ROOT/'scripts/3_Game/LFPG_WireHelper.c').read_text(encoding='utf-8')
        defines = (ROOT/'scripts/3_Game/LFPG_Defines.c').read_text(encoding='utf-8')
        env = {'__builtins__': {'range': range}, 'LFPG_WIRE_CHUNK_MARKER': const_str(defines, 'LFPG_WIRE_CHUNK_MARKER')}
        for name in ['LFPG_WIRE_CHUNK_LEN', 'LFPG_WIRE_CHUNK_MAX', 'LFPG_WIRE_LEGACY_MAX']:
            env[name] = const_int(defines, name)
        cls.write = staticmethod(compile_write(helper, env))
        cls.read = staticmethod(compile_read(helper, env))
        cls.max_entries = const_int(defines, 'LFPG_WIRE_DELTA_MAX_ENTRIES')

    def send(self, name, values):
        # From `new ScriptRPC()` to the last write, closing the loop it may be in.
        code = body(self.server, name)
        writes = list(re.finditer(WRITE, code))
        code = code[code.index('new ScriptRPC();') + len('new ScriptRPC();'):writes[-1].end()]
        code = code.replace('(int)', '') + '}' * (code.count('{') - code.count('}'))
        rpc = Ctx()
        load('void Run() {' + code + '}', 'Run', ['rpc'], {
            **values, 'range': range,
            'LFPG_RPC_SubId': SimpleNamespace(SYNC_OWNER_WIRES_V2='V2', SYNC_OWNER_WIRES_DELTA='DELTA'),
            'LFPG_WireHelper': SimpleNamespace(WriteWireJSONChunked=self.write),
        })(rpc)
        return rpc.written

    def receive(self, name, items):
        def read_wire_json(ctx):
            ok, text = self.read(ctx, EStr(''))
            return text if ok else None

        code = declarations(body(self.client, name))
        code = re.sub(r'\bLFPG_CableRenderer\s+(?=\w+\s*=)', '', code)
        code = re.sub(r'\bnew array<\w+>', 'Rows()', code)
        code = re.sub(r'if \(!ctx\.Read\((\w+)\)\)', r'\1 = ctx.Read();\nif (\1 == null)', code)
        code = re.sub(r'if \(!LFPG_WireHelper\.ReadWireJSON\(ctx, (\w+)\)\)', r'\1 = ReadWireJSON(ctx);\nif (\1 == null)', code)
        drawn = []
        renderer = SimpleNamespace(UpsertOwnerBlobV2=lambda *call: drawn.append(call),
                                   ApplyOwnerDelta=lambda *call: drawn.append(call))
        ctx = CappedCtx(items)
        load('void Run() {' + code + '}', 'Run', ['ctx'], {
            'range': range, 'Rows': Players, 'ReadWireJSON': read_wire_json,
            'LFPG_CableRenderer': SimpleNamespace(Get=lambda: renderer),
            'LFPG_WIRE_DELTA_MAX_ENTRIES': self.max_entries,
            'LFPG_LOG_LEVEL': 0, 'LFPG_PERFDIAG_ENABLED': False,
        })(ctx)
        self.assertEqual(ctx.pos, len(items), 'unread fields left in the message')
        return drawn

    def test_stub_has_the_engine_cap(self):
        self.assertEqual(CappedCtx(['a' * 1023]).Read(), 'a' * 1023)
        self.assertIsNone(CappedCtx(['a' * 1024]).Read())

    def test_client_gets_the_same_snapshot_the_server_sent(self):
        # 2154 and 2984 are the owners that lost their cables in the game;
        # 4500 is a Sorter with its six outputs at ten bends each.
        for name, expected in PRODUCERS.items():
            if expected[0] != V2:
                continue
            for length in [0, 20, 900, 901, 1023, 1024, 2154, 2984, 4500, 12345]:
                with self.subTest(sender=name, length=length):
                    sent = (*self.OWNER, EStr(payload(length)), 7)
                    values = {}
                    for field, value in zip(expected[1:], sent):
                        local, _, member = field.replace('chunked ', '').partition('.')
                        if member:
                            vars(values.setdefault(local, SimpleNamespace()))[member] = value
                        else:
                            values[local] = value
                    items = self.send(name, values)
                    self.assertEqual(items[0], 'V2')
                    self.assertEqual(self.receive('HandleSyncOwnerWiresV2', items[1:]), [sent])

    def test_client_gets_the_same_delta_the_server_sent(self):
        operations = [2, 1, 3]
        wires = [EStr(payload(length)) for length in (761, 1024, 2154)]
        items = self.send('BroadcastOwnerWireDelta', {
            'ownerId': self.OWNER[0], 'low': self.OWNER[1], 'high': self.OWNER[2], 'generation': 8,
            'entryCount': 3, 'operations': operations, 'entryJsons': wires,
        })
        self.assertEqual(items[0], 'DELTA')
        self.assertEqual(self.receive('HandleSyncOwnerWiresDelta', items[1:]), [(*self.OWNER, 8, operations, wires)])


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
