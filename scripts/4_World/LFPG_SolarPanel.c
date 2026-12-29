// =========================================================
// LF_PowerGrid - Solar Panel devices (v4.1 Registry Refactor)
//
// LFPG_SolarPanel_Kit:  DeployableContainer_Base (box model + hologram).
// LFPG_SolarPanel:      SOURCE, 1 OUT (output_1), 20 u/s (T1).
//                     Sun-driven via centralized NM timer.
// LFPG_SolarPanel_T2_Kit: same box model, hologram of the T2 panel.
//                     Only source is dismantling a deployed T2; the
//                     Hammer upgrade path still consumes a T1 in place.
//
// v4.0: Migrated from Inventory_Base to LFPG_WireOwnerBase.
//   Persists m_SourceOn via LFPG_OnStoreSaveDevice hook.
// v4.1: RegisterSolar/UnregisterSolar in NM. Eliminates GetAll+Cast.
//   Added LFPG_OnDeleted override (bug fix: admin ObjectDelete path).
// =========================================================

// ---------------------------------------------------------
// KIT (unchanged)
// ---------------------------------------------------------

class LFPG_SolarPanel_Kit : LFPG_KitBaseDeployable
{
    override string LFPG_GetSpawnClassname()
    {
        return "LFPG_SolarPanel";
    }

    override vector GetDeployOrientationOffset()
    {
        return "0 -90 0";
    }
};

// ---------------------------------------------------------
// DEVICE - SOURCE : LFPG_WireOwnerBase
// ---------------------------------------------------------
class LFPG_SolarPanel : LFPG_WireOwnerBase
{
    // F6 B1: idempotent re-registration point for the OnInit sweep
    // (devices restored during super.OnInit() registered against the
    // inert fallback). RegisterX dedups. Runs after persistence is
    // applied, so restore side effects are safe here.
    override void LFPG_RegisterWithNetworkManager(LFPG_NetworkManager nm)
    {
        if (nm)
        {
            nm.RegisterSolar(this);
            bool sunOn = nm.LFPG_GetCachedSunState();
            if (IsRuined())
                sunOn = false;
            LFPG_UpdateSunState(sunOn);
        }
        // F6 B1 sweep entry point: runs after persistence is applied, so the
        // restored ON state is readable here (review blocker B1: without
        // this call the solar resume never runs).
        LFPG_ResumeFromPersistence();
    }

    // Post-load resume, called by the F6 registration sweep once persistence
    // has been applied: LFPG_OnInitDevice runs before OnStoreLoad, so a solar
    // restored ON (with sun) must request its startup propagate from here.
    void LFPG_ResumeFromPersistence()
    {
        #ifdef SERVER
        if (m_SourceOn && m_DeviceId != "")
        {
            LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
            if (nm) nm.RequestPropagate(m_DeviceId);
        }
        #endif
    }

    // ---- Device-specific SyncVars ----
    protected bool  m_SourceOn   = false;
    protected float m_LoadRatio  = 0.0;
    protected bool  m_Overloaded = false;

    void LFPG_SolarPanel()
    {
        string pOut = "output_1";
        LFPG_AddPort(pOut, LFPG_PortDir.OUT, "Output");

        string varSrc = "m_SourceOn";
        RegisterNetSyncVariableBool(varSrc);
        string varLoad = "m_LoadRatio";
        RegisterNetSyncVariableFloat(varLoad, 0.0, 5.0, 2);
        string varOver = "m_Overloaded";
        RegisterNetSyncVariableBool(varOver);
    }

    // ---- Virtual interface ----
    override int LFPG_GetDeviceType() { return LFPG_DeviceType.SOURCE; }
    override bool LFPG_IsSource() { return true; }
    override bool LFPG_GetSourceOn() { return m_SourceOn; }
    override float LFPG_GetConsumption() { return 0.0; }
    override float LFPG_GetCapacity() { return 20.0; }

    override float LFPG_GetLoadRatio() { return m_LoadRatio; }

    override void LFPG_SetLoadRatio(float ratio)
    {
        #ifdef SERVER
        if (ratio < 0.0)
        {
            ratio = 0.0;
        }

        float diff = ratio - m_LoadRatio;
        if (diff < 0.0)
        {
            diff = -diff;
        }
        if (diff > 0.01)
        {
            m_LoadRatio = ratio;
            SetSynchDirty();
        }
        #endif
    }

    override bool LFPG_GetOverloaded() { return m_Overloaded; }

    override void LFPG_SetOverloaded(bool val)
    {
        #ifdef SERVER
        if (m_Overloaded != val)
        {
            m_Overloaded = val;
            SetSynchDirty();
        }
        #endif
    }

    // SOURCE: SetPowered is no-op (driven by m_SourceOn / sun)
    override void LFPG_SetPowered(bool powered) {}
    override bool LFPG_IsPowered() { return m_SourceOn; }

    // ---- Sun state (called by NM centralized timer) ----
    void LFPG_UpdateSunState(bool hasSun)
    {
        #ifdef SERVER
        if (hasSun == m_SourceOn)
            return;

        m_SourceOn = hasSun;
        SetSynchDirty();

        if (m_DeviceId != "")
        {
            LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
            if (nm) nm.RequestPropagate(m_DeviceId);
        }

        if (LFPG_LOG_LEVEL >= 2)
        {
            string sunMsg = "[LFPG_SolarPanel] Sun state updated: m_SourceOn=" + m_SourceOn.ToString();
            sunMsg = sunMsg + " id=";
            sunMsg = sunMsg + m_DeviceId;
            LFPG_Util.Debug(sunMsg);
        }
        #endif
    }

    // ---- Lifecycle hooks ----
    override void LFPG_OnInitDevice()
    {
        #ifdef SERVER
        LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
        if (nm) nm.RegisterSolar(this);

        bool preState = m_SourceOn;
        bool cachedSun = false;
        if (nm) cachedSun = nm.LFPG_GetCachedSunState();
        LFPG_UpdateSunState(cachedSun);

        // Persistence restore: if loaded m_SourceOn matched cached sun,
        // UpdateSunState was a no-op. Must propagate explicitly.
        if (preState == m_SourceOn && m_SourceOn && m_DeviceId != "")
        {
            if (nm) nm.RequestPropagate(m_DeviceId);
        }
        #endif
    }

    override void LFPG_OnKilled()
    {
        #ifdef SERVER
        LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
        if (nm) nm.UnregisterSolar(this);
        if (m_SourceOn)
        {
            m_SourceOn = false;
            SetSynchDirty();
        }
        #endif
    }

    override void LFPG_OnDeleted()
    {
        #ifdef SERVER
        LFPG_NetworkManager nm = LFPG_NetworkManager.GetExisting();
        if (nm) nm.UnregisterSolar(this);
        #endif
    }

    // LFPG_OnWiresCut is not overridden: m_SourceOn is the sun, not the wiring. Clearing
    // it left a panel that was moved and wired again dead until the next dawn.

    // ---- Extra persistence: m_SourceOn ----
    override void LFPG_OnStoreSaveDevice(ParamsWriteContext ctx)
    {
        ctx.Write(m_SourceOn);
    }

    override bool LFPG_OnStoreLoadDevice(ParamsReadContext ctx, int deviceVer)
    {
        // Read only to keep old saves aligned. The sun decides: the flag saved before a
        // restart left panels generating at night, or dead by day, until the next edge.
        bool savedSourceOn = false;
        if (!ctx.Read(savedSourceOn))
        {
            string errSrc = "[LFPG_SolarPanel] OnStoreLoad: failed to read m_SourceOn for " + m_DeviceId;
            LFPG_Util.Error(errSrc);
            return false;
        }
        return true;
    }
};

// ---------------------------------------------------------
// T2: Upgraded Solar Panel SOURCE (50 u/s during daylight)
// ---------------------------------------------------------
class LFPG_SolarPanel_T2 : LFPG_SolarPanel
{
    override float LFPG_GetCapacity()
    {
        return 50.0;
    }

    override bool CanReceiveAttachment(EntityAI attachment, int slotId)
    {
        return false;
    }

    // Dismantles into its own kit, not the T1 one: the MetalPlate and
    // Nails spent on the upgrade stay inside the kit and are not refunded.
    override string LFPG_GetKitClassname()
    {
        string kitClass = "LFPG_SolarPanel_T2_Kit";
        return kitClass;
    }
};

// ---------------------------------------------------------
// T2 KIT
// ---------------------------------------------------------
class LFPG_SolarPanel_T2_Kit : LFPG_KitBaseDeployable
{
    override string LFPG_GetSpawnClassname()
    {
        return "LFPG_SolarPanel_T2";
    }

    override vector GetDeployOrientationOffset()
    {
        return "0 -90 0";
    }
};
