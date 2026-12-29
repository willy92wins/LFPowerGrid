// =========================================================
// LF_PowerGrid - Wash Hands at Water Pump (v1.1.0 Sprint W2)
//
// Parity with vanilla ActionWashHandsWell.
// CCINone + CCTObject. T1: powered. T2: powered OR tank > 0.
// [FIX-11] Full agent cleanup logic matching vanilla.
// =========================================================

class LFPG_ActionWashHandsPumpCB : ActionContinuousBaseCB
{
    override void CreateActionComponent()
    {
        m_ActionData.m_ActionComponent = new CAContinuousRepeat(UATimeSpent.WASH_HANDS);
    }
};

class LFPG_ActionWashHandsPump : ActionContinuousBase
{
    void LFPG_ActionWashHandsPump()
    {
        m_CallbackClass = LFPG_ActionWashHandsPumpCB;
        m_CommandUID = DayZPlayerConstants.CMD_ACTIONFB_WASHHANDSWELL;
        m_FullBody = true;
        m_StanceMask = DayZPlayerConstants.STANCEMASK_CROUCH;
        m_Text = "#STR_LFPG_ACTION_WASH_PUMP";
    }

    override void CreateConditionComponents()
    {
        m_ConditionItem = new CCINone;
        m_ConditionTarget = new CCTObject(UAMaxDistances.DEFAULT);
    }

    override typename GetInputType()
    {
        return ContinuousInteractActionInput;
    }

    override bool ActionCondition(PlayerBase player, ActionTarget target, ItemBase item)
    {
        if (!player || !target)
            return false;

        if (!player.HasBloodyHands())
            return false;

        // Must have empty hands
        if (player.GetItemInHands())
            return false;

        // Must not have gloves (vanilla parity)
        EntityAI gloves = player.GetItemOnSlot("Gloves");
        if (gloves)
            return false;

        Object targetObj = target.GetObject();
        if (!targetObj)
            return false;

        LFPG_WaterPump pump1 = LFPG_WaterPump.Cast(targetObj);
        if (pump1)
        {
            // v5.1: T1 water goes entirely to sprinkler — no washing
            if (pump1.LFPG_GetHasSprinklerOutput())
                return false;

            EntityAI ent1 = EntityAI.Cast(targetObj);
            return LFPG_PumpHelper.VerifyPowered(ent1);
        }

        LFPG_WaterPump_T2 pump2 = LFPG_WaterPump_T2.Cast(targetObj);
        if (pump2)
        {
            EntityAI ent2 = EntityAI.Cast(targetObj);
            bool t2Powered = LFPG_PumpHelper.VerifyPowered(ent2);

            if (t2Powered)
            {
                // v5.1: 3+ sprinklers with empty tank → no water left
                int sprCnt = pump2.LFPG_GetConnectedSprinklerCount();
                if (sprCnt >= 3)
                {
                    float tankCheck = pump2.LFPG_GetTankLevel();
                    if (tankCheck <= 0.0)
                        return false;
                }
                return true;
            }

            float tankLvl = pump2.LFPG_GetTankLevel();
            if (tankLvl > 0.0)
                return true;
        }

        return false;
    }

    override void OnFinishProgressServer(ActionData action_data)
    {
        if (!action_data || !action_data.m_Target || !action_data.m_Player)
            return;

        Object targetObj = action_data.m_Target.GetObject();
        if (!targetObj)
            return;

        PlayerBase player = action_data.m_Player;
        EntityAI targetEnt = EntityAI.Cast(targetObj);
        if (!targetEnt)
            return;

        bool powered = false;
        int tankLiquidType = 0;

        LFPG_WaterPump pump1 = LFPG_WaterPump.Cast(targetObj);
        LFPG_WaterPump_T2 pump2 = LFPG_WaterPump_T2.Cast(targetObj);

        if (pump1)
        {
            powered = LFPG_PumpHelper.VerifyPowered(targetEnt);
        }
        if (pump2)
        {
            powered = LFPG_PumpHelper.VerifyPowered(targetEnt);
            tankLiquidType = pump2.LFPG_GetTankLiquidType();
        }

        // Server-side authority: abort if no valid water source
        if (pump1 && !powered)
            return;

        if (pump2 && !powered)
        {
            float srvTankLvl = pump2.LFPG_GetTankLevel();
            if (srvTankLvl <= 0.0)
                return;
        }

        int liquidType = LFPG_PumpHelper.DetermineLiquidType(targetEnt, powered, tankLiquidType);

        // [FIX-11] Full agent cleanup (vanilla parity)
        PluginLifespan lifespan = PluginLifespan.Cast(GetPlugin(PluginLifespan));
        if (lifespan)
        {
            lifespan.UpdateBloodyHandsVisibility(player, false);
        }

        // Same as the vanilla well: any water clears salmonella, only clean water clears cholera.
        player.ClearBloodyHandsPenaltyChancePerAgent(eAgents.SALMONELLA);
        if (liquidType == LIQUID_CLEANWATER)
        {
            player.ClearBloodyHandsPenaltyChancePerAgent(eAgents.CHOLERA);
        }

        // T2 unpowered: decrement tank
        if (pump2 && !powered)
        {
            float level = pump2.LFPG_GetTankLevel();
            level = level - LFPG_PUMP_TANK_WASH_COST;
            if (level < 0.0)
            {
                level = 0.0;
            }
            pump2.LFPG_SetTankLevel(level);
        }
    }

    #ifndef SERVER
    override void OnFinishProgressClient(ActionData action_data)
    {
        // SEffectManager is client-side only
        if (action_data && action_data.m_Target)
        {
            Object sndObj = action_data.m_Target.GetObject();
            if (sndObj)
            {
                EntityAI sndEnt = EntityAI.Cast(sndObj);
                if (sndEnt)
                {
                    SEffectManager.PlaySound(LFPG_PUMP_WATER_SOUNDSET, sndEnt.GetPosition());
                }
            }
        }
    }
    #endif
};
