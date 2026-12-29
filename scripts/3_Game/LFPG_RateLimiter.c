// =========================================================
// LF_PowerGrid - small per-player rate limiter (anti spam)
// =========================================================

class LFPG_RateLimiter
{
    protected float m_NextAllowed = 0.0;

    bool Allow(float nowSeconds, float cooldownSeconds)
    {
        if (nowSeconds < m_NextAllowed)
            return false;

        m_NextAllowed = nowSeconds + cooldownSeconds;
        return true;
    }

    // Same average rate as Allow, but lets through up to burstSeconds of requests at once.
    bool AllowBurst(float nowSeconds, float cooldownSeconds, float burstSeconds)
    {
        if (m_NextAllowed > nowSeconds + burstSeconds)
            return false;

        if (m_NextAllowed < nowSeconds)
            m_NextAllowed = nowSeconds;
        m_NextAllowed = m_NextAllowed + cooldownSeconds;
        return true;
    }

    // Used by periodic cleanup to detect stale entries
    float GetNextAllowed()
    {
        return m_NextAllowed;
    }
};
