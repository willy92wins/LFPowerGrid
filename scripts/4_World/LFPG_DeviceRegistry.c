// =========================================================
// LF_PowerGrid - server-side registry deviceId -> EntityAI
// NOTE: kept minimal; avoids global ticks.
//
// v0.7.43 (Fix 1): Stale ref auto-prune in FindById.
// v0.7.44 (Level 4): Null filter in GetAll (hallazgo 1a),
//                     Count() diagnostic helper.
// =========================================================

class LFPG_DeviceRegistry
{
    protected static ref LFPG_DeviceRegistry s_Instance;

    protected ref TStringManagedMap m_ById;
	// The keys of m_ById. map.GetKey(i) and map.GetElement(i) step through the map from
	// its start, so walking m_ById by index costs the square of its size.
	protected ref array<string> m_Ids;
	protected ref map<string, bool> m_AmbiguousIds;
	protected ref array<EntityAI> m_AllRegistered;
    protected string m_LastFindId;
    protected EntityAI m_LastFindEnt;

    void LFPG_DeviceRegistry()
    {
        m_ById = new TStringManagedMap;
		m_Ids = new array<string>;
		m_AmbiguousIds = new map<string, bool>;
		m_AllRegistered = new array<EntityAI>;
        m_LastFindId = "";
        m_LastFindEnt = null;
    }

    static LFPG_DeviceRegistry Get()
    {
        if (!s_Instance)
            s_Instance = new LFPG_DeviceRegistry();
        return s_Instance;
    }

    void Register(EntityAI obj, string deviceId)
    {
        if (!obj || deviceId == "")
            return;

        if (deviceId == m_LastFindId)
        {
            m_LastFindId = "";
            m_LastFindEnt = null;
        }

		if (m_AllRegistered.Find(obj) < 0)
			m_AllRegistered.Insert(obj);

		if (m_AmbiguousIds.Contains(deviceId))
			return;

		Managed currentRaw;
		if (m_ById.Find(deviceId, currentRaw))
		{
			EntityAI current = EntityAI.Cast(currentRaw);
			if (!current)
			{
				m_ById.Remove(deviceId);
				m_ById[deviceId] = obj;
				return;
			}
			if (current == obj)
				return;

			if (m_AllRegistered.Find(current) < 0)
				m_AllRegistered.Insert(current);
			DropId(deviceId);
			m_AmbiguousIds.Set(deviceId, true);
			LFPG_Util.Error("[DeviceRegistry] Ambiguous live deviceId latched until restart: " + deviceId);
			return;
		}

        m_ById[deviceId] = obj;
        m_Ids.Insert(deviceId);
    }

	protected void DropId(string deviceId)
	{
		m_ById.Remove(deviceId);
		int slot = m_Ids.Find(deviceId);
		if (slot >= 0)
			m_Ids.Remove(slot);
	}

    void Unregister(string deviceId, EntityAI objExpected = null)
    {
        if (deviceId == "")
			return;

        if (deviceId == m_LastFindId)
        {
            m_LastFindId = "";
            m_LastFindEnt = null;
        }

		if (objExpected)
		{
			int trackedIndex = m_AllRegistered.Find(objExpected);
			if (trackedIndex >= 0)
				m_AllRegistered.RemoveOrdered(trackedIndex);
		}

		if (m_AmbiguousIds.Contains(deviceId))
            return;

        Managed currentRaw;
        if (m_ById.Find(deviceId, currentRaw))
        {
            EntityAI current = EntityAI.Cast(currentRaw);
            if (!objExpected || objExpected == current)
                DropId(deviceId);
        }
    }

    // v0.7.43 (Fix 1): Validate entity ref is still alive.
    // DayZ can invalidate EntityAI refs when the C++ backing
    // is destroyed (streaming, forced deletion without EEDelete).
    // Stale refs evaluate as non-null in map but null in usage.
    // One null-check per lookup — zero overhead for valid refs.
    // Optional known: reuse a pointer already resolved this tick when
    // it is still alive and still the mapping for this id. A destroyed
    // ref returns null; a different live entity under the same id is
    // returned instead of known.
    EntityAI FindById(string deviceId, EntityAI known = null)
    {
        Managed objRaw;
        EntityAI obj;

		if (m_AmbiguousIds.Contains(deviceId))
			return null;

        if (known)
        {
            if (!known)
            {
                if (m_LastFindId == deviceId)
                {
                    m_LastFindId = "";
                    m_LastFindEnt = null;
                }
                return null;
            }

            if (m_LastFindId == deviceId && m_LastFindEnt == known)
                return known;

            if (m_ById.Find(deviceId, objRaw))
            {
                obj = EntityAI.Cast(objRaw);
                if (!obj)
                {
                    DropId(deviceId);
                    m_LastFindId = "";
                    m_LastFindEnt = null;
                    return null;
                }
                if (obj != known)
                    return obj;
                m_LastFindId = deviceId;
                m_LastFindEnt = known;
                return known;
            }
            if (m_LastFindId == deviceId)
            {
                m_LastFindId = "";
                m_LastFindEnt = null;
            }
            return null;
        }

        if (m_ById.Find(deviceId, objRaw))
        {
            obj = EntityAI.Cast(objRaw);
            if (!obj)
            {
                DropId(deviceId);
                if (m_LastFindId == deviceId)
                {
                    m_LastFindId = "";
                    m_LastFindEnt = null;
                }
                return null;
            }
            m_LastFindId = deviceId;
            m_LastFindEnt = obj;
            return obj;
        }
        if (m_LastFindId == deviceId)
        {
            m_LastFindId = "";
            m_LastFindEnt = null;
        }
        return null;
    }

	bool IsAmbiguous(string deviceId)
	{
		if (deviceId == "")
			return false;
		return m_AmbiguousIds.Contains(deviceId);
	}

	// Latch ambiguity detected BEFORE any registration: two or more same-type
	// candidates at a persisted id position make identity unprovable, so the
	// id must not be accredited by any path. Register already refuses ambiguous
	// ids and FindById returns null for them; same lifetime as a collision
	// latch (until restart).
	void LatchAmbiguous(string deviceId)
	{
		if (deviceId == "")
			return;
		if (m_AmbiguousIds.Contains(deviceId))
			return;
		m_AmbiguousIds.Set(deviceId, true);
		LFPG_Util.Error("[DeviceRegistry] Ambiguous deviceId latched before accreditation: " + deviceId);
	}

	// Ambiguous ids are NOT accredited: any path building a valid-ids set by
	// enumerating the registry (prune paths) must treat them as PRESENT, or a
	// quarantined id would read as absent and its wires would be pruned
	// without the quarantine policy ever applying.
	void GetAllAmbiguousIds(out array<string> outIds)
	{
		outIds = new array<string>;
		for (int i = 0; i < m_AmbiguousIds.Count(); i = i + 1)
		{
			outIds.Insert(m_AmbiguousIds.GetKey(i));
		}
	}

    // v0.7.44 (Level 4, hallazgo 1a): Filter null refs in GetAll.
    // v0.9.3: Deduplicate by entity pointer — same entity can be registered
    // under multiple keys if TryRegister misses cleanup of old key.
    // Without dedup, RebuildFromWires iterates wires twice → double edges.
    void GetAll(array<EntityAI> outArr)
    {
        if (!outArr)
        {
            LFPG_Util.Warn("DeviceRegistry.GetAll called with null outArr");
            return;
        }

        outArr.Clear();

        // Dedup by entity pointer in O(n): a hashed seen-map replaces the former
        // O(n^2) outArr.Find() scan. Object-keyed maps are a vanilla pattern
        // (scripts/4_world/classes/useractionscomponent/actiontargets.c:4
        // map<Object,Object>).
        ref map<Object, Object> seen = new map<Object, Object>;

        int i;
        for (i = 0; i < m_Ids.Count(); i = i + 1)
        {
            EntityAI ent = EntityAI.Cast(m_ById.Get(m_Ids[i]));
            if (!ent) continue;

            if (seen.Contains(ent))
            {
                // Log the duplicate key for debugging
                string dedupMsg = "[DeviceRegistry] DEDUP: dupKey=";
                dedupMsg = dedupMsg + m_Ids[i];
                dedupMsg = dedupMsg + " type=";
                dedupMsg = dedupMsg + ent.GetType();
                LFPG_Util.Warn(dedupMsg);
                continue;
            }

            seen.Set(ent, ent);
            outArr.Insert(ent);
        }
    }

	void GetAllRegisteredForSafety(array<EntityAI> outArr)
	{
		if (!outArr)
		{
			LFPG_Util.Warn("DeviceRegistry.GetAllRegisteredForSafety called with null outArr");
			return;
		}

		outArr.Clear();
		int safetyIndex = 0;
		for (safetyIndex = 0; safetyIndex < m_AllRegistered.Count(); safetyIndex = safetyIndex + 1)
		{
			EntityAI safetyEntity = m_AllRegistered[safetyIndex];
			if (safetyEntity)
				outArr.Insert(safetyEntity);
		}
	}

	// Stable compaction of m_AllRegistered: live refs keep their relative
	// order and membership, and the tail is truncated once. Removing each
	// null with RemoveOrdered instead shifted every surviving ref behind it,
	// so a burst of stale refs at the front cost the square of the live tail.
	// A live ref is only written into an earlier slot (a skipped null or a
	// duplicate of a ref already stored), so its copy exists before the
	// trailing Resize drops the original slot.
	protected int CompactRegistered()
	{
		int readIndex = 0;
		int writeIndex = 0;
		int pruned = 0;
		int registeredCount = m_AllRegistered.Count();

		for (readIndex = 0; readIndex < registeredCount; readIndex = readIndex + 1)
		{
			EntityAI safetyEntity = m_AllRegistered[readIndex];
			if (safetyEntity)
			{
				if (writeIndex != readIndex)
					m_AllRegistered[writeIndex] = safetyEntity;
				writeIndex = writeIndex + 1;
			}
			else
			{
				pruned = pruned + 1;
			}
		}

		if (pruned > 0)
			m_AllRegistered.Resize(writeIndex);

		return pruned;
	}

    // v0.7.4: remove entries where the entity reference has been
    // invalidated by the engine (despawn, streaming, forced deletion
    // without EEDelete). Called during self-heal.
    int PruneNullEntries()
    {
        ref array<string> nullKeys = new array<string>;

        int i;
        for (i = 0; i < m_Ids.Count(); i = i + 1)
        {
            EntityAI ent = EntityAI.Cast(m_ById.Get(m_Ids[i]));
            if (!ent)
            {
                nullKeys.Insert(m_Ids[i]);
            }
        }

        int k;
        for (k = 0; k < nullKeys.Count(); k = k + 1)
        {
            DropId(nullKeys[k]);
        }

		int safetyPruned = CompactRegistered();

		if (nullKeys.Count() > 0 || safetyPruned > 0)
		{
			LFPG_Util.Info("[DeviceRegistry] Pruned " + nullKeys.Count().ToString() + " null canonical entries and " + safetyPruned.ToString() + " safety refs");
        }

        return nullKeys.Count();
    }

    // v0.7.44: Diagnostic — count entries (for debug logging).
    int Count()
    {
        return m_ById.Count();
    }
};
