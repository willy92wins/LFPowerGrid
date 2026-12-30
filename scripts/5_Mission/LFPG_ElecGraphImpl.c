// =========================================================
// LF_PowerGrid - Electrical Graph (v1.0)
//
// In-memory directed graph of the electrical network.
// Nodes = devices, edges = wires. Rebuilt from wire data at
// startup, maintained incrementally during runtime.
//
// NOT persisted — wires are the source of truth.
// Server-only: all public methods are guarded by #ifdef SERVER.
//
// === POWER ALLOCATION (v1.0) ===
// Binary all-off policy: if totalDemand > availableOutput on any
// distributor node, ALL downstream of that node receives 0.
// AllocateOutput (~90 lines) is the sole allocation function.
// Overload state is per-node (m_Overloaded bool), not per-edge.
// PASSTHROUGH always reports real demand (self + downstream) via
// m_LastStableOutput, even when unpowered — prevents oscillation.
//
// === KEY SUBSYSTEMS ===
// - ProcessDirtyQueue: BFS propagation with node+edge budgets,
//   requeue limits, and deferred requeue for deep chains.
// - AllocateOutput: binary demand/allocation on outgoing edges.
//   Multi-source split via CountPoweredIncoming (Combiner pattern).
// - SyncNodeToEntity: syncs LoadRatio+Overloaded (SOURCE),
//   Powered+Overloaded (PASSTHROUGH), Powered (CONSUMER/CAMERA).
// - ValidateConsumerStates: bidirectional zombie/dark detection.
// - PostBulkRebuild: type-aware orphan SyncVar reset.
//
// === ANTI-OSCILLATION ===
// PASSTHROUGH demand signal = downstreamDemand + selfConsumption,
// always written to m_LastStableOutput regardless of power state.
// Demand is a topology property, not a power-flow property.
// Cold-start fallback: capacity estimate only while PASSTHROUGH demand
// is unknown (m_DemandKnown == false). A published zero stays zero.
//
// === SAFETY NETS ===
// - Component Watchdog: per-subnet node limit (v0.7.31)
// - Atomic Graph Mutations: deferred cleanup (v0.7.34)
// - Topology-aware downstream propagation (v0.7.38 B1)
// - Carryover requeue count reset (v0.7.38 RC-09)
// - Deferred requeue for requeue-limit orphans (v0.8.3)
// =========================================================

class LFPG_ElecGraphImpl : LFPG_ElecGraph
{
    // --- Nodes ---
    protected ref map<string, ref LFPG_ElecNode> m_Nodes;

    // --- Dual adjacency ---
    protected ref map<string, ref array<ref LFPG_ElecEdge>> m_Outgoing;
    protected ref map<string, ref array<ref LFPG_ElecEdge>> m_Incoming;

    // --- Connected components ---
    protected int m_NextComponentId;
    protected bool m_ComponentsDirty;

    // --- Propagation (Sprint 4.2 active) ---
    protected ref array<string> m_DirtyQueue;
    protected int m_DirtyQueueHead;      // H4: head index for O(1) dequeue without array copy
    protected int m_CurrentEpoch;
    // T5 W1-F08: epoch stamp per node for lazy requeue-count reset.
    // Avoids walking the full carryover queue at the start of every epoch.
    protected ref map<string, int> m_RequeueEpoch;

    // --- Telemetry ---
    protected int m_NodeCount;
    protected int m_EdgeCount;
    protected int m_LastRebuildMs;
    protected int m_LastProcessMs;        // Sprint 4.2 S2: time spent in ProcessDirtyQueue

    // --- Sprint 4.3: Edge budget tracking ---
    protected int m_EdgesVisitedThisEpoch;
    // T5 R21-T5-001: port-aware devices synchronously query graph edges
    // from SyncNodeToEntity. Charge those visits only while PDQ owns the
    // budget; external gameplay/UI queries must not mutate scheduler state.
    protected bool m_PropagationEdgeAccountingActive;

    // v0.7.46: Flag set by AllocateOutput when any edge's
    // m_AllocatedPower changed. ProcessDirtyQueue Step 3 uses this to
    // re-enqueue downstream even when total output is unchanged.
    protected bool m_AllocChanged;
    protected bool m_SignalChanged;
	// Reused per allocation call; compare final hard and soft power to entry state.
	protected ref array<float> m_PreviousAllocations;

    // v2.0: Soft demand total from last AllocateOutput call.
    // Set by AllocateOutput, read by PDQ demand signal section.
    // Avoids redundant outgoing edge iteration in demand signal.
    // Reset to 0.0 per-node in PDQ (alongside m_AllocChanged).
    protected float m_LastAllocSoftDemand;

    // --- v0.7.31 (Bloque B): Component Watchdog ---
    // m_ComponentSizes: populated in RebuildComponents(), keyed by componentId.
    // m_WdgQueue/m_WdgVisited: reusable BFS buffers for CountComponentLimited().
    // Max 256 entries → Clear() is negligible cost.
    protected ref map<int, int>     m_ComponentSizes;
    protected ref array<string>     m_WdgQueue;
    protected ref map<string, bool> m_WdgVisited;

    // --- v0.7.32 (Bloque C): Consumer Zombie Validation ---
    // Periodic sweep of consumer nodes to detect and fix "zombie" powered state.
    // m_ValidateTickCount: counts ProcessDirtyQueue calls (advances even when idle).
    // m_LastValidateTick: tick count when last validation batch ran.
    // m_ValidateNodeIdx: round-robin index into m_NodeList for budgeted batching.
    // m_ValidateFixCount: telemetry — total zombies fixed since startup.
    protected int m_ValidateTickCount;
    protected int m_LastValidateTick;
    // ProcessDirtyQueue call count (m_ValidateTickCount) of the last gate-retry round.
    protected int m_LastGateRetryTick;
    protected int m_ValidateNodeIdx;
    protected int m_ValidateFixCount;

    // Charger interval ledger and bounded round-robin registry.
    // Graph power transitions close the previous battery's interval.
    protected ref map<string, float> m_ChargerLastChargeSec;
	protected ref array<string> m_ChargerIds;
	protected ref map<string, Managed> m_ChargerEntities;
	protected ref map<string, Managed> m_ChargerBatteries;
	protected ref map<string, bool> m_ChargerCharging;
	protected int m_ChargerCursor;

    // --- v0.7.34 (Bloque E): Atomic Graph Mutations ---
    // When m_MutationActive is true, CleanupOrphanNode is deferred to
    // EndGraphMutation. Prevents premature node deletion during multi-op
    // sequences (e.g. replace wire = remove old + add new).
    // m_MutationDepth supports safe nesting (Begin can be called N times,
    // only the outermost End triggers cleanup).
    // m_DeferredOrphanCleanup: reusable buffer, cleared on End.
    protected bool m_MutationActive;
    protected int  m_MutationDepth;
    protected ref array<string> m_DeferredOrphanCleanup;

    // --- v0.8.3: Deferred requeue for requeue-limit orphans ---
    // When a node hits LFPG_MAX_REQUEUE_PER_EPOCH and is skipped, its dirty
    // state is preserved and the nodeId is added here. At the end of the epoch,
    // these nodes are re-inserted into the dirty queue for next-epoch processing
    // with reset requeue counts. Prevents permanent orphaning when downstream
    // converges while the node is limit-skipped.
    protected ref array<string> m_DeferredRequeue;
    protected int m_NextRequeueWarnMs;
    protected ref array<string> m_GateRetry;

    // --- v0.7.43 (Fix 3): NetworkID backup for entity re-resolution ---
    // When DeviceRegistry ref goes stale (entity streamed/recreated),
    // SyncNodeToEntity can re-resolve via GetObjectByNetworkId.
    // Populated in EnsureNode when entity is available. Session-local
    // (NetworkIDs change on restart, graph is rebuilt anyway).
    protected ref map<string, int> m_NodeNetLow;
    protected ref map<string, int> m_NodeNetHigh;

    // Last values written by SyncNodeToEntity. Used to skip a write when
    // the same live entity already holds the same syncable fields.
    // Missing m_LastSyncEntity is the first-write sentinel. Load ratio on
    // the node is stored only after SetLoadRatio actually writes.
    protected ref map<string, bool> m_LastSyncPowered;
    protected ref map<string, bool> m_LastSyncOverloaded;
    protected ref TStringManagedMap m_LastSyncEntity;

    // S2: epoch-scoped memos so AllocateOutput does not rewalk the same
    // PASSTHROUGH incoming/outgoing lists. Cleared at PDQ epoch start and
    // on topology mutate. Powered-incoming is also cleared at each
    // AllocateOutput so combiner splits still see SOURCE m_OutputPower
    // published this epoch (v2.2 Bug #2). Fail-closed: miss recomputes.
    protected ref map<string, int> m_PoweredIncomingMemo;
    protected ref map<string, bool> m_HasEnabledDownstreamMemo;

    // Same nodes as m_Nodes. map.GetKey(i) and map.GetElement(i) step through the
    // map from its start, so walking m_Nodes by index costs the square of its size.
    // StoreNode and DropNode keep both in step.
    protected ref array<ref LFPG_ElecNode> m_NodeList;

    // Next slot of m_NodeList that MarkUnreachedNodes looks at, -1 when it has finished.
    protected int m_UnreachedCursor;

    void LFPG_ElecGraphImpl()
    {
        m_Nodes = new map<string, ref LFPG_ElecNode>;
        m_NodeList = new array<ref LFPG_ElecNode>;
        m_UnreachedCursor = -1;
        m_Outgoing = new map<string, ref array<ref LFPG_ElecEdge>>;
        m_Incoming = new map<string, ref array<ref LFPG_ElecEdge>>;
        m_DirtyQueue = new array<string>;
        m_DirtyQueueHead = 0;
        m_NextComponentId = 0;
        m_ComponentsDirty = true;
        m_CurrentEpoch = 0;
        m_RequeueEpoch = new map<string, int>;
        m_NodeCount = 0;
        m_EdgeCount = 0;
        m_LastRebuildMs = 0;
        m_LastProcessMs = 0;
        m_EdgesVisitedThisEpoch = 0;
        m_PropagationEdgeAccountingActive = false;
        m_AllocChanged = false;
        m_SignalChanged = false;
		m_PreviousAllocations = new array<float>;
        m_LastAllocSoftDemand = 0.0;

        // v0.7.31 (Bloque B): Component Watchdog buffers
        m_ComponentSizes = new map<int, int>;
        m_WdgQueue = new array<string>;
        m_WdgVisited = new map<string, bool>;

        // v0.7.32 (Bloque C): Consumer Zombie Validation
        m_ValidateTickCount = 0;
        m_LastValidateTick = 0;
        m_LastGateRetryTick = 0;
        m_ValidateNodeIdx = 0;
        m_ValidateFixCount = 0;
        m_ChargerLastChargeSec = new map<string, float>;
		m_ChargerIds = new array<string>;
		m_ChargerEntities = new map<string, Managed>;
		m_ChargerBatteries = new map<string, Managed>;
		m_ChargerCharging = new map<string, bool>;
		m_ChargerCursor = 0;

        // v0.7.34 (Bloque E): Atomic Graph Mutations
        m_MutationActive = false;
        m_MutationDepth = 0;
        m_DeferredOrphanCleanup = new array<string>;

        // v0.8.3: Deferred requeue
        m_DeferredRequeue = new array<string>;
        m_GateRetry = new array<string>;

        // v0.7.43 (Fix 3): NetworkID backup maps
        m_NodeNetLow = new map<string, int>;
        m_NodeNetHigh = new map<string, int>;
        m_LastSyncPowered = new map<string, bool>;
        m_LastSyncOverloaded = new map<string, bool>;
        m_LastSyncEntity = new TStringManagedMap;
        m_PoweredIncomingMemo = new map<string, int>;
        m_HasEnabledDownstreamMemo = new map<string, bool>;
    }

    // ===========================
    // Full rebuild from wires
    // ===========================

	// Candidate collection is read-only. Admission and orphan pruning remain below.
	protected void CollectWiredNodeIds(LFPG_NetworkManager mgr, array<EntityAI> devices, map<string, bool> nodeIds)
	{
		#ifdef SERVER
		for (int deviceIdx = 0; deviceIdx < devices.Count(); deviceIdx = deviceIdx + 1)
		{
			EntityAI device = devices[deviceIdx];
			if (!device || !LFPG_DeviceAPI.HasWireStore(device))
				continue;
			string ownerId = LFPG_DeviceAPI.GetOrCreateDeviceId(device);
			if (ownerId == "")
				continue;
			array<ref LFPG_WireData> wires = LFPG_DeviceAPI.GetDeviceWires(device);
			if (!wires)
				continue;
			for (int wireIdx = 0; wireIdx < wires.Count(); wireIdx = wireIdx + 1)
			{
				LFPG_WireData wire = wires[wireIdx];
				if (!wire || wire.m_TargetDeviceId == "")
					continue;
				nodeIds.Set(ownerId, true);
				nodeIds.Set(wire.m_TargetDeviceId, true);
			}
		}

		int vanillaCount = mgr.GetVanillaWireOwnerCount();
		for (int vanillaIdx = 0; vanillaIdx < vanillaCount; vanillaIdx = vanillaIdx + 1)
		{
			string vanillaOwnerId = mgr.GetVanillaWireOwnerKey(vanillaIdx);
			if (vanillaOwnerId == "")
				continue;
			array<ref LFPG_WireData> vanillaWires = mgr.GetVanillaWires(vanillaOwnerId);
			if (!vanillaWires)
				continue;
			for (int vanillaWireIdx = 0; vanillaWireIdx < vanillaWires.Count(); vanillaWireIdx = vanillaWireIdx + 1)
			{
				LFPG_WireData vanillaWire = vanillaWires[vanillaWireIdx];
				if (!vanillaWire || vanillaWire.m_TargetDeviceId == "")
					continue;
				nodeIds.Set(vanillaOwnerId, true);
				nodeIds.Set(vanillaWire.m_TargetDeviceId, true);
			}
		}
		#endif
	}

    // Reconstructs the entire graph from existing wire data.
    // Called once at server startup after all loads complete.
    // Does NOT modify the wire data — read only.
    override void RebuildFromWires(LFPG_NetworkManager mgr)
    {
        #ifdef SERVER
        if (!mgr)
            return;

        int startMs = g_Game.GetTime();

		// Close powered intervals before discarding the authoritative nodes.
		ClearVanillaChargers();
        // Clear everything
        m_Nodes.Clear();
        m_NodeList.Clear();
        m_Outgoing.Clear();
        m_Incoming.Clear();
        m_DirtyQueue.Clear();
        m_DirtyQueueHead = 0;
        m_NodeCount = 0;
        m_EdgeCount = 0;
        m_NodeNetLow.Clear();
        m_GateRetry.Clear();
        m_NodeNetHigh.Clear();
        m_RequeueEpoch.Clear();
        m_LastSyncPowered.Clear();
        m_LastSyncOverloaded.Clear();
        m_LastSyncEntity.Clear();
        ClearPropagationMemos();

        // v0.7.34 (Bloque E): Full rebuild invalidates any active mutation
        if (m_MutationActive)
        {
            m_MutationActive = false;
            m_MutationDepth = 0;
            m_DeferredOrphanCleanup.Clear();
        }
        m_DeferredRequeue.Clear();

		// Step 1: Hydrate only wire candidates, in the original registry order.
        ref array<EntityAI> allDevices = new array<EntityAI>;
        LFPG_DeviceRegistry.Get().GetAll(allDevices);
		map<string, bool> wiredNodeIds = new map<string, bool>;
		CollectWiredNodeIds(mgr, allDevices, wiredNodeIds);

        int di;
        for (di = 0; di < allDevices.Count(); di = di + 1)
        {
            EntityAI devObj = allDevices[di];
            if (!devObj)
                continue;

            string devId = LFPG_DeviceAPI.GetOrCreateDeviceId(devObj);
            if (devId == "")
                continue;

			if (!wiredNodeIds.Contains(devId))
			{
				// This isolated node is no longer constructed and pruned below.
				UntrackVanillaCharger(devId);
				continue;
			}

            EnsureNode(devId, devObj);
        }

        // Step 2: Iterate wire sources — LFPG devices with wire stores
        for (di = 0; di < allDevices.Count(); di = di + 1)
        {
            EntityAI srcObj = allDevices[di];
            if (!srcObj)
                continue;

            if (!LFPG_DeviceAPI.HasWireStore(srcObj))
                continue;

            string srcId = LFPG_DeviceAPI.GetOrCreateDeviceId(srcObj);
            if (srcId == "")
                continue;

            ref array<ref LFPG_WireData> wires = LFPG_DeviceAPI.GetDeviceWires(srcObj);
            if (!wires)
                continue;

            int wi;
            for (wi = 0; wi < wires.Count(); wi = wi + 1)
            {
                LFPG_WireData wd = wires[wi];
                if (!wd)
                    continue;

                AddEdgeInternal(srcId, wd.m_TargetDeviceId, wd.m_SourcePort, wd.m_TargetPort, wd);
            }
        }

        // Step 3: Iterate vanilla wires
        int vCount = mgr.GetVanillaWireOwnerCount();
        int vi;
        for (vi = 0; vi < vCount; vi = vi + 1)
        {
            string vOwnerId = mgr.GetVanillaWireOwnerKey(vi);
            ref array<ref LFPG_WireData> vWires = mgr.GetVanillaWires(vOwnerId);
            if (!vWires)
                continue;

            int vwi;
            for (vwi = 0; vwi < vWires.Count(); vwi = vwi + 1)
            {
                LFPG_WireData vwd = vWires[vwi];
                if (!vwd)
                    continue;

                string srcPort = vwd.m_SourcePort;
                if (srcPort == "")
                    srcPort = LFPG_PORT_OUTPUT_1;

                AddEdgeInternal(vOwnerId, vwd.m_TargetDeviceId, srcPort, vwd.m_TargetPort, vwd);
            }
        }

        // Step 4: Prune nodes with no edges
        ref array<string> emptyNodes = new array<string>;
        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode listedNode = m_NodeList[ni];
            string nid = listedNode.m_DeviceId;
            bool hasOut = false;
            bool hasIn = false;

            ref array<ref LFPG_ElecEdge> outEdges;
            if (m_Outgoing.Find(nid, outEdges) && outEdges && outEdges.Count() > 0)
                hasOut = true;

            ref array<ref LFPG_ElecEdge> inEdges;
            if (m_Incoming.Find(nid, inEdges) && inEdges && inEdges.Count() > 0)
                hasIn = true;

            if (!hasOut && !hasIn)
                emptyNodes.Insert(nid);
        }

        int ei;
        for (ei = 0; ei < emptyNodes.Count(); ei = ei + 1)
        {
            DropNode(emptyNodes[ei]);
            m_Outgoing.Remove(emptyNodes[ei]);
            m_Incoming.Remove(emptyNodes[ei]);
            // v0.7.45 (H5): Consistent with OnDeviceRemoved and CleanupOrphanNode.
            m_NodeNetLow.Remove(emptyNodes[ei]);
            m_NodeNetHigh.Remove(emptyNodes[ei]);
            // v5.1: Clean up charger delta-time timestamp for removed node
            UntrackVanillaCharger(emptyNodes[ei]);
        }
        m_NodeCount = m_Nodes.Count();

        // Step 5: Rebuild component IDs
        m_ComponentsDirty = true;
        RebuildComponents();
        m_UnreachedCursor = m_NodeList.Count() - 1;

        int elapsed = g_Game.GetTime() - startMs;
        m_LastRebuildMs = elapsed;

        string rbMsg = "[ElecGraph] Rebuilt: " + m_NodeCount.ToString() + " nodes, ";
        rbMsg = rbMsg + m_EdgeCount.ToString() + " edges, ";
        rbMsg = rbMsg + m_ComponentSizes.Count().ToString() + " components in ";
        rbMsg = rbMsg + elapsed.ToString() + "ms";
        LFPG_Util.Info(rbMsg);
        #endif
    }

    // ===========================
    // Incremental operations
    // ===========================

    // v0.7.31 (Bloque B): BFS acotada para watchdog por componente.
    // Counts nodes in the connected component containing startId.
    // Early exits when count exceeds limit (returns limit+1).
    // Uses reusable buffers m_WdgQueue/m_WdgVisited — zero alloc per call.
    // Undirected traversal: walks both m_Outgoing and m_Incoming.
    protected int CountComponentLimited(string startId, int limit)
    {
        #ifdef SERVER
        if (startId == "" || limit <= 0)
            return 0;

        m_WdgQueue.Clear();
        m_WdgVisited.Clear();

        bool bTrue = true;
        m_WdgQueue.Insert(startId);
        m_WdgVisited.Set(startId, bTrue);

        int count = 0;
        int headIdx = 0;

        while (headIdx < m_WdgQueue.Count())
        {
            string currId = m_WdgQueue[headIdx];
            headIdx = headIdx + 1;
            count = count + 1;

            // Early exit: component exceeds limit
            if (count > limit)
                return count;

            // Explore outgoing neighbors
            ref array<ref LFPG_ElecEdge> outEdges;
            if (m_Outgoing.Find(currId, outEdges) && outEdges)
            {
                int oi;
                for (oi = 0; oi < outEdges.Count(); oi = oi + 1)
                {
                    ref LFPG_ElecEdge oEdge = outEdges[oi];
                    if (oEdge && oEdge.m_TargetNodeId != "")
                    {
                        bool oVisited = false;
                        m_WdgVisited.Find(oEdge.m_TargetNodeId, oVisited);
                        if (!oVisited)
                        {
                            m_WdgVisited.Set(oEdge.m_TargetNodeId, bTrue);
                            m_WdgQueue.Insert(oEdge.m_TargetNodeId);
                        }
                    }
                }
            }

            // Explore incoming neighbors (undirected traversal)
            ref array<ref LFPG_ElecEdge> inEdges;
            if (m_Incoming.Find(currId, inEdges) && inEdges)
            {
                int ii;
                for (ii = 0; ii < inEdges.Count(); ii = ii + 1)
                {
                    ref LFPG_ElecEdge iEdge = inEdges[ii];
                    if (iEdge && iEdge.m_SourceNodeId != "")
                    {
                        bool iVisited = false;
                        m_WdgVisited.Find(iEdge.m_SourceNodeId, iVisited);
                        if (!iVisited)
                        {
                            m_WdgVisited.Set(iEdge.m_SourceNodeId, bTrue);
                            m_WdgQueue.Insert(iEdge.m_SourceNodeId);
                        }
                    }
                }
            }
        }

        return count;
        #else
        return 0;
        #endif
    }

	// Count distinct missing endpoints before admitting any new node.
	protected bool WouldExceedGlobalNodeLimit(string sourceId, string targetId)
	{
		int projectedCount = m_NodeCount;
		if (!m_Nodes.Contains(sourceId))
			projectedCount = projectedCount + 1;
		if (targetId != sourceId && !m_Nodes.Contains(targetId))
			projectedCount = projectedCount + 1;
		return projectedCount > LFPG_MAX_NODES_GLOBAL;
	}

    override bool OnWireAdded(string sourceId, string targetId, string sourcePort, string targetPort, LFPG_WireData wireRef)
    {
        #ifdef SERVER
        // ==========================================
        // PASO 0: Null guards + self-loop
        // ==========================================
        if (sourceId == "" || targetId == "")
            return false;

        if (sourceId == targetId)
            return false;

        // ==========================================
        // PASO 1: Global hard-cap O(1)
        // ==========================================
		if (WouldExceedGlobalNodeLimit(sourceId, targetId))
        {
            string capMsg = "[ElecGraph] OnWireAdded REJECTED: global cap (" + m_NodeCount.ToString() + "/" + LFPG_MAX_NODES_GLOBAL.ToString() + ")";
            LFPG_Util.Warn(capMsg);
            return false;
        }

        // ==========================================
        // PASO 2: Component Watchdog (v0.7.31)
        // ==========================================
        ref LFPG_ElecNode nodeA;
        ref LFPG_ElecNode nodeB;
        bool hasA = m_Nodes.Find(sourceId, nodeA);
        bool hasB = m_Nodes.Find(targetId, nodeB);

        // Fast-paths: only when components are clean (already rebuilt)
        int limit = LFPG_MAX_NODES_PER_COMPONENT;
        int sizeA = 0;
        int sizeB = 0;
        int remaining = 0;
        int totalSize = 0;
        if (!m_ComponentsDirty)
        {
            int compA = -1;
            int compB = -1;
            if (hasA && nodeA)
                compA = nodeA.m_ComponentId;
            if (hasB && nodeB)
                compB = nodeB.m_ComponentId;

            // 2a: Same component — internal cable, size unchanged → ALLOW
            if (compA >= 0 && compA == compB)
            {
                // Skip watchdog, proceed directly to insert
            }
            // 2b: Different known components — O(1) size lookup
            else if (compA >= 0 && compB >= 0)
            {
                sizeA = 0;
                sizeB = 0;
                m_ComponentSizes.Find(compA, sizeA);
                m_ComponentSizes.Find(compB, sizeB);

                int mergedSize = sizeA + sizeB;
                if (mergedSize > LFPG_MAX_NODES_PER_COMPONENT)
                {
                    string mergeMsg = "[ElecGraph] OnWireAdded REJECTED: merge exceeds component limit (" + mergedSize.ToString() + "/" + LFPG_MAX_NODES_PER_COMPONENT.ToString() + ")";
                    LFPG_Util.Warn(mergeMsg);
                    return false;
                }
                // Merged size OK, proceed to insert
            }
            // 2c: One or both nodes are new (compId == -1) — BFS fallback
            else
            {
                limit = LFPG_MAX_NODES_PER_COMPONENT;
                int bfsSizeA = 1;
                int bfsSizeB = 1;

                if (hasA && nodeA)
                {
                    if (compA >= 0)
                    {
                        m_ComponentSizes.Find(compA, bfsSizeA);
                    }
                    else
                    {
                        bfsSizeA = CountComponentLimited(sourceId, limit);
                    }
                }

                if (bfsSizeA > limit)
                {
                    string wMsg = "[ElecGraph] OnWireAdded REJECTED: source component exceeds limit";
                    LFPG_Util.Warn(wMsg);
                    return false;
                }

                remaining = limit - bfsSizeA;
                if (remaining <= 0)
                {
                    string wMsg2 = "[ElecGraph] OnWireAdded REJECTED: no budget for target";
                    LFPG_Util.Warn(wMsg2);
                    return false;
                }

                if (hasB && nodeB)
                {
                    if (compB >= 0)
                    {
                        m_ComponentSizes.Find(compB, bfsSizeB);
                    }
                    else
                    {
                        bfsSizeB = CountComponentLimited(targetId, remaining);
                    }
                }

                totalSize = bfsSizeA + bfsSizeB;
                if (totalSize > limit)
                {
                    string szMsg = "[ElecGraph] OnWireAdded REJECTED: merged size (" + totalSize.ToString() + "/" + limit.ToString() + ")";
                    LFPG_Util.Warn(szMsg);
                    return false;
                }
            }
        }
        else
        {
            // ==========================================
            // PASO 3: Components dirty — BFS fallback
            // ==========================================
            limit = LFPG_MAX_NODES_PER_COMPONENT;
            sizeA = 1;
            bool ranBfsA = false;

            if (hasA && nodeA)
            {
                sizeA = CountComponentLimited(sourceId, limit);
                ranBfsA = true;
            }

            if (sizeA > limit)
            {
                string wMsgD = "[ElecGraph] OnWireAdded REJECTED: source exceeds limit (dirty)";
                LFPG_Util.Warn(wMsgD);
                return false;
            }

            // If we ran BFS for A, check if B was already visited (= same component).
            // This avoids double-counting that would cause false rejections.
            // Only safe to check m_WdgVisited when it was freshly populated by BFS-A.
            bool bInA = false;
            if (ranBfsA && hasB && nodeB)
            {
                m_WdgVisited.Find(targetId, bInA);
            }

            if (!bInA)
            {
                // Different components (or A was new) — count B with remaining budget
                remaining = limit - sizeA;
                if (remaining <= 0)
                {
                    string wMsgD2 = "[ElecGraph] OnWireAdded REJECTED: no budget for target (dirty)";
                    LFPG_Util.Warn(wMsgD2);
                    return false;
                }

                sizeB = 1;
                if (hasB && nodeB)
                {
                    sizeB = CountComponentLimited(targetId, remaining);
                }

                totalSize = sizeA + sizeB;
                if (totalSize > limit)
                {
                    string szMsgD = "[ElecGraph] OnWireAdded REJECTED: merged size (" + totalSize.ToString() + "/" + limit.ToString() + ") (dirty)";
                    LFPG_Util.Warn(szMsgD);
                    return false;
                }
            }
            // else: bInA — same component, size doesn't grow, sizeA <= limit already checked
        }

        // ==========================================
        // PASO 4: Insert edge (original logic preserved)
        // ==========================================
        EntityAI srcObj = LFPG_DeviceRegistry.Get().FindById(sourceId);
        EntityAI tgtObj = LFPG_DeviceRegistry.Get().FindById(targetId);

        EnsureNode(sourceId, srcObj);
        EnsureNode(targetId, tgtObj);

        bool inserted = AddEdgeInternal(sourceId, targetId, sourcePort, targetPort, wireRef);
        if (!inserted)
        {
            string wInsMsg = "[ElecGraph] OnWireAdded: edge not inserted " + sourceId + " -> " + targetId;
            LFPG_Util.Warn(wInsMsg);
            return false;
        }

        // [DIAG PT-CHAIN] Punto 1: Post-edge insert verification
        if (LFPG_DIAG_PT_CHAIN)
        {
            ref LFPG_ElecNode diagSrc;
            ref LFPG_ElecNode diagTgt;
            string dSrcType = "?";
            string dTgtType = "?";
            string dSrcOut = "0";
            string dSrcPow = "0";
            string dTgtOut = "0";
            string dTgtPow = "0";
            if (m_Nodes.Find(sourceId, diagSrc) && diagSrc)
            {
                dSrcType = diagSrc.m_DeviceType.ToString();
                dSrcOut = diagSrc.m_OutputPower.ToString();
                dSrcPow = diagSrc.m_Powered.ToString();
            }
            if (m_Nodes.Find(targetId, diagTgt) && diagTgt)
            {
                dTgtType = diagTgt.m_DeviceType.ToString();
                dTgtOut = diagTgt.m_OutputPower.ToString();
                dTgtPow = diagTgt.m_Powered.ToString();
            }
            string ptLog1 = "[PT-CHAIN] OnWireAdded OK: ";
            ptLog1 = ptLog1 + sourceId;
            ptLog1 = ptLog1 + "(type=" + dSrcType;
            ptLog1 = ptLog1 + " out=" + dSrcOut;
            ptLog1 = ptLog1 + " pow=" + dSrcPow + ")";
            ptLog1 = ptLog1 + " -> " + targetId;
            ptLog1 = ptLog1 + "(type=" + dTgtType;
            ptLog1 = ptLog1 + " out=" + dTgtOut;
            ptLog1 = ptLog1 + " pow=" + dTgtPow + ")";
            ptLog1 = ptLog1 + " port=" + sourcePort + "->" + targetPort;
            LFPG_Util.Info(ptLog1);
        }

        // T5 W1-F06: union only the two affected components. The traversal
        // below is filtered by the old component ID, so it cannot cross the
        // newly inserted edge into the component whose ID is retained.
        bool addComponentsUpdated = false;
        if (!m_ComponentsDirty)
        {
            ref LFPG_ElecNode addSourceNode;
            ref LFPG_ElecNode addTargetNode;
            if (m_Nodes.Find(sourceId, addSourceNode) && addSourceNode && m_Nodes.Find(targetId, addTargetNode) && addTargetNode)
            {
                int addSourceComponent = addSourceNode.m_ComponentId;
                int addTargetComponent = addTargetNode.m_ComponentId;
                int addSourceSize = 0;
                int addTargetSize = 0;
                bool addSizesValid = true;
                if (addSourceComponent >= 0 && !m_ComponentSizes.Find(addSourceComponent, addSourceSize))
                    addSizesValid = false;
                if (addTargetComponent >= 0 && !m_ComponentSizes.Find(addTargetComponent, addTargetSize))
                    addSizesValid = false;

                if (addSizesValid && addSourceComponent >= 0 && addSourceComponent == addTargetComponent)
                {
                    addComponentsUpdated = true;
                }
                else if (addSizesValid && addSourceComponent < 0 && addTargetComponent < 0)
                {
                    int addNewComponent = m_NextComponentId;
                    m_NextComponentId = m_NextComponentId + 1;
                    addSourceNode.m_ComponentId = addNewComponent;
                    addTargetNode.m_ComponentId = addNewComponent;
                    m_ComponentSizes.Set(addNewComponent, 2);
                    addComponentsUpdated = true;
                }
                else if (addSizesValid && addSourceComponent < 0)
                {
                    addSourceNode.m_ComponentId = addTargetComponent;
                    m_ComponentSizes.Set(addTargetComponent, addTargetSize + 1);
                    addComponentsUpdated = true;
                }
                else if (addSizesValid && addTargetComponent < 0)
                {
                    addTargetNode.m_ComponentId = addSourceComponent;
                    m_ComponentSizes.Set(addSourceComponent, addSourceSize + 1);
                    addComponentsUpdated = true;
                }
                else if (addSizesValid)
                {
                    int addFromComponent = addTargetComponent;
                    int addToComponent = addSourceComponent;
                    string addRelabelStart = targetId;
                    int addExpectedRelabel = addTargetSize;
                    if (addSourceSize < addTargetSize)
                    {
                        addFromComponent = addSourceComponent;
                        addToComponent = addTargetComponent;
                        addRelabelStart = sourceId;
                        addExpectedRelabel = addSourceSize;
                    }

                    m_WdgQueue.Clear();
                    m_WdgVisited.Clear();
                    m_WdgQueue.Insert(addRelabelStart);
                    int addRelabelHead = 0;
                    int addRelabeled = 0;
                    while (addRelabelHead < m_WdgQueue.Count())
                    {
                        string addCurrentId = m_WdgQueue[addRelabelHead];
                        addRelabelHead = addRelabelHead + 1;
                        bool addWasVisited = false;
                        m_WdgVisited.Find(addCurrentId, addWasVisited);
                        if (addWasVisited)
                            continue;
                        m_WdgVisited.Set(addCurrentId, true);

                        ref LFPG_ElecNode addCurrentNode;
                        if (!m_Nodes.Find(addCurrentId, addCurrentNode) || !addCurrentNode || addCurrentNode.m_ComponentId != addFromComponent)
                            continue;

                        addCurrentNode.m_ComponentId = addToComponent;
                        addRelabeled = addRelabeled + 1;

                        ref array<ref LFPG_ElecEdge> addOutgoing;
                        if (m_Outgoing.Find(addCurrentId, addOutgoing) && addOutgoing)
                        {
                            int addOutIndex;
                            for (addOutIndex = 0; addOutIndex < addOutgoing.Count(); addOutIndex = addOutIndex + 1)
                            {
                                LFPG_ElecEdge addOutEdge = addOutgoing[addOutIndex];
                                ref LFPG_ElecNode addOutNode;
                                if (addOutEdge && m_Nodes.Find(addOutEdge.m_TargetNodeId, addOutNode) && addOutNode && addOutNode.m_ComponentId == addFromComponent)
                                    m_WdgQueue.Insert(addOutEdge.m_TargetNodeId);
                            }
                        }

                        ref array<ref LFPG_ElecEdge> addIncoming;
                        if (m_Incoming.Find(addCurrentId, addIncoming) && addIncoming)
                        {
                            int addInIndex;
                            for (addInIndex = 0; addInIndex < addIncoming.Count(); addInIndex = addInIndex + 1)
                            {
                                LFPG_ElecEdge addInEdge = addIncoming[addInIndex];
                                ref LFPG_ElecNode addInNode;
                                if (addInEdge && m_Nodes.Find(addInEdge.m_SourceNodeId, addInNode) && addInNode && addInNode.m_ComponentId == addFromComponent)
                                    m_WdgQueue.Insert(addInEdge.m_SourceNodeId);
                            }
                        }
                    }

                    if (addRelabeled == addExpectedRelabel)
                    {
                        m_ComponentSizes.Remove(addFromComponent);
                        m_ComponentSizes.Set(addToComponent, addSourceSize + addTargetSize);
                        addComponentsUpdated = true;
                    }
                }
            }
        }
        if (!addComponentsUpdated)
            m_ComponentsDirty = true;

        MarkNodeDirty(sourceId, LFPG_DIRTY_TOPOLOGY);
        MarkNodeDirty(targetId, LFPG_DIRTY_TOPOLOGY);

        return true;
        #else
        return false;
        #endif
    }

    override void OnWireRemoved(string sourceId, string targetId, string sourcePort, string targetPort)
    {
        #ifdef SERVER
        bool componentsWereClean = !m_ComponentsDirty;
        int oldComponentId = -1;
        ref LFPG_ElecNode oldSourceNode;
        if (componentsWereClean && m_Nodes.Find(sourceId, oldSourceNode) && oldSourceNode)
            oldComponentId = oldSourceNode.m_ComponentId;

        RemoveEdgeInternal(sourceId, targetId, sourcePort, targetPort);

        // v0.7.34 (Bloque E): Defer orphan cleanup during atomic mutations.
        // In a replace sequence (remove old + add new), the target node
        // temporarily has no incoming edges after remove. Immediate cleanup
        // would delete it, losing m_Consumption/m_MaxOutput state. The new
        // OnWireAdded would recreate it via EnsureNode, but with default
        // values — causing a stale-state propagation bug.
        if (m_MutationActive)
        {
            m_DeferredOrphanCleanup.Insert(sourceId);
            m_DeferredOrphanCleanup.Insert(targetId);
        }
        else
        {
            // v0.7.37 (Audit 6, H3): Force target powered=false BEFORE orphan cleanup.
            // CleanupOrphanNode may remove the target from the graph if it has
            // no remaining edges. Once removed, MarkNodeDirty below is a no-op
            // and the entity's m_PoweredNet stays stale (true). Forcing false
            // here ensures it goes dark. Propagation re-enables it next tick
            // if an alternate power path exists.
            // Only needed outside mutations: during atomic ops, cleanup is
            // deferred so the node survives and MarkNodeDirty works normally.
            // Skipping here also avoids an unnecessary entity resolve + RPC
            // and prevents visible powered→unpowered→powered flicker during
            // replace wire sequences.
            EntityAI tgtObj = LFPG_DeviceRegistry.Get().FindById(targetId);
            if (!tgtObj)
            {
                tgtObj = LFPG_DeviceAPI.ResolveVanillaDevice(targetId);
            }
            if (tgtObj)
            {
				UpdateVanillaChargerPower(targetId, false);
                LFPG_DeviceAPI.SetPowered(tgtObj, false);
            }
            CleanupOrphanNode(sourceId);
            CleanupOrphanNode(targetId);
        }

        // T5 W1-F06: only the old component can split. Count the source
        // side, then relabel the target side only when it is no longer
        // reachable. Unrelated component IDs and size entries stay untouched.
        bool removeComponentsUpdated = false;
        if (componentsWereClean && oldComponentId >= 0)
        {
            m_ComponentSizes.Remove(oldComponentId);
            m_WdgQueue.Clear();
            m_WdgVisited.Clear();

            int removeSourceSize = 0;
            ref LFPG_ElecNode removeSourceNode;
            if (m_Nodes.Find(sourceId, removeSourceNode) && removeSourceNode && removeSourceNode.m_ComponentId == oldComponentId)
                removeSourceSize = CountComponentLimited(sourceId, m_NodeCount + 1);

            bool removeTargetInSource = false;
            m_WdgVisited.Find(targetId, removeTargetInSource);
            int removeTargetSize = 0;
            ref LFPG_ElecNode removeTargetNode;
            if (!removeTargetInSource && m_Nodes.Find(targetId, removeTargetNode) && removeTargetNode && removeTargetNode.m_ComponentId == oldComponentId)
            {
                removeTargetSize = CountComponentLimited(targetId, m_NodeCount + 1);
                if (removeSourceSize > 0)
                {
                    int removeSplitComponent = m_NextComponentId;
                    m_NextComponentId = m_NextComponentId + 1;
                    int removeVisitedIndex;
                    if (LFPG_PERF_PROBE)
                        LFPG_PerfProbe.CountMapSweep("m_WdgVisited", m_WdgVisited.Count(), m_WdgVisited.Count());
                    for (removeVisitedIndex = 0; removeVisitedIndex < m_WdgVisited.Count(); removeVisitedIndex = removeVisitedIndex + 1)
                    {
                        string removeVisitedId = m_WdgVisited.GetKey(removeVisitedIndex);
                        ref LFPG_ElecNode removeVisitedNode;
                        if (m_Nodes.Find(removeVisitedId, removeVisitedNode) && removeVisitedNode)
                            removeVisitedNode.m_ComponentId = removeSplitComponent;
                    }
                    if (removeTargetSize > 0)
                        m_ComponentSizes.Set(removeSplitComponent, removeTargetSize);
                }
            }

            if (removeSourceSize > 0)
                m_ComponentSizes.Set(oldComponentId, removeSourceSize);
            else if (removeTargetSize > 0)
                m_ComponentSizes.Set(oldComponentId, removeTargetSize);

            removeComponentsUpdated = true;
        }
        if (!removeComponentsUpdated)
            m_ComponentsDirty = true;

        MarkNodeDirty(sourceId, LFPG_DIRTY_TOPOLOGY);
        MarkNodeDirty(targetId, LFPG_DIRTY_TOPOLOGY);
        #endif
    }

#ifdef SERVER
	// A node enters and leaves m_Nodes and m_NodeList together. Only for a device not in the graph yet.
	protected void StoreNode(LFPG_ElecNode node)
	{
		m_Nodes.Set(node.m_DeviceId, node);
		m_NodeList.Insert(node);
	}

	protected void DropNode(string deviceId)
	{
		ref LFPG_ElecNode node;
		if (!m_Nodes.Find(deviceId, node))
			return;
		m_Nodes.Remove(deviceId);
		int slot = m_NodeList.Find(node);
		if (slot >= 0)
			m_NodeList.Remove(slot);
	}

    // v0.7.45 (H5): Clean up cached NetworkIDs for the removed node.
    // Without this, m_NodeNetLow/High grow unbounded on servers with
    // device turnover. CleanupOrphanNode handles neighbors, but the
    // primary removed node never passes through that path.
    protected void DropRemovedNodeMaps(string deviceId)
    {
        DropNode(deviceId);
        m_Outgoing.Remove(deviceId);
        m_Incoming.Remove(deviceId);
        m_NodeNetLow.Remove(deviceId);
        m_NodeNetHigh.Remove(deviceId);
        m_RequeueEpoch.Remove(deviceId);
        m_LastSyncPowered.Remove(deviceId);
        m_LastSyncOverloaded.Remove(deviceId);
        m_LastSyncEntity.Remove(deviceId);
        UntrackVanillaCharger(deviceId);
        m_NodeCount = m_Nodes.Count();
    }

	// Every node left in the component was joined to the removed device through one
	// of its former neighbours, so relabelling from each of them covers all of it.
	protected void SplitComponentAfterRemoval(int oldComponentId, array<string> formerNeighbors)
	{
		m_ComponentSizes.Remove(oldComponentId);
		int neighborIndex;
		for (neighborIndex = 0; neighborIndex < formerNeighbors.Count(); neighborIndex = neighborIndex + 1)
		{
			string partStartId = formerNeighbors[neighborIndex];
			ref LFPG_ElecNode partStartNode;
			if (!m_Nodes.Find(partStartId, partStartNode) || !partStartNode)
				continue;
			if (partStartNode.m_ComponentId != oldComponentId)
				continue;

			int partSize = CountComponentLimited(partStartId, m_NodeCount + 1);
			int partComponentId = m_NextComponentId;
			m_NextComponentId = m_NextComponentId + 1;
			if (LFPG_PERF_PROBE)
				LFPG_PerfProbe.CountMapSweep("m_WdgVisited", m_WdgVisited.Count(), m_WdgVisited.Count());
			int partVisitedIndex;
			for (partVisitedIndex = 0; partVisitedIndex < m_WdgVisited.Count(); partVisitedIndex = partVisitedIndex + 1)
			{
				string partVisitedId = m_WdgVisited.GetKey(partVisitedIndex);
				ref LFPG_ElecNode partVisitedNode;
				if (m_Nodes.Find(partVisitedId, partVisitedNode) && partVisitedNode)
					partVisitedNode.m_ComponentId = partComponentId;
			}
			m_ComponentSizes.Set(partComponentId, partSize);
		}
	}
#endif

    override void OnDeviceRemoved(string deviceId)
    {
        #ifdef SERVER
        if (deviceId == "")
            return;

        ref LFPG_ElecNode removedNode;
        ref array<ref LFPG_ElecEdge> outEdges;
        ref array<ref LFPG_ElecEdge> inEdges;
        bool hadNode = m_Nodes.Find(deviceId, removedNode);
        bool hadOutgoing = m_Outgoing.Find(deviceId, outEdges);
        bool hadIncoming = m_Incoming.Find(deviceId, inEdges);
        if (!hadNode && !hadOutgoing && !hadIncoming)
            return;

        bool componentsWereClean = !m_ComponentsDirty;
        int oldComponentId = -1;
        if (hadNode && removedNode)
            oldComponentId = removedNode.m_ComponentId;

        ref array<string> affectedNeighbors = new array<string>;

        if (hadOutgoing && outEdges)
        {
            int oi = outEdges.Count() - 1;
            while (oi >= 0)
            {
                ref LFPG_ElecEdge oEdge = outEdges[oi];
                if (oEdge)
                {
                    RemoveFromIncoming(oEdge.m_TargetNodeId, deviceId, oEdge.m_SourcePort, oEdge.m_TargetPort);
                    affectedNeighbors.Insert(oEdge.m_TargetNodeId);
                    m_EdgeCount = m_EdgeCount - 1;
                }
                oi = oi - 1;
            }
        }

        if (hadIncoming && inEdges)
        {
            int ii = inEdges.Count() - 1;
            while (ii >= 0)
            {
                ref LFPG_ElecEdge iEdge = inEdges[ii];
                if (iEdge)
                {
                    RemoveFromOutgoing(iEdge.m_SourceNodeId, deviceId, iEdge.m_SourcePort, iEdge.m_TargetPort);
                    affectedNeighbors.Insert(iEdge.m_SourceNodeId);
                    m_EdgeCount = m_EdgeCount - 1;
                }
                ii = ii - 1;
            }
        }

        DropRemovedNodeMaps(deviceId);

        int ai;
        for (ai = 0; ai < affectedNeighbors.Count(); ai = ai + 1)
        {
            // v0.7.34 (Bloque E): Defer orphan cleanup during atomic mutations.
            // Neighbors may be targets of subsequent operations in the same batch.
            if (m_MutationActive)
            {
                m_DeferredOrphanCleanup.Insert(affectedNeighbors[ai]);
            }
            else
            {
                CleanupOrphanNode(affectedNeighbors[ai]);
            }
            MarkNodeDirty(affectedNeighbors[ai], LFPG_DIRTY_TOPOLOGY);
        }

        // Only the component that held this device can split. Marking every
        // component dirty would recount all networks for one removed device.
        if (componentsWereClean && oldComponentId >= 0)
            SplitComponentAfterRemoval(oldComponentId, affectedNeighbors);
        else
            m_ComponentsDirty = true;
        #endif
    }

    // ===========================
    // v0.7.34 (Bloque E): Atomic Graph Mutations
    // ===========================

    // Begin a batch of graph mutations. While active, CleanupOrphanNode
    // is deferred to EndGraphMutation to prevent premature node deletion
    // during multi-op sequences (replace wire, multi-port cut, etc.).
    //
    // Nesting-safe: Begin can be called N times; only the outermost End
    // triggers deferred cleanups. This allows helper methods to wrap
    // their own Begin/End without conflicting with caller batches.
    //
    // Usage (caller in NetworkManager or PlayerRPC):
    //   m_Graph.BeginGraphMutation();
    //   m_Graph.OnWireRemoved(oldSrc, oldTgt, srcP, tgtP);
    //   m_Graph.OnWireAdded(newSrc, newTgt, srcP, tgtP, wireRef);
    //   m_Graph.EndGraphMutation();
    //
    // Cost: zero when not in mutation (single bool check in OnWireRemoved).
    override void BeginGraphMutation()
    {
        #ifdef SERVER
        m_MutationDepth = m_MutationDepth + 1;
        m_MutationActive = true;
        #endif
    }

    // End a batch of graph mutations. When the outermost batch closes
    // (depth reaches 0), processes all deferred orphan cleanups.
    //
    // Dirty marks were already accumulated during the mutation via
    // MarkNodeDirty (idempotent — m_InQueue prevents duplicates).
    // Component membership is maintained by each OnWireAdded/Removed.
    override void EndGraphMutation()
    {
        #ifdef SERVER
        if (m_MutationDepth <= 0)
        {
            string wMutMsg = "[ElecGraph] EndGraphMutation called without matching Begin";
            LFPG_Util.Warn(wMutMsg);
            m_MutationActive = false;
            m_MutationDepth = 0;
            // v0.7.34: Safety clear — prevent stale deferred entries from leaking
            m_DeferredOrphanCleanup.Clear();
            return;
        }

        m_MutationDepth = m_MutationDepth - 1;

        if (m_MutationDepth > 0)
            return;  // Still inside nested mutation

        m_MutationActive = false;

        // Process deferred orphan cleanups.
        // Some nodes may have gained new edges during the mutation,
        // so CleanupOrphanNode correctly skips them (checks hasOut/hasIn).
        int deferredCount = m_DeferredOrphanCleanup.Count();
        int ci;
        for (ci = 0; ci < deferredCount; ci = ci + 1)
        {
            CleanupOrphanNode(m_DeferredOrphanCleanup[ci]);
        }

        if (deferredCount > 0)
        {
            string dbgFlush = "[ElecGraph] EndGraphMutation: flushed " + deferredCount.ToString() + " deferred orphan checks";
            LFPG_Util.Debug(dbgFlush);
        }

        m_DeferredOrphanCleanup.Clear();
        #endif
    }

    // ===========================
    // Cycle detection
    // ===========================

    override bool DetectCycleIfAdded(string sourceId, string targetId)
    {
        #ifdef SERVER
        if (sourceId == targetId)
            return true;

        ref array<string> stack = new array<string>;
        ref map<string, bool> visited = new map<string, bool>;

        stack.Insert(targetId);
        int visitedCount = 0;
        bool bVisTrue = true;

        while (stack.Count() > 0)
        {
            // v0.7.26 (Audit 4): Depth limit guard for very dense graphs.
            // Conservatively assumes cycle if limit reached (safe: rejects wire).
            if (visitedCount >= LFPG_DFS_MAX_VISITED)
            {
                string wDfsMsg = "[ElecGraph] DetectCycle: visited limit reached (" + visitedCount.ToString() + "), assuming cycle";
                LFPG_Util.Warn(wDfsMsg);
                return true;
            }

            int topIdx = stack.Count() - 1;
            string current = stack[topIdx];
            stack.Remove(topIdx);

            if (current == sourceId)
                return true;

            bool alreadyVisited = false;
            visited.Find(current, alreadyVisited);
            if (alreadyVisited)
                continue;

            visited.Set(current, bVisTrue);
            visitedCount = visitedCount + 1;

            ref array<ref LFPG_ElecEdge> edges;
            if (m_Outgoing.Find(current, edges) && edges)
            {
                int edgeI;
                for (edgeI = 0; edgeI < edges.Count(); edgeI = edgeI + 1)
                {
                    ref LFPG_ElecEdge edge = edges[edgeI];
                    if (edge && edge.m_TargetNodeId != "")
                    {
                        bool tgtVisited = false;
                        visited.Find(edge.m_TargetNodeId, tgtVisited);
                        if (!tgtVisited)
                        {
                            stack.Insert(edge.m_TargetNodeId);
                        }
                    }
                }
            }
        }

        return false;
        #else
        return false;
        #endif
    }

    // ===========================
    // Connected components
    // ===========================

    void RebuildComponents()
    {
        #ifdef SERVER
        if (!m_ComponentsDirty)
            return;

        int ri;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ri = 0; ri < m_NodeList.Count(); ri = ri + 1)
        {
            ref LFPG_ElecNode rNode = m_NodeList[ri];
            if (rNode)
                rNode.m_ComponentId = -1;
        }

        // v0.7.31: Clear component sizes for rebuild
        m_ComponentSizes.Clear();

        int nextId = 0;

        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode startNode = m_NodeList[ni];
            if (!startNode)
                continue;
            if (startNode.m_ComponentId != -1)
                continue;

            // v0.7.31: Count nodes per component during BFS
            int compSize = 0;

            ref array<string> queue = new array<string>;
            queue.Insert(startNode.m_DeviceId);
            int head = 0;

            while (head < queue.Count())
            {
                string curId = queue[head];
                head = head + 1;

                ref LFPG_ElecNode curNode;
                if (!m_Nodes.Find(curId, curNode) || !curNode)
                    continue;
                if (curNode.m_ComponentId != -1)
                    continue;

                curNode.m_ComponentId = nextId;
                compSize = compSize + 1;

                ref array<ref LFPG_ElecEdge> outE;
                if (m_Outgoing.Find(curId, outE) && outE)
                {
                    int oi;
                    for (oi = 0; oi < outE.Count(); oi = oi + 1)
                    {
                        ref LFPG_ElecEdge oEdge = outE[oi];
                        if (oEdge)
                        {
                            ref LFPG_ElecNode tgtNode;
                            if (m_Nodes.Find(oEdge.m_TargetNodeId, tgtNode) && tgtNode)
                            {
                                if (tgtNode.m_ComponentId == -1)
                                    queue.Insert(oEdge.m_TargetNodeId);
                            }
                        }
                    }
                }

                ref array<ref LFPG_ElecEdge> inE;
                if (m_Incoming.Find(curId, inE) && inE)
                {
                    int ii;
                    for (ii = 0; ii < inE.Count(); ii = ii + 1)
                    {
                        ref LFPG_ElecEdge iEdge = inE[ii];
                        if (iEdge)
                        {
                            ref LFPG_ElecNode srcNode;
                            if (m_Nodes.Find(iEdge.m_SourceNodeId, srcNode) && srcNode)
                            {
                                if (srcNode.m_ComponentId == -1)
                                    queue.Insert(iEdge.m_SourceNodeId);
                            }
                        }
                    }
                }
            }

            // v0.7.31: Store component size for O(1) watchdog lookups
            m_ComponentSizes.Set(nextId, compSize);

            nextId = nextId + 1;
        }

        m_NextComponentId = nextId;
        m_ComponentsDirty = false;
        #endif
    }

    // ===========================
    // Internal helpers
    // ===========================

#ifdef SERVER
    // Live source switch: scripted sources report GetSourceOn; vanilla
    // energy managers report IsWorking. Missing EM stays off.
    protected bool ReadLiveSourceOn(EntityAI obj)
    {
        if (LFPG_DeviceAPI.IsSource(obj))
            return LFPG_DeviceAPI.GetSourceOn(obj);
        ComponentEnergyManager em = obj.GetCompEM();
        if (em)
            return em.IsWorking();
        return false;
    }
#endif

    protected void EnsureNode(string deviceId, EntityAI obj)
    {
        #ifdef SERVER
        if (deviceId == "")
            return;

        ref LFPG_ElecNode existing;
        if (m_Nodes.Find(deviceId, existing))
        {
			TrackVanillaCharger(deviceId, obj);
            return;
        }

        ref LFPG_ElecNode node = new LFPG_ElecNode();
        node.m_DeviceId = deviceId;

        if (obj)
        {
            node.m_DeviceType = LFPG_DeviceAPI.GetDeviceType(obj);

            // v0.7.43 (Fix 3): Cache NetworkID for fallback resolution.
            // If DeviceRegistry ref goes stale, SyncNodeToEntity can
            // re-resolve via GetObjectByNetworkId.
            int nLow = 0;
            int nHigh = 0;
            obj.GetNetworkID(nLow, nHigh);
            if (nLow != 0 || nHigh != 0)
            {
                m_NodeNetLow.Set(deviceId, nLow);
                m_NodeNetHigh.Set(deviceId, nHigh);
            }

            // v0.7.38 (BugFix): Populate electrical properties on creation.
            // Previously only set by PopulateAllNodeElecStates (bulk rebuild).
            // Without this, runtime wire-adds created nodes with consumption=0
            // and maxOutput=0 — causing no-overload and always-powered bugs.
            if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
            {
                node.m_MaxOutput = LFPG_DeviceAPI.GetCapacity(obj);
                node.m_Powered = ReadLiveSourceOn(obj);
            }
            else if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                node.m_MaxOutput = LFPG_DeviceAPI.GetCapacity(obj);
                if (node.m_MaxOutput < LFPG_PROPAGATION_EPSILON)
                {
                    node.m_MaxOutput = LFPG_DEFAULT_PASSTHROUGH_CAPACITY;
                }
                // v0.7.47: PASSTHROUGH self-consumption (CeilingLight pattern).
                // Splitter returns 0.0 explicitly → no regression.
                node.m_Consumption = LFPG_DeviceAPI.GetConsumption(obj);
                // P1: Cache gate capability to avoid entity lookup every tick.
                node.m_IsGated = LFPG_DeviceAPI.IsGateCapable(obj);
                node.m_IsLogicGate = false;
                if (node.m_IsGated)
                {
                    LFPG_LogicGateBase lgCached = LFPG_LogicGateBase.Cast(obj);
                    if (lgCached)
                    {
                        node.m_IsLogicGate = true;
                    }
                }

                // v2.1: Initialize gate-closed state at rebuild time so the
                // first AllocateOutput pass uses probe demand instead of
                // m_MaxOutput for closed gates. Without this, the first epoch
                // has a 1-pass inflation before converging.
                if (node.m_IsGated)
                {
                    bool initGateOpen = LFPG_DeviceAPI.IsGateOpen(obj);
                    if (!initGateOpen)
                    {
                        node.m_GateClosed = true;
                    }
                }
            }
            else if (node.m_DeviceType == LFPG_DeviceType.CONSUMER || node.m_DeviceType == LFPG_DeviceType.CAMERA)
            {
                node.m_Consumption = LFPG_DeviceAPI.GetConsumption(obj);
            }
        }

        StoreNode(node);
        m_NodeCount = m_Nodes.Count();
		TrackVanillaCharger(deviceId, obj);
        #endif
    }

    protected bool AddEdgeInternal(string sourceId, string targetId, string srcPort, string tgtPort, LFPG_WireData wireRef)
    {
        #ifdef SERVER
        if (sourceId == "" || targetId == "")
            return false;

        ref LFPG_ElecNode srcNode;
        if (!m_Nodes.Find(sourceId, srcNode))
        {
            EntityAI srcObj = LFPG_DeviceRegistry.Get().FindById(sourceId);
            if (!srcObj)
            {
                string wSrcReg = "[ElecGraph] AddEdge rejected: source " + sourceId + " not in registry";
                LFPG_Util.Warn(wSrcReg);
                return false;
            }
            EnsureNode(sourceId, srcObj);
        }

        ref LFPG_ElecNode tgtNode;
        if (!m_Nodes.Find(targetId, tgtNode))
        {
            EntityAI tgtObj = LFPG_DeviceRegistry.Get().FindById(targetId);
            if (!tgtObj)
            {
                string wTgtReg = "[ElecGraph] AddEdge rejected: target " + targetId + " not in registry";
                LFPG_Util.Warn(wTgtReg);
                return false;
            }
            EnsureNode(targetId, tgtObj);
        }

        ref array<ref LFPG_ElecEdge> existOut;
        if (m_Outgoing.Find(sourceId, existOut) && existOut)
        {
            if (existOut.Count() >= LFPG_MAX_EDGES_PER_NODE)
            {
                string wOutLim = "[ElecGraph] AddEdge rejected: source limit " + sourceId + " (out=" + existOut.Count().ToString() + ")";
                LFPG_Util.Warn(wOutLim);
                return false;
            }
        }

        ref array<ref LFPG_ElecEdge> existIn;
        if (m_Incoming.Find(targetId, existIn) && existIn)
        {
            if (existIn.Count() >= LFPG_MAX_EDGES_PER_NODE)
            {
                string wInLim = "[ElecGraph] AddEdge rejected: target limit " + targetId + " (in=" + existIn.Count().ToString() + ")";
                LFPG_Util.Warn(wInLim);
                return false;
            }
        }

        // v0.9.3: Duplicate edge guard — skip if edge with same src+tgt+ports exists.
        // Can happen if DeviceRegistry returns same entity under multiple keys,
        // causing RebuildFromWires to iterate the same wire store twice.
        if (existOut)
        {
            int dupCheck;
            for (dupCheck = 0; dupCheck < existOut.Count(); dupCheck = dupCheck + 1)
            {
                LFPG_ElecEdge dupE = existOut[dupCheck];
                if (!dupE) continue;
                if (dupE.m_TargetNodeId == targetId && dupE.m_SourcePort == srcPort && dupE.m_TargetPort == tgtPort)
                {
                    return false;
                }
            }
        }

        // Create edge
        ref LFPG_ElecEdge edge = new LFPG_ElecEdge();
        edge.m_SourceNodeId = sourceId;
        edge.m_TargetNodeId = targetId;
        edge.m_SourcePort = srcPort;
        edge.m_TargetPort = tgtPort;
        edge.m_WireRef = wireRef;
        // Edges must start ENABLED. Without this, every check that
        // filters by LFPG_EDGE_ENABLED skips the edge entirely.
        edge.m_Flags = LFPG_EDGE_ENABLED;

        // Insert into outgoing
        ref array<ref LFPG_ElecEdge> outArr;
        if (!m_Outgoing.Find(sourceId, outArr) || !outArr)
        {
            outArr = new array<ref LFPG_ElecEdge>;
            m_Outgoing.Set(sourceId, outArr);
        }
        outArr.Insert(edge);

        // Insert into incoming
        ref array<ref LFPG_ElecEdge> inArr;
        if (!m_Incoming.Find(targetId, inArr) || !inArr)
        {
            inArr = new array<ref LFPG_ElecEdge>;
            m_Incoming.Set(targetId, inArr);
        }
        inArr.Insert(edge);

        m_EdgeCount = m_EdgeCount + 1;
        ClearPropagationMemos();
        return true;
        #else
        return false;
        #endif
    }

    protected void RemoveEdgeInternal(string sourceId, string targetId, string srcPort, string tgtPort)
    {
        #ifdef SERVER
        bool removedOut = RemoveFromOutgoing(sourceId, targetId, srcPort, tgtPort);
        bool removedIn = RemoveFromIncoming(targetId, sourceId, srcPort, tgtPort);

        if (removedOut || removedIn)
        {
            m_EdgeCount = m_EdgeCount - 1;
            if (m_EdgeCount < 0)
                m_EdgeCount = 0;

            // B6 fix: Detect asymmetric edge state (present in one list but
            // not the other). This indicates a prior bug that left the graph
            // inconsistent. Log it for diagnosis.
            if (removedOut != removedIn)
            {
                string asymMsg = "[ElecGraph] WARN: asymmetric edge removal ";
                asymMsg = asymMsg + sourceId + " -> " + targetId;
                asymMsg = asymMsg + " out=" + removedOut.ToString();
                asymMsg = asymMsg + " in=" + removedIn.ToString();
                LFPG_Util.Warn(asymMsg);
            }

            ClearPropagationMemos();
        }
        #endif
    }

    protected bool RemoveFromOutgoing(string ownerId, string targetId, string srcPort, string tgtPort)
    {
        #ifdef SERVER
        ref array<ref LFPG_ElecEdge> arr;
        if (!m_Outgoing.Find(ownerId, arr) || !arr)
            return false;

        int i = arr.Count() - 1;
        while (i >= 0)
        {
            ref LFPG_ElecEdge e = arr[i];
            if (e && e.m_TargetNodeId == targetId && e.m_SourcePort == srcPort && e.m_TargetPort == tgtPort)
            {
                arr.Remove(i);
                return true;
            }
            i = i - 1;
        }
        return false;
        #else
        return false;
        #endif
    }

    protected bool RemoveFromIncoming(string targetId, string sourceId, string srcPort, string tgtPort)
    {
        #ifdef SERVER
        ref array<ref LFPG_ElecEdge> arr;
        if (!m_Incoming.Find(targetId, arr) || !arr)
            return false;

        int i = arr.Count() - 1;
        while (i >= 0)
        {
            ref LFPG_ElecEdge e = arr[i];
            if (e && e.m_SourceNodeId == sourceId && e.m_SourcePort == srcPort && e.m_TargetPort == tgtPort)
            {
                arr.Remove(i);
                return true;
            }
            i = i - 1;
        }
        return false;
        #else
        return false;
        #endif
    }

     protected void CleanupOrphanNode(string deviceId)
    {
        #ifdef SERVER
        if (deviceId == "")
            return;

        ref LFPG_ElecNode node;
        if (!m_Nodes.Find(deviceId, node))
            return;

        bool hasOut = false;
        ref array<ref LFPG_ElecEdge> outE;
        if (m_Outgoing.Find(deviceId, outE) && outE && outE.Count() > 0)
            hasOut = true;

        bool hasIn = false;
        ref array<ref LFPG_ElecEdge> inE;
        if (m_Incoming.Find(deviceId, inE) && inE && inE.Count() > 0)
            hasIn = true;

        if (!hasOut && !hasIn)
        {
            // v0.7.49: Reset entity SyncVars BEFORE deleting node.
            // After removal, ProcessDirtyQueue skips the missing nodeId
            // so SyncNodeToEntity never fires. The entity retains stale
            // m_LoadRatio / m_PoweredNet / mask SyncVars forever.
            // Node still in m_Nodes here, so m_DeviceType is available.
            int orphanType = LFPG_DeviceType.CONSUMER;
            if (node)
            {
                orphanType = node.m_DeviceType;
            }
            ResetOrphanSyncVars(deviceId, orphanType);

            int orphanComponent = -1;
            int orphanComponentSize = 0;
            if (node)
                orphanComponent = node.m_ComponentId;
            if (orphanComponent >= 0 && m_ComponentSizes.Find(orphanComponent, orphanComponentSize))
            {
                orphanComponentSize = orphanComponentSize - 1;
                if (orphanComponentSize > 0)
                    m_ComponentSizes.Set(orphanComponent, orphanComponentSize);
                else
                    m_ComponentSizes.Remove(orphanComponent);
            }

            DropRemovedNodeMaps(deviceId);
        }
        #endif
    }

	// v0.7.49: Shared helper for resetting entity SyncVars when a graph
    // node becomes orphaned (zero edges). Called from:
    //   - CleanupOrphanNode (incremental path, type from live node)
    //   - PostBulkRebuild   (bulk path, type from pre-rebuild snapshot)
    //
    // Entity resolution: 3-tier (Registry -> Vanilla -> NetworkID).
    // NOTE: NetworkID fallback only effective in CleanupOrphanNode path.
    // PostBulkRebuild clears m_NodeNetLow/High during RebuildFromWires
    // (line ~300), so the map lookups return false in that context.
    // This is harmless (2 map misses) and correct: all devices are
    // resolved via Registry or Vanilla after a full rebuild.
    //
    // Returns true if entity was resolved and SyncVars were reset.
    protected bool ResetOrphanSyncVars(string deviceId, int deviceType)
    {
        #ifdef SERVER
        EntityAI orphanObj = LFPG_DeviceRegistry.Get().FindById(deviceId);
        if (!orphanObj)
        {
            orphanObj = LFPG_DeviceAPI.ResolveVanillaDevice(deviceId);
        }
        if (!orphanObj)
        {
            // NetworkID fallback (same pattern as SyncNodeToEntity).
            // Only effective in CleanupOrphanNode path where
            // m_NodeNetLow/High still exist pre-deletion.
            int cachedNetLow = 0;
            int cachedNetHigh = 0;
            bool hasNetLow = m_NodeNetLow.Find(deviceId, cachedNetLow);
            bool hasNetHigh = m_NodeNetHigh.Find(deviceId, cachedNetHigh);
            if (hasNetLow && hasNetHigh)
            {
                if (cachedNetLow != 0 || cachedNetHigh != 0)
                {
                    Object rawObj = g_Game.GetObjectByNetworkId(cachedNetLow, cachedNetHigh);
                    orphanObj = EntityAI.Cast(rawObj);
                }
            }
        }
        if (!orphanObj)
        {
            string missMsg = "[CleanupOrphan] Entity not found for " + deviceId;
            LFPG_Util.Debug(missMsg);
            return false;
        }

        if (deviceType == LFPG_DeviceType.SOURCE)
        {
            // Reset load state. m_SourceOn NOT reset (sun/fuel independent).
            LFPG_DeviceAPI.SetLoadRatio(orphanObj, 0.0);
            LFPG_DeviceAPI.SetOverloaded(orphanObj, false);
        }
        else if (deviceType == LFPG_DeviceType.CONSUMER || deviceType == LFPG_DeviceType.CAMERA)
        {
			UpdateVanillaChargerPower(deviceId, false);
            LFPG_DeviceAPI.SetPowered(orphanObj, false);
        }
        else if (deviceType == LFPG_DeviceType.PASSTHROUGH)
        {
            LFPG_DeviceAPI.SetPowered(orphanObj, false);
            LFPG_DeviceAPI.SetOverloaded(orphanObj, false);
        }

        string resetMsg = "[CleanupOrphan] Reset SyncVars type=" + deviceType.ToString() + " id=" + deviceId;
        LFPG_Util.Info(resetMsg);
        return true;
        #else
        return false;
        #endif
    }






    // ===========================
    // Public accessors
    // ===========================

    override LFPG_ElecNode GetNode(string deviceId)
    {
        ref LFPG_ElecNode node;
        if (m_Nodes.Find(deviceId, node))
            return node;
        return null;
    }

    override array<ref LFPG_ElecEdge> GetOutgoing(string deviceId)
    {
        ref array<ref LFPG_ElecEdge> arr;
        if (m_Outgoing.Find(deviceId, arr))
            return arr;
        return null;
    }

    // v2.0: Sum allocated power on all outgoing edges for a node.
    // Used by battery timer to compute actual downstream energy consumption.
    // O(K) where K = outgoing edges (typically 1-3 for batteries).
    override float SumOutgoingAllocations(string nodeId)
    {
        float total = 0.0;
        ref array<ref LFPG_ElecEdge> outEdges;
        if (!m_Outgoing.Find(nodeId, outEdges) || !outEdges)
            return 0.0;

        int oi;
        for (oi = 0; oi < outEdges.Count(); oi = oi + 1)
        {
            ref LFPG_ElecEdge edge = outEdges[oi];
            if (!edge)
                continue;
            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            total = total + edge.m_AllocatedPower;
        }
        return total;
    }

    // v0.7.36 (Audit Feb2026): Pre-check component size before wire storage.
    // Returns true if adding a wire between sourceId and targetId would
    // cause the merged component to exceed LFPG_MAX_NODES_PER_COMPONENT.
    // Called from FinishWiring BEFORE the replacement phase so the player
    // gets clear feedback without any data mutation.
    // Logic mirrors OnWireAdded watchdog but is read-only.
    override bool WouldExceedComponentLimit(string sourceId, string targetId)
    {
        #ifdef SERVER
        if (sourceId == "" || targetId == "")
            return false;

        // Global hard-cap
		if (WouldExceedGlobalNodeLimit(sourceId, targetId))
            return true;

        int limit = LFPG_MAX_NODES_PER_COMPONENT;

        ref LFPG_ElecNode nodeA;
        ref LFPG_ElecNode nodeB;
        bool hasA = m_Nodes.Find(sourceId, nodeA);
        bool hasB = m_Nodes.Find(targetId, nodeB);

        // Both nodes are new (not in graph yet) → merged size = 2, always OK
        if (!hasA && !hasB)
            return false;

        if (!m_ComponentsDirty)
        {
            int compA = -1;
            int compB = -1;
            if (hasA && nodeA)
                compA = nodeA.m_ComponentId;
            if (hasB && nodeB)
                compB = nodeB.m_ComponentId;

            // Same component → no size growth
            if (compA >= 0 && compA == compB)
                return false;

            // Different known components → O(1) size lookup
            if (compA >= 0 && compB >= 0)
            {
                int sizeA = 0;
                int sizeB = 0;
                m_ComponentSizes.Find(compA, sizeA);
                m_ComponentSizes.Find(compB, sizeB);
                int mergedSize = sizeA + sizeB;
                if (mergedSize > limit)
                    return true;
                return false;
            }

			// A missing endpoint adds exactly one node. An existing endpoint
			// with no component ID may already be connected: keep the BFS.
			if (!hasA || !hasB)
			{
				int existingComponent = compA;
				if (!hasA)
					existingComponent = compB;

				int existingSize = 0;
				if (existingComponent >= 0 && m_ComponentSizes.Find(existingComponent, existingSize) && existingSize > 0)
					return existingSize >= limit;
			}
        }

        // Fallback: dirty components or no usable cached size
        int bfsSizeA = 1;
        if (hasA && nodeA)
        {
            bfsSizeA = CountComponentLimited(sourceId, limit);
        }
        if (bfsSizeA > limit)
            return true;

        // Check if B is already in A's component (same component, no growth)
        bool bInA = false;
        if (hasA && nodeA && hasB && nodeB)
        {
            m_WdgVisited.Find(targetId, bInA);
        }
        if (bInA)
            return false;

        int remaining = limit - bfsSizeA;
        if (remaining <= 0)
            return true;

        int bfsSizeB = 1;
        if (hasB && nodeB)
        {
            bfsSizeB = CountComponentLimited(targetId, remaining);
        }

        int totalSize = bfsSizeA + bfsSizeB;
        if (totalSize > limit)
            return true;

        return false;
        #else
        return false;
        #endif
    }

    override array<ref LFPG_ElecEdge> GetIncoming(string deviceId)
    {
        ref array<ref LFPG_ElecEdge> arr;
        if (m_Incoming.Find(deviceId, arr))
            return arr;
        return null;
    }

    override int GetNodeCount()
    {
        return m_NodeCount;
    }

    override int GetEdgeCount()
    {
        return m_EdgeCount;
    }

    override int GetComponentCount()
    {
        if (m_ComponentsDirty)
            RebuildComponents();
        return m_ComponentSizes.Count();
    }

    override int GetLastRebuildMs()
    {
        return m_LastRebuildMs;
    }

    override int GetLastProcessMs()
    {
        return m_LastProcessMs;
    }

    override int GetCurrentEpoch()
    {
        return m_CurrentEpoch;
    }

    override int GetDirtyQueueSize()
    {
        return m_DirtyQueue.Count() - m_DirtyQueueHead;
    }

    // Sprint 4.3: Get count of sources currently in overload state.
    override int GetOverloadedSourceCount()
    {
        #ifdef SERVER
        int count = 0;
        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode node = m_NodeList[ni];
            if (node && node.m_DeviceType == LFPG_DeviceType.SOURCE)
            {
                if (node.m_Overloaded)
                {
                    count = count + 1;
                }
            }
        }
        return count;
        #else
        return 0;
        #endif
    }

    // Sprint 4.3: Get edges visited in last ProcessDirtyQueue call.
    override int GetLastEdgesVisited()
    {
        return m_EdgesVisitedThisEpoch;
    }

    // v1.1.0: Independent verification of PASSTHROUGH power state.
    // Recalculates inputSum from edge allocations, not from cached m_Powered.
    // Used by water pump actions to guard against stale SyncVar state.
    override bool VerifyPassthroughPowered(string nodeId)
    {
        #ifdef SERVER
        ref LFPG_ElecNode node;
        if (!m_Nodes.Find(nodeId, node) || !node)
            return false;

        if (node.m_DeviceType != LFPG_DeviceType.PASSTHROUGH)
            return node.m_Powered;

        float inputSum = 0.0;
        ref array<ref LFPG_ElecEdge> inEdges;
        if (m_Incoming.Find(nodeId, inEdges) && inEdges)
        {
            int ei;
            for (ei = 0; ei < inEdges.Count(); ei = ei + 1)
            {
                ref LFPG_ElecEdge edge = inEdges[ei];
                if (!edge)
                    continue;
                if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                    continue;
                inputSum = inputSum + edge.m_AllocatedPower;
            }
        }

        if (node.m_Consumption > LFPG_PROPAGATION_EPSILON)
        {
            return (inputSum + LFPG_PROPAGATION_EPSILON >= node.m_Consumption);
        }

        return (inputSum > LFPG_PROPAGATION_EPSILON);
        #else
        return false;
        #endif
    }

    // ===========================
    // Bulk rebuild helpers
    // ===========================

    override void PostBulkRebuild(LFPG_NetworkManager mgr)
    {
        #ifdef SERVER
        if (!mgr)
            return;

        // v0.7.49: Snapshot old node IDs AND types BEFORE rebuild.
        // After RebuildFromWires, disconnected devices are pruned from graph.
        // Propagation is additive (source->down) so orphans never get visited
        // and their entity SyncVars stay stale. We detect them here.
        // Types are snapshotted in parallel array so the orphan loop can do
        // type-aware reset (SOURCE needs LoadRatio+overloaded, CONSUMER needs
        // powered, PASSTHROUGH needs powered+overloaded).
        ref array<string> oldNodeIds = new array<string>;
        ref array<int> oldNodeTypes = new array<int>;
        int sni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (sni = 0; sni < m_NodeList.Count(); sni = sni + 1)
        {
            ref LFPG_ElecNode snapNode = m_NodeList[sni];
            oldNodeIds.Insert(snapNode.m_DeviceId);
            oldNodeTypes.Insert(snapNode.m_DeviceType);
        }

        RebuildFromWires(mgr);
        PopulateAllNodeElecStates();
        MarkSourcesDirty();

        // v0.7.49: Full SyncVar reset on orphaned devices.
        // v0.7.41 only called SetPowered(false), which is a no-op for SOURCE
        // (LFPG_SetPowered is empty on sources). Left SOURCE m_LoadRatio and
        // masks stale. Now uses type-aware ResetOrphanSyncVars.
        int orphanCount = 0;
        int oni;
        for (oni = 0; oni < oldNodeIds.Count(); oni = oni + 1)
        {
            string orphanId = oldNodeIds[oni];
            ref LFPG_ElecNode testNode;
            if (!m_Nodes.Find(orphanId, testNode))
            {
                int orphanType = oldNodeTypes[oni];
                bool resolved = ResetOrphanSyncVars(orphanId, orphanType);
                if (resolved)
                {
                    orphanCount = orphanCount + 1;
                }
            }
        }


        string infoRebuild = "[ElecGraph] PostBulkRebuild: rebuilt + populated + sources dirty";
        if (orphanCount > 0)
        {
            infoRebuild = infoRebuild + " orphans=" + orphanCount.ToString();
        }
        LFPG_Util.Info(infoRebuild);
        #endif
    }

    // ===========================
    // Sprint 4.2+4.3: Dirty marking
    // ===========================

    // Sprint 4.3: Now tracks enqueued nodes for targeted requeue reset.
    override void MarkNodeDirty(string nodeId, int mask)
    {
        #ifdef SERVER
        if (nodeId == "")
            return;

        ref LFPG_ElecNode node;
        if (!m_Nodes.Find(nodeId, node) || !node)
            return;

        node.m_DirtyMask = node.m_DirtyMask | mask;
        node.m_Dirty = true;

        // A node that already ran this epoch is still re-enqueued below, but
        // the dequeue dedup runs BEFORE the requeue-limit path and consumes
        // that entry without processing it, so the mark is accepted and then
        // dropped. That swallows RequestPropagate() whenever it arrives from
        // inside SyncNodeToEntity - which is how a device asks for the extra
        // pass its own latch change needs (LFPG_LogicGate.c, gateChanged ->
        // RequestPropagate).
        //
        // The rewind is unconditional, exactly like the two in-loop call
        // sites that re-dirty a node which already ran this epoch. The
        // LFPG_MAX_REQUEUE_PER_EPOCH ceiling is deliberately NOT re-checked
        // here: it is enforced at the dequeue, and that path DEFERS the mark
        // to the next epoch (m_DeferredRequeue) instead of losing it, which
        // is what bounds the work. Gating this rewind on the ceiling would
        // leave m_LastEpoch == m_CurrentEpoch on the over-budget mark and
        // hand it straight back to the dedup - the swallow this block is
        // here to remove.
        if (m_CurrentEpoch > 0 && node.m_LastEpoch == m_CurrentEpoch)
        {
            EnsureRequeueEpoch(nodeId, node);
            node.m_RequeueCount = node.m_RequeueCount + 1;
            int prevEpochMark = m_CurrentEpoch - 1;
            node.m_LastEpoch = prevEpochMark;
        }

        if (!node.m_InQueue)
        {
            node.m_InQueue = true;
            m_DirtyQueue.Insert(nodeId);
        }
        #endif
    }

    void MarkComponentDirty(int componentId, int mask)
    {
        #ifdef SERVER
        if (componentId < 0)
            return;

        if (m_ComponentsDirty)
            RebuildComponents();

        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode node = m_NodeList[ni];
            if (node && node.m_ComponentId == componentId)
            {
                MarkNodeDirty(node.m_DeviceId, mask);
            }
        }
        #endif
    }

    override void MarkSourcesDirty()
    {
        #ifdef SERVER
        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode node = m_NodeList[ni];
            if (!node)
                continue;

            if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
            {
                // v0.7.37 (Audit 6, M4): Use DIRTY_INTERNAL, not DIRTY_INPUT.
                // Sources manage their own powered state — they don't need input
                // re-evaluation on startup. DIRTY_INTERNAL skips the incoming edge
                // loop and directly computes output from m_Powered + m_MaxOutput.
                MarkNodeDirty(node.m_DeviceId, LFPG_DIRTY_INTERNAL);
            }
            else if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH && node.m_VirtualGeneration > LFPG_PROPAGATION_EPSILON)
            {
                // v2.0: Battery PASSTHROUGH with stored energy can produce power
                // without upstream input. Must be marked dirty on startup so
                // downstream consumers wake up. Uses DIRTY_INPUT (not INTERNAL)
                // because PASSTHROUGH needs to evaluate incoming edges to combine
                // inputSum + virtualGeneration.
                MarkNodeDirty(node.m_DeviceId, LFPG_DIRTY_INPUT);
            }
        }

        string infoSrcDirty = "[ElecGraph] MarkSourcesDirty: queued " + m_DirtyQueue.Count().ToString() + " sources";
        LFPG_Util.Info(infoSrcDirty);
        #endif
    }

#ifdef SERVER
	// Call with the queue drained. A rebuild starts every node from zero and power spreads
	// from the sources that are on, so what hangs from a source that is off is never
	// visited: a device that was lit before the rebuild would stay lit. This queues those
	// nodes once per rebuild, up to nodeBudget each time. It starts from the end because
	// DropNode fills a gap with the last node, which has been looked at already.
	protected void MarkUnreachedNodes(int nodeBudget)
	{
		int marked = 0;
		if (m_UnreachedCursor >= m_NodeList.Count())
			m_UnreachedCursor = m_NodeList.Count() - 1;
		while (m_UnreachedCursor >= 0 && marked < nodeBudget)
		{
			LFPG_ElecNode node = m_NodeList[m_UnreachedCursor];
			m_UnreachedCursor = m_UnreachedCursor - 1;
			if (!node || node.m_LastEpoch > 0)
				continue;
			MarkNodeDirty(node.m_DeviceId, LFPG_DIRTY_INPUT);
			marked = marked + 1;
		}
	}
#endif

    // ===========================
    // Sprint 4.3: Budgeted propagation with load allocation
    // ===========================

    override int ProcessDirtyQueue(int nodeBudget, int edgeBudget)
    {
        #ifdef SERVER
        string dbgProc;
        EntityAI resolvedEnt;
        int idleRemaining;
        bool signalIn;
        bool isSourceForSignal;
        bool signalOut;
        string gateSigPort0;
        string gateSigPort1;
        LFPG_LogicGateBase logicGateLive;
        bool gateSig0;
        bool gateSig1;
		int startMs = g_Game.GetTime();
        m_PropagationEdgeAccountingActive = true;
        m_EdgesVisitedThisEpoch = 0;
        ClearPropagationMemos();

        // v0.7.32 (Bloque C): Tick counter advances on every call,
        // including when queue is empty. Used for validation gating.
        m_ValidateTickCount = m_ValidateTickCount + 1;

        // v0.7.34 (Bloque E): Auto-close stale mutation if caller forgot
        // EndGraphMutation. This is a safety net — should never trigger
        // in normal operation. If it does, the log helps diagnose the
        // caller that forgot to close its batch.
        if (m_MutationActive)
        {
            string mutMsg = "[ElecGraph] ProcessDirtyQueue: mutation still active (depth=" + m_MutationDepth.ToString() + "), force-closing";
            LFPG_Util.Warn(mutMsg);
            m_MutationActive = false;
            m_MutationDepth = 0;
            int sci;
            for (sci = 0; sci < m_DeferredOrphanCleanup.Count(); sci = sci + 1)
            {
                CleanupOrphanNode(m_DeferredOrphanCleanup[sci]);
            }
            m_DeferredOrphanCleanup.Clear();
        }

        int queueLen = m_DirtyQueue.Count() - m_DirtyQueueHead;
        if (queueLen <= 0)
        {
            if (m_DirtyQueue.Count() > 0)
            {
                m_DirtyQueue.Clear();
                m_DirtyQueueHead = 0;
            }

            // v0.7.32 (Bloque C): Also validate during idle periods.
            // Queue is empty — all propagation is complete, safe to check.
            MarkUnreachedNodes(nodeBudget);
            ValidateConsumerStates(edgeBudget);
            RetryUnresolvedGates();

			m_LastProcessMs = g_Game.GetTime() - startMs;
            idleRemaining = m_DirtyQueue.Count() - m_DirtyQueueHead;
            if (LFPG_PERF_PROBE)
                LFPG_PerfProbe.OnProcessDirtyQueue(idleRemaining, 0, 0, m_LastProcessMs);
            m_PropagationEdgeAccountingActive = false;
            return idleRemaining;
        }

        if (m_ComponentsDirty)
            RebuildComponents();

        m_CurrentEpoch = m_CurrentEpoch + 1;

        int processed = 0;

        while (m_DirtyQueueHead < m_DirtyQueue.Count())
        {
            resolvedEnt = null;
            if (processed >= nodeBudget)
                break;
            if (m_EdgesVisitedThisEpoch >= edgeBudget)
                break;

            string nodeId = m_DirtyQueue[m_DirtyQueueHead];
            m_DirtyQueueHead = m_DirtyQueueHead + 1;

            ref LFPG_ElecNode node;
            if (!m_Nodes.Find(nodeId, node) || !node)
                continue;

            EnsureRequeueEpoch(nodeId, node);

            // Skip if already processed this epoch (dedup)
            if (node.m_LastEpoch == m_CurrentEpoch)
            {
                // v0.7.40: Clear m_InQueue so future MarkNodeDirty can re-enqueue.
                // Without this, nodes consumed by epoch-skip retain m_InQueue=true
                // even though they are no longer in the queue, permanently blocking
                // re-enqueue and leaving stale dirty state (zombie node).
                node.m_InQueue = false;
                continue;  // Sprint 4.3 fix: processed NOT incremented here
            }

            // NOW increment processed (after dedup check)
            processed = processed + 1;

            if (node.m_RequeueCount > LFPG_MAX_REQUEUE_PER_EPOCH)
            {
                // The node is not lost: it waits for the next epoch. One line every 10 s is enough.
                int requeueNowMs = g_Game.GetTime();
                if (requeueNowMs >= m_NextRequeueWarnMs)
                {
                    m_NextRequeueWarnMs = requeueNowMs + 10000;
                    string wReqMsg = "[ElecGraph] Requeue limit reached for " + nodeId + " epoch=" + m_CurrentEpoch.ToString();
                    LFPG_Util.Warn(wReqMsg);
                }
                // v0.8.3: Preserve dirty state for next-epoch recovery.
                // Previous behavior cleared m_Dirty+m_DirtyMask, permanently
                // orphaning the node when all downstream converged and stopped
                // sending re-dirty signals (Bug: 3rd CeilingLight in chain at
                // zero consumption). Now: keep dirty, defer to next epoch.
                // m_InQueue=false allows future MarkNodeDirty to re-enqueue if
                // an upstream re-dirty arrives before the deferred sweep runs.
                node.m_InQueue = false;
                m_DeferredRequeue.Insert(nodeId);
                continue;
            }

            int dirtyMask = node.m_DirtyMask;

            // v0.7.46: Reset per-node (not per-branch) to prevent stale flag
            // from a previous SOURCE/PASSTHROUGH leaking into a CONSUMER iteration.
            m_AllocChanged = false;
            m_SignalChanged = false;
            m_LastAllocSoftDemand = 0.0;

            // --- Step 1: Evaluate inputs ---
            bool skipInputEval = false;
            if (node.m_DeviceType == LFPG_DeviceType.SOURCE && dirtyMask == LFPG_DIRTY_INTERNAL)
            {
                skipInputEval = true;
            }

            float inputSum = 0.0;
            signalIn = false;
            if (!skipInputEval)
            {
                ref array<ref LFPG_ElecEdge> inEdges;
                if (m_Incoming.Find(nodeId, inEdges) && inEdges)
                {
                    int ii;
                    for (ii = 0; ii < inEdges.Count(); ii = ii + 1)
                    {
                        m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                        ref LFPG_ElecEdge inEdge = inEdges[ii];
                        if (!inEdge)
                            continue;

                        if ((inEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                            continue;

                        if (inEdge.m_SignalHigh)
                            signalIn = true;

                        // Sprint 4.3: Use priority-aware allocated power
                        float edgePower = GetEdgeAllocatedPower(inEdge);
                        // v0.7.26 (Audit 4): Guard against NaN/negative from floating point corruption
                        if (edgePower < 0.0)
                        {
                            edgePower = 0.0;
                        }
                        // [DIAG PT-CHAIN] Point 3: Per input edge detail (PASSTHROUGH only)
                        if (LFPG_DIAG_PT_CHAIN && node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                        {
                            string ptLog3 = "[PT-CHAIN] InputEdge: tgt=";
                            ptLog3 = ptLog3 + nodeId;
                            ptLog3 = ptLog3 + " src=" + inEdge.m_SourceNodeId;
                            ptLog3 = ptLog3 + " alloc=" + inEdge.m_AllocatedPower.ToString();
                            ptLog3 = ptLog3 + " resolved=" + edgePower.ToString();
                            ptLog3 = ptLog3 + " flags=" + inEdge.m_Flags.ToString();
                            LFPG_Util.Info(ptLog3);
                        }
                        inputSum = inputSum + edgePower;
                    }
                }
                // v0.7.27 (Audit 5): Final guard on accumulated inputSum.
                // Individual edgePower is guarded, but accumulated sum could
                // theoretically go negative from floating point corruption.
                if (inputSum < 0.0)
                {
                    inputSum = 0.0;
                }
                node.m_InputPower = inputSum;
            }
            else
            {
                inputSum = node.m_InputPower;
            }

            // --- Step 2: Compute output based on device type ---
            float newOutput = 0.0;
            bool newPowered = false;
            // F1: set when this pass is the first published PASSTHROUGH demand.
            bool demandBecameKnown = false;

            if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
            {
                if (node.m_Powered)
                {
                    newOutput = node.m_MaxOutput;
                }
                newPowered = node.m_Powered;
            }
            else if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                // v2.0: Battery support — m_VirtualGeneration adds discharge
                // power from storage to effective input. For non-battery
                // PASSTHROUGH devices this is 0.0 (zero regression).
                float effectiveInput = inputSum + node.m_VirtualGeneration;

                if (effectiveInput > LFPG_PROPAGATION_EPSILON)
                {
                    // v0.7.47: Subtract self-consumption before passing downstream.
                    // CeilingLight consumes 10 u/s for its own light, rest goes out.
                    // Splitter has consumption=0 → afterSelf = effectiveInput (no regression).
                    float selfCons = node.m_Consumption;
                    if (selfCons > LFPG_PROPAGATION_EPSILON)
                    {
                        // Has self-consumption: check if input covers it
                        if (effectiveInput + LFPG_PROPAGATION_EPSILON >= selfCons)
                        {
                            // Enough for self → powered, pass remainder downstream
                            newPowered = true;
                            float afterSelf = effectiveInput - selfCons;
                            if (afterSelf < 0.0)
                            {
                                afterSelf = 0.0;
                            }
                            newOutput = afterSelf;
                        }
                        else
                        {
                            // Insufficient for self → unpowered, nothing downstream
                            // Matches CONSUMER logic: input must cover consumption.
                            newPowered = false;
                            newOutput = 0.0;
                        }
                    }
                    else
                    {
                        // Zero self-consumption (Splitter pattern) → pass everything
                        // v1.1.0: Only powered if actually receiving input.
                        if (effectiveInput > LFPG_PROPAGATION_EPSILON)
                        {
                            newPowered = true;
                        }
                        newOutput = effectiveInput;
                    }

                    // v0.7.33 (Fix #22): Cap output to max throughput capacity.
                    // Without this, passthrough relayed infinite power.
                    if (node.m_MaxOutput > LFPG_PROPAGATION_EPSILON && newOutput > node.m_MaxOutput)
                    {
                        newOutput = node.m_MaxOutput;
                    }
                }
                // [DIAG PT-CHAIN] Punto 2: PASSTHROUGH evaluation result
                if (LFPG_DIAG_PT_CHAIN)
                {
                    string ptLog2 = "[PT-CHAIN] PDQ PASSTHROUGH: ";
                    ptLog2 = ptLog2 + nodeId;
                    ptLog2 = ptLog2 + " mask=" + dirtyMask.ToString();
                    ptLog2 = ptLog2 + " inSum=" + inputSum.ToString();
                    ptLog2 = ptLog2 + " selfCons=" + node.m_Consumption.ToString();
                    ptLog2 = ptLog2 + " newOut=" + newOutput.ToString();
                    ptLog2 = ptLog2 + " powered=" + newPowered.ToString();
                    ptLog2 = ptLog2 + " lastStable=" + node.m_LastStableOutput.ToString();
                    ptLog2 = ptLog2 + " maxOut=" + node.m_MaxOutput.ToString();
                    ptLog2 = ptLog2 + " epoch=" + m_CurrentEpoch.ToString();
                    ptLog2 = ptLog2 + " requeue=" + node.m_RequeueCount.ToString();
                    LFPG_Util.Info(ptLog2);
                }
            }
            else if (node.m_DeviceType == LFPG_DeviceType.CONSUMER || node.m_DeviceType == LFPG_DeviceType.CAMERA)
            {
                if (node.m_Consumption > LFPG_PROPAGATION_EPSILON)
                {
                    if (inputSum + LFPG_PROPAGATION_EPSILON >= node.m_Consumption)
                    {
                        newPowered = true;
                    }
                }
                else
                {
                    if (inputSum > LFPG_PROPAGATION_EPSILON)
                    {
                        newPowered = true;
                    }
                }
                newOutput = 0.0;
            }
            else
            {
                if (inputSum > LFPG_PROPAGATION_EPSILON)
                    newPowered = true;
            }

            node.m_Powered = newPowered;

            // --- Step 2b (v1.0): Binary power allocation + demand signaling ---
            // AllocateOutput always runs for SOURCE/PASSTHROUGH (even with newOutput=0)
            // to compute totalDemand for upstream demand signaling.
            if (node.m_DeviceType == LFPG_DeviceType.SOURCE || node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                // v2.1: Pre-gate check — determine if gate blocks downstream.
                // Must run BEFORE AllocateOutput so we pass availableOutput=0
                // for closed gates. This prevents the allocate→zero→requeue
                // ping-pong: AllocateOutput with 0 produces overload→all-edges-0,
                // matching steady-state for closed gates → no allocDelta →
                // no m_AllocChanged → no wasted requeue cycles per epoch.
                // Non-gated devices (Splitter, Combiner, CeilingLight, Monitor):
                // m_IsGated=false → gateIsClosed stays false → zero regression.
                bool gateIsClosed = false;
                bool gateEntityResolved = false;
                if (node.m_IsGated)
                {
                    resolvedEnt = ResolveGatedEntity(nodeId);
                    if (resolvedEnt)
                    {
                        gateEntityResolved = true;
                        bool gateOpen = LFPG_DeviceAPI.IsGateOpen(resolvedEnt);
                        if (!gateOpen)
                        {
                            gateIsClosed = true;
                        }
                    }
                    else
                    {
                        // Entity unresolvable (streamed out / registry stale).
                        // Preserve last known gate state to avoid phantom
                        // transition (closed→open surge or open→closed blackout).
                        gateIsClosed = node.m_GateClosed;
                    }
                }

                // v2.2 (Fix Bug #2): SOURCE must publish m_OutputPower
                // BEFORE AllocateOutput so CountPoweredIncoming sees it
                // when evaluating multi-source PASSTHROUGH targets.
                // Without this, a newly-powered SOURCE has m_OutputPower=0
                // from the previous epoch, CountPoweredIncoming undercounts,
                // demand is not split, and the SOURCE falsely overloads.
                // PASSTHROUGH excluded: newOutput changes later (demand signal
                // override), so early-set would be incorrect.
                if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
                {
                    node.m_OutputPower = newOutput;
                }

                float allocAvail = newOutput;
                if (gateIsClosed)
                {
                    allocAvail = 0.0;
                }

                isSourceForSignal = false;
                if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
                {
                    isSourceForSignal = true;
                }
                signalOut = ComputeSignalOut(isSourceForSignal, newOutput, signalIn, node.m_VirtualGeneration, node.m_Consumption, newPowered, gateIsClosed);
                if (node.m_IsLogicGate)
                {
                    gateSigPort0 = "input_0";
                    gateSigPort1 = "input_1";
                    logicGateLive = null;
                    if (gateEntityResolved && resolvedEnt)
                    {
                        logicGateLive = LFPG_LogicGateBase.Cast(resolvedEnt);
                    }
                    if (logicGateLive)
                    {
                        gateSig0 = IsPortReceivingSignal(nodeId, gateSigPort0);
                        gateSig1 = IsPortReceivingSignal(nodeId, gateSigPort1);
                        signalOut = logicGateLive.LFPG_EvaluateGateLogic(gateSig0, gateSig1);
                    }
                    else
                    {
                        signalOut = false;
                        QueueGateRetry(nodeId);
                    }
                }
                else
                {
                    if (node.m_IsGated && !gateEntityResolved)
                    {
                        QueueGateRetry(nodeId);
                    }
                }

                float downstreamDemand = AllocateOutput(nodeId, allocAvail, signalOut);

                // Off source/passthrough: clear overload state.
                // "Off" is not "overloaded" — cables should show IDLE, not CRITICAL.
                if (newOutput < LFPG_PROPAGATION_EPSILON)
                {
                    node.m_Overloaded = false;
                    node.m_LoadRatio = 0.0;
                }

                // v2.1: Closed gate is not "overloaded". AllocateOutput with 0
                // as available marks the node overloaded (0 < demand), but a
                // closed gate is blocking by design, not overloaded. Clear the
                // stale overload state so cables show IDLE, not CRITICAL.
                if (gateIsClosed)
                {
                    node.m_Overloaded = false;
                    node.m_LoadRatio = 0.0;
                }

                // PASSTHROUGH: always report real demand (self + downstream)
                // via m_LastStableOutput so upstream sources allocate correctly.
                // This replaces Step 2c demand probe — demand is always signaled,
                // even when unpowered or overloaded, preventing oscillation.
                if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    // v2.0: Read downstream soft demand from AllocateOutput cache.
                    // AllocateOutput already iterated all outgoing edges and computed
                    // totalSoftDemand → stored in m_LastAllocSoftDemand.
                    // Eliminates redundant O(K) edge iteration + map lookups.
                    float downstreamSoft = m_LastAllocSoftDemand;

                    // v2.5 (Battery charge fix): Demand signal split into hard + soft.
                    //   hard = (downstreamDemand - downstreamSoft) + selfConsumption
                    //   soft = downstreamSoft + node.m_SoftDemand (charge want)
                    //   virtualGen offsets ONLY hard portion (storage covers downstream).
                    //   Soft demand (charging) is NEVER cancelled by virtualGen.
                    //   Without this, virtualGen > hardBase makes demandSignal=0
                    //   and the battery stops requesting charge power from upstream.
                    float totalSoft = downstreamSoft + node.m_SoftDemand;
                    float hardBase = downstreamDemand - downstreamSoft + node.m_Consumption;
                    if (hardBase < 0.0)
                    {
                        hardBase = 0.0;
                    }
                    float virtualOffset = node.m_VirtualGeneration;
                    if (virtualOffset > hardBase)
                    {
                        virtualOffset = hardBase;
                    }
                    float demandSignal = hardBase - virtualOffset + totalSoft;
                    if (demandSignal < 0.0)
                    {
                        demandSignal = 0.0;
                    }

                    if (demandSignal > LFPG_PROPAGATION_EPSILON)
                    {
                        newOutput = demandSignal;

                        // v2.0 (Fix C1): MaxOutput cap with hard-priority.
                        // When throughput bottleneck forces a cap, reduce soft FIRST
                        // so hard consumers retain full demand signal upstream.
                        // Without this, uniform scaling starves hard demand when
                        // soft demand is large relative to total.
                        if (node.m_MaxOutput > LFPG_PROPAGATION_EPSILON && newOutput > node.m_MaxOutput)
                        {
                            float excess = newOutput - node.m_MaxOutput;
                            newOutput = node.m_MaxOutput;
                            // Reduce soft by the excess amount (cap soft first).
                            totalSoft = totalSoft - excess;
                            if (totalSoft < 0.0)
                            {
                                totalSoft = 0.0;
                            }
                        }

                        // Compute soft ratio for upstream propagation.
                        // Non-battery PASSTHROUGH: totalSoft=0 → ratio=0 (no regression).
                        float ratioVal = totalSoft / newOutput;
                        if (ratioVal < 0.0)
                        {
                            ratioVal = 0.0;
                        }
                        if (ratioVal > 1.0)
                        {
                            ratioVal = 1.0;
                        }
                        node.m_SoftDemandRatio = ratioVal;
                    }
                    else
                    {
                        node.m_SoftDemandRatio = 0.0;

                        if (node.m_Consumption > LFPG_PROPAGATION_EPSILON)
                        {
                            newOutput = node.m_Consumption;
                        }
                        else
                        {
                            // B1 fix: No downstream demand, no self-consumption.
                            // Without this, newOutput retains effectiveInput from Step 2a,
                            // causing phantom load on upstream source via stale
                            // m_LastStableOutput. Zero it explicitly.
                            newOutput = 0.0;
                        }
                    }

                    // v2.1: Post-gate — override demand signal for closed gates
                    // and track gate state transitions for re-evaluation.
                    // This runs AFTER the demand signal section so it can override
                    // newOutput cleanly. The pre-gate check already prevented
                    // AllocateOutput from producing non-zero allocations.
                    if (node.m_IsGated)
                    {
                        bool prevGateClosed = node.m_GateClosed;

                        // Only update m_GateClosed when entity was resolved.
                        // If stale (streamed out), preserve last known state —
                        // gateIsClosed already copied from node.m_GateClosed in
                        // pre-gate, so behavior is consistent but no false transition.
                        if (gateEntityResolved)
                        {
                            if (gateIsClosed)
                            {
                                node.m_GateClosed = true;
                            }
                            else
                            {
                                node.m_GateClosed = false;
                            }
                        }

                        if (gateIsClosed)
                        {
                            // v2.3: Closed gate demand = max(probe, selfCons).
                            // Device needs enough input to power itself and run
                            // detection logic (LaserDetector raycast, PressurePad step).
                            // Gate only blocks downstream output, not self-powering.
                            float selfForGate = node.m_Consumption;
                            float baseDemand = LFPG_GATE_PROBE_DEMAND;
                            if (selfForGate > baseDemand)
                            {
                                baseDemand = selfForGate;
                            }
                            float gatedDemand = baseDemand + node.m_SoftDemand;
                            newOutput = gatedDemand;
                            if (node.m_SoftDemand > LFPG_PROPAGATION_EPSILON)
                            {
                                node.m_SoftDemandRatio = node.m_SoftDemand / gatedDemand;
                            }
                            else
                            {
                                node.m_SoftDemandRatio = 0.0;
                            }
                        }

                        // Force upstream re-evaluation on gate state transition.
                        // Without this, opening a gate after steady-state (demand=0)
                        // produces no outputDelta, so upstream never re-allocates
                        // and the chain stays dead.
                        // Only fire on real transitions (entity resolved), not
                        // stale reads where m_GateClosed is preserved unchanged.
                        if (gateEntityResolved && prevGateClosed != node.m_GateClosed)
                        {
                            m_AllocChanged = true;

                            // v4.1: Mark upstream sources dirty so they re-evaluate
                            // allocation through this gate. Without this, upstream
                            // keeps stale allocation (e.g. probe-only 1.0 u/s) and
                            // downstream consumers never receive enough power.
                            ref array<ref LFPG_ElecEdge> gateInEdges;
                            if (m_Incoming.Find(nodeId, gateInEdges) && gateInEdges)
                            {
                                int gi;
                                for (gi = 0; gi < gateInEdges.Count(); gi = gi + 1)
                                {
                                    m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                                    ref LFPG_ElecEdge gInEdge = gateInEdges[gi];
                                    if (gInEdge && gInEdge.m_SourceNodeId != "")
                                    {
                                        MarkNodeDirty(gInEdge.m_SourceNodeId, LFPG_DIRTY_INPUT);
                                    }
                                }
                            }
                        }
                    }

                    // F1: publish is known only after hard/soft, virtual
                    // generation, and gate policy. Step 2a supply is not a
                    // publish. Zero is valid. The flag stays set if power
                    // drops; a new or rebuilt node starts unknown.
                    if (!node.m_DemandKnown)
                    {
                        node.m_DemandKnown = true;
                        demandBecameKnown = true;
                    }
                }
            }

            // --- Step 3: If output changed, mark downstream dirty ---
            float outputDelta = newOutput - node.m_LastStableOutput;
            if (outputDelta < 0.0)
                outputDelta = -outputDelta;

            // v2.2 (Fix Bug #1): PASSTHROUGH input change detection.
            // When a PASSTHROUGH has stable demand signal (outputDelta=0) but
            // its inputSum changed (e.g. one of N sources cleared overload),
            // propagation must trigger so upstream sources get re-evaluated.
            // Without this, the three original conditions (outputDelta,
            // forceDownstream, m_AllocChanged) all fail simultaneously for
            // multi-source topologies, causing permanent overload deadlock.
            // Only applies to PASSTHROUGH — SOURCE/CONSUMER unaffected.
            bool inputChanged = false;
            if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                float inputDelta = inputSum - node.m_PrevInputPower;
                if (inputDelta < 0.0)
                {
                    inputDelta = 0.0 - inputDelta;
                }
                if (inputDelta > LFPG_PROPAGATION_EPSILON)
                {
                    inputChanged = true;
                }
                node.m_PrevInputPower = inputSum;
            }

            // v0.7.38 (BugFix B1): Force downstream re-evaluation when topology
            // changed on a source/passthrough, even if total output is unchanged.
            // Wire replace creates fresh edges with m_AllocatedPower=0.
            // If a consumer processes BEFORE the source in the same epoch,
            // it reads stale allocation via equal-split fallback (e.g. 50/2=25
            // for a 50W consumer → incorrectly powers off).
            // AllocateOutput on the source DOES set correct per-edge
            // allocations, but outputDelta=0 means Step 3 never re-queues
            // consumers to read them.
            // Fix: always re-queue downstream when DIRTY_TOPOLOGY on a producer.
            // Additionally, reset m_LastEpoch on consumers that already processed
            // this epoch so they can re-evaluate in the SAME epoch with correct
            // allocations. Both SetPowered calls (stale→correct) land in the same
            // frame, so DayZ SyncVar batching sends only the final value to clients
            // — zero visible flicker. Safe: m_RequeueCount prevents infinite loops.
            bool forceDownstream = false;
            if ((dirtyMask & LFPG_DIRTY_TOPOLOGY) != 0)
            {
                if (node.m_DeviceType == LFPG_DeviceType.SOURCE || node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    forceDownstream = true;
                }
            }

            // v0.7.46: m_AllocChanged — per-edge allocation changed even if
            // total output (outputDelta) is unchanged. Example: SOURCE always
            // outputs 50, but splits 10→20 for a splitter after demand increase.
            // Without this, downstream never re-reads the new allocation.
            // v2.2: inputChanged — PASSTHROUGH input changed but demand signal
            // (output) is stable. Triggers upstream re-evaluation for multi-source
            // convergence (Fix Bug #1).
            // F1: demandBecameKnown — first publish, including 0 -> 0, so
            // upstream drops a cold-start estimate instead of keeping it.
            if (outputDelta > LFPG_PROPAGATION_EPSILON || forceDownstream || m_AllocChanged || m_SignalChanged || inputChanged || demandBecameKnown)
            {
                node.m_OutputPower = newOutput;
                node.m_LastStableOutput = newOutput;

                ref array<ref LFPG_ElecEdge> outEdges;
                if (m_Outgoing.Find(nodeId, outEdges) && outEdges)
                {
                    int oi;
                    for (oi = 0; oi < outEdges.Count(); oi = oi + 1)
                    {
                        ref LFPG_ElecEdge outEdge = outEdges[oi];
                        m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                        if (outEdge && outEdge.m_TargetNodeId != "")
                        {
                            ref LFPG_ElecNode tgtNode;
                            if (m_Nodes.Find(outEdge.m_TargetNodeId, tgtNode) && tgtNode)
                            {
                                EnsureRequeueEpoch(outEdge.m_TargetNodeId, tgtNode);
                                tgtNode.m_RequeueCount = tgtNode.m_RequeueCount + 1;

                                // B1: Allow same-epoch reprocessing for consumers
                                // that already ran this epoch with stale allocations.
                                // Only reset if they were actually processed this epoch
                                // (m_LastEpoch == current); otherwise they haven't run
                                // yet and don't need the reset.
                                // v0.7.46: Also reset when m_AllocChanged — per-edge
                                // allocations changed but outputDelta=0, downstream
                                // already processed with old allocations this epoch.
                                if ((forceDownstream || m_AllocChanged || m_SignalChanged) && tgtNode.m_LastEpoch == m_CurrentEpoch)
                                {
                                    int prevEpoch = m_CurrentEpoch - 1;
                                    tgtNode.m_LastEpoch = prevEpoch;
                                }
                            }
                            MarkNodeDirty(outEdge.m_TargetNodeId, LFPG_DIRTY_INPUT);
                        }
                    }
                }

                // v0.7.40: Upstream demand propagation for PASSTHROUGH nodes.
                // When a PASSTHROUGH output changes, upstream sources must
                // re-evaluate because they use m_LastStableOutput as demand.
                // Without this, the source processes first during warmup with
                // cold-start fallback demand (inflated), the passthrough caps
                // to real demand, but the source never re-evaluates — its
                // loadRatio stays permanently inflated, causing false
                // WARNING/CRITICAL cable colors on the upstream wire.
                // Mirrors the B1 pattern: reset m_LastEpoch so upstream can
                // re-process in the SAME epoch with corrected demand values.
                // Safe: bounded by m_RequeueCount (LFPG_MAX_REQUEUE_PER_EPOCH).
                // Convergence: SOURCE output is fixed (m_MaxOutput), so re-processing
                // only updates loadRatio/masks — no cascading downstream changes.
                if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    ref array<ref LFPG_ElecEdge> upEdges;
                    if (m_Incoming.Find(nodeId, upEdges) && upEdges)
                    {
                        int ui;
                        for (ui = 0; ui < upEdges.Count(); ui = ui + 1)
                        {
                            ref LFPG_ElecEdge upEdge = upEdges[ui];
                            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                            if (upEdge && upEdge.m_SourceNodeId != "")
                            {
                                ref LFPG_ElecNode upNode;
                                if (m_Nodes.Find(upEdge.m_SourceNodeId, upNode) && upNode)
                                {
                                    EnsureRequeueEpoch(upEdge.m_SourceNodeId, upNode);
                                    upNode.m_RequeueCount = upNode.m_RequeueCount + 1;
                                    // Allow same-epoch reprocessing (B1 pattern).
                                    // Without this reset, epoch-skip (line ~1647)
                                    // consumes the node without clearing m_InQueue,
                                    // leaving a zombie that blocks future re-enqueue.
                                    if (upNode.m_LastEpoch == m_CurrentEpoch)
                                    {
                                        int prevUp = m_CurrentEpoch - 1;
                                        upNode.m_LastEpoch = prevUp;
                                    }
                                }
                                MarkNodeDirty(upEdge.m_SourceNodeId, LFPG_DIRTY_INPUT);
                            }
                        }
                    }
                }
            }
            else
            {
                node.m_OutputPower = newOutput;
            }

            // --- Step 4: Mark as processed ---
            node.m_LastEpoch = m_CurrentEpoch;
            node.m_Dirty = false;
            node.m_InQueue = false;
            node.m_DirtyMask = 0;

            // --- Step 5: Sync state to entity ---
            SyncNodeToEntity(nodeId, node, resolvedEnt, dirtyMask);
        }

        // v0.8.3: Re-enqueue nodes deferred by requeue limit.
        // Dirty state was preserved in Edit 4. These nodes will process in
        // the next epoch with a lazy reset when each node is touched.
        // O(K) where K = deferred nodes (typically 1-3).
        // Convergence: each deferred epoch makes at least one node's worth
        // of progress, so topologies with N layers converge in ≤N extra epochs.
        if (m_DeferredRequeue.Count() > 0)
        {
            int dri;
            for (dri = 0; dri < m_DeferredRequeue.Count(); dri = dri + 1)
            {
                string drNodeId = m_DeferredRequeue[dri];
                ref LFPG_ElecNode drNode;
                if (m_Nodes.Find(drNodeId, drNode) && drNode)
                {
                    if (drNode.m_Dirty && !drNode.m_InQueue)
                    {
                        drNode.m_InQueue = true;
                        m_DirtyQueue.Insert(drNodeId);
                    }
                }
            }
            m_DeferredRequeue.Clear();
        }

        // H4: Compact the queue only when head passes threshold
        int remaining = m_DirtyQueue.Count() - m_DirtyQueueHead;
        if (remaining <= 0)
        {
            m_DirtyQueue.Clear();
            m_DirtyQueueHead = 0;

            // v0.7.32 (Bloque C): Validate consumers in steady-state.
            // Only runs when no pending propagation (queue fully drained).
            MarkUnreachedNodes(nodeBudget);
            ValidateConsumerStates(edgeBudget);
            RetryUnresolvedGates();
            remaining = m_DirtyQueue.Count() - m_DirtyQueueHead;
        }
        else if (m_DirtyQueueHead >= LFPG_DIRTY_QUEUE_COMPACT_THRESHOLD && m_DirtyQueueHead >= remaining)
        {
			// Move the pending suffix forward once; retain this array and FIFO order.
			int ci;
			for (ci = 0; ci < remaining; ci = ci + 1)
			{
				string pendingNodeId = m_DirtyQueue[m_DirtyQueueHead + ci];
				m_DirtyQueue[ci] = pendingNodeId;
			}
			m_DirtyQueue.Resize(remaining);
            m_DirtyQueueHead = 0;
            remaining = m_DirtyQueue.Count();
        }

        int elapsed = g_Game.GetTime() - startMs;
        m_LastProcessMs = elapsed;

        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.OnProcessDirtyQueue(remaining, processed, m_EdgesVisitedThisEpoch, elapsed);

        if (processed > 0)
        {
            if (LFPG_LOG_LEVEL >= 2)
            {
                dbgProc = "[ElecGraph] ProcessDirtyQueue: processed=" + processed.ToString() + " edges=" + m_EdgesVisitedThisEpoch.ToString() + " remaining=" + remaining.ToString() + " epoch=" + m_CurrentEpoch.ToString() + " ms=" + elapsed.ToString();
                LFPG_Util.Debug(dbgProc);
            }
        }

        m_PropagationEdgeAccountingActive = false;
        return remaining;
        #else
        return 0;
        #endif
    }

    // ===========================
    // Sprint 4.3: Entity sync
    // ===========================

    // True when this live entity already holds the syncable fields that
    // SyncNodeToEntity would write. First write after create or load has
    // no last entity. Topology, DIRTY_INPUT, and a different entity always write.
    protected bool NodeEntitySyncUnchanged(string nodeId, LFPG_ElecNode node, EntityAI entObj, int dirtyMask)
    {
        Managed lastEntRaw;
        EntityAI lastEnt;
        bool lastPowered;
        bool lastOverloaded;
        float loadDelta;

        lastEnt = null;
        lastPowered = false;
        lastOverloaded = false;
        loadDelta = 0.0;

        if (!node || !entObj)
            return false;

        if ((dirtyMask & LFPG_DIRTY_TOPOLOGY) != 0)
            return false;

        if ((dirtyMask & LFPG_DIRTY_INPUT) != 0)
            return false;

        if (!m_LastSyncEntity.Find(nodeId, lastEntRaw))
            return false;
        lastEnt = EntityAI.Cast(lastEntRaw);
        if (!lastEnt)
            return false;
        if (lastEnt != entObj)
            return false;

        if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
        {
            if (node.m_LastSyncedLoadRatio < 0.0)
                return false;
            if (!m_LastSyncPowered.Find(nodeId, lastPowered))
                return false;
            if (lastPowered != node.m_Powered)
                return false;
            if (!m_LastSyncOverloaded.Find(nodeId, lastOverloaded))
                return false;
            if (lastOverloaded != node.m_Overloaded)
                return false;
            loadDelta = node.m_LoadRatio - node.m_LastSyncedLoadRatio;
            if (loadDelta < 0.0)
                loadDelta = -loadDelta;
            if (loadDelta > 0.01)
                return false;
            return true;
        }

        if (!m_LastSyncPowered.Find(nodeId, lastPowered))
            return false;
        if (lastPowered != node.m_Powered)
            return false;

        if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
        {
            if (!m_LastSyncOverloaded.Find(nodeId, lastOverloaded))
                return false;
            if (lastOverloaded != node.m_Overloaded)
                return false;
        }

        return true;
    }

    // Records the last entity and powered/overload actually synced.
    // Load ratio is stored on the node only when SetLoadRatio writes.
    protected void RememberNodeEntitySync(string nodeId, LFPG_ElecNode node, EntityAI entObj)
    {
        if (!node || !entObj)
            return;

        m_LastSyncEntity[nodeId] = entObj;
        m_LastSyncPowered.Set(nodeId, node.m_Powered);
        m_LastSyncOverloaded.Set(nodeId, node.m_Overloaded);
    }

    // Same three levels as SyncNodeToEntity FindById / vanilla / NetworkID, kept in lockstep.
    protected EntityAI ResolveGatedEntity(string nodeId)
    {
        EntityAI resolvedGateEnt;
        int resolvedNetLow;
        int resolvedNetHigh;
        bool resolvedHasNetLow;
        bool resolvedHasNetHigh;
        Object resolvedRawObj;

        resolvedGateEnt = LFPG_DeviceRegistry.Get().FindById(nodeId);
        if (resolvedGateEnt)
            return resolvedGateEnt;

        resolvedGateEnt = LFPG_DeviceAPI.ResolveVanillaDevice(nodeId);
        if (resolvedGateEnt)
            return resolvedGateEnt;

        resolvedNetLow = 0;
        resolvedNetHigh = 0;
        resolvedHasNetLow = m_NodeNetLow.Find(nodeId, resolvedNetLow);
        resolvedHasNetHigh = m_NodeNetHigh.Find(nodeId, resolvedNetHigh);
        if (resolvedHasNetLow && resolvedHasNetHigh)
        {
            if (resolvedNetLow != 0 || resolvedNetHigh != 0)
            {
                resolvedRawObj = g_Game.GetObjectByNetworkId(resolvedNetLow, resolvedNetHigh);
                resolvedGateEnt = EntityAI.Cast(resolvedRawObj);
                if (resolvedGateEnt)
                {
                    LFPG_DeviceRegistry.Get().Register(resolvedGateEnt, nodeId);
                    return resolvedGateEnt;
                }
            }
        }
        return null;
    }

    protected void QueueGateRetry(string nodeId)
    {
        if (m_GateRetry.Find(nodeId) < 0)
        {
            m_GateRetry.Insert(nodeId);
        }
    }

    protected void RetryUnresolvedGates()
    {
        int retryRoundCount;
        int retryTried;
        int retryRoundLimit;
        string retryNodeId;
        LFPG_ElecNode retryNode;
        EntityAI retryEnt;
        LFPG_LogicGateBase retryGate;

        if (m_GateRetry.Count() <= 0)
            return;
        if (m_ValidateTickCount - m_LastGateRetryTick < LFPG_CONSUMER_VALIDATE_TICK_INTERVAL)
            return;
        m_LastGateRetryTick = m_ValidateTickCount;

        retryRoundCount = m_GateRetry.Count();
        retryRoundLimit = LFPG_GATE_RETRY_PER_CALL;
        if (retryRoundLimit > retryRoundCount)
        {
            retryRoundLimit = retryRoundCount;
        }
        retryTried = 0;
        while (retryTried < retryRoundLimit)
        {
            retryNodeId = m_GateRetry[0];
            m_GateRetry.RemoveOrdered(0);
            retryTried = retryTried + 1;

            retryNode = null;
            if (!m_Nodes.Find(retryNodeId, retryNode) || !retryNode)
                continue;
            if (!retryNode.m_IsGated)
                continue;

            retryEnt = ResolveGatedEntity(retryNodeId);
            if (retryEnt)
            {
                if (retryNode.m_IsLogicGate)
                {
                    retryGate = LFPG_LogicGateBase.Cast(retryEnt);
                    if (!retryGate)
                    {
                        m_GateRetry.Insert(retryNodeId);
                        continue;
                    }
                }
                MarkNodeDirty(retryNodeId, LFPG_DIRTY_INPUT);
                continue;
            }
            m_GateRetry.Insert(retryNodeId);
        }
    }

    protected void SyncNodeToEntity(string nodeId, LFPG_ElecNode node, EntityAI knownEnt = null, int dirtyMask = 0)
    {
        #ifdef SERVER
        EntityAI entObj;
        int cachedNetLow;
        int cachedNetHigh;
        bool hasNetLow;
        bool hasNetHigh;
        Object rawObj;
        string ptLog5a;
        string ptLog5b;
        float loadDelta;
        string loadState;
        string telemMsg;
        Managed lastLoadEntRaw;
        EntityAI lastLoadEnt;
        bool forceLoadWrite;

        entObj = null;
        cachedNetLow = 0;
        cachedNetHigh = 0;
        hasNetLow = false;
        hasNetHigh = false;
        rawObj = null;
        ptLog5a = "";
        ptLog5b = "";
        loadDelta = 0.0;
        loadState = "";
        telemMsg = "";
        lastLoadEnt = null;
        forceLoadWrite = false;

        if (!node)
            return;

        if (knownEnt)
        {
            entObj = LFPG_DeviceRegistry.Get().FindById(nodeId, knownEnt);
        }
        if (!entObj)
        {
            entObj = LFPG_DeviceRegistry.Get().FindById(nodeId);
        }
        if (!entObj)
        {
            entObj = LFPG_DeviceAPI.ResolveVanillaDevice(nodeId);
        }

        // v0.7.43 (Fix 3): NetworkID fallback when registry ref is stale.
        // DeviceRegistry may lose valid refs when DayZ recreates the C++
        // backing of an entity (streaming, initialization race).
        // NetworkID (engine identity) survives this. If re-resolved,
        // auto-register to prevent future misses.
        if (!entObj)
        {
            hasNetLow = m_NodeNetLow.Find(nodeId, cachedNetLow);
            hasNetHigh = m_NodeNetHigh.Find(nodeId, cachedNetHigh);
            if (hasNetLow && hasNetHigh)
            {
                if (cachedNetLow != 0 || cachedNetHigh != 0)
                {
                    rawObj = g_Game.GetObjectByNetworkId(cachedNetLow, cachedNetHigh);
                    entObj = EntityAI.Cast(rawObj);
                    if (entObj)
                    {
                        LFPG_DeviceRegistry.Get().Register(entObj, nodeId);
                    }
                }
            }
        }

        if (!entObj)
        {
            m_LastSyncEntity.Remove(nodeId);
            // [DIAG PT-CHAIN] Punto 5a: Entity resolution failed
            if (LFPG_DIAG_PT_CHAIN && node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                ptLog5a = "[PT-CHAIN] SyncToEntity FAILED: entity NULL for ";
                ptLog5a = ptLog5a + nodeId;
                ptLog5a = ptLog5a + " type=PASSTHROUGH";
                ptLog5a = ptLog5a + " powered=" + node.m_Powered.ToString();
                ptLog5a = ptLog5a + " input=" + node.m_InputPower.ToString();
                ptLog5a = ptLog5a + " output=" + node.m_OutputPower.ToString();
                LFPG_Util.Warn(ptLog5a);
            }
            return;
        }

		TrackVanillaCharger(nodeId, entObj);
        if (NodeEntitySyncUnchanged(nodeId, node, entObj, dirtyMask))
            return;

        if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
        {
            // v1.0: Sync load ratio + overloaded bool to source entity.
            // First write and a new live entity always push load. The cached
            // ratio is only the last value actually written, not the last skip.
            forceLoadWrite = false;
            if (node.m_LastSyncedLoadRatio < 0.0)
            {
                forceLoadWrite = true;
            }
            else if (!m_LastSyncEntity.Find(nodeId, lastLoadEntRaw))
            {
                forceLoadWrite = true;
            }
            else
            {
                lastLoadEnt = EntityAI.Cast(lastLoadEntRaw);
                if (!lastLoadEnt)
                {
                    forceLoadWrite = true;
                }
                else if (lastLoadEnt != entObj)
                {
                    forceLoadWrite = true;
                }
            }

            loadDelta = node.m_LoadRatio - node.m_LastSyncedLoadRatio;
            if (loadDelta < 0.0)
            {
                loadDelta = -loadDelta;
            }
            if (forceLoadWrite || loadDelta > 0.01)
            {
                LFPG_DeviceAPI.SetLoadRatio(entObj, node.m_LoadRatio);

                if (loadDelta > LFPG_LOAD_TELEM_DELTA)
                {
                    // A source charging a battery runs at 100 % without being overloaded.
                    loadState = "NORMAL";
                    if (node.m_Overloaded)
                    {
                        loadState = "OVERLOADED";
                    }
                    telemMsg = "[LoadTelem] " + nodeId;
                    telemMsg = telemMsg + " load=" + node.m_LoadRatio.ToString();
                    telemMsg = telemMsg + " prev=" + node.m_LastSyncedLoadRatio.ToString();
                    telemMsg = telemMsg + " cap=" + node.m_MaxOutput.ToString();
                    telemMsg = telemMsg + " state=" + loadState;
                    LFPG_Util.Info(telemMsg);
                }
                node.m_LastSyncedLoadRatio = node.m_LoadRatio;
            }
            LFPG_DeviceAPI.SetOverloaded(entObj, node.m_Overloaded);
            RememberNodeEntitySync(nodeId, node, entObj);
            return;
        }

        // v1.0: PASSTHROUGH nodes sync powered + overloaded for cable visuals.
        if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
        {
            // [DIAG PT-CHAIN] Punto 5b: PASSTHROUGH entity sync
            if (LFPG_DIAG_PT_CHAIN)
            {
                ptLog5b = "[PT-CHAIN] SyncToEntity: ";
                ptLog5b = ptLog5b + nodeId;
                ptLog5b = ptLog5b + " powered=" + node.m_Powered.ToString();
                ptLog5b = ptLog5b + " input=" + node.m_InputPower.ToString();
                ptLog5b = ptLog5b + " output=" + node.m_OutputPower.ToString();
                ptLog5b = ptLog5b + " entity=" + entObj.GetType();
                LFPG_Util.Info(ptLog5b);
            }
            LFPG_DeviceAPI.SetPowered(entObj, node.m_Powered);
            LFPG_DeviceAPI.SetOverloaded(entObj, node.m_Overloaded);
            RememberNodeEntitySync(nodeId, node, entObj);
            return;
        }

        LFPG_DeviceAPI.SetPowered(entObj, node.m_Powered);
		UpdateVanillaChargerPower(nodeId, node.m_Powered);
        RememberNodeEntitySync(nodeId, node, entObj);
        #endif
    }


	// Registered graph chargers only; no scan of unrelated electrical nodes.
	protected void TrackVanillaCharger(string nodeId, EntityAI charger)
	{
		#ifdef SERVER
		if (!charger || nodeId.IndexOf("vp:") != 0 || !charger.IsKindOf("BatteryCharger"))
			return;
		Managed previous;
		if (m_ChargerEntities.Find(nodeId, previous))
		{
			if (previous == charger)
				return;
			UntrackVanillaCharger(nodeId);
		}
		m_ChargerIds.Insert(nodeId);
		m_ChargerEntities.Set(nodeId, charger);
		m_ChargerLastChargeSec.Set(nodeId, g_Game.GetTime() * 0.001);
		m_ChargerCharging.Set(nodeId, false);
		#endif
	}

	// A closed interval belongs to the previous battery and powered state.
	protected float ChargerChargeAmount(float nowSec, float lastSec, bool wasCharging, bool sameBattery)
	{
		if (!wasCharging || !sameBattery || nowSec <= lastSec)
			return 0.0;
		return (nowSec - lastSec) * LFPG_CHARGER_ENERGY_PER_SEC;
	}

	override void UpdateVanillaChargerPower(string nodeId, bool powered)
	{
		#ifdef SERVER
		Managed chargerRaw;
		if (!m_ChargerEntities.Find(nodeId, chargerRaw))
			return;
		EntityAI charger = EntityAI.Cast(chargerRaw);
		float nowSec = g_Game.GetTime() * 0.001;
		float lastSec = nowSec;
		bool wasCharging = false;
		Managed lastBattery;
		m_ChargerLastChargeSec.Find(nodeId, lastSec);
		m_ChargerCharging.Find(nodeId, wasCharging);
		m_ChargerBatteries.Find(nodeId, lastBattery);
		EntityAI battery;
		ComponentEnergyManager chargerEm;
		if (charger)
		{
			battery = charger.FindAttachmentBySlotName("LargeBattery");
			chargerEm = charger.GetCompEM();
		}
		ComponentEnergyManager batteryEm;
		if (battery)
			batteryEm = battery.GetCompEM();
		bool sameBattery = false;
		if (battery && lastBattery == battery)
			sameBattery = true;
		float amount = ChargerChargeAmount(nowSec, lastSec, wasCharging, sameBattery);
		bool charging = false;
		if (powered && chargerEm && chargerEm.IsSwitchedOn() && batteryEm)
		{
			if (batteryEm.GetEnergy() < batteryEm.GetEnergyMax())
				charging = true;
		}
		// Publish the clock before AddEnergy can fire native/mod callbacks.
		m_ChargerLastChargeSec.Set(nodeId, nowSec);
		m_ChargerBatteries.Set(nodeId, battery);
		m_ChargerCharging.Set(nodeId, charging);
		if (amount > 0.0 && batteryEm)
		{
			batteryEm.AddEnergy(amount);
			ItemBase batteryItem = ItemBase.Cast(battery);
			if (batteryItem)
				batteryItem.SetQuantityNormalized(batteryEm.GetEnergy0To1());
			if (batteryEm.GetEnergy() >= batteryEm.GetEnergyMax())
				m_ChargerCharging.Set(nodeId, false);
		}
		#endif
	}

	protected void CloseVanillaChargerAttachment(string nodeId, bool detached)
	{
		#ifdef SERVER
		bool powered = false;
		LFPG_ElecNode node = GetNode(nodeId);
		if (node)
			powered = node.m_Powered;
		UpdateVanillaChargerPower(nodeId, powered);
		if (detached)
			m_ChargerBatteries.Remove(nodeId);
		#endif
	}

	override void NotifyVanillaChargerAttachment(EntityAI charger, bool detached)
	{
		#ifdef SERVER
		if (!charger)
			return;
		int count = m_ChargerIds.Count();
		for (int index = 0; index < count; index = index + 1)
		{
			string nodeId = m_ChargerIds[index];
			Managed chargerRaw;
			if (!m_ChargerEntities.Find(nodeId, chargerRaw))
				continue;
			if (chargerRaw != charger)
				continue;
			CloseVanillaChargerAttachment(nodeId, detached);
			return;
		}
		#endif
	}

	protected void UntrackVanillaCharger(string nodeId)
	{
		#ifdef SERVER
		UpdateVanillaChargerPower(nodeId, false);
		int index = m_ChargerIds.Find(nodeId);
		if (index >= 0)
		{
			m_ChargerIds.RemoveOrdered(index);
			if (index < m_ChargerCursor)
				m_ChargerCursor = m_ChargerCursor - 1;
		}
		if (m_ChargerCursor >= m_ChargerIds.Count())
			m_ChargerCursor = 0;
		m_ChargerEntities.Remove(nodeId);
		m_ChargerBatteries.Remove(nodeId);
		m_ChargerCharging.Remove(nodeId);
		m_ChargerLastChargeSec.Remove(nodeId);
		#endif
	}

	protected void ClearVanillaChargers()
	{
		#ifdef SERVER
		for (int index = 0; index < m_ChargerIds.Count(); index = index + 1)
			UpdateVanillaChargerPower(m_ChargerIds[index], false);
		m_ChargerIds.Clear();
		m_ChargerEntities.Clear();
		m_ChargerBatteries.Clear();
		m_ChargerCharging.Clear();
		m_ChargerLastChargeSec.Clear();
		m_ChargerCursor = 0;
		#endif
	}

	override void TickVanillaChargers()
	{
		#ifdef SERVER
		int visits = m_ChargerIds.Count();
		if (visits > LFPG_VALIDATE_BATCH_SIZE)
			visits = LFPG_VALIDATE_BATCH_SIZE;
		for (int checked = 0; checked < visits && m_ChargerIds.Count() > 0; checked = checked + 1)
		{
			if (m_ChargerCursor >= m_ChargerIds.Count())
				m_ChargerCursor = 0;
			string nodeId = m_ChargerIds[m_ChargerCursor];
			m_ChargerCursor = m_ChargerCursor + 1;
			LFPG_ElecNode node = GetNode(nodeId);
			if (!node)
			{
				UntrackVanillaCharger(nodeId);
				continue;
			}
			UpdateVanillaChargerPower(nodeId, node.m_Powered);
		}
		#endif
	}

    // ===========================
    // v0.7.32 (Bloque C): Consumer Zombie Validation
    // ===========================

    // Periodic sweep to detect consumers claiming m_Powered=true without
    // sufficient incoming power. This catches edge cases where the graph
    // changes without propagating to a downstream consumer (timing gaps,
    // entity deletion races, or hypothetical propagation bugs).
    //
    // Design:
    //   - Runs when queue is empty (either post-drain or idle).
    //   - Throttled by LFPG_CONSUMER_VALIDATE_TICK_INTERVAL ticks.
    //     Uses m_ValidateTickCount (increments on every ProcessDirtyQueue call,
    //     including early-returns) so validation fires even during idle periods.
    //   - Budgeted: checks LFPG_VALIDATE_BATCH_SIZE (32) nodes per call.
    //   - Round-robin via m_ValidateNodeIdx — full sweep of N nodes takes
    //     ceil(N/32) invocations × interval each = predictable spread.
    //   - When a zombie is found: sets m_Powered=false, syncs to entity,
    //     and logs for telemetry. Does NOT re-enqueue (avoids cascading).
    //
    // Power source: reads inEdge.m_AllocatedPower directly (NOT via
    //   GetEdgeAllocatedPower). Intentional: the helper's equal-split
    //   fallback can mask brownout edges (m_AllocatedPower=0 but fallback
    //   returns non-zero). Direct read gives ground truth in steady-state.
    //
    // Cost: O(batch * avg_incoming_edges). At 32 nodes/tick with avg 2
    //       incoming edges = ~64 edge checks per tick. Negligible.
    //
    // Returns number of zombies fixed in this batch.
    protected int ValidateConsumerStates(int edgeBudget)
    {
        #ifdef SERVER
        int nodeTotal = m_NodeList.Count();
        if (nodeTotal <= 0)
            return 0;

        // Tick interval gate (advances even when queue is idle)
        int tickDelta = m_ValidateTickCount - m_LastValidateTick;
        if (tickDelta < LFPG_CONSUMER_VALIDATE_TICK_INTERVAL)
            return 0;

        // Clamp round-robin index if graph shrank
        if (m_ValidateNodeIdx >= nodeTotal)
            m_ValidateNodeIdx = 0;

        int batchSize = LFPG_VALIDATE_BATCH_SIZE;
        if (batchSize > nodeTotal)
            batchSize = nodeTotal;

        int checked = 0;
        int fixed = 0;

        while (checked < batchSize)
        {
            // Preserve the round-robin cursor and stop between nodes. As with
            // AllocateOutput, one node may finish after crossing the budget.
            if (m_EdgesVisitedThisEpoch >= edgeBudget)
                break;

            // Bounds check before access
            if (m_ValidateNodeIdx >= nodeTotal)
                m_ValidateNodeIdx = 0;

            ref LFPG_ElecNode node = m_NodeList[m_ValidateNodeIdx];

            m_ValidateNodeIdx = m_ValidateNodeIdx + 1;
            checked = checked + 1;

            if (!node)
                continue;
            string nodeId = node.m_DeviceId;

            // Only validate non-source nodes (CONSUMER, CAMERA, PASSTHROUGH)
            // B5 fix: Previously excluded PASSTHROUGH — a zombie passthrough
            // (m_Powered=true without sufficient input) was never autocorrected.
            if (node.m_DeviceType == LFPG_DeviceType.SOURCE || node.m_DeviceType == LFPG_DeviceType.UNKNOWN)
                continue;

            // Skip nodes currently in the dirty queue — they have pending updates
            if (node.m_InQueue || node.m_Dirty)
                continue;

            // Sum actual incoming power from enabled edges.
            // Reads m_AllocatedPower directly — see method doc above for rationale.
            float incomingPower = 0.0;
            bool hasAnyIncoming = false;

            ref array<ref LFPG_ElecEdge> inEdges;
            if (m_Incoming.Find(nodeId, inEdges) && inEdges)
            {
                int ii;
                for (ii = 0; ii < inEdges.Count(); ii = ii + 1)
                {
                    m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                    ref LFPG_ElecEdge inEdge = inEdges[ii];
                    if (!inEdge)
                        continue;

                    if ((inEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                        continue;

                    hasAnyIncoming = true;
                    float edgePower = inEdge.m_AllocatedPower;
                    if (edgePower < 0.0)
                    {
                        edgePower = 0.0;
                    }
                    incomingPower = incomingPower + edgePower;
                }
            }

            // v0.7.32: Final NaN/negative guard on accumulated sum.
            // Matches ProcessDirtyQueue pattern (v0.7.27 Audit 5).
            if (incomingPower < 0.0)
            {
                incomingPower = 0.0;
            }

			// PASSTHROUGH uses the same effective input as ProcessDirtyQueue.
			// Stored generation can power a battery without any incoming edge.
			float effectivePower = incomingPower;
			bool canEvaluatePower = hasAnyIncoming;
			if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
			{
				effectivePower = effectivePower + node.m_VirtualGeneration;
				canEvaluatePower = effectivePower > LFPG_PROPAGATION_EPSILON;
			}

            // Determine if this consumer should actually be powered
            bool shouldBePowered = false;

			if (canEvaluatePower)
            {
                if (node.m_Consumption > LFPG_PROPAGATION_EPSILON)
                {
                    // Declared consumption: needs enough power to meet demand
					if (effectivePower + LFPG_PROPAGATION_EPSILON >= node.m_Consumption)
                    {
                        shouldBePowered = true;
                    }
                }
                else
                {
                    // Legacy consumer (consumption=0): any power suffices
					if (effectivePower > LFPG_PROPAGATION_EPSILON)
                    {
                        shouldBePowered = true;
                    }
                }
            }

            // v5.0 debug: trace BatteryCharger node state on each visit
            if (nodeId.IndexOf("BatteryCharger") >= 0)
            {
                if (LFPG_LOG_LEVEL >= 2)
                {
                    string dbgMsg = "[Charger] Validate " + nodeId;
                    dbgMsg = dbgMsg + " powered=" + node.m_Powered.ToString();
                    dbgMsg = dbgMsg + " shouldBe=" + shouldBePowered.ToString();
                    dbgMsg = dbgMsg + " inPower=" + incomingPower.ToString();
                    dbgMsg = dbgMsg + " consumption=" + node.m_Consumption.ToString();
                    dbgMsg = dbgMsg + " hasIncoming=" + hasAnyIncoming.ToString();
                    LFPG_Util.Info(dbgMsg);
                }
            }

            // v0.7.38 (RC-09 safety net): Bidirectional zombie detection.
            // Original: only caught powered=true when shouldBePowered=false (zombie).
            // Added: also catch powered=false when shouldBePowered=true (dark consumer).
            // Dark consumers arise from race conditions like B1 (topology change
            // with stale per-edge allocations during same-epoch processing).
            if (node.m_Powered && !shouldBePowered)
            {
                // Classic zombie: powered but shouldn't be
                node.m_Powered = false;
                node.m_InputPower = incomingPower;

                SyncNodeToEntity(nodeId, node);

                fixed = fixed + 1;
                m_ValidateFixCount = m_ValidateFixCount + 1;

                string zombMsg = "[ElecGraph] Zombie node fixed: " + nodeId;
                zombMsg = zombMsg + " type=" + node.m_DeviceType.ToString();
                zombMsg = zombMsg + " inPower=" + incomingPower.ToString();
                zombMsg = zombMsg + " consumption=" + node.m_Consumption.ToString();
                zombMsg = zombMsg + " totalFixes=" + m_ValidateFixCount.ToString();
                LFPG_Util.Warn(zombMsg);
            }
            else if (!node.m_Powered && shouldBePowered)
            {
                // Inverse zombie (dark consumer): should be powered but isn't.
                // Caused by topology race conditions (B1) or stale allocation reads.
                node.m_Powered = true;
                node.m_InputPower = incomingPower;

                SyncNodeToEntity(nodeId, node);

                fixed = fixed + 1;
                m_ValidateFixCount = m_ValidateFixCount + 1;

                string darkMsg = "[ElecGraph] Dark node fixed: " + nodeId;
                darkMsg = darkMsg + " type=" + node.m_DeviceType.ToString();
                darkMsg = darkMsg + " inPower=" + incomingPower.ToString();
                darkMsg = darkMsg + " consumption=" + node.m_Consumption.ToString();
                darkMsg = darkMsg + " totalFixes=" + m_ValidateFixCount.ToString();
                LFPG_Util.Warn(darkMsg);
            }
            else if (node.m_Powered && shouldBePowered)
            {
                // v4.7: Vanilla consumer energy maintenance.
                // Vanilla CompEM drains energy over time. If not refilled,
                // CanWork() fails and the device stops working even though
                // the LFPG graph still considers it powered.
                // Only applies to vanilla devices (ID starts with "vp:").
                if (nodeId.IndexOf("vp:") == 0)
                {
                    EntityAI vanEnt = LFPG_DeviceRegistry.Get().FindById(nodeId);
                    if (!vanEnt)
                    {
                        vanEnt = LFPG_DeviceAPI.ResolveVanillaDevice(nodeId);
                    }
                    if (vanEnt)
                    {
                        ComponentEnergyManager vanEm = vanEnt.GetCompEM();
                        if (vanEm)
                        {
                            // v4.9 (BugFix): Top up energy regardless of IsSwitchedOn.
                            // Matches SetPowered v4.9 — energy injection is required
                            // for CanSwitchOn() to return true. Without this, vanilla
                            // CompEM drain depletes the pool and the "Turn On" action
                            // disappears even though LFPG considers it powered.
                            // Residual energy is harmless while IsSwitchedOn=false:
                            // the work cycle is stopped, and we never drain via
                            // SetEnergy(0) (which would cause BatteryCharger to pull
                            // from car battery).
                            float vanEnergy = vanEm.GetEnergy();
                            if (vanEnergy < LFPG_VANILLA_ENERGY_POOL * 0.5)
                            {
                                vanEm.SetEnergy(LFPG_VANILLA_ENERGY_POOL);
                            }
                        }
                    }
                }
            }
        }

        // Wrap index for next invocation
        if (m_ValidateNodeIdx >= nodeTotal)
            m_ValidateNodeIdx = 0;

        // Update the interval only when this invocation actually examined a
        // node; an exhausted propagation budget must not starve validation.
        if (checked > 0)
            m_LastValidateTick = m_ValidateTickCount;

        if (fixed > 0)
        {
            string valMsg = "[ElecGraph] ValidateConsumers: ";
            valMsg = valMsg + fixed.ToString() + " zombies fixed this batch, tick=" + m_ValidateTickCount.ToString();
            LFPG_Util.Info(valMsg);
        }

        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", nodeTotal, checked);

        return fixed;
        #else
        return 0;
        #endif
    }

    // ===========================
    // Sprint 4.2+4.3: Warmup helpers
    // ===========================

    override void PopulateAllNodeElecStates()
    {
        #ifdef SERVER
        int ni;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.CountMapSweep("m_Nodes", m_Nodes.Count(), m_NodeList.Count());
        for (ni = 0; ni < m_NodeList.Count(); ni = ni + 1)
        {
            ref LFPG_ElecNode node = m_NodeList[ni];
            if (!node)
                continue;
            string nid = node.m_DeviceId;

            EntityAI obj = LFPG_DeviceRegistry.Get().FindById(nid);
            if (!obj)
            {
                obj = LFPG_DeviceAPI.ResolveVanillaDevice(nid);
            }
            if (!obj)
                continue;

			TrackVanillaCharger(nid, obj);
            if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
            {
                node.m_MaxOutput = LFPG_DeviceAPI.GetCapacity(obj);
                node.m_Powered = ReadLiveSourceOn(obj);
            }
            else if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                // v0.7.33 (Fix #22): Read max throughput capacity from device.
                // Previously hardcoded to 0.0 (infinite passthrough).
                // Now uses LFPG_GetCapacity if available, else default constant.
                node.m_MaxOutput = LFPG_DeviceAPI.GetCapacity(obj);
                if (node.m_MaxOutput < LFPG_PROPAGATION_EPSILON)
                {
                    node.m_MaxOutput = LFPG_DEFAULT_PASSTHROUGH_CAPACITY;
                }
                // v0.7.47: PASSTHROUGH self-consumption (CeilingLight pattern).
                // Splitter returns 0.0 explicitly → no regression.
                node.m_Consumption = LFPG_DeviceAPI.GetConsumption(obj);
                // P1: Cache gate capability for bulk warmup path.
                node.m_IsGated = LFPG_DeviceAPI.IsGateCapable(obj);
                node.m_IsLogicGate = false;
                if (node.m_IsGated)
                {
                    LFPG_LogicGateBase lgCached = LFPG_LogicGateBase.Cast(obj);
                    if (lgCached)
                    {
                        node.m_IsLogicGate = true;
                    }
                }
                // v2.0: Battery fields (m_VirtualGeneration, m_SoftDemand) are
                // set by NetworkManager battery timer on first tick (~5s).
                // Warmup gap is acceptable (same pattern as solar panels).
                // Sprint 2 timer calls RefreshBatteryNodeState() which reads
                // stored energy from entity and computes virtualGen + softDemand.
                // For non-battery PASSTHROUGH, fields remain 0.0 (default).
            }
            else if (node.m_DeviceType == LFPG_DeviceType.CONSUMER || node.m_DeviceType == LFPG_DeviceType.CAMERA)
            {
                node.m_Consumption = LFPG_DeviceAPI.GetConsumption(obj);
            }
        }

        string infoPopulate = "[ElecGraph] PopulateAllNodeElecStates: " + m_Nodes.Count().ToString() + " nodes";
        LFPG_Util.Info(infoPopulate);
        #endif
    }

    override void RefreshSourceState(string nodeId)
    {
        #ifdef SERVER
        LFPG_ElecNode node = GetNode(nodeId);
        if (!node)
            return;

        if (node.m_DeviceType != LFPG_DeviceType.SOURCE && node.m_DeviceType != LFPG_DeviceType.CONSUMER && node.m_DeviceType != LFPG_DeviceType.CAMERA && node.m_DeviceType != LFPG_DeviceType.PASSTHROUGH)
            return;

        EntityAI obj = LFPG_DeviceRegistry.Get().FindById(nodeId);
        if (!obj)
        {
            obj = LFPG_DeviceAPI.ResolveVanillaDevice(nodeId);
        }
        if (!obj)
            return;

        if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
        {
            node.m_Powered = ReadLiveSourceOn(obj);
            node.m_MaxOutput = LFPG_DeviceAPI.GetCapacity(obj);
            MarkNodeDirty(nodeId, LFPG_DIRTY_INTERNAL);
            return;
        }

		if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
		{
			// Attachment changes must refresh cached throughput before propagation.
			// Preserve the same zero-capacity fallback as EnsureNode/Populate.
			float capacity = LFPG_DeviceAPI.GetCapacity(obj);
			if (capacity < LFPG_PROPAGATION_EPSILON)
				capacity = LFPG_DEFAULT_PASSTHROUGH_CAPACITY;
			float consumption = LFPG_DeviceAPI.GetConsumption(obj);
			float capacityDelta = capacity - node.m_MaxOutput;
			if (capacityDelta < 0.0)
				capacityDelta = -capacityDelta;
			float consumptionDelta = consumption - node.m_Consumption;
			if (consumptionDelta < 0.0)
				consumptionDelta = -consumptionDelta;
			node.m_MaxOutput = capacity;
			node.m_Consumption = consumption;
			MarkNodeDirty(nodeId, LFPG_DIRTY_INTERNAL);
			if (capacityDelta > LFPG_PROPAGATION_EPSILON || consumptionDelta > LFPG_PROPAGATION_EPSILON)
				MarkUpstreamNodesDirty(nodeId);
			return;
		}

        node.m_Consumption = LFPG_DeviceAPI.GetConsumption(obj);
        MarkNodeDirty(nodeId, LFPG_DIRTY_INTERNAL);
        MarkUpstreamNodesDirty(nodeId);
        #endif
    }

    // ===========================
    // Sprint 4.2+4.3: Internal helpers
    // ===========================

    protected void MarkUpstreamNodesDirty(string nodeId)
    {
        #ifdef SERVER
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.Begin("R02");
        array<string> upstreamQueue = new array<string>;
        map<string, bool> upstreamVisited = new map<string, bool>;
        if (LFPG_PERF_PROBE)
            LFPG_PerfProbe.AddAlloc(2);
        int queueHead = 0;
        string currentId;
        array<ref LFPG_ElecEdge> incomingEdges;
        int edgeIndex;
        LFPG_ElecEdge incomingEdge;
        string upstreamId;
        bool alreadyVisited;
        LFPG_ElecNode upstreamNode;

        upstreamQueue.Insert(nodeId);
        upstreamVisited.Set(nodeId, true);

        while (queueHead < upstreamQueue.Count())
        {
            currentId = upstreamQueue[queueHead];
            queueHead = queueHead + 1;
            incomingEdges = GetIncoming(currentId);
            if (!incomingEdges)
                continue;

            for (edgeIndex = 0; edgeIndex < incomingEdges.Count(); edgeIndex = edgeIndex + 1)
            {
                incomingEdge = incomingEdges[edgeIndex];
                if (!incomingEdge || incomingEdge.m_SourceNodeId == "")
                    continue;

                upstreamId = incomingEdge.m_SourceNodeId;
                alreadyVisited = false;
                upstreamVisited.Find(upstreamId, alreadyVisited);
                if (alreadyVisited)
                    continue;

                upstreamVisited.Set(upstreamId, true);
                upstreamNode = GetNode(upstreamId);
                if (!upstreamNode)
                    continue;

                MarkNodeDirty(upstreamId, LFPG_DIRTY_INPUT);
                if (LFPG_PERF_PROBE)
                    LFPG_PerfProbe.AddRequeue(1);
                if (upstreamNode.m_DeviceType != LFPG_DeviceType.SOURCE)
                    upstreamQueue.Insert(upstreamId);
                if (LFPG_PERF_PROBE)
                    LFPG_PerfProbe.AddVisit(1, 1);
            }
        }
        if (LFPG_PERF_PROBE)
        {
            LFPG_PerfProbe.Phase("walk");
            LFPG_PerfProbe.End();
        }
        #endif
    }

    protected void ClearPropagationMemos()
    {
        if (m_PoweredIncomingMemo)
            m_PoweredIncomingMemo.Clear();
        if (m_HasEnabledDownstreamMemo)
            m_HasEnabledDownstreamMemo.Clear();
    }

    protected int CountEnabledOutgoing(string nodeId)
    {
        ref array<ref LFPG_ElecEdge> outEdges;
        if (!m_Outgoing.Find(nodeId, outEdges) || !outEdges)
            return 0;

        int count = 0;
        int oi;
        for (oi = 0; oi < outEdges.Count(); oi = oi + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            ref LFPG_ElecEdge edge = outEdges[oi];
            if (edge && (edge.m_Flags & LFPG_EDGE_ENABLED) != 0)
            {
                count = count + 1;
            }
        }
        return count;
    }

    // S2: epoch memo of "has at least one enabled outgoing". Same walk as the
    // cold-start ptHasDown loop; miss recomputes and charges edge budget.
    protected bool HasEnabledDownstream(string nodeId)
    {
        bool cachedHasDown;
        if (m_HasEnabledDownstreamMemo)
        {
            if (m_HasEnabledDownstreamMemo.Contains(nodeId))
            {
                cachedHasDown = m_HasEnabledDownstreamMemo.Get(nodeId);
                return cachedHasDown;
            }
        }

        bool hasDown = false;
        ref array<ref LFPG_ElecEdge> ptOutEdges;
        if (m_Outgoing.Find(nodeId, ptOutEdges) && ptOutEdges)
        {
            int pti;
            for (pti = 0; pti < ptOutEdges.Count(); pti = pti + 1)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                if (!hasDown)
                {
                    LFPG_ElecEdge ptEdge = ptOutEdges[pti];
                    if (ptEdge && (ptEdge.m_Flags & LFPG_EDGE_ENABLED) != 0)
                    {
                        hasDown = true;
                        break;
                    }
                }
            }
        }

        if (m_HasEnabledDownstreamMemo)
            m_HasEnabledDownstreamMemo.Set(nodeId, hasDown);
        return hasDown;
    }

    // v0.8.3: Count powered incoming edges for multi-source demand sharing.
    // Used in AllocateOutput to proportionally divide
    // PASSTHROUGH demand among active suppliers for LoadRatio calculation.
    // Returns 0 if node has no incoming edges or none are powered.
    // Cost: O(K) where K = incoming edge count (typically 1-2 for Combiner).
    protected int CountPoweredIncoming(string nodeId)
    {
        int memoCount;
        if (m_PoweredIncomingMemo)
        {
            if (m_PoweredIncomingMemo.Find(nodeId, memoCount))
                return memoCount;
        }

        ref array<ref LFPG_ElecEdge> inEdges;
        if (!m_Incoming.Find(nodeId, inEdges) || !inEdges)
        {
            if (m_PoweredIncomingMemo)
                m_PoweredIncomingMemo.Set(nodeId, 0);
            return 0;
        }

        int count = 0;
        int cpi;
        for (cpi = 0; cpi < inEdges.Count(); cpi = cpi + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            ref LFPG_ElecEdge cpEdge = inEdges[cpi];
            if (!cpEdge)
                continue;
            if ((cpEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;

            ref LFPG_ElecNode cpSrcNode;
            if (m_Nodes.Find(cpEdge.m_SourceNodeId, cpSrcNode) && cpSrcNode)
            {
				// PASSTHROUGH output is demand, not supply. Count available power
				// after self-consumption so zero allocations can recover from overload.
				float supplierPower = cpSrcNode.m_OutputPower;
				if (cpSrcNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
				{
					supplierPower = cpSrcNode.m_InputPower + cpSrcNode.m_VirtualGeneration;
					if (cpSrcNode.m_Consumption > LFPG_PROPAGATION_EPSILON)
					{
						supplierPower = supplierPower - cpSrcNode.m_Consumption;
					}
					if (cpSrcNode.m_GateClosed)
					{
						supplierPower = 0.0;
					}
				}
				if (supplierPower > LFPG_PROPAGATION_EPSILON)
                {
                    count = count + 1;
                }
            }
        }

        if (m_PoweredIncomingMemo)
            m_PoweredIncomingMemo.Set(nodeId, count);
        return count;
    }

    // G-01: written offer vs never-written sentinel. A published 0 is real.
    protected float OfferCapFromWritten(float offeredResidual, float fallbackMax)
    {
        if (offeredResidual < 0.0)
        {
            return fallbackMax;
        }
        return offeredResidual;
    }

    protected bool ShouldNotifyOfferDirty(float delta, bool neverWritten)
    {
        if (neverWritten)
        {
            return true;
        }
        if (delta > LFPG_PROPAGATION_EPSILON)
        {
            return true;
        }
        return false;
    }

    protected float ComputeOfferTowardEdge(float baseP, float totalHard, float ownHard)
    {
        float otherHard = totalHard - ownHard;
        float offer = baseP - otherHard;
        if (offer < 0.0)
        {
            offer = 0.0;
        }
        return offer;
    }

    protected bool IncludeInMergerVector(bool fromSelfNode, float supplierPower)
    {
        if (fromSelfNode)
        {
            return true;
        }
        if (supplierPower > LFPG_PROPAGATION_EPSILON)
        {
            return true;
        }
        return false;
    }

    protected bool ComputeSignalOut(bool isSource, float newOutput, bool signalIn, float virt, float cons, bool powered, bool gateClosed)
    {
        if (isSource)
        {
            if (newOutput > LFPG_PROPAGATION_EPSILON)
            {
                return true;
            }
            return false;
        }
        if (gateClosed)
        {
            return false;
        }
        bool liveIn = false;
        if (signalIn)
        {
            liveIn = true;
        }
        if (virt > LFPG_PROPAGATION_EPSILON)
        {
            liveIn = true;
        }
        if (!liveIn)
        {
            return false;
        }
        if (cons > LFPG_PROPAGATION_EPSILON)
        {
            if (powered)
            {
                return true;
            }
            return false;
        }
        return true;
    }

    protected float PassthroughSupplyAt(float inputPower, float virt, float cons, bool gateClosed)
    {
        if (gateClosed)
        {
            return 0.0;
        }
        float supplierPower = inputPower + virt;
        if (cons > LFPG_PROPAGATION_EPSILON)
        {
            supplierPower = supplierPower - cons;
        }
        return supplierPower;
    }

    protected bool SupplierVisibilityFlipped(float prevSupplier, float curSupplier)
    {
        bool prevOn = false;
        if (prevSupplier > LFPG_PROPAGATION_EPSILON)
        {
            prevOn = true;
        }
        bool curOn = false;
        if (curSupplier > LFPG_PROPAGATION_EPSILON)
        {
            curOn = true;
        }
        if (prevOn != curOn)
        {
            return true;
        }
        return false;
    }

    protected float SupplierPowerForMerger(LFPG_ElecNode cpSrc)
    {
        if (!cpSrc)
        {
            return 0.0;
        }
        float supplierPower = cpSrc.m_OutputPower;
        if (cpSrc.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
        {
            supplierPower = PassthroughSupplyAt(cpSrc.m_InputPower, cpSrc.m_VirtualGeneration, cpSrc.m_Consumption, cpSrc.m_GateClosed);
        }
        return supplierPower;
    }

    protected float ComputeOfferBaseSource(float availableOutput)
    {
        return availableOutput;
    }

    protected float ComputeOfferBasePassthrough(float maxOutput, float incomingOfferSum, float virt, float cons, bool gateClosed)
    {
        if (gateClosed)
        {
            return 0.0;
        }
        float raw = incomingOfferSum + virt - cons;
        if (raw < 0.0)
        {
            raw = 0.0;
        }
        if (maxOutput > LFPG_PROPAGATION_EPSILON)
        {
            if (raw > maxOutput)
            {
                raw = maxOutput;
            }
        }
        return raw;
    }

    protected float WaterFillShareAsk(float demand, int k, float cap)
    {
        if (k <= 0)
        {
            return 0.0;
        }
        if (cap < 0.0)
        {
            cap = 0.0;
        }
        float kf = k;
        float share = demand / kf;
        float a = share;
        if (a > cap)
        {
            a = cap;
        }
        if (a < 0.0)
        {
            a = 0.0;
        }
        return a;
    }

    protected float WaterFillLeftoverAdd(float leftover, float cap, float already)
    {
        if (leftover <= LFPG_PROPAGATION_EPSILON)
        {
            return 0.0;
        }
        float room = cap - already;
        if (room <= LFPG_PROPAGATION_EPSILON)
        {
            return 0.0;
        }
        float add = leftover;
        if (add > room)
        {
            add = room;
        }
        if (add < 0.0)
        {
            add = 0.0;
        }
        return add;
    }

    protected float EdgeHardPortion(float demand, float softRatio)
    {
        float hard = demand * (1.0 - softRatio);
        if (hard < 0.0)
        {
            hard = 0.0;
        }
        return hard;
    }

    protected bool MergerSortLess(string idA, string portA, string idB, string portB)
    {
        if (idA != idB)
        {
            int ia = 0;
            int la = idA.Length();
            int lb = idB.Length();
            int n = la;
            if (lb < n)
            {
                n = lb;
            }
            for (ia = 0; ia < n; ia = ia + 1)
            {
                string ca = idA.Substring(ia, 1);
                string cb = idB.Substring(ia, 1);
                int codeA = ca.ToAscii();
                int codeB = cb.ToAscii();
                if (codeA != codeB)
                {
                    return codeA < codeB;
                }
            }
            return la < lb;
        }
        int pa = 0;
        int lpa = portA.Length();
        int lpb = portB.Length();
        int np = lpa;
        if (lpb < np)
        {
            np = lpb;
        }
        for (pa = 0; pa < np; pa = pa + 1)
        {
            string cpa = portA.Substring(pa, 1);
            string cpb = portB.Substring(pa, 1);
            int codePa = cpa.ToAscii();
            int codePb = cpb.ToAscii();
            if (codePa != codePb)
            {
                return codePa < codePb;
            }
        }
        return lpa < lpb;
    }

    protected float IncomingOfferSumForBase(string nodeId)
    {
        array<ref LFPG_ElecEdge> inEdges;
        if (!m_Incoming.Find(nodeId, inEdges) || !inEdges)
            return 0.0;
        float sum = 0.0;
        int ii;
        for (ii = 0; ii < inEdges.Count(); ii = ii + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge inE = inEdges[ii];
            if (!inE)
                continue;
            if ((inE.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            LFPG_ElecNode inSrc;
            float fallback = 0.0;
            if (m_Nodes.Find(inE.m_SourceNodeId, inSrc) && inSrc)
            {
                fallback = inSrc.m_MaxOutput;
            }
            sum = sum + OfferCapFromWritten(inE.m_OfferedResidual, fallback);
        }
        return sum;
    }

    protected float ProviderOfferBase(string nodeId, float availableOutput)
    {
        LFPG_ElecNode node;
        if (!m_Nodes.Find(nodeId, node) || !node)
            return 0.0;
        if (node.m_DeviceType == LFPG_DeviceType.SOURCE)
        {
            return ComputeOfferBaseSource(availableOutput);
        }
        if (node.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
        {
            return ComputeOfferBasePassthrough(node.m_MaxOutput, IncomingOfferSumForBase(nodeId), node.m_VirtualGeneration, node.m_Consumption, node.m_GateClosed);
        }
        return 0.0;
    }

    protected void NotifyOfferChanged(string providerId, LFPG_ElecEdge edge)
    {
        if (!edge)
            return;
        string targetId = edge.m_TargetNodeId;
        array<ref LFPG_ElecEdge> inEdges;
        if (m_Incoming.Find(targetId, inEdges) && inEdges)
        {
            int ni;
            for (ni = 0; ni < inEdges.Count(); ni = ni + 1)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                LFPG_ElecEdge sib = inEdges[ni];
                if (!sib)
                    continue;
                if ((sib.m_Flags & LFPG_EDGE_ENABLED) == 0)
                    continue;
                if (sib.m_SourceNodeId == providerId)
                    continue;
                MarkNodeDirty(sib.m_SourceNodeId, LFPG_DIRTY_INPUT);
            }
        }
        LFPG_ElecNode tgtNode;
        if (!m_Nodes.Find(targetId, tgtNode) || !tgtNode)
            return;
        if (tgtNode.m_DeviceType != LFPG_DeviceType.PASSTHROUGH)
            return;
        array<ref LFPG_ElecEdge> tgtOut;
        if (!m_Outgoing.Find(targetId, tgtOut) || !tgtOut)
            return;
        int ti;
        for (ti = 0; ti < tgtOut.Count(); ti = ti + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge te = tgtOut[ti];
            if (!te)
                continue;
            if ((te.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            if (CountPoweredIncoming(te.m_TargetNodeId) > 1)
            {
                MarkNodeDirty(targetId, LFPG_DIRTY_INPUT);
                return;
            }
        }
    }

    protected void PublishEdgeOffers(string nodeId, float availableOutput)
    {
        array<ref LFPG_ElecEdge> outEdges;
        if (!m_Outgoing.Find(nodeId, outEdges) || !outEdges)
            return;
        int edgeCount = outEdges.Count();
        float baseP = ProviderOfferBase(nodeId, availableOutput);
        bool visFlip = false;
        LFPG_ElecNode pubNode;
        if (m_Nodes.Find(nodeId, pubNode) && pubNode)
        {
            if (pubNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                float prevS = PassthroughSupplyAt(pubNode.m_PrevInputPower, pubNode.m_VirtualGeneration, pubNode.m_Consumption, pubNode.m_GateClosed);
                float curS = PassthroughSupplyAt(pubNode.m_InputPower, pubNode.m_VirtualGeneration, pubNode.m_Consumption, pubNode.m_GateClosed);
                visFlip = SupplierVisibilityFlipped(prevS, curS);
            }
        }
        float totalHard = 0.0;
        int hi;
        for (hi = 0; hi < edgeCount; hi = hi + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge hardE = outEdges[hi];
            if (!hardE)
                continue;
            if ((hardE.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            float ratio = 0.0;
            LFPG_ElecNode ht;
            if (m_Nodes.Find(hardE.m_TargetNodeId, ht) && ht)
            {
                ratio = ht.m_SoftDemandRatio;
            }
            totalHard = totalHard + EdgeHardPortion(hardE.m_Demand, ratio);
        }
        int ei;
        for (ei = 0; ei < edgeCount; ei = ei + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge edge = outEdges[ei];
            if (!edge)
                continue;
            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            float ownRatio = 0.0;
            LFPG_ElecNode ot;
            if (m_Nodes.Find(edge.m_TargetNodeId, ot) && ot)
            {
                ownRatio = ot.m_SoftDemandRatio;
            }
            float ownHard = EdgeHardPortion(edge.m_Demand, ownRatio);
            float newOffer = ComputeOfferTowardEdge(baseP, totalHard, ownHard);
            float prevOffer = edge.m_OfferedResidual;
            float delta = newOffer - prevOffer;
            if (delta < 0.0)
            {
                delta = -delta;
            }
            bool neverWritten = prevOffer < 0.0;
            edge.m_OfferedResidual = newOffer;
            if (ShouldNotifyOfferDirty(delta, neverWritten) || visFlip)
            {
                NotifyOfferChanged(nodeId, edge);
            }
        }
    }

    protected int MergerVectorCount(string providerId, LFPG_ElecEdge mEdge)
    {
        if (!mEdge)
            return 0;
        array<ref LFPG_ElecEdge> inEdges;
        if (!m_Incoming.Find(mEdge.m_TargetNodeId, inEdges) || !inEdges)
            return 0;
        int count = 0;
        int cpi;
        for (cpi = 0; cpi < inEdges.Count(); cpi = cpi + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge cpEdge = inEdges[cpi];
            if (!cpEdge)
                continue;
            if ((cpEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            LFPG_ElecNode cpSrc;
            if (!m_Nodes.Find(cpEdge.m_SourceNodeId, cpSrc) || !cpSrc)
                continue;
            float supplierPower = SupplierPowerForMerger(cpSrc);
            bool fromSelf = false;
            if (cpEdge.m_SourceNodeId == providerId)
            {
                fromSelf = true;
            }
            if (IncludeInMergerVector(fromSelf, supplierPower))
            {
                count = count + 1;
            }
        }
        return count;
    }

    protected bool ApplyMergerWaterFill(string nodeId, float availableOutput)
    {
        array<ref LFPG_ElecEdge> outEdges;
        if (!m_Outgoing.Find(nodeId, outEdges) || !outEdges)
            return false;
        int edgeCount = outEdges.Count();
        array<int> mergerIdx = new array<int>;
        int ei;
        for (ei = 0; ei < edgeCount; ei = ei + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            LFPG_ElecEdge edge = outEdges[ei];
            if (!edge)
                continue;
            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            LFPG_ElecNode tgt;
            if (!m_Nodes.Find(edge.m_TargetNodeId, tgt) || !tgt)
                continue;
            if (tgt.m_DeviceType != LFPG_DeviceType.PASSTHROUGH)
                continue;
            if (MergerVectorCount(nodeId, edge) > 1)
            {
                mergerIdx.Insert(ei);
            }
        }
        int mCount = mergerIdx.Count();
        if (mCount <= 0)
            return false;

        int a;
        int b;
        for (a = 0; a < mCount; a = a + 1)
        {
            for (b = a + 1; b < mCount; b = b + 1)
            {
                LFPG_ElecEdge ea = outEdges[mergerIdx[a]];
                LFPG_ElecEdge eb = outEdges[mergerIdx[b]];
                if (!ea || !eb)
                    continue;
                if (MergerSortLess(eb.m_TargetNodeId, eb.m_TargetPort, ea.m_TargetNodeId, ea.m_TargetPort))
                {
                    int tmp = mergerIdx[a];
                    mergerIdx[a] = mergerIdx[b];
                    mergerIdx[b] = tmp;
                }
            }
        }

        float baseP = ProviderOfferBase(nodeId, availableOutput);
        float remaining = baseP;
        int hi;
        for (hi = 0; hi < edgeCount; hi = hi + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            bool isMerger = false;
            int mj;
            for (mj = 0; mj < mCount; mj = mj + 1)
            {
                if (mergerIdx[mj] == hi)
                {
                    isMerger = true;
                }
            }
            if (isMerger)
                continue;
            LFPG_ElecEdge hardE = outEdges[hi];
            if (!hardE)
                continue;
            if ((hardE.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;
            float ratio = 0.0;
            LFPG_ElecNode ht;
            if (m_Nodes.Find(hardE.m_TargetNodeId, ht) && ht)
            {
                ratio = ht.m_SoftDemandRatio;
            }
            remaining = remaining - EdgeHardPortion(hardE.m_Demand, ratio);
        }
        if (remaining < 0.0)
        {
            remaining = 0.0;
        }

        bool rewrote = false;
        int mi;
        for (mi = 0; mi < mCount; mi = mi + 1)
        {
            int idx = mergerIdx[mi];
            LFPG_ElecEdge mEdge = outEdges[idx];
            if (!mEdge)
                continue;
            float D = mEdge.m_Demand;
            array<ref LFPG_ElecEdge> inEdges;
            if (!m_Incoming.Find(mEdge.m_TargetNodeId, inEdges) || !inEdges)
                continue;
            array<float> caps = new array<float>;
            int selfIndex = -1;
            int cpi;
            for (cpi = 0; cpi < inEdges.Count(); cpi = cpi + 1)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                LFPG_ElecEdge cpEdge = inEdges[cpi];
                if (!cpEdge)
                    continue;
                if ((cpEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                    continue;
                LFPG_ElecNode cpSrc;
                if (!m_Nodes.Find(cpEdge.m_SourceNodeId, cpSrc) || !cpSrc)
                    continue;
                float supplierPower = SupplierPowerForMerger(cpSrc);
                bool fromSelf = false;
                if (cpEdge.m_SourceNodeId == nodeId)
                {
                    fromSelf = true;
                }
                if (!IncludeInMergerVector(fromSelf, supplierPower))
                    continue;
                float cap;
                if (cpEdge == mEdge)
                {
                    selfIndex = caps.Count();
                    cap = remaining;
                }
                else
                {
                    cap = OfferCapFromWritten(cpEdge.m_OfferedResidual, cpSrc.m_MaxOutput);
                }
                caps.Insert(cap);
            }
            int k = caps.Count();
            if (k <= 1 || selfIndex < 0)
                continue;
            array<float> asks = new array<float>;
            float leftover = D;
            int wi;
            for (wi = 0; wi < k; wi = wi + 1)
            {
                float ask0 = WaterFillShareAsk(D, k, caps[wi]);
                asks.Insert(ask0);
                leftover = leftover - ask0;
            }
            if (leftover < 0.0)
            {
                leftover = 0.0;
            }
            for (wi = 0; wi < k; wi = wi + 1)
            {
                float add = WaterFillLeftoverAdd(leftover, caps[wi], asks[wi]);
                asks[wi] = asks[wi] + add;
                leftover = leftover - add;
            }
            float selfAsk = asks[selfIndex];
            if (selfAsk > remaining)
            {
                selfAsk = remaining;
            }
            mEdge.m_Demand = selfAsk;
            rewrote = true;
            remaining = remaining - selfAsk;
            if (remaining < 0.0)
            {
                remaining = 0.0;
            }
        }
        return rewrote;
    }

    // v1.0: Binary power allocation (all-off policy).
    // If totalDemand > availableOutput → ALL edges get 0 (overloaded).
    // If totalDemand <= availableOutput → each edge gets its full demand.
    // Returns totalDemand (always — even when overloaded, for upstream demand signaling).
    protected float AllocateOutput(string nodeId, float availableOutput, bool signalOut)
    {
        #ifdef SERVER
        if (m_PoweredIncomingMemo)
            m_PoweredIncomingMemo.Clear();

        ref array<ref LFPG_ElecEdge> outEdges;
        bool noOutputs = false;
        if (!m_Outgoing.Find(nodeId, outEdges) || !outEdges)
            noOutputs = true;
        if (!noOutputs && outEdges.Count() <= 0)
            noOutputs = true;
        if (noOutputs)
        {
            // A powered source with no cables used to keep the old overload.
            // The caller only clears it when output is ~0 or the gate is shut.
            m_LastAllocSoftDemand = 0.0;
            ref LFPG_ElecNode emptyNode;
            if (m_Nodes.Find(nodeId, emptyNode) && emptyNode)
            {
                if (emptyNode.m_DeviceType == LFPG_DeviceType.SOURCE || emptyNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    emptyNode.m_Overloaded = false;
                    emptyNode.m_LoadRatio = 0.0;
                }
            }
            return 0.0;
        }

        int edgeCount = outEdges.Count();

        // Pass 1: Collect demands and compute total.
        // Store per-edge demand in edge.m_Demand for pass 2.
        // v2.0: Also track totalSoftDemand via target node m_SoftDemandRatio.
        // For non-battery networks, all ratios are 0.0 → totalSoftDemand stays 0.0.
        float totalDemand = 0.0;
        float totalSoftDemand = 0.0;
        float edgeDemand = 0.0;
        float edgeSoftPortion = 0.0;
        int ei;
        for (ei = 0; ei < edgeCount; ei = ei + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            ref LFPG_ElecEdge edge = outEdges[ei];
            if (!edge)
                continue;
            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;

            edgeDemand = 0.0;
            edgeSoftPortion = 0.0;
            ref LFPG_ElecNode targetNode;
            if (m_Nodes.Find(edge.m_TargetNodeId, targetNode) && targetNode)
            {
                if (targetNode.m_DeviceType == LFPG_DeviceType.CONSUMER || targetNode.m_DeviceType == LFPG_DeviceType.CAMERA)
                {
                    edgeDemand = targetNode.m_Consumption;
                }
                else if (targetNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    edgeDemand = targetNode.m_LastStableOutput;
                    // F1: a published zero is real demand. Capacity and
                    // closed-gate probe estimates stay reserved for unknown.
                    if (edgeDemand < LFPG_PROPAGATION_EPSILON && !targetNode.m_DemandKnown)
                    {
                        // Cold-start fallback: bootstrap demand estimate.
                        // Only use m_MaxOutput if the passthrough has downstream
                        // consumers to serve. A passthrough with no outgoing edges
                        // demands only its self-consumption (0 for Splitter/Combiner,
                        // N for CeilingLight). Without this check, an empty Combiner
                        // (cap=500) causes permanent false overload on a 50 u/s source.
                        // B3 fix: Only count ENABLED outgoing edges.
                        // Without this, disabled edges make ptHasDown=true
                        // and the fallback uses m_MaxOutput (200) as demand
                        // instead of consumption (0), inflating upstream load.

                        // v2.1: Gated PASSTHROUGH with gate closed cannot
                        // serve downstream, so cold-start must NOT inflate
                        // demand to m_MaxOutput OR to selfConsumption.
                        // Using consumption (e.g. 5.0 for PressurePad) creates
                        // a feedback loop: upstream allocates 5.0 → device
                        // powers on → cable green → wrong. Instead, use only
                        // the small probe trickle. The device stays unpowered
                        // (probe < consumption) but can re-evaluate its gate
                        // when toggled. On gate open, demand signal jumps to
                        // real value → upstream re-allocates → converges in
                        // 2-3 requeue cycles. Non-gated PASSTHROUGH (Splitter,
                        // Combiner, CeilingLight, Monitor) has m_GateClosed=
                        // false always → zero regression.
                        if (targetNode.m_GateClosed)
                        {
                            // v2.3: Gated PASSTHROUGH with self-consumption
                            // must demand at least its consumption so it powers
                            // up and can run its detection logic (raycast, step).
                            // Without this, probe=1.0 < consumption=5.0 → device
                            // stays unpowered → gate never opens → deadlock.
                            float gateSelf = targetNode.m_Consumption;
                            if (gateSelf > LFPG_GATE_PROBE_DEMAND)
                            {
                                edgeDemand = gateSelf;
                            }
                            else
                            {
                                edgeDemand = LFPG_GATE_PROBE_DEMAND;
                            }
                        }
                        else
                        {
                            bool ptHasDown = HasEnabledDownstream(edge.m_TargetNodeId);

                            if (ptHasDown && targetNode.m_MaxOutput > LFPG_PROPAGATION_EPSILON)
                            {
                                edgeDemand = targetNode.m_MaxOutput;
                                // v2.4 (Battery oscillation fix): Cap cold-start
                                // estimate to what the source can actually provide.
                                // Without this, a battery with m_MaxOutput=120
                                // connected to a 50 u/s generator triggers overload
                                // on epoch 1 → allocation 0 → cold-start again → loop.
                                // Capping to availableOutput lets the first epoch
                                // converge without false overload. Real demand via
                                // m_LastStableOutput takes over from epoch 2 onward.
                                if (edgeDemand > availableOutput)
                                {
                                    edgeDemand = availableOutput;
                                }
                            }
                            else
                            {
                                edgeDemand = targetNode.m_Consumption;
                            }
                        }
                    }

                    // v0.9.3 / G-01: Multi-source split is applied after this
                    // loop (ApplyMergerWaterFill) so every provider of a merger
                    // uses the same LastStable demand and last-written offers.

                    // v2.0: Track soft portion of this edge's demand.
                    // SoftDemandRatio is 0.0 for all non-battery PASSTHROUGH
                    // (Splitter, Combiner, CeilingLight, etc.) → no regression.
                    if (targetNode.m_SoftDemandRatio > LFPG_PROPAGATION_EPSILON)
                    {
                        edgeSoftPortion = edgeDemand * targetNode.m_SoftDemandRatio;
                    }
                }
            }

            edge.m_Demand = edgeDemand;
            totalDemand = totalDemand + edgeDemand;
            totalSoftDemand = totalSoftDemand + edgeSoftPortion;
        }

        bool mergerChanged = ApplyMergerWaterFill(nodeId, availableOutput);
        if (mergerChanged)
        {
            totalDemand = 0.0;
            totalSoftDemand = 0.0;
            for (ei = 0; ei < edgeCount; ei = ei + 1)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                LFPG_ElecEdge sumEdge = outEdges[ei];
                if (!sumEdge)
                    continue;
                if ((sumEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                    continue;
                totalDemand = totalDemand + sumEdge.m_Demand;
                LFPG_ElecNode sumTgt;
                if (m_Nodes.Find(sumEdge.m_TargetNodeId, sumTgt) && sumTgt)
                {
                    if (sumTgt.m_SoftDemandRatio > LFPG_PROPAGATION_EPSILON)
                    {
                        totalSoftDemand = totalSoftDemand + (sumEdge.m_Demand * sumTgt.m_SoftDemandRatio);
                    }
                }
            }
        }

        // v2.0: Cache soft demand total for PDQ demand signal section.
        // Eliminates redundant outgoing edge iteration in PDQ.
        m_LastAllocSoftDemand = totalSoftDemand;

        // v2.0: Overload decision uses hard demand only.
        // Soft demand (battery charging) NEVER causes overload.
        // For non-battery networks: totalSoftDemand=0 → identical to before.
        float totalHardDemand = totalDemand - totalSoftDemand;
        if (totalHardDemand < 0.0)
        {
            totalHardDemand = 0.0;
        }
        bool overloaded = false;
        if (totalHardDemand > availableOutput + LFPG_PROPAGATION_EPSILON)
        {
            overloaded = true;
        }

		// Pass 2: Hard-only allocations are final and can be compared inline.
		bool compareInline = totalSoftDemand <= LFPG_PROPAGATION_EPSILON;
		m_PreviousAllocations.Clear();
        // v2.0: When soft demand exists and not overloaded, allocate only
        // the hard portion per edge. Soft surplus handled in Pass 3.
        // When totalSoftDemand=0 (99.9% of nodes), newAlloc = edge.m_Demand
        // (unchanged behavior).
        float totalAllocated = 0.0;
        int ai;
        for (ai = 0; ai < edgeCount; ai = ai + 1)
        {
            m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
			if (!compareInline)
				m_PreviousAllocations.Insert(0.0);
            ref LFPG_ElecEdge allocEdge = outEdges[ai];
            if (!allocEdge)
                continue;
            if ((allocEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;

            if (allocEdge.m_SignalHigh != signalOut)
            {
                m_SignalChanged = true;
            }
            allocEdge.m_SignalHigh = signalOut;

			if (!compareInline)
				m_PreviousAllocations[ai] = allocEdge.m_AllocatedPower;
            float newAlloc = 0.0;
            if (!overloaded)
            {
                if (totalSoftDemand > LFPG_PROPAGATION_EPSILON)
                {
                    // Has soft demand in this node's edges: allocate hard portion only.
                    // Soft portion deferred to Pass 3 (surplus distribution).
                    ref LFPG_ElecNode allocTarget;
                    float allocTargetRatio = 0.0;
                    if (m_Nodes.Find(allocEdge.m_TargetNodeId, allocTarget) && allocTarget)
                    {
                        allocTargetRatio = allocTarget.m_SoftDemandRatio;
                    }
                    float edgeHard = allocEdge.m_Demand * (1.0 - allocTargetRatio);
                    if (edgeHard < 0.0)
                    {
                        edgeHard = 0.0;
                    }
                    newAlloc = edgeHard;
                }
                else
                {
                    // No soft demand anywhere → full demand (existing behavior).
                    newAlloc = allocEdge.m_Demand;
                }
            }
            if (compareInline && !m_AllocChanged)
            {
                float hardDelta = newAlloc - allocEdge.m_AllocatedPower;
                if (hardDelta < 0.0)
                    hardDelta = -hardDelta;
                if (hardDelta > LFPG_PROPAGATION_EPSILON)
                    m_AllocChanged = true;
            }
            allocEdge.m_AllocatedPower = newAlloc;
            totalAllocated = totalAllocated + newAlloc;

        }

        // v2.0 Pass 3: Distribute surplus to soft demand edges proportionally.
        // Only runs when: not overloaded, totalSoftDemand > 0, and surplus exists.
        // For non-battery networks this block is skipped entirely (totalSoftDemand=0).
        if (!overloaded && totalSoftDemand > LFPG_PROPAGATION_EPSILON)
        {
            float surplus = availableOutput - totalAllocated;
            if (surplus > LFPG_PROPAGATION_EPSILON)
            {
                // Cap surplus to total soft demand (don't over-allocate).
                if (surplus > totalSoftDemand)
                {
                    surplus = totalSoftDemand;
                }
                int si;
                for (si = 0; si < edgeCount; si = si + 1)
                {
                    m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
                    ref LFPG_ElecEdge softEdge = outEdges[si];
                    if (!softEdge)
                        continue;
                    if ((softEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                        continue;

                    ref LFPG_ElecNode softTarget;
                    if (!m_Nodes.Find(softEdge.m_TargetNodeId, softTarget))
                        continue;
                    if (!softTarget)
                        continue;
                    if (softTarget.m_SoftDemandRatio < LFPG_PROPAGATION_EPSILON)
                        continue;

                    // Proportional share: this edge's soft / totalSoft * surplus
                    float thisEdgeSoft = softEdge.m_Demand * softTarget.m_SoftDemandRatio;
                    float softBonus = surplus * thisEdgeSoft / totalSoftDemand;
                    if (softBonus < 0.0)
                    {
                        softBonus = 0.0;
                    }

                    float prevAlloc = softEdge.m_AllocatedPower;
                    softEdge.m_AllocatedPower = prevAlloc + softBonus;
                    totalAllocated = totalAllocated + softBonus;

                }
            }
        }

		if (!compareInline)
		{
			// Only the final allocation can trigger downstream re-enqueue.
			LFPG_ElecEdge finalEdge;
			float finalDelta;
			for (int ci = 0; ci < edgeCount; ci = ci + 1)
			{
				if (m_AllocChanged)
					break;
				m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
				finalEdge = outEdges[ci];
				if (!finalEdge)
					continue;
				if ((finalEdge.m_Flags & LFPG_EDGE_ENABLED) == 0)
					continue;

				finalDelta = finalEdge.m_AllocatedPower - m_PreviousAllocations[ci];
				if (finalDelta < 0.0)
				{
					finalDelta = -finalDelta;
				}
				if (finalDelta > LFPG_PROPAGATION_EPSILON)
				{
					m_AllocChanged = true;
				}
			}
		}

        // Update node load metrics.
        // v2.0: LoadRatio uses totalAllocated (hard+soft) for accurate display.
        // Overloaded flag uses totalHardDemand (soft never causes overload).
        ref LFPG_ElecNode srcNode;
        if (m_Nodes.Find(nodeId, srcNode) && srcNode)
        {
            if (srcNode.m_DeviceType == LFPG_DeviceType.SOURCE || srcNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            {
                // LoadRatio: actual usage / capacity (for inspector display + cable color)
                float capacity = srcNode.m_MaxOutput;
                if (srcNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
                {
                    capacity = availableOutput;
                }

                if (capacity > LFPG_PROPAGATION_EPSILON)
                {
                    float rawRatio = totalAllocated / capacity;
                    if (rawRatio < 0.0)
                    {
                        rawRatio = 0.0;
                    }
                    if (rawRatio > 100.0)
                    {
                        rawRatio = 100.0;
                    }
                    srcNode.m_LoadRatio = rawRatio;
                }
                else
                {
                    if (totalHardDemand > LFPG_PROPAGATION_EPSILON)
                    {
                        srcNode.m_LoadRatio = 100.0;
                    }
                    else
                    {
                        srcNode.m_LoadRatio = 0.0;
                    }
                }
                srcNode.m_Overloaded = overloaded;
            }
        }

        PublishEdgeOffers(nodeId, availableOutput);

        // v2.0: Return totalDemand (hard + soft) for upstream demand signaling.
        // The demand signal carries the full picture; the ratio separates them.
        return totalDemand;
        #else
        return 0.0;
        #endif
    }

    // v1.0: Get allocated power for a specific incoming edge.
    // If source is overloaded (all-off), returns 0 immediately.
    // Otherwise returns per-edge allocation, with equal-split fallback for cold-start.
    protected float GetEdgeAllocatedPower(LFPG_ElecEdge inEdge)
    {
        #ifdef SERVER
        if (!inEdge)
            return 0.0;

        ref LFPG_ElecNode srcNode;
        if (!m_Nodes.Find(inEdge.m_SourceNodeId, srcNode) || !srcNode)
            return 0.0;

        // v1.0: Source in overload → all downstream gets 0.
        if (srcNode.m_Overloaded)
            return 0.0;

        if (inEdge.m_AllocatedPower > LFPG_PROPAGATION_EPSILON)
            return inEdge.m_AllocatedPower;

        // v2.0.1: Gated PASSTHROUGH nodes (PushButton, PressurePad, Laser,
        // Counter) use m_OutputPower as demand signal, NOT real power.
        // When gate closes or upstream has no power, AllocateOutput zeroes
        // edge allocations. The fallback below would read the demand signal
        // from m_OutputPower and leak phantom power to downstream consumers,
        // causing a 1-frame flash. For gated devices, AllocateOutput always
        // runs (they are PASSTHROUGH), so m_AllocatedPower=0 is authoritative.
        // v2.2 (Fix Bug #4): Extended to ALL PASSTHROUGH, not just gated.
        // Any PASSTHROUGH sets m_OutputPower = demandSignal (not real power)
        // in the PDQ demand signal section. AllocateOutput always runs for
        // PASSTHROUGH (Step 2b), so m_AllocatedPower is authoritative.
        // The equal-split fallback would leak phantom power (demand signal)
        // to downstream consumers, showing them as powered when upstream
        // is dead. Cold-start cost: 1 extra convergence cycle (consumer
        // processes before PASSTHROUGH → sees 0 → PASSTHROUGH processes →
        // sets real allocation → consumer re-evaluates with correct data).
        if (srcNode.m_DeviceType == LFPG_DeviceType.PASSTHROUGH)
            return 0.0;

        // Fallback: equal split (cold-start / first pass before AllocateOutput runs)
        float srcOutput = srcNode.m_OutputPower;
        if (srcOutput < LFPG_PROPAGATION_EPSILON)
            return 0.0;

        int enabledOutCount = CountEnabledOutgoing(inEdge.m_SourceNodeId);
        if (enabledOutCount <= 0)
            return 0.0;

        return srcOutput / enabledOutCount;
        #else
        return 0.0;
        #endif
    }

    // T5 W1-F08: Lazy reset keyed by the epoch in which a node is touched.
    protected void EnsureRequeueEpoch(string nodeId, LFPG_ElecNode node)
    {
        #ifdef SERVER
        if (!node)
            return;

        int nodeEpoch = -1;
        bool hasEpoch = m_RequeueEpoch.Find(nodeId, nodeEpoch);
        if (!hasEpoch || nodeEpoch != m_CurrentEpoch)
        {
            node.m_RequeueCount = 0;
            m_RequeueEpoch.Set(nodeId, m_CurrentEpoch);
        }
        #endif
    }

    // =========================================================
    // Port-level power query (v1.3.1)
    //
    // Returns true if any incoming edge targeting the given port
    // on the given device has allocated power > 0 this epoch.
    //
    // Used by devices that need per-port awareness (e.g., RaidAlarm
    // Station uses input_2 as a trigger port distinct from the
    // always-on power feed on input_1).
    //
    // Safe to call from LFPG_SetPowered or any server-side context
    // after ProcessDirtyQueue has run for the current epoch.
    // =========================================================
    override bool IsPortReceivingPower(string deviceId, string portName)
    {
        ref array<ref LFPG_ElecEdge> inEdges;
        if (!m_Incoming.Find(deviceId, inEdges))
            return false;

        if (!inEdges)
            return false;

        int i;
        int count = inEdges.Count();
        for (i = 0; i < count; i = i + 1)
        {
            if (m_PropagationEdgeAccountingActive)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            }
            ref LFPG_ElecEdge edge = inEdges[i];
            if (!edge)
                continue;

            // B4 fix: Skip disabled edges. Without this, a stale
            // m_AllocatedPower from a previous epoch on a disabled
            // edge returns a false positive.
            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;

            if (edge.m_TargetPort != portName)
                continue;

            // B4 fix: Use EPSILON for consistency with rest of graph.
            if (edge.m_AllocatedPower > LFPG_PROPAGATION_EPSILON)
                return true;
        }

        return false;
    }

    override bool IsPortReceivingSignal(string deviceId, string portName)
    {
        array<ref LFPG_ElecEdge> inEdges;
        if (!m_Incoming.Find(deviceId, inEdges))
            return false;

        if (!inEdges)
            return false;

        int i;
        int count = inEdges.Count();
        for (i = 0; i < count; i = i + 1)
        {
            if (m_PropagationEdgeAccountingActive)
            {
                m_EdgesVisitedThisEpoch = m_EdgesVisitedThisEpoch + 1;
            }
            LFPG_ElecEdge edge = inEdges[i];
            if (!edge)
                continue;

            if ((edge.m_Flags & LFPG_EDGE_ENABLED) == 0)
                continue;

            if (edge.m_TargetPort != portName)
                continue;

            if (edge.m_SignalHigh)
                return true;
        }

        return false;
    }

    // v3.1: Enable/disable outgoing edges for a specific output port.
    // Used by MemoryCell to route power to output_0 or output_1.
    override void SetOutputPortEnabled(string deviceId, string portName, bool enabled)
    {
        #ifdef SERVER
        ref array<ref LFPG_ElecEdge> outEdges;
        if (!m_Outgoing.Find(deviceId, outEdges))
            return;

        if (!outEdges)
            return;

        int i;
        int count = outEdges.Count();
        bool anyChanged = false;
        for (i = 0; i < count; i = i + 1)
        {
            ref LFPG_ElecEdge edge = outEdges[i];
            if (!edge)
                continue;

            if (edge.m_SourcePort != portName)
                continue;

            bool wasEnabled = ((edge.m_Flags & LFPG_EDGE_ENABLED) != 0);
            if (enabled && !wasEnabled)
            {
                edge.m_Flags = edge.m_Flags | LFPG_EDGE_ENABLED;
                edge.m_SignalHigh = false;
                anyChanged = true;
            }
            else if (!enabled && wasEnabled)
            {
                edge.m_Flags = 0;
                edge.m_SignalHigh = false;
                // v3.1: Do NOT zero m_AllocatedPower here.
                // All readers (AllocateOutput, IsPortReceivingPower,
                // ValidateConsumerStates, PDQ input eval) check
                // LFPG_EDGE_ENABLED before reading allocation.
                // Zeroing here disrupts the demand signal mid-epoch,
                // causing upstream reallocation oscillation.
                // DIRTY_TOPOLOGY + forceDownstream ensures downstream
                // re-evaluates and sees the disabled edge via flag check.
                anyChanged = true;
            }
        }

        if (anyChanged)
        {
            MarkNodeDirty(deviceId, LFPG_DIRTY_TOPOLOGY);

            string dbg = "[ElecGraph] SetOutputPortEnabled: ";
            dbg = dbg + deviceId;
            dbg = dbg + " port=" + portName;
            dbg = dbg + " enabled=" + enabled.ToString();
            LFPG_Util.Debug(dbg);
        }
        #endif
    }
};
