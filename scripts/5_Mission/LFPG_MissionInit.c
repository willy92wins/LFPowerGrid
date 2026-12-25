// =========================================================
// LF_PowerGrid - mission hooks (v1.0.0)
//
// v1.0.0: Clean rewrite.
//   - OnKeyPress override: delega SPACE/Q/E al viewport.
//     NO llama super cuando CCTV activo (evita crash de BBP).
//   - super.OnUpdate se llama SIEMPRE — sin skip, sin cooldown.
//     Camera de script (new Camera) no corrompe estado del engine.
//   - ShouldSkipInspector solo cubre viewport activo.
// =========================================================

modded class MissionServer
{
    override void OnInit()
    {
        super.OnInit();
        // Entities restored inside super.OnInit() can reconcile before the
        // mission is reachable; this drains anything that had to wait.
        LFPG_AtmStock.DrainPendingReconcile(this);
        LFPG_NetworkManager initNm = LFPG_NetworkManager.Get();
        if (initNm) initNm.StartServerScheduler();
        // F6 B1: devices restored during super.OnInit() registered while
        // Get() returned the inert fallback. Re-register every known device
        // now that the mission-backed manager exists (RegisterX is idempotent).
        if (initNm)
        {
            array<EntityAI> lfpgBootDevices = new array<EntityAI>;
            LFPG_DeviceRegistry.Get().GetAll(lfpgBootDevices);
            int lfpgBootIdx;
            for (lfpgBootIdx = 0; lfpgBootIdx < lfpgBootDevices.Count(); lfpgBootIdx = lfpgBootIdx + 1)
            {
                LFPG_DeviceBase lfpgBootDev = LFPG_DeviceBase.Cast(lfpgBootDevices[lfpgBootIdx]);
                if (lfpgBootDev) lfpgBootDev.LFPG_RegisterWithNetworkManager(initNm);
            }
        }
        Print(LFPG_LOG_PREFIX + "MissionServer OnInit (v" + LFPG_VERSION_STR + ")");
    }

    void LFPG_RunOrphanSweep()
    {
        LFPG_BalanceProvider_NativeImpl.SweepOrphanClaims();
    }

    override void InvokeOnConnect(PlayerBase player, PlayerIdentity identity)
    {
        super.InvokeOnConnect(player, identity);
        LFPG_BTCHelper.ReconcilePendingAccountSell(player);
    }

	override void PlayerDisconnected(PlayerBase player, PlayerIdentity identity, string uid)
	{
		// Vanilla passes the hashed UID even when the identity has already expired.
		LFPG_BTCSessionRegistry.ReleaseDisconnected(uid);
		super.PlayerDisconnected(player, identity, uid);
	}

    override void OnMissionStart()
    {
        super.OnMissionStart();
        // This one-shot entry point owns no handler state or staged references.
        // BTC handlers remain synchronous; their IN_FLIGHT assumption is unchanged.
        GetGame().GetCallQueue(CALL_CATEGORY_SYSTEM).CallLater(LFPG_RunOrphanSweep, LFPG_BalanceProvider_NativeImpl.LFPG_BTC_ORPHAN_SWEEP_DELAY_MS, false);
    }

    override void OnMissionFinish()
    {
        LFPG_NetworkManager nm = LFPG_NetworkManager.GetExisting();
        if (nm)
        {
            nm.StopServerScheduler();
            nm.FlushVanillaOnShutdown();
        }
        LFPG_BalanceProvider activeBalance = LFPG_BalanceRegistry.GetActive();
        if (activeBalance && activeBalance.GetName() == "Native")
            LFPG_BalanceProvider_NativeImpl.FlushBalanceOnShutdown();
        if (GetGame())
            GetGame().GetCallQueue(CALL_CATEGORY_SYSTEM).Remove(LFPG_RunOrphanSweep);
        LFPG_BalanceProvider_NativeImpl.ResetMissionClaimState();
        // If the shutdown flush failed, m_VanillaDirty stays set and the
        // unsaved wires exist only in this manager's memory. Releasing it
        // would let a later mission build a fresh manager from disk and
        // lose them, so in that case both statics stay retained (the old
        // reuse-on-next-mission behaviour) and are reported as leaked.
        bool vanillaWritesPending = false;
        if (nm)
            vanillaWritesPending = nm.HasPendingVanillaWrites();
        if (!vanillaWritesPending)
        {
            LFPG_BTCPriceFetcher.Destroy();
            LFPG_BalanceRegistry.Reset();
            LFPG_NetworkManager.ReleaseInstance();
        }
        super.OnMissionFinish();
    }

    override LFPG_ElecGraph LFPG_CreateElecGraph() { return new LFPG_ElecGraphImpl(); }

    override LFPG_NetworkManager LFPG_CreateNetworkManager() { return new LFPG_NetworkManagerImpl(); }

    override LFPG_ServerActions LFPG_CreateServerActions() { return new LFPG_ServerActionsImpl(); }

    override void LFPG_DispatchServerRPC(PlayerBase player, PlayerIdentity sender, int subId, ParamsReadContext ctx)
    {
        LFPG_RPCServerHandlerImpl.Dispatch(player, sender, subId, ctx);
    }

    override bool LFPG_AtmCanPrepareStockMutation(string deviceId, int stockBefore, int stockTarget)
    {
        return LFPG_BalanceProvider_NativeImpl.CanPrepareStockMutation(deviceId, stockBefore, stockTarget);
    }

    override bool LFPG_AtmPrepareStockMutation(string deviceId, int stockBefore, int stockTarget)
    {
        return LFPG_BalanceProvider_NativeImpl.PrepareStockMutation(deviceId, stockBefore, stockTarget);
    }

    override void LFPG_AtmReconcileLoaded(LFPG_BTCAtmBase atm)
    {
        LFPG_BalanceProvider_NativeImpl.ReconcileLoadedAtm(atm);
    }

    override void LFPG_AtmReportKillDropDenied(string deviceId, int stock)
    {
        LFPG_BalanceProvider_NativeImpl.ReportKillDropDenied(deviceId, stock);
    }

    override int LFPG_NativeGetPlayerBalance(string uid)
    {
        return LFPG_BalanceProvider_NativeImpl.ReadPlayerBalance(uid);
    }

    override bool LFPG_NativeSetPlayerBalance(string uid, int balance)
    {
        return LFPG_BalanceProvider_NativeImpl.WritePlayerBalance(uid, balance);
    }
};

#ifndef SERVER
modded class MissionGameplay
{
    override LFPG_NetworkManager LFPG_CreateNetworkManager() { return new LFPG_NetworkManagerImpl(); }

    // Offline sessions run MissionGameplay without a MissionServer, so the
    // factory has to answer here too or a heater never heats in singleplayer.
    override LFPG_ServerActions LFPG_CreateServerActions() { return new LFPG_ServerActionsImpl(); }

    protected bool m_LFPG_WasActive      = false;
    protected bool m_LFPG_SyncRequested   = false;
    protected bool m_LFPG_WidgetsCreated  = false;

    // COT pattern: ResetGUI is called by vanilla OnSelectPlayer.
    // During SelectPlayer(sender, NULL) this crashes the client.
    // Flag m_LFPG_SkipResetGUI is inherited from modded MissionBaseWorld (4_World).
    // LFPG_SetSkipResetGUI() setter also inherited.
    override void ResetGUI()
    {
        if (m_LFPG_SkipResetGUI)
        {
            m_LFPG_SkipResetGUI = false;
            Print("[LF_PowerGrid] ResetGUI skipped (CCTV spectator transition)");
            return;
        }
        super.ResetGUI();
    }

    override void OnInit()
    {
        super.OnInit();

        Print(LFPG_LOG_PREFIX + "MissionGameplay OnInit (v" + LFPG_VERSION_STR + ")");

        Print(LFPG_LOG_PREFIX + "Resetting client singletons...");
        LFPG_CableHUD.Reset();
        LFPG_CableRenderer.Reset();
        LFPG_WiringClient.Reset();
        LFPG_DeviceInspector.Init();

        LFPG_CameraViewport.Reset();
        LFPG_SearchlightController.Reset();
        LFPG_SearchlightLightManager.Reset();
        // v1.2.3: TEST view is constructed lazily by LFPG_SorterView_TEST.Open().
        LFPG_BTCAtmView.Init();
        LFPG_LaserBeamRenderer.Reset();
        LFPG_ActionRaycast.InitProximityCache();
        LFPG_TankHUD.Init();
        LFPG_BTCAtmClientData.Reset();

        Print(LFPG_LOG_PREFIX + "Client singletons reset complete");
    }

    // =========================================================
    // OnKeyPress — funciona incluso con Camera activa.
    // Cuando CCTV activo: consume la tecla, NO llama super.
    // =========================================================
    override void OnKeyPress(int key)
    {
        LFPG_CameraViewport vp = LFPG_CameraViewport.Get();
        if (vp && vp.IsActive())
        {
            vp.HandleKeyDown(key);
            return;
        }

        // v2.4 Bug A+D: When Sorter UI open, consume ALL keys.
        // ESC (key==1) triggers double-ESC pattern.
        // All other keys are swallowed (no super call).
        // EditBox typing uses widget event path, not OnKeyPress.
        if (LFPG_SorterView_TEST.IsOpen())
        {
            if (key == 1)
            {
                LFPG_SorterView_TEST.HandleEscKey();
            }
            return;
        }

        // BTC ATM UI: same pattern as Sorter
        if (LFPG_BTCAtmView.IsOpen())
        {
            if (key == 1)
            {
                LFPG_BTCAtmView.HandleEscKey();
            }
            return;
        }

        // 3D cables: F9 with a cable reel or pliers in hands toggles 2D / 3D,
        // in plain gameplay only (LFPG_C3DCanToggle).
        if (key == KeyCode.KC_F9 && LFPG_C3DCanToggle())
        {
            PlayerBase c3dPlayer = PlayerBase.Cast(g_Game.GetPlayer());
            bool c3dTool = false;
            if (c3dPlayer)
            {
                if (LFPG_WorldUtil.PlayerHasCableReelInHands(c3dPlayer))
                    c3dTool = true;
                else if (LFPG_WorldUtil.PlayerHasPliersInHands(c3dPlayer))
                    c3dTool = true;
            }
            if (c3dTool)
            {
                int c3dMode = LFPG_Cable3D.ToggleMode();
                string c3dMsg = "Cables: ";
                c3dMsg = c3dMsg + LFPG_Cable3D.ModeName(c3dMode);
                LFPG_ShowMsg(c3dMsg);
            }
        }

        super.OnKeyPress(key);
    }

    // =========================================================
    // OnKeyRelease — clears WASD held state for CCTV pan.
    // =========================================================
    override void OnKeyRelease(int key)
    {
        LFPG_CameraViewport vp = LFPG_CameraViewport.Get();
        if (vp && vp.IsActive())
        {
            vp.HandleKeyUp(key);
            return;
        }

        // A7: Consume ESC release when BTC ATM or Sorter was just closed
        // to prevent engine from opening pause menu
        if (key == 1)
        {
            if (LFPG_BTCAtmView.IsOpen())
                return;
            if (LFPG_BTCAtmView.IsEscCooldown())
                return;
            if (LFPG_SorterView_TEST.IsOpen())
                return;
            if (LFPG_SorterView_TEST.IsEscCooldown())
                return;
        }

        super.OnKeyRelease(key);
    }

    // F9 cable mode toggle only in plain gameplay: no scripted menu on top
    // (inventory, pause and chat are UIScriptedMenus; vanilla
    // MissionGameplay.OnItemUsed uses the same GetMenu() test) and game focus
    // held (the mod panels take it with Input.ChangeGameFocus).
    protected bool LFPG_C3DCanToggle()
    {
        UIManager uiMgr = g_Game.GetUIManager();
        if (uiMgr && uiMgr.GetMenu())
            return false;
        Input inp = g_Game.GetInput();
        if (inp && !inp.HasGameFocus())
            return false;
        return true;
    }

    // U6: los dos paneles cerraban con este mismo predicado, copiado dos veces.
    protected bool LFPG_ShouldCloseUI(PlayerBase player)
    {
        if (!player)
            return true;
        if (!player.IsAlive())
            return true;
        return player.IsUnconscious();
    }

    override void OnUpdate(float timeslice)
    {
        super.OnUpdate(timeslice);

        if (g_Game.IsDedicatedServer())
            return;

        // U6: el jugador local se resuelve UNA vez por frame. Antes habia cuatro
        // GetPlayer() en este mismo OnUpdate, con tres nombres distintos porque en
        // Enforce los locales son de ambito de funcion y no se pueden redeclarar.
        PlayerBase player = PlayerBase.Cast(g_Game.GetPlayer());

        // ---- R2: Force-close Sorter UI if player dies or goes unconscious ----
        // SetDisabled(true) would remain stuck without this guard.
        // Pattern: TraderPlus, Expansion Trader use same OnUpdate check.
        if (LFPG_SorterView_TEST.IsOpen() && LFPG_ShouldCloseUI(player))
        {
            LFPG_SorterView_TEST.Close();
        }

        // ---- Force-close BTC ATM UI if player dies or goes unconscious ----
        if (LFPG_BTCAtmView.IsOpen() && LFPG_ShouldCloseUI(player))
        {
            LFPG_BTCAtmView.Close();
        }

        // ---- FullSync: once when player position is valid ----
        if (!m_LFPG_SyncRequested)
        {
            if (player)
            {
                vector syncPos = player.GetPosition();
                if (syncPos[0] != 0.0 || syncPos[1] != 0.0 || syncPos[2] != 0.0)
                {
                    m_LFPG_SyncRequested = true;
                    LFPG_WiringClient.RequestFullSync();
                }
            }
        }

        // ---- CCTV overlay widgets: crear en contexto OnUpdate (seguro) ----
        // CreateWidgets() cuelga cuando se llama desde contexto RPC.
        // Creamos los widgets aquí (hidden) y solo Show(true/false) desde RPC.
        if (!m_LFPG_WidgetsCreated && m_LFPG_SyncRequested)
        {
            LFPG_CameraViewport vpInit = LFPG_CameraViewport.Get();
            if (vpInit)
            {
                bool widgetsOk = vpInit.InitWidgets();
                if (widgetsOk)
                {
                    m_LFPG_WidgetsCreated = true;
                }
            }
        }

        // ---- Wiring session lifecycle ----
        LFPG_WiringClient wc = LFPG_WiringClient.Get();
        bool isActive = wc.IsActive();

        if (isActive && !m_LFPG_WasActive)
        {
            m_LFPG_WasActive = true;
            LFPG_ShowMsg("Wiring: scroll to place waypoint / finish / cancel.");
        }

        if (!isActive && m_LFPG_WasActive)
        {
            m_LFPG_WasActive = false;
        }

        // ---- Tick del viewport CCTV ----
        LFPG_CameraViewport viewport = LFPG_CameraViewport.Get();
        if (viewport)
        {
            viewport.Tick(timeslice);
        }

        // ---- Tick del searchlight grab controller ----
        LFPG_SearchlightController slCtrl = LFPG_SearchlightController.Get();
        if (slCtrl)
        {
            slCtrl.Tick(timeslice);
        }
        LFPG_SearchlightLightManager.Tick();

        // ---- Render cables + preview + CCTV overlay ----
        bool skipCameraOps = false;
        if (viewport)
        {
            skipCameraOps = viewport.ShouldSkipInspector();
        }

        LFPG_CableRenderer renderer = LFPG_CableRenderer.Get();
        LFPG_LaserBeamRenderer laserR = LFPG_LaserBeamRenderer.Get();

        // U6: mantenimiento de los renderers, gobernado por el frame en vez de por
        // cinco cadenas CallLater repetidas. Va SIN condicionar a que haya algo que
        // dibujar: RetryTick y ReconcileTick existen justamente para construir cables
        // que todavia no se renderizan, y colgarlos de HasRenderableWires los mataria.
        if (renderer)
        {
            renderer.MaintenanceTick(timeslice);
        }
        if (laserR)
        {
            laserR.MaintenanceTick(timeslice);
        }

        bool cableProducerActive = (renderer && renderer.HasRenderableWires() && !LFPG_Cable3D.Is3D());
        bool laserProducerActive = (laserR && laserR.HasActiveBeams());
        bool canvasProducerActive = (!skipCameraOps && (cableProducerActive || laserProducerActive || isActive));

        LFPG_CableHUD hud = LFPG_CableHUD.Get();
        hud.BeginFrame(canvasProducerActive);

		// TickPreview also expires wiring sessions and guards its own drawing with IsReady.
		bool canvasFrameReady = hud.IsReady();
		if (canvasProducerActive && canvasFrameReady)
        {
            if (cableProducerActive)
            {
                renderer.DrawFrame();
            }
            if (laserProducerActive)
            {
                laserR.DrawFrame();
            }
        }
		if (isActive && !skipCameraOps)
		{
			LFPG_WiringClient.TickPreview();
		}
		if (canvasProducerActive && canvasFrameReady)
		{
			hud.EndFrame();
		}

        if (viewport)
        {
            viewport.DrawOverlay();
        }

        // Telemetry tick
        LFPG_Telemetry.Tick(g_Game.GetTime());

        // TankHUD tick
        LFPG_TankHUD tankHud = LFPG_TankHUD.Get();
		if (tankHud) tankHud.Tick();

        // DeviceInspector — skip durante CCTV activo
        if (!skipCameraOps)
        {
            LFPG_DeviceInspector.Tick();
        }
        else
        {
            LFPG_DeviceInspector.ForceHide();
        }

        // ---- Auto-cancel wiring: cable reel removed from hands ----
        if (!isActive)
            return;

        if (!player)
            return;

        HumanInventory hinv = player.GetHumanInventory();
        if (!hinv)
            return;

        EntityAI inHands = hinv.GetEntityInHands();
        if (!inHands || !inHands.IsKindOf(LFPG_CABLE_REEL_TYPE))
        {
            LFPG_ShowMsg("Wiring cancelled.");
            wc.Cancel();
        }
    }

    override void OnMissionFinish()
    {
        LFPG_WiringClient.Reset();
        LFPG_CableRenderer.Reset();
        LFPG_CableHUD.Reset();
        LFPG_LaserBeamRenderer.Reset();

        LFPG_DeviceInspector.Cleanup();

        LFPG_CameraViewport.Reset();
        LFPG_SearchlightController.Reset();
        LFPG_SearchlightLightManager.Reset();
        // Sprint 0 (2026-04-26): V4 TEST view cleanup
        LFPG_SorterView_TEST.Cleanup();
        LFPG_BTCAtmView.Cleanup();
        LFPG_TankHUD.Cleanup();

        super.OnMissionFinish();
    }

    protected void LFPG_ShowMsg(string text)
    {
        PlayerBase player = PlayerBase.Cast(g_Game.GetPlayer());
        if (!player)
            return;

        player.MessageStatus("[LFPG] " + text);
    }
};
#endif
