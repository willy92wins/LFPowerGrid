// =========================================================
// LF_PowerGrid - Wire ownership helper (v0.7.16, Hotfix)
//
// Centralized wire array manipulation. Used by any device
// that owns wires (LFPG_Generator, LFPG_Splitter, future).
//
// All methods are static and operate on an external array.
// The calling device handles SetSynchDirty() after mutation.
//
// v0.7.15 (Sprint 3):
//   - ValidateWireData: exhaustive per-wire sanitization
//   - DeserializeJSON: exhaustive per-wire validation
//   - ValidateWaypoints: NaN + range check per waypoint
//
// v0.7.16 (Hotfix):
//   - H1: Fixed migration log (was always false)
//   - H2: Waypoints out-of-range → discard wire (was clamp)
//   - H2: Inter-waypoint distance check (> MAX_WIRE_LEN → discard)
//   - H3: Map-based O(N) dedup in DeserializeJSON
//   - H7: Port string constants
// =========================================================

class LFPG_WireHelper
{
    // Canonical empty wire payload, generated once by the serializer.
    protected static string s_EmptyWiresJSON;
    // ===========================
    // Wire validation (v0.7.15, Sprint 3 P2)
    // ===========================

    // Validate a single wire's data integrity.
    // Returns true if wire is valid and should be kept.
    // Returns false if wire is corrupt and should be discarded.
    // Applies fixups where possible (defaults for missing fields).
    static bool ValidateWireData(LFPG_WireData wd, string debugLabel)
    {
        if (!wd)
            return false;

        // Required fields
        if (wd.m_TargetDeviceId == "")
        {
            LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: empty m_TargetDeviceId");
            return false;
        }

        if (wd.m_TargetPort == "")
        {
            LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: empty m_TargetPort (target=" + wd.m_TargetDeviceId + ")");
            return false;
        }

        // Forward-compat default for source port
        if (wd.m_SourcePort == "")
        {
            wd.m_SourcePort = LFPG_PORT_OUTPUT_1;
            LFPG_Util.Info("[" + debugLabel + "] Wire fixup: empty m_SourcePort → output_1 (target=" + wd.m_TargetDeviceId + ")");
        }

        // Ensure waypoints array exists
        if (!wd.m_Waypoints)
        {
            wd.m_Waypoints = new array<vector>;
        }

        // Cap waypoints
        if (wd.m_Waypoints.Count() > LFPG_MAX_WAYPOINTS)
        {
            LFPG_Util.Warn("[" + debugLabel + "] Wire fixup: truncating " + wd.m_Waypoints.Count().ToString() + " waypoints to " + LFPG_MAX_WAYPOINTS.ToString());
            while (wd.m_Waypoints.Count() > LFPG_MAX_WAYPOINTS)
            {
                wd.m_Waypoints.RemoveOrdered(wd.m_Waypoints.Count() - 1);
            }
        }

        // Validate each waypoint (NaN + range)
        if (!ValidateWaypoints(wd.m_Waypoints, debugLabel, wd.m_TargetDeviceId))
        {
            // Wire has corrupt waypoints → discard entire wire
            return false;
        }

        return true;
    }

    // Validate all waypoints in an array.
    // Returns false if any waypoint is irreparably corrupt.
    //
    // v0.7.16 (H2): Changed from clamp to discard.
    // Clamping out-of-range waypoints to map edges created "spaghetti" cables
    // stretching across the entire map. Now we discard the wire entirely if:
    //   - Any coordinate is NaN (irrecoverable)
    //   - Any coordinate is outside world bounds (corrupt data)
    //   - Any two consecutive waypoints are farther than MAX_WIRE_LEN_M (corrupt topology)
    static bool ValidateWaypoints(array<vector> wps, string debugLabel, string wireId)
    {
        if (!wps)
            return true;

        int i;
        for (i = 0; i < wps.Count(); i = i + 1)
        {
            vector wp = wps[i];
            float px = wp[0];
            float py = wp[1];
            float pz = wp[2];

            // NaN check — irrecoverable, discard wire
            if (px != px || py != py || pz != pz)
            {
                LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: NaN waypoint[" + i.ToString() + "] (target=" + wireId + ")");
                return false;
            }

            bool outX = (px < LFPG_COORD_MIN || px > LFPG_COORD_MAX);
			bool outZ = (pz < LFPG_COORD_MIN || pz > LFPG_COORD_MAX);
			bool outY = (py < -500.0 || py > 2000.0);

			if (outX || outZ || outY)
			{
				LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: waypoint[" + i.ToString() + "] out of range (target=" + wireId + ")");
				return false;
			}

            // Inter-waypoint distance check (v0.7.16 H2)
            // If consecutive waypoints are farther than MAX_WIRE_LEN_M,
            // the data is corrupt (legitimate cables can't exceed this).
            if (i > 0)
            {
                vector prev = wps[i - 1];
                float dx = px - prev[0];
                float dy = py - prev[1];
                float dz = pz - prev[2];
                float distSq = dx * dx + dy * dy + dz * dz;
                float maxSq = LFPG_MAX_WIRE_LEN_M * LFPG_MAX_WIRE_LEN_M;
                if (distSq > maxSq)
                {
                    LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: waypoint[" + i.ToString() + "] too far from previous (target=" + wireId + ")");
                    return false;
                }
            }
        }

        return true;
    }

    // ===========================
    // Wire array manipulation (unchanged from v0.7.11)
    // ===========================

    // Add a wire to the array. Returns true if inserted.
    // Handles: default source port, settings cap, hardcap, dedup.
    static bool AddWire(array<ref LFPG_WireData> wires, LFPG_WireData wd)
    {
        if (!wires || !wd)
            return false;

        // Forward-compat default
        if (wd.m_SourcePort == "")
            wd.m_SourcePort = LFPG_PORT_OUTPUT_1;

        // Settings cap
        LFPG_ServerSettings st = LFPG_Settings.Get();
        if (st && st.MaxWiresPerDevice > 0 && wires.Count() >= st.MaxWiresPerDevice)
        {
            LFPG_Util.Info("[WireHelper] MaxWiresPerDevice reached");
            return false;
        }

        // Hard cap
        if (wires.Count() >= LFPG_MAX_WIRES_PER_DEVICE)
            return false;

        // Deduplicate exact same link
        int i;
        for (i = 0; i < wires.Count(); i = i + 1)
        {
            LFPG_WireData e = wires[i];
            if (!e)
                continue;
            if (e.m_TargetDeviceId == wd.m_TargetDeviceId && e.m_TargetPort == wd.m_TargetPort && e.m_SourcePort == wd.m_SourcePort)
                return false;
        }

        wires.Insert(wd);
        return true;
    }

    // Clear all wires. Returns true if anything was removed.
    static bool ClearAll(array<ref LFPG_WireData> wires)
    {
        if (!wires)
            return false;
        if (wires.Count() == 0)
            return false;

        wires.Clear();
        return true;
    }

    // Clear wires created by a given player, plus unclaimed wires (empty CreatorId).
    // Returns true if changed.
    static bool ClearForCreator(array<ref LFPG_WireData> wires, string creatorId)
    {
        if (!wires || creatorId == "")
            return false;

        bool changed = false;
        int i;
        for (i = wires.Count() - 1; i >= 0; i = i - 1)
        {
            LFPG_WireData wd = wires[i];
            if (!wd)
            {
                wires.Remove(i);
                changed = true;
                continue;
            }
            if (wd.m_CreatorId == "" || wd.m_CreatorId == creatorId)
            {
                wires.Remove(i);
                changed = true;
            }
        }

        return changed;
    }

    // Player-cut policy: unrestricted when enabled; otherwise own + unclaimed.
    static bool CanCreatorCutWire(LFPG_WireData wire, string creatorId, bool allowOthers)
    {
        if (!wire || creatorId == "")
            return false;
        if (allowOthers)
            return true;
        return wire.m_CreatorId == "" || wire.m_CreatorId == creatorId;
    }

    // Remove wires whose targets are not in the provided set of valid IDs.
    // Caller (4_World) builds validIds from DeviceRegistry, keeping
    // WireHelper independent of 4_World classes.
    static bool PruneMissingTargets(array<ref LFPG_WireData> wires, map<string, bool> validIds)
    {
        if (!wires || wires.Count() == 0)
            return false;

        bool changed = false;
        int i;
        for (i = wires.Count() - 1; i >= 0; i = i - 1)
        {
            LFPG_WireData wd = wires[i];
            if (!wd)
            {
                wires.Remove(i);
                changed = true;
                continue;
            }

            bool exists = false;
            if (validIds)
            {
                validIds.Find(wd.m_TargetDeviceId, exists);
            }

            if (!exists)
            {
                wires.Remove(i);
                changed = true;
            }
        }

        return changed;
    }

    // Initialize once through the same serializer used for non-empty stores so
    // persistence output remains byte-identical.
    protected static string GetEmptyWiresJSON()
    {
        if (s_EmptyWiresJSON == "")
        {
            LFPG_PersistBlob emptyBlob = new LFPG_PersistBlob();
            string emptyErr;
            if (!JsonFileLoader<LFPG_PersistBlob>.MakeData(emptyBlob, s_EmptyWiresJSON, emptyErr, false))
            {
                s_EmptyWiresJSON = "";
            }
        }
        return s_EmptyWiresJSON;
    }

    // ---- ParamsWriteContext transport ----
    // A single string written through ParamsWriteContext cannot be read back
    // once it exceeds ~1 KB: the engine logs "String CORRUPTED - FIX
    // OnStoreLoad()" and the caller loses the whole wire store.
    // A payload that fits the legacy single-string limit is still written as a
    // plain string (one ctx.Write, no marker), so a build without chunk
    // support keeps reading it. Only longer payloads use the chunk container:
    // marker + chunk count + chunks under LFPG_WIRE_CHUNK_LEN.
    // ROLLBACK: a world that has already saved a chunked payload cannot be
    // read by a build without ReadWireJSON. It takes the marker for the JSON,
    // clears the wires and re-saves just the marker, so the chunks are lost
    // for good. To roll such a world back, restore a save backup taken BEFORE
    // deploying chunking; reinstalling chunk support later does not recover it.
    // RPC: ScriptRPC is a ParamsWriteContext too and has the same cap, so every
    // SYNC_OWNER_WIRES_V2 / SYNC_OWNER_WIRES_DELTA sender and its client handler
    // use this pair. Keep both sides on it: a plain Write or Read on either one
    // leaves the client without the cables of any owner over the cap.
    static void WriteWireJSONChunked(ParamsWriteContext ctx, string json)
    {
        int total = json.Length();
        if (total <= LFPG_WIRE_LEGACY_MAX)
        {
            ctx.Write(json);
            return;
        }
        int count = (total + LFPG_WIRE_CHUNK_LEN - 1) / LFPG_WIRE_CHUNK_LEN;
        ctx.Write(LFPG_WIRE_CHUNK_MARKER);
        ctx.Write(count);
        int start = 0;
        int i;
        for (i = 0; i < count; i = i + 1)
        {
            int remaining = total - start;
            int len = LFPG_WIRE_CHUNK_LEN;
            if (remaining < len)
            {
                len = remaining;
            }
            ctx.Write(json.Substring(start, len));
            start = start + len;
        }
    }

    // Reassembles the chunked format written by WriteWireJSONChunked and
    // still accepts the legacy single-string format (saves made before
    // chunking). Returns false on a short or corrupt read.
    static bool ReadWireJSON(ParamsReadContext ctx, out string jsonOut)
    {
        jsonOut = "";
        string head;
        if (!ctx.Read(head))
        {
            return false;
        }
        if (head != LFPG_WIRE_CHUNK_MARKER)
        {
            jsonOut = head;
            return true;
        }
        int count = 0;
        if (!ctx.Read(count))
        {
            return false;
        }
        if (count < 0 || count > LFPG_WIRE_CHUNK_MAX)
        {
            return false;
        }
        int i;
        for (i = 0; i < count; i = i + 1)
        {
            string chunk;
            if (!ctx.Read(chunk))
            {
                jsonOut = "";
                return false;
            }
            jsonOut = jsonOut + chunk;
        }
        return true;
    }

    // Serialize wire array to JSON string.
    static void SerializeJSON(array<ref LFPG_WireData> wires, out string jsonOut)
    {
        jsonOut = "";

        if (!wires || wires.Count() == 0)
        {
            jsonOut = GetEmptyWiresJSON();
            return;
        }

        LFPG_PersistBlob blob = new LFPG_PersistBlob();
        blob.ver = LFPG_PERSIST_VER;

        int i;
        for (i = 0; i < wires.Count(); i = i + 1)
        {
            blob.wires.Insert(wires[i]);
        }

        string err;
        if (!JsonFileLoader<LFPG_PersistBlob>.MakeData(blob, jsonOut, err, false))
        {
            jsonOut = "";
        }
    }

    // Deserialize JSON into wire array (clears existing contents).
    // v0.7.15: Exhaustive per-wire validation.
    // v0.7.16: H1 fix migration log, H3 map-based O(N) dedup.
    // v0.7.34: Removed migrator chain (no production saves exist pre-v3).
    // Returns false when the store is FROZEN (blob written by a future
    // schema version): the caller must keep and re-save the ORIGINAL JSON
    // untouched instead of regenerating an empty store (review blocker B2,
    // same conservative policy as the vanilla store read-only gate).
    // true otherwise (including legacy ver < LFPG_PERSIST_VER, which loads
    // best-effort: the repo declares no production saves pre-v3).
    static bool DeserializeJSON(array<ref LFPG_WireData> wires, string jsonIn, string debugLabel)
    {
        if (!wires)
            return true;

        wires.Clear();

        if (jsonIn == "")
            return true;

        LFPG_PersistBlob blob = new LFPG_PersistBlob();
        string err;
        if (!JsonFileLoader<LFPG_PersistBlob>.LoadData(jsonIn, blob, err))
        {
            LFPG_Util.Info("[" + debugLabel + "] Deserialize wires failed: " + err);
            // Unreadable JSON: freeze the store (conservative policy, like
            // a future-version blob) so the save re-emits the original bytes
            // instead of an empty regenerate (review blocker B3).
            return false;
        }

        // Version check (audit A-20, review blocker B2 policy):
        //  - ver < LFPG_PERSIST_VER: legacy store, load best-effort with a
        //    warning (the repo declares no production saves pre-v3 and v3
        //    was a WIPE boundary).
        //  - ver > LFPG_PERSIST_VER: FUTURE store (e.g. rollback after a
        //    deploy): store frozen, wires NOT loaded (memory stays empty);
        //    the owner keeps re-saving the original JSON instead of wiping
        //    it with an empty regenerate. Mirrors the vanilla read-only gate.
        if (blob.ver < LFPG_PERSIST_VER)
        {
            LFPG_Util.Warn("[" + debugLabel + "] Wire blob legacy version " + blob.ver.ToString() + " (current " + LFPG_PERSIST_VER.ToString() + "); best-effort load");
        }
        else if (blob.ver > LFPG_PERSIST_VER)
        {
            LFPG_Util.Warn("[" + debugLabel + "] Wire blob future version " + blob.ver.ToString() + " (current " + LFPG_PERSIST_VER.ToString() + "); store frozen, wires not loaded");
            return false;
        }

        if (!blob.wires)
            return true; // empty store: nothing to load, save regenerates

        LFPG_ServerSettings st = LFPG_Settings.Get();
        int maxWires = LFPG_MAX_WIRES_PER_DEVICE;
        if (st && st.MaxWiresPerDevice > 0)
        {
            maxWires = Math.Min(maxWires, st.MaxWiresPerDevice);
        }

        // v0.7.16 H3: Map-based O(N) dedup (replaced legacy IsDuplicate loop)
        ref map<string, bool> dedupMap = new map<string, bool>;

        int discarded = 0;
        int duplicates = 0;
        int count = blob.wires.Count();
        int i;
        for (i = 0; i < count; i = i + 1)
        {
            // Cap check
            if (wires.Count() >= maxWires)
            {
                LFPG_Util.Info("[" + debugLabel + "] Trimmed at MaxWiresPerDevice=" + maxWires.ToString() + " (had " + count.ToString() + ")");
                break;
            }

            LFPG_WireData wd = blob.wires[i];

            // v0.7.15: Exhaustive per-wire validation
            if (!ValidateWireData(wd, debugLabel))
            {
                discarded = discarded + 1;
                continue;
            }

            // v0.7.16 H3: O(1) dedup via map
            string dedupKey = wd.m_TargetDeviceId + "|" + wd.m_TargetPort + "|" + wd.m_SourcePort;
            bool exists = false;
            dedupMap.Find(dedupKey, exists);
            if (exists)
            {
                duplicates = duplicates + 1;
                LFPG_Util.Warn("[" + debugLabel + "] Wire discarded: duplicate target=" + wd.m_TargetDeviceId + " port=" + wd.m_TargetPort);
                continue;
            }
            dedupMap.Set(dedupKey, true);

            wires.Insert(wd);
        }

        if (discarded > 0)
        {
            LFPG_Util.Warn("[" + debugLabel + "] Discarded " + discarded.ToString() + " corrupt wires during load");
        }
        if (duplicates > 0)
        {
            LFPG_Util.Warn("[" + debugLabel + "] Removed " + duplicates.ToString() + " duplicate wires during load");
        }

        return true;
    }

    // Convenience: serialize and return JSON string.
    static string GetJSON(array<ref LFPG_WireData> wires)
    {
        string json;
        SerializeJSON(wires, json);
        return json;
    }
};
