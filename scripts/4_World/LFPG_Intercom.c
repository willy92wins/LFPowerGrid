// =========================================================
// LF_PowerGrid - Intercom / RF Broadcaster (v4.1 PAS)
//
// LFPG_Intercom_Kit: Holdable, deployable (same-model pattern).
// LFPG_Intercom:     CONSUMER, 2 IN ports (input_1 + input_toggle).
//                   No output, no wire store.
//                   T1: 10 u/s, gate toggle on/off, RF toggle.
//                   T2: 20 u/s, ghost radio bidirectional VOIP
//                       + ghost PAS broadcaster (megaphone).
//
// v4.1: Added GhostPASBroadcaster alongside GhostRadio.
//   When T2 broadcast is ON, both ghosts spawn simultaneously:
//   - GhostRadio: VOIP by frequency (PersonalRadio system)
//   - GhostPASBroadcaster: megaphone to all PASReceivers
//   Same conditions: m_RadioInstalled && m_PoweredNet &&
//                    m_SwitchOn && m_BroadcastEnabled.
//   No persistence change — ghosts re-created at runtime.
//
// v4.0: Migrated from Inventory_Base to LFPG_DeviceBase.
//   All boilerplate (SyncVars DeviceId, lifecycle, persistence,
//   guards, CompEM block) now in DeviceBase.
//   Intercom declares: ports, SyncVars, RF, ghost radio, T2, gate.
//   GetPortWorldPos override required: p3d uses port_input_0/port_output_0
//   but LFPG ports are input_1/input_toggle (non-standard mapping).
//
// Model: rf_broadcaster.p3d
//   Memory points: port_input_0 (input_1), port_output_0 (input_toggle)
//   Animations: knob_freq, knob_input, knob_vol
//   Hidden selections: camo(0), camoscreen(1), light_led(2),
//                       light_led2(3), microphone(4)
// =========================================================

// ---------------------------------------------------------
// RVMAT paths for LED states
// ---------------------------------------------------------
static const string LFPG_INTERCOM_RVMAT_OFF    = "LFPowerGrid\\data\\rf_broadcaster\\data\\led_off.rvmat";
static const string LFPG_INTERCOM_RVMAT_GREEN  = "LFPowerGrid\\data\\rf_broadcaster\\data\\rf_broadcaster_green.rvmat";
static const string LFPG_INTERCOM_RVMAT_RED    = "LFPowerGrid\\data\\rf_broadcaster\\data\\rf_broadcaster_red.rvmat";
static const string LFPG_INTERCOM_RVMAT_BLUE   = "LFPowerGrid\\data\\rf_broadcaster\\data\\rf_broadcaster_blue.rvmat";

static const string LFPG_INTERCOM_MIC_TEX      = "LFPowerGrid\\data\\rf_broadcaster\\data\\rf_broadcaster_microphone_co.paa";
static const string LFPG_INTERCOM_MIC_RVMAT    = "LFPowerGrid\\data\\rf_broadcaster\\data\\rf_broadcaster.rvmat";

// ---------------------------------------------------------
// Constants
// ---------------------------------------------------------
static const float LFPG_INTERCOM_CONSUMPTION_T1 = 10.0;
static const float LFPG_INTERCOM_CONSUMPTION_T2 = 20.0;

static const int LFPG_INTERCOM_HS_LED1       = 2;
static const int LFPG_INTERCOM_HS_LED2       = 3;
static const int LFPG_INTERCOM_HS_MIC        = 4;

static const string LFPG_INTERCOM_SND_RF_BEEP      = "LFPG_Intercom_RFBeep_SoundSet";
static const string LFPG_INTERCOM_SND_KNOB_CLICK   = "LFPG_Intercom_KnobClick_SoundSet";
static const string LFPG_INTERCOM_SND_STATIC_BURST  = "LFPG_Intercom_Static_SoundSet";

static const int LFPG_SND_KNOB_CLICK   = 1;
static const int LFPG_SND_RF_BEEP      = 2;
static const int LFPG_SND_STATIC_BURST = 3;

class LFPG_Intercom_Kit : LFPG_KitBase
{
    override string LFPG_GetSpawnClassname()
    {
        return "LFPG_Intercom";
    }

    override int LFPG_GetPlacementModes()
    {
        return 1;
    }
};

// ---------------------------------------------------------
// DEVICE — CONSUMER : LFPG_DeviceBase
// 2 IN (input_1 + input_toggle), no output, no wire store
// ---------------------------------------------------------
class LFPG_Intercom : LFPG_DeviceBase
{
    // F6 B1: idempotent re-registration point for the OnInit sweep
    // (devices restored during super.OnInit() registered against the
    // inert fallback). RegisterX dedups; this replicates only the
    // registration condition, never init side effects.
    override void LFPG_RegisterWithNetworkManager(LFPG_NetworkManager nm)
    {
        if (nm) nm.RegisterIntercom(this);
    }

    // ---- Device-specific SyncVars ----
    protected bool m_PoweredNet      = false;
    protected bool m_SwitchOn        = false;
    protected bool m_RadioInstalled  = false;
    protected bool m_BroadcastEnabled = false;
    protected int  m_FrequencyIndex  = 0;
    protected bool m_Overloaded      = false;

    // ---- Sound event SyncVars ----
    protected int m_SoundEvent      = 0;
    protected int m_SoundEventSeq   = 0;   // incremental counter — guarantees SyncVar change
    #ifndef SERVER
    protected int m_SoundEventSeqPrev = 0; // client-only: last seen sequence
	protected bool m_VisualsInitialized = false;
	protected bool m_VisualPowered = false;
	protected bool m_VisualSwitchOn = false;
	protected bool m_VisualRadioInstalled = false;
	protected bool m_VisualBroadcastEnabled = false;
	protected int m_VisualFrequencyIndex = 0;
    #endif
    // ---- RF toggle state (not SyncVars) ----
    protected bool m_PrevToggleInput   = false;
    protected int  m_LastRFToggleTime  = 0;

    // ---- Ghost radio (T2 bidirectional VOIP) ----
    protected LFPG_GhostRadio m_GhostRadio;

    // ---- Ghost PAS broadcaster (T2 megaphone) ----
    protected LFPG_GhostPASBroadcaster m_GhostPAS;

    // ============================================
    // Constructor — ports + SyncVars
    // ============================================
    void LFPG_Intercom()
    {
        LFPG_AddPort("input_1", LFPG_PortDir.IN, "Power In");

        LFPG_AddPort("input_toggle", LFPG_PortDir.IN, "Toggle Signal");

        RegisterNetSyncVariableBool("m_PoweredNet");
        RegisterNetSyncVariableBool("m_SwitchOn");
        RegisterNetSyncVariableBool("m_RadioInstalled");
        RegisterNetSyncVariableBool("m_BroadcastEnabled");
        RegisterNetSyncVariableInt("m_FrequencyIndex");
        RegisterNetSyncVariableBool("m_Overloaded");
        RegisterNetSyncVariableInt("m_SoundEvent", 0, 15);
        RegisterNetSyncVariableInt("m_SoundEventSeq", 0, 255);
    }

    // ============================================
    // SetActions — DeviceBase already removes TakeItem/TakeItemToHands
    // ============================================
    override void SetActions()
    {
        super.SetActions();
        AddAction(LFPG_ActionToggleIntercom);
        AddAction(LFPG_ActionRFToggle);
        AddAction(LFPG_ActionToggleBroadcast);
        AddAction(LFPG_ActionCycleFrequency);
    }

    // ============================================
    // Attachment slot control (radio slot)
    // ============================================
    override bool CanReceiveAttachment(EntityAI attachment, int slotId)
    {
        if (!attachment)
            return false;

        if (attachment.GetType() == "LFPG_GhostRadio")
            return false;

        if (!attachment.IsKindOf("PersonalRadio"))
            return false;

        return super.CanReceiveAttachment(attachment, slotId);
    }

    override bool CanReleaseAttachment(EntityAI attachment)
    {
        if (!attachment)
            return false;

        if (m_RadioInstalled && attachment.IsKindOf("PersonalRadio"))
            return false;

        return super.CanReleaseAttachment(attachment);
    }

    // ============================================
    // Port world pos override — non-standard p3d mapping
    // input_1 → port_input_0, input_toggle → port_output_0
    // ============================================
    override vector LFPG_GetPortWorldPos(string portName)
    {
        string memPoint;
        if (portName == "input_1")
        {
            memPoint = "port_input_0";
        }
        else if (portName == "input_toggle")
        {
            memPoint = "port_output_0";
        }
        else
        {
            memPoint = "port_input_0";
        }

        if (MemoryPointExists(memPoint))
        {
            return ModelToWorld(GetMemoryPointPos(memPoint));
        }

        return GetPosition();
    }

    // ============================================
    // Virtual interface
    // ============================================
    override int LFPG_GetDeviceType()
    {
        return LFPG_DeviceType.CONSUMER;
    }

    override float LFPG_GetConsumption()
    {
        if (m_RadioInstalled)
        {
            return LFPG_INTERCOM_CONSUMPTION_T2;
        }
        return LFPG_INTERCOM_CONSUMPTION_T1;
    }

    override bool LFPG_IsPowered()
    {
        return m_PoweredNet;
    }

    override void LFPG_SetPowered(bool powered)
    {
        #ifdef SERVER
        if (m_PoweredNet == powered)
            return;

        m_PoweredNet = powered;
        SetSynchDirty();

        if (!powered)
        {
            m_PrevToggleInput = false;
        }

        LFPG_UpdateGhostRadio();
        LFPG_UpdateGhostPAS();

        if (LFPG_LOG_LEVEL >= 2)
        {
            string pwrMsg = "[LFPG_Intercom] SetPowered(";
            pwrMsg = pwrMsg + powered.ToString();
            pwrMsg = pwrMsg + ") id=";
            pwrMsg = pwrMsg + m_DeviceId;
            LFPG_Util.Debug(pwrMsg);
        }
        #endif
    }

    override bool LFPG_GetOverloaded()
    {
        return m_Overloaded;
    }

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

    override bool LFPG_IsGateCapable()
    {
        return true;
    }

    override bool LFPG_IsGateOpen()
    {
        return m_SwitchOn;
    }

    // ============================================
    // Lifecycle hooks
    // ============================================
    override void LFPG_OnInit()
    {
        #ifdef SERVER
        LFPG_NetworkManager.Get().RegisterIntercom(this);
        #endif

        LFPG_UpdateVisuals();
    }

    override void LFPG_OnKilled()
    {
        LFPG_DestroyGhostRadio();
        LFPG_DestroyGhostPAS();

        #ifdef SERVER
        LFPG_NetworkManager.Get().UnregisterIntercom(this);

        bool dirty = false;
        if (m_PoweredNet)
        {
            m_PoweredNet = false;
            dirty = true;
        }
        if (m_SwitchOn)
        {
            m_SwitchOn = false;
            dirty = true;
        }
        if (dirty)
        {
            SetSynchDirty();
        }
        #endif
    }

    override void LFPG_OnDeleted()
    {
        LFPG_DestroyGhostRadio();
        LFPG_DestroyGhostPAS();

        #ifdef SERVER
        LFPG_NetworkManager nm = LFPG_NetworkManager.GetExisting();
        if (nm) nm.UnregisterIntercom(this);
        #endif
    }

    override void LFPG_OnWiresCut()
    {
        #ifdef SERVER
        bool locDirty = false;
        if (m_PoweredNet)
        {
            m_PoweredNet = false;
            locDirty = true;
        }
        if (m_SwitchOn)
        {
            m_SwitchOn = false;
            locDirty = true;
        }
        if (locDirty)
        {
            SetSynchDirty();
            LFPG_UpdateGhostRadio();
            LFPG_UpdateGhostPAS();
        }
        #endif
    }

    // ============================================
    // VarSync: LED + animation + microphone
    // ============================================
    override void LFPG_OnVarSync()
    {
        #ifndef SERVER
        LFPG_UpdateVisuals();

        if (m_SoundEventSeq != m_SoundEventSeqPrev)
        {
            m_SoundEventSeqPrev = m_SoundEventSeq;
            if (m_SoundEvent == LFPG_SND_KNOB_CLICK)
                SEffectManager.PlaySound(LFPG_INTERCOM_SND_KNOB_CLICK, GetPosition());
            else if (m_SoundEvent == LFPG_SND_RF_BEEP)
                SEffectManager.PlaySound(LFPG_INTERCOM_SND_RF_BEEP, GetPosition());
            else if (m_SoundEvent == LFPG_SND_STATIC_BURST)
                SEffectManager.PlaySound(LFPG_INTERCOM_SND_STATIC_BURST, GetPosition());
        }
        #endif
    }

    // ============================================
    // Persistence
    // ============================================
    override void LFPG_OnStoreSaveExtra(ParamsWriteContext ctx)
    {
        ctx.Write(m_SwitchOn);
        ctx.Write(m_RadioInstalled);
        ctx.Write(m_BroadcastEnabled);
        ctx.Write(m_FrequencyIndex);
    }

    override bool LFPG_OnStoreLoadExtra(ParamsReadContext ctx, int ver)
    {
		// v1 (DeviceBase migration) and v2: bool switch, bool radio,
		// bool broadcast, int frequency. The header belongs to DeviceBase.
		switch (ver)
		{
			case 1:
			case 2:
				break;
			default:
				LFPG_Util.Error("[LFPG_Intercom] Unsupported persistence version");
				return false;
		}
		bool switchOn;
		bool radioInstalled;
		bool broadcastEnabled;
		int frequencyIndex;
		if (!ctx.Read(switchOn))
        {
            LFPG_Util.Error("[LFPG_Intercom] OnStoreLoad failed: m_SwitchOn");
            return false;
        }

		if (!ctx.Read(radioInstalled))
        {
            LFPG_Util.Error("[LFPG_Intercom] OnStoreLoad failed: m_RadioInstalled");
            return false;
        }

		if (!ctx.Read(broadcastEnabled))
        {
            LFPG_Util.Error("[LFPG_Intercom] OnStoreLoad failed: m_BroadcastEnabled");
            return false;
        }

		if (!ctx.Read(frequencyIndex))
        {
            LFPG_Util.Error("[LFPG_Intercom] OnStoreLoad failed: m_FrequencyIndex");
            return false;
        }

		// Repair invalid dial values without discarding an otherwise readable entity.
		if (frequencyIndex < 0 || frequencyIndex >= LFPG_INTERCOM_FREQ_COUNT)
		{
			LFPG_Util.Warn("[LFPG_Intercom] Persisted frequency outside 0..6; clamping");
			if (frequencyIndex < 0)
				frequencyIndex = 0;
			else
				frequencyIndex = LFPG_INTERCOM_FREQ_COUNT - 1;
		}
		m_SwitchOn = switchOn;
		m_RadioInstalled = radioInstalled;
		m_BroadcastEnabled = broadcastEnabled;
		m_FrequencyIndex = frequencyIndex;

        string loadMsg = "[LFPG_Intercom] Loaded id=";
        loadMsg = loadMsg + m_DeviceId;
        loadMsg = loadMsg + " switchOn=";
        loadMsg = loadMsg + m_SwitchOn.ToString();
        loadMsg = loadMsg + " radioInstalled=";
        loadMsg = loadMsg + m_RadioInstalled.ToString();
        loadMsg = loadMsg + " freq=";
        loadMsg = loadMsg + m_FrequencyIndex.ToString();
        LFPG_Util.Info(loadMsg);

        return true;
    }

    // ============================================
    // AfterStoreLoad — ghost radio re-creation is deferred
    // ============================================
    override void AfterStoreLoad()
    {
        super.AfterStoreLoad();

        #ifdef SERVER
        string afterMsg = "[LFPG_Intercom] AfterStoreLoad id=";
        afterMsg = afterMsg + m_DeviceId;
        afterMsg = afterMsg + " radio=";
        afterMsg = afterMsg + m_RadioInstalled.ToString();
        afterMsg = afterMsg + " broadcast=";
        afterMsg = afterMsg + m_BroadcastEnabled.ToString();
        LFPG_Util.Debug(afterMsg);
        #endif
    }

    // ============================================
    // Visual update (client only)
    // ============================================
    protected void LFPG_UpdateVisuals()
    {
        #ifndef SERVER
		// Sound sequence updates do not invalidate materials or animation phases.
		bool visualsUnchanged = m_VisualsInitialized && m_VisualPowered == m_PoweredNet && m_VisualSwitchOn == m_SwitchOn;
		visualsUnchanged = visualsUnchanged && m_VisualRadioInstalled == m_RadioInstalled && m_VisualBroadcastEnabled == m_BroadcastEnabled;
		visualsUnchanged = visualsUnchanged && m_VisualFrequencyIndex == m_FrequencyIndex;

        // LED1 (light_led, index 2): Power/Gate state
        string led1Mat = LFPG_INTERCOM_RVMAT_OFF;
        if (m_PoweredNet && m_SwitchOn)
        {
            led1Mat = LFPG_INTERCOM_RVMAT_GREEN;
        }
        else if (m_PoweredNet)
        {
            led1Mat = LFPG_INTERCOM_RVMAT_RED;
        }

		// Right after an intercom streams in, the engine puts the config materials back:
		// the cached state only counts while LED1 still carries ours.
		string led1Now = GetObjectMaterial(LFPG_INTERCOM_HS_LED1);
		if (visualsUnchanged && led1Now == led1Mat)
			return;

        SetObjectMaterial(LFPG_INTERCOM_HS_LED1, led1Mat);

        // LED2 (light_led2, index 3): T2 broadcast state
        if (m_RadioInstalled && m_BroadcastEnabled && m_PoweredNet)
        {
            SetObjectMaterial(LFPG_INTERCOM_HS_LED2, LFPG_INTERCOM_RVMAT_BLUE);
        }
        else
        {
            SetObjectMaterial(LFPG_INTERCOM_HS_LED2, LFPG_INTERCOM_RVMAT_OFF);
        }

        // Knob_input: 0.0 = off, 1.0 = on
        if (m_SwitchOn)
        {
            SetAnimationPhase("knob_input", 1.0);
        }
        else
        {
            SetAnimationPhase("knob_input", 0.0);
        }

        // Knob_freq: frequency dial position (0.0 to 1.0)
        float freqPhase = 0.0;
        if (m_FrequencyIndex > 0)
        {
            freqPhase = m_FrequencyIndex / 6.0;
        }
        string animFreq = "knob_freq";
        SetAnimationPhase(animFreq, freqPhase);

        // Microphone visibility: show if radio installed
        if (m_RadioInstalled)
        {
            SetObjectTexture(LFPG_INTERCOM_HS_MIC, LFPG_INTERCOM_MIC_TEX);
            SetObjectMaterial(LFPG_INTERCOM_HS_MIC, LFPG_INTERCOM_MIC_RVMAT);
        }
        else
        {
            SetObjectTexture(LFPG_INTERCOM_HS_MIC, "");
            SetObjectMaterial(LFPG_INTERCOM_HS_MIC, "");
        }
		m_VisualPowered = m_PoweredNet;
		m_VisualSwitchOn = m_SwitchOn;
		m_VisualRadioInstalled = m_RadioInstalled;
		m_VisualBroadcastEnabled = m_BroadcastEnabled;
		m_VisualFrequencyIndex = m_FrequencyIndex;
		m_VisualsInitialized = true;
        #endif
    }

    // ============================================
    // Toggle logic (called by action, server only)
    // ============================================
    void LFPG_ToggleIntercom()
    {
        #ifdef SERVER
        m_SwitchOn = !m_SwitchOn;
        string togMsg = "[LFPG_Intercom] Toggle ";
        if (m_SwitchOn)
        {
            togMsg = togMsg + "ON";
        }
        else
        {
            togMsg = togMsg + "OFF";
        }
        togMsg = togMsg + " id=";
        togMsg = togMsg + m_DeviceId;
        LFPG_Util.Info(togMsg);

        LFPG_UpdateGhostRadio();
        LFPG_UpdateGhostPAS();

        LFPG_NetworkManager.Get().RequestPropagate(m_DeviceId);

        m_SoundEvent = LFPG_SND_KNOB_CLICK;
        m_SoundEventSeq = (m_SoundEventSeq + 1) % 256;
        SetSynchDirty();

        #endif
    }

    // ============================================
    // State accessors
    // ============================================
    bool LFPG_GetSwitchOn()
    {
        return m_SwitchOn;
    }

    bool LFPG_GetRadioInstalled()
    {
        return m_RadioInstalled;
    }

    bool LFPG_GetBroadcastEnabled()
    {
        return m_BroadcastEnabled;
    }

    int LFPG_GetFrequencyIndex()
    {
        return m_FrequencyIndex;
    }

    int LFPG_GetLastRFToggleTime()
    {
        return m_LastRFToggleTime;
    }

    // ============================================
    // RF Toggle
    // ============================================
    void LFPG_ExecuteRFToggle()
    {
        #ifdef SERVER
        int now = g_Game.GetTime();
        int elapsed = now - m_LastRFToggleTime;
        if (elapsed < LFPG_INTERCOM_RF_COOLDOWN_MS)
            return;

        m_LastRFToggleTime = now;

        array<EntityAI> allDevices = new array<EntityAI>;
        LFPG_DeviceRegistry.Get().GetAll(allDevices);

        vector myPos = GetPosition();
        int i;
        int count = allDevices.Count();
        int toggled = 0;

        for (i = 0; i < count; i = i + 1)
        {
            EntityAI device = allDevices[i];
            if (!device)
                continue;

            if (device == this)
                continue;

            float distSq = LFPG_WorldUtil.DistSq(myPos, device.GetPosition());
            if (distSq > LFPG_INTERCOM_RF_RANGE_SQ)
                continue;

            if (!LFPG_DeviceAPI.IsRFCapable(device))
                continue;

            bool result = LFPG_DeviceAPI.RemoteToggle(device);
            if (result)
            {
                toggled = toggled + 1;
            }
        }

        if (LFPG_LOG_LEVEL >= 1)
        {
            string rfMsg = "[LFPG_Intercom] RF toggle executed: ";
            rfMsg = rfMsg + toggled.ToString();
            rfMsg = rfMsg + " devices toggled, id=";
            rfMsg = rfMsg + m_DeviceId;
            LFPG_Util.Info(rfMsg);
        }

        m_SoundEvent = LFPG_SND_RF_BEEP;
        m_SoundEventSeq = (m_SoundEventSeq + 1) % 256;
        SetSynchDirty();
        #endif
    }

    void LFPG_EvaluateToggleInput()
    {
        #ifdef SERVER
        if (!m_PoweredNet || !m_SwitchOn)
        {
            m_PrevToggleInput = false;
            return;
        }

        float togglePower = 0.0;
        LFPG_ElecGraph graph = LFPG_NetworkManager.Get().GetGraph();
        if (graph)
        {
            array<ref LFPG_ElecEdge> inEdges = graph.GetIncoming(m_DeviceId);
            if (inEdges)
            {
                int i;
                int edgeCount = inEdges.Count();
                for (i = 0; i < edgeCount; i = i + 1)
                {
                    LFPG_ElecEdge edge = inEdges[i];
                    if (!edge)
                        continue;

                    // A disabled edge (memory cell output that is off) keeps its last allocation.
                    if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                        continue;

                    if (edge.m_TargetPort == "input_toggle")
                    {
                        togglePower = togglePower + edge.m_AllocatedPower;
                    }
                }
            }
        }

        bool currentInput = togglePower >= LFPG_INTERCOM_TOGGLE_INPUT_MIN;

        if (currentInput && !m_PrevToggleInput)
        {
            if (LFPG_LOG_LEVEL >= 1)
            {
                string edgeMsg = "[LFPG_Intercom] Toggle input rising edge detected, id=";
                edgeMsg = edgeMsg + m_DeviceId;
                LFPG_Util.Info(edgeMsg);
            }
            LFPG_ExecuteRFToggle();
        }

        m_PrevToggleInput = currentInput;
        #endif
    }

    // ============================================
    // T2: Ghost Radio Lifecycle
    // ============================================
    protected void LFPG_SpawnGhostRadio()
    {
        #ifdef SERVER
        if (m_GhostRadio)
            return;

        vector pos = GetPosition();
        string ghostClass = "LFPG_GhostRadio";
        Object ghostObj = g_Game.CreateObjectEx(ghostClass, pos, ECE_CREATEPHYSICS);
        m_GhostRadio = LFPG_GhostRadio.Cast(ghostObj);
        if (!m_GhostRadio)
        {
            string errGhost = "[LFPG_Intercom] Failed to spawn GhostRadio at ";
            errGhost = errGhost + pos.ToString();
            LFPG_Util.Error(errGhost);
            return;
        }

        ComponentEnergyManager ghostCEM = m_GhostRadio.GetCompEM();
        if (ghostCEM)
        {
            ghostCEM.SetEnergy(9999);
            ghostCEM.SwitchOn();
        }
        m_GhostRadio.EnableBroadcast(true);
        m_GhostRadio.EnableReceive(true);
        m_GhostRadio.SetFrequencyByIndex(m_FrequencyIndex);
        m_GhostRadio.SetSynchDirty();

        if (LFPG_LOG_LEVEL >= 1)
        {
            string spawnMsg = "[LFPG_Intercom] GhostRadio spawned at ";
            spawnMsg = spawnMsg + pos.ToString();
            spawnMsg = spawnMsg + " freq=";
            spawnMsg = spawnMsg + m_FrequencyIndex.ToString();
            spawnMsg = spawnMsg + " id=";
            spawnMsg = spawnMsg + m_DeviceId;
            LFPG_Util.Info(spawnMsg);
        }
        #endif
    }

    protected void LFPG_DestroyGhostRadio()
    {
        #ifdef SERVER
        if (m_GhostRadio)
        {
            g_Game.ObjectDelete(m_GhostRadio);
            m_GhostRadio = null;

            if (LFPG_LOG_LEVEL >= 1)
            {
                string destroyMsg = "[LFPG_Intercom] GhostRadio destroyed, id=";
                destroyMsg = destroyMsg + m_DeviceId;
                LFPG_Util.Info(destroyMsg);
            }
        }
        #endif
    }

    protected void LFPG_UpdateGhostRadio()
    {
        #ifdef SERVER
        if (m_RadioInstalled && m_PoweredNet && m_SwitchOn && m_BroadcastEnabled && !m_GhostRadio)
        {
            LFPG_SpawnGhostRadio();
        }
        else if (!(m_RadioInstalled && m_PoweredNet && m_SwitchOn && m_BroadcastEnabled) && m_GhostRadio)
        {
            LFPG_DestroyGhostRadio();
        }
        #endif
    }

    // ============================================
    // T2: Ghost PAS Broadcaster Lifecycle
    // ============================================
    protected void LFPG_SpawnGhostPAS()
    {
        #ifdef SERVER
        if (m_GhostPAS)
            return;

        vector pasPos = GetPosition();
        string pasClass = "LFPG_GhostPASBroadcaster";
        Object pasObj = g_Game.CreateObjectEx(pasClass, pasPos, ECE_CREATEPHYSICS);
        m_GhostPAS = LFPG_GhostPASBroadcaster.Cast(pasObj);
        if (!m_GhostPAS)
        {
            string errPas = "[LFPG_Intercom] Failed to spawn GhostPASBroadcaster at ";
            errPas = errPas + pasPos.ToString();
            LFPG_Util.Error(errPas);
            return;
        }

        ComponentEnergyManager pasCEM = m_GhostPAS.GetCompEM();
        if (pasCEM)
        {
            pasCEM.SetEnergy(9999);
            pasCEM.SwitchOn();
        }

        if (LFPG_LOG_LEVEL >= 1)
        {
            string pasSpawnMsg = "[LFPG_Intercom] GhostPASBroadcaster spawned at ";
            pasSpawnMsg = pasSpawnMsg + pasPos.ToString();
            pasSpawnMsg = pasSpawnMsg + " id=";
            pasSpawnMsg = pasSpawnMsg + m_DeviceId;
            LFPG_Util.Info(pasSpawnMsg);
        }
        #endif
    }

    protected void LFPG_DestroyGhostPAS()
    {
        #ifdef SERVER
        if (m_GhostPAS)
        {
            g_Game.ObjectDelete(m_GhostPAS);
            m_GhostPAS = null;

            if (LFPG_LOG_LEVEL >= 1)
            {
                string pasDestroyMsg = "[LFPG_Intercom] GhostPASBroadcaster destroyed, id=";
                pasDestroyMsg = pasDestroyMsg + m_DeviceId;
                LFPG_Util.Info(pasDestroyMsg);
            }
        }
        #endif
    }

    protected void LFPG_UpdateGhostPAS()
    {
        #ifdef SERVER
        if (m_RadioInstalled && m_PoweredNet && m_SwitchOn && m_BroadcastEnabled && !m_GhostPAS)
        {
            LFPG_SpawnGhostPAS();
        }
        else if (!(m_RadioInstalled && m_PoweredNet && m_SwitchOn && m_BroadcastEnabled) && m_GhostPAS)
        {
            LFPG_DestroyGhostPAS();
        }
        #endif
    }

    // ============================================
    // T2: Install Radio
    // ============================================
    void LFPG_InstallRadio()
    {
        #ifdef SERVER
        m_RadioInstalled = true;
        m_FrequencyIndex = 0;
        SetSynchDirty();

        LFPG_UpdateGhostRadio();
        LFPG_UpdateGhostPAS();

        // T1 to T2 raises this consumer's demand (10 to 20 u/s): ask the
        // graph to re-read the node so the reservation does not lag behind
        // until some other event refreshes it (audit A-02).
        if (m_DeviceId != "")
        {
            LFPG_NetworkManager nm = LFPG_NetworkManager.Get();
            if (nm) nm.RequestPropagate(m_DeviceId);
        }

        string installMsg = "[LFPG_Intercom] Radio installed, id=";
        installMsg = installMsg + m_DeviceId;
        LFPG_Util.Info(installMsg);
        #endif
    }

    // ============================================
    // T2: Toggle Broadcast
    // ============================================
    void LFPG_ToggleBroadcast()
    {
        #ifdef SERVER
        m_BroadcastEnabled = !m_BroadcastEnabled;
        LFPG_UpdateGhostRadio();
        LFPG_UpdateGhostPAS();

        string bcMsg = "[LFPG_Intercom] Broadcast ";
        if (m_BroadcastEnabled)
        {
            bcMsg = bcMsg + "ENABLED";
        }
        else
        {
            bcMsg = bcMsg + "DISABLED";
        }
        bcMsg = bcMsg + " id=";
        bcMsg = bcMsg + m_DeviceId;
        LFPG_Util.Info(bcMsg);

        if (m_BroadcastEnabled)
        {
            m_SoundEvent = LFPG_SND_STATIC_BURST;
            m_SoundEventSeq = (m_SoundEventSeq + 1) % 256;
        }
        SetSynchDirty();

        #endif
    }

    // ============================================
    // T2: Cycle Frequency
    // ============================================
    void LFPG_CycleFrequency()
    {
        #ifdef SERVER
        m_FrequencyIndex = m_FrequencyIndex + 1;
        if (m_FrequencyIndex >= LFPG_INTERCOM_FREQ_COUNT)
        {
            m_FrequencyIndex = 0;
        }
        if (m_GhostRadio)
        {
            m_GhostRadio.SetFrequencyByIndex(m_FrequencyIndex);
            m_GhostRadio.SetSynchDirty();
        }

        string freqMsg = "[LFPG_Intercom] Frequency changed to index=";
        freqMsg = freqMsg + m_FrequencyIndex.ToString();
        freqMsg = freqMsg + " id=";
        freqMsg = freqMsg + m_DeviceId;
        LFPG_Util.Info(freqMsg);

        m_SoundEvent = LFPG_SND_KNOB_CLICK;
        m_SoundEventSeq = (m_SoundEventSeq + 1) % 256;
        SetSynchDirty();

        #endif
    }
};
