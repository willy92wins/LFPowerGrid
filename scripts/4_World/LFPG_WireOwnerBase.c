// =========================================================
// LF_PowerGrid - Wire Owner Base Class (v4.0, Refactor)
//
// Base class for ~15 devices that own wires (output side).
// Extends LFPG_DeviceBase with wire store, wire API,
// wire persistence (JSON), and CableRenderer sync.
//
// Hierarchy:
//   Inventory_Base → LFPG_DeviceBase → LFPG_WireOwnerBase
//
// Includes m_WireGeneration SyncVar (Sync Hardening layer A).
// Incremented on every wire mutation (server). Client compares
// against CableRenderer's cached generation for auto-resync.
//
// Hook chain:
//   DeviceBase.LFPG_OnInit()     → WireOwnerBase: BroadcastOwnerWires + LFPG_OnInitDevice()
//   DeviceBase.LFPG_OnVarSync()  → WireOwnerBase: NotifyOwnerVisualChanged + LFPG_OnVarSyncDevice()
//   DeviceBase.LFPG_OnStoreSaveExtra() → WireOwnerBase: wireJSON + LFPG_OnStoreSaveDevice()
//   DeviceBase.LFPG_OnStoreLoadExtra() → WireOwnerBase: wireJSON + LFPG_OnStoreLoadDevice()
//
// Persistence format (v3):
//   [Inventory_Base super]
//   [m_DeviceIdLow : int]
//   [m_DeviceIdHigh : int]
//   [devicePersistVer : int]
//   [wireJSON chunks]         ← WireOwnerBase (marker + count + chunks; legacy single string still read)
//   [...device extras...]     ← LFPG_OnStoreSaveDevice hook
//
// v4.0: Initial implementation. Centralizes wire boilerplate
//   from Splitter, Combiner, CeilingLight, Monitor, SolarPanel, etc.
// =========================================================

class LFPG_WireOwnerBase : LFPG_DeviceBase
{
    // ---- Wire store ----
    protected ref array<ref LFPG_WireData> m_Wires;

    // ---- Sync Hardening A: wire generation counter ----
    // Incremented server-side on every wire mutation.
    // Client compares against CableRenderer cache for auto-resync.

    // Frozen store: the wire JSON on disk was written by a FUTURE schema
    // version (e.g. rollback after a deploy). While set, saves re-emit the
    // original JSON untouched instead of regenerating from the (empty)
    // in-memory wires, so a future build recovers the real data.
    protected bool m_WireStoreFrozen = false;
    protected string m_FrozenWireJSON = "";
    // NOT persisted — session-only, starts at 0 each restart.
    protected int m_WireGeneration = 0;

    // Cached canonical JSON shared by persistence and owner sync.
    protected string m_WireJSONCache;
    protected int m_WireJSONCacheGeneration = -1;
    protected string m_LoadedWireJSON;
    protected string m_LastStoredWireJSON;
    protected string m_PrevStoredWireJSON;

    // ============================================
    // Constructor
    // ============================================
    void LFPG_WireOwnerBase()
    {
        m_Wires = new array<ref LFPG_WireData>;
        m_WireJSONCache = "";
        m_WireJSONCacheGeneration = -1;
        m_LoadedWireJSON = "";
        m_LastStoredWireJSON = "";
        m_PrevStoredWireJSON = "";

        string varWireGen = "m_WireGeneration";
        RegisterNetSyncVariableInt(varWireGen);
    }

    // ============================================
    // DeviceBase overrides
    // ============================================
    override bool LFPG_HasWireStore()
    {
        return true;
    }

    // ---- Init hook: broadcast wires + device init ----
    override void LFPG_OnInit()
    {
        #ifdef SERVER
        LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
        if (nm) nm.BroadcastOwnerWires(this);
        #endif

        LFPG_OnInitDevice();
    }

    // ---- VarSync hook: notify CableRenderer + device sync ----
    override void LFPG_OnVarSync()
    {
        #ifndef SERVER
        if (m_DeviceId != "")
        {
            LFPG_CableRenderer r = LFPG_CableRenderer.Get();
            if (r)
            {
                if (r.HasOwnerData(m_DeviceId))
                {
                    r.NotifyOwnerVisualChanged(m_DeviceId);
                }
            }
        }
        #endif

        LFPG_OnVarSyncDevice();
    }

    // ---- Persistence: save wireJSON + device extras ----
    override void LFPG_OnStoreSaveExtra(ParamsWriteContext ctx)
    {
        string json;
        if (m_WireStoreFrozen)
        {
            // Store frozen (future schema on disk): re-emit the ORIGINAL
            // JSON byte-for-byte so the newer build still reads its data
            // (review blocker B2).
            json = m_FrozenWireJSON;
        }
        else
        {
            json = LFPG_GetWiresJSON();
        }
        if (json != m_LastStoredWireJSON)
        {
            m_PrevStoredWireJSON = m_LastStoredWireJSON;
            m_LastStoredWireJSON = json;
        }
        #ifdef SERVER
        if (!m_WireStoreFrozen)
        {
            LFPG_WireJournal.Get().OnOwnerSaved(m_DeviceId, json);
        }
        #endif
        LFPG_WireHelper.WriteWireJSONChunked(ctx, json);

        LFPG_OnStoreSaveDevice(ctx);
    }

    // ---- Persistence: load wireJSON + device extras ----
    // PR-A P0-7: on truncated wireJSON, preserve the entity instead of letting
    // the engine discard it (which would orphan vanilla wires linked to this
    // device). Trade-off: device-specific extras (BTCAtm balance, Searchlight
    // dir, etc.) are LOST for this entity in this boot because the ctx cursor
    // is now in an unknown position and reading further would yield garbage.
    // Entity survives with defaults; admin/player can rebuild/resync in-game.
    override bool LFPG_OnStoreLoadExtra(ParamsReadContext ctx, int ver)
    {
        // Read the wire payload back; a chunked store is reassembled here and
        // a legacy single-string store still loads unchanged.
        string json;
        if (!LFPG_WireHelper.ReadWireJSON(ctx, json))
        {
            string errJson = "[LFPG_WireOwnerBase] OnStoreLoad wireJSON truncated on ";
            errJson = errJson + GetType();
            errJson = errJson + ". Preserving entity with empty wires; device-specific state defaults applied (cursor misaligned, downstream Reads skipped).";
            LFPG_Util.Error(errJson);
            m_Wires = new array<ref LFPG_WireData>;
            m_WireJSONCache = "";
            m_WireJSONCacheGeneration = -1;
            m_LoadedWireJSON = "";
            m_LastStoredWireJSON = "";
            m_PrevStoredWireJSON = "";
            return true;
        }

        m_LoadedWireJSON = json;
        m_LastStoredWireJSON = json;
        m_PrevStoredWireJSON = "";

        string debugLabel = GetType();
        bool storeLoaded = LFPG_WireHelper.DeserializeJSON(m_Wires, json, debugLabel);
        m_WireStoreFrozen = (storeLoaded == false);
        m_FrozenWireJSON = json;
        m_WireJSONCacheGeneration = -1;

        return LFPG_OnStoreLoadDevice(ctx, ver);
    }

    // ============================================
    // Wire API (centralized — was duplicated in every wire owner)
    // ============================================
    array<ref LFPG_WireData> LFPG_GetWires()
    {
        return m_Wires;
    }

    string LFPG_GetWiresJSON()
    {
        if (m_WireJSONCacheGeneration != m_WireGeneration)
        {
            LFPG_WireHelper.SerializeJSON(m_Wires, m_WireJSONCache);
            m_WireJSONCacheGeneration = m_WireGeneration;
        }
        return m_WireJSONCache;
    }

    void LFPG_InvalidateWireJSONCache()
    {
        m_WireJSONCacheGeneration = -1;
    }

    string LFPG_GetLoadedWiresJSON()
    {
        return m_LoadedWireJSON;
    }

    string LFPG_GetLastStoredWiresJSON()
    {
        return m_LastStoredWireJSON;
    }

    string LFPG_GetPrevStoredWiresJSON()
    {
        return m_PrevStoredWireJSON;
    }

    bool LFPG_IsWireStoreFrozen()
    {
        return m_WireStoreFrozen;
    }

    int LFPG_GetWireGeneration()
    {
        return m_WireGeneration;
    }

    // Server mutation paths that edit m_Wires directly use one explicit commit.
    void LFPG_CommitWireMutation()
    {
        #ifdef SERVER
        m_WireGeneration = m_WireGeneration + 1;
        SetSynchDirty();
        #endif
    }

    bool LFPG_AddWire(LFPG_WireData wd)
    {
        if (!wd)
            return false;

        if (wd.m_SourcePort == "")
        {
            wd.m_SourcePort = LFPG_PORT_OUTPUT_1;
        }

        if (!LFPG_HasPort(wd.m_SourcePort, LFPG_PortDir.OUT))
        {
            string warnPort = "[";
            warnPort = warnPort + GetType();
            warnPort = warnPort + "] AddWire rejected: not an output port: ";
            warnPort = warnPort + wd.m_SourcePort;
            LFPG_Util.Warn(warnPort);
            return false;
        }

        bool result = LFPG_WireHelper.AddWire(m_Wires, wd);
        if (result)
        {
            #ifdef SERVER
            m_WireGeneration = m_WireGeneration + 1;
            SetSynchDirty();
            #endif
        }
        return result;
    }

    bool LFPG_ClearWires()
    {
        bool result = LFPG_WireHelper.ClearAll(m_Wires);
        if (result)
        {
            #ifdef SERVER
            m_WireGeneration = m_WireGeneration + 1;
            SetSynchDirty();
            #endif
        }
        return result;
    }

    bool LFPG_ClearWiresForCreator(string creatorId)
    {
        bool result = LFPG_WireHelper.ClearForCreator(m_Wires, creatorId);
        if (result)
        {
            #ifdef SERVER
            m_WireGeneration = m_WireGeneration + 1;
            SetSynchDirty();
            #endif
        }
        return result;
    }

    bool LFPG_PruneMissingTargets()
    {
        LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
        ref map<string, bool> validIds;
        if (nm) validIds = nm.GetCachedValidIds();
        if (!validIds)
        {
            validIds = new map<string, bool>;
            array<EntityAI> all = new array<EntityAI>;
            LFPG_DeviceRegistry.Get().GetAll(all);
            int vi;
            for (vi = 0; vi < all.Count(); vi = vi + 1)
            {
                string did = LFPG_DeviceAPI.GetOrCreateDeviceId(all[vi]);
                if (did != "")
                {
                    validIds[did] = true;
                }
            }
            // Quarantined ids count as valid targets: absence here would
            // prune their wires without the quarantine policy applying
            // (review round 4).
            array<string> fbAmbIds;
            LFPG_DeviceRegistry.Get().GetAllAmbiguousIds(fbAmbIds);
            int aIdx;
            for (aIdx = 0; aIdx < fbAmbIds.Count(); aIdx = aIdx + 1)
            {
                validIds[fbAmbIds[aIdx]] = true;
            }
        }

        bool result = LFPG_WireHelper.PruneMissingTargets(m_Wires, validIds);
        if (result)
        {
            #ifdef SERVER
            m_WireGeneration = m_WireGeneration + 1;
            SetSynchDirty();
            #endif
        }
        return result;
    }

    // ============================================
    // Default CanConnectTo (wire owners can connect OUT→IN)
    // Subclass can override for custom logic (e.g. Monitor camera-only).
    // ============================================
    override bool LFPG_CanConnectTo(Object other, string myPort, string otherPort)
    {
        if (!other)
            return false;

        if (!LFPG_HasPort(myPort, LFPG_PortDir.OUT))
            return false;

        EntityAI otherEntity = EntityAI.Cast(other);
        if (!otherEntity)
            return false;

        string otherId = LFPG_DeviceAPI.GetDeviceId(otherEntity);
        if (otherId != "")
        {
            return LFPG_DeviceAPI.HasPort(other, otherPort, LFPG_PortDir.IN);
        }

        // Vanilla fallback
        return LFPG_DeviceAPI.IsEnergyConsumer(otherEntity);
    }

    // ============================================
    // Port world pos for p3ds that number ports _0 while LFPG uses _1.
    // Shared by Battery/Adapter/MotionSensor/PressurePad/Laser/PushButton
    // and the switches (B9). Leaves keep LFPG_GetPortWorldPos as a thin
    // override that only passes their model-space offsets.
    //   input_1  -> port_input_0,  fallback "0 ioY -ioZ"
    //   output_1 -> port_output_0, fallback "0 ioY  ioZ"
    //   other    -> port_<name> (only if probeUnknown), fallback "0 defaultY 0"
    // No allocations beyond the port_<name> string the leaves already built.
    // ============================================
    protected vector LFPG_GetMappedPortWorldPos(string portName, float ioY, float ioZ, float defaultY, bool probeUnknown)
    {
        string memPoint = "";
        bool isInput = (portName == LFPG_PORT_INPUT_1);
        bool isOutput = (portName == LFPG_PORT_OUTPUT_1);
        if (isInput)
        {
            memPoint = "port_input_0";
        }
        else if (isOutput)
        {
            memPoint = "port_output_0";
        }
        else if (probeUnknown)
        {
            string portPrefix = "port_";
            memPoint = portPrefix + portName;
        }

        if (memPoint != "")
        {
            if (MemoryPointExists(memPoint))
            {
                return ModelToWorld(GetMemoryPointPos(memPoint));
            }
        }

        vector offset = Vector(0, defaultY, 0);
        if (isInput)
        {
            offset = Vector(0, ioY, -ioZ);
        }
        else if (isOutput)
        {
            offset = Vector(0, ioY, ioZ);
        }
        return ModelToWorld(offset);
    }

    // ============================================
    // Hooks for concrete device (empty — subclass overrides)
    // ============================================
    void LFPG_OnInitDevice() {}
    void LFPG_OnVarSyncDevice() {}
    void LFPG_OnStoreSaveDevice(ParamsWriteContext ctx) {}
    bool LFPG_OnStoreLoadDevice(ParamsReadContext ctx, int deviceVer) { return true; }
};
