// =========================================================
// LF_PowerGrid - constants, enums, budgets (v0.7.33, Sprint 4.3+audit4)
//
// v0.7.33 changes:
//   - A4-2/3: LFPG_DIAG_ENABLED default false (production)
//   - Fix #14: LFPG_WIRING_SESSION_TIMEOUT_MS added
//
// Sprint 4.3 changes:
//   - Version bump to 0.7.22
//   - EDGE_BUDGET activated (was reserved in 4.2)
//   - Load telemetry constants added
//   - LFPG_EDGE_BROWNOUT flag added
// =========================================================

// ---- Wire construction limits ----
static const float LFPG_MAX_WIRE_LEN_M    = 100.0;  // single wire total length
static const int   LFPG_MAX_WAYPOINTS     = 10;
static const int   LFPG_MAX_WIRES_PER_DEVICE = 64;

// ---- Cable sag parameters (v0.7.9: adaptive subdivisions + quadratic scaling) ----
static const float LFPG_SAG_FACTOR        = 0.06;
static const float LFPG_SAG_SHORT_THRESH_M = 2.0;
static const float LFPG_SAG_QUAD_REF_M    = 10.0;
static const float LFPG_SAG_UPRIGHT_RATIO = 0.05;  // horizontal / total length below this: the span is upright and stays straight
static const float LFPG_UPRIGHT_PIECE_M   = 5.0;   // upright spans are cut every 5 m (the longest 3D model is 4 m, stretched by 26 %)

// ---- Cable sway (v0.7.10: environmental animation) ----
// Applied per-frame during projection. Endpoints (ports) and waypoints
// do NOT sway — only the sag interpolation points between them.
static const float LFPG_SWAY_AMPLITUDE     = 0.025;  // metres (vertical)
static const float LFPG_SWAY_SPEED         = 0.0008; // radians per millisecond (~0.8 Hz)
// v0.7.38 (L2): Spatial hash primes for sway phase differentiation.
// Adjacent cables get distinct phases so they don't sway in lockstep.
// Values chosen to be non-integer, co-prime, and visually verified.
static const float LFPG_SWAY_HASH_X        = 17.3;
static const float LFPG_SWAY_HASH_Z        = 31.7;
// v0.7.38: Distance-based sway attenuation.
// At 50m, 0.025m sway projects to <1px — invisible but costs Math.Sin.
// Attenuate to zero over SWAY_ATTEN_DIST_M.
static const float LFPG_SWAY_ATTEN_INV     = 0.02;    // 1.0 / 50.0m (avoid per-wire divide)
// v0.7.38: Horizontal sway — perpendicular wind component.
// Lower amplitude + different speed gives organic 2D motion.
static const float LFPG_SWAY_X_AMPLITUDE   = 0.008;   // metres (horizontal, ~30% of vertical)
static const float LFPG_SWAY_X_SPEED       = 0.00056; // radians/ms (~0.7× vertical speed)
static const float LFPG_SWAY_X_PHASE_OFS   = 1.5;     // radians offset from vertical phase

// v0.7.38 (L8): Z-depth threshold for behind-camera detection.
// GetScreenPos returns z < threshold when the point is at or behind
// the camera plane. At Z=0.3m the perspective projection is ~3x
// distorted — enough to produce ±30000px screen coords that cause
// edge artifacts after clipping. 0.3m is well within the near plane.
static const float LFPG_BEHIND_CAM_Z       = 0.3;

// v0.8.x: Degenerate projection guard.
// GetScreenPos produces extreme screen coords (±50000 px) when a point
// is in front of the camera but at a wide angle (near frustum edge).
// If |x| or |y| exceeds screen dimension * this factor, the projection
// is unreliable and the point should be treated as off-screen.
// 3.0 is generous enough to never cull legitimately visible geometry
// but catches the ±30000 px projections that produce edge artifacts.
static const float LFPG_SCREEN_DEGENERATE_MULT = 3.0;

// v0.8.x: 3D near-plane clip distance for ClipBehindCamera.
// When one endpoint is behind the camera, the segment is clipped
// to this distance in front of the camera plane before projection.
// 0.5m (vs BEHIND_CAM_Z=0.3m) ensures the projected point has z
// well above the behind-camera threshold, reducing perspective
// distortion at the clip boundary. Must be > LFPG_BEHIND_CAM_Z.
static const float LFPG_NEAR_CLIP_M = 0.5;

// v0.8.x: Edge fade — smooth alpha falloff near screen edges.
// Segments clipped by Cohen-Sutherland fade proportionally to how
// close the clipped endpoint is to the screen edge. Eliminates the
// hard visual cut when cables exit the viewport. Only computed for
// segments that enter the C-S path (outsideA || outsideB), so zero
// cost for the 90%+ of segments fully on-screen.
// 80px at 1080p ≈ 4% of screen height. Subtle but effective.
static const float LFPG_EDGE_FADE_PX = 80.0;

// ---- Cable state system (v0.7.8) ----
// Each committed wire has a visual state that determines color,
// and in the future, pattern (dash, pulse, etc.).
// Only IDLE / POWERED / CRITICAL_LOAD are ever assigned to cableState today (see
// LFPG_CableRenderer.GetStateColor and every `cableState =` writer); RESOLVING,
// DISCONNECTED and ERROR_*/BLOCKED_LOGIC/SELECTED are reserved for future server data.
enum LFPG_CableState
{
    IDLE             = 0,   // Connected, no power flowing
    POWERED          = 1,   // Connected, owner is active/energized
    RESOLVING        = 2,   // Target entity not yet loaded (network bubble edge)
    DISCONNECTED     = 3,   // Target lost / retry exhausted
    CRITICAL_LOAD    = 5,   // Overloaded (v1.0: all-off policy, demand > capacity)
    ERROR_SHORT      = 6,   // Short circuit / electrical fault (future)
    ERROR_TOPOLOGY   = 7,   // Loop or invalid route (future)
    BLOCKED_LOGIC    = 8,   // Port/switch blocked (future)
    SELECTED         = 9    // Inspection/editing mode (future)
};

// v0.7.10: Retry reason for deferred wire builds.
// TARGET_MISSING: entity not yet loaded in network bubble.
// BUDGET: segment budget exceeded — wire is valid but skipped for capacity.
// Budget retries do NOT increment retryCount (they aren't failures).
enum LFPG_RetryReason
{
    TARGET_MISSING = 0,
    BUDGET         = 1
};

// State colors: ARGB format.
// Based on accessibility guidelines: color + pattern, not color alone.
// Palette designed for readability on DayZ's typically dark/outdoor environments.
static const int LFPG_STATE_COLOR_IDLE          = 0xFF7A7F87;  // neutral gray
static const int LFPG_STATE_COLOR_POWERED       = 0xFF2E9B59;  // green
static const int LFPG_STATE_COLOR_RESOLVING     = 0xFF6B7A99;  // blue-gray
static const int LFPG_STATE_COLOR_DISCONNECTED  = 0xFF6A625C;  // broken gray
static const int LFPG_STATE_COLOR_CRITICAL      = 0xFFE67E22;  // orange
static const int LFPG_STATE_COLOR_ERROR_SHORT   = 0xFFC94242;  // red
static const int LFPG_STATE_COLOR_ERROR_TOPO    = 0xFF8A3FFC;  // purple
static const int LFPG_STATE_COLOR_BLOCKED       = 0xFF6B7A99;  // blue-gray
static const int LFPG_STATE_COLOR_SELECTED      = 0xFF00B4D8;  // cyan

// ---- Cable rendering LOD boundaries (v0.7.7+) ----
// Close/Medium/Far LOD boundaries in metres.
static const float LFPG_LOD_CLOSE_M  = 15.0;
static const float LFPG_LOD_MEDIUM_M = 40.0;
// v0.7.38: Transition band for LOD anti-popping.
// Highlight and endcaps/joints fade out over this distance before
// the LOD tier boundary, preventing hard on/off popping.
static const float LFPG_LOD_TRANSITION_M = 2.0;      // fade band width in metres
static const float LFPG_LOD_FADE_START_M = 13.0;     // LOD_CLOSE_M - TRANSITION_M (precomputed)
static const float LFPG_LOD_TRANSITION_INV = 0.5;    // 1.0 / TRANSITION_M (avoid per-wire divide)

// Line widths per LOD band.
static const float LFPG_LINE_W_CLOSE  = 3.0;
static const float LFPG_LINE_W_MEDIUM = 2.0;
static const float LFPG_LINE_W_FAR    = 1.0;
static const float LFPG_LINE_W_MIN    = 0.8;

// Alpha (opacity) by distance (0.0–1.0).
static const float LFPG_ALPHA_CLOSE   = 1.0;
static const float LFPG_ALPHA_FAR     = 0.35;

// ---- Pre-connect status (v0.7.10) ----
// Values 0-9 = connectable (OK/warnings), 10+ = not connectable (invalid).
// Helper returns status + reason string, NEVER UI/color.
enum LFPG_PreConnectStatus
{
    OK                        = 0,   // Valid connection
    WARN_SEGMENT_NEAR_LIMIT   = 1,   // Segment at 80%+ of max (yellow)
    WARN_TOTAL_NEAR_LIMIT     = 2,   // Total wire at 80%+ of max (yellow)
    WARN_TOTAL_EXCEEDED       = 3,   // Total exceeds max (amber)
    NO_TARGET                 = 5,   // No device under cursor (grey)
    INVALID_SAME_DIRECTION    = 10,  // Both ports same dir (IN+IN / OUT+OUT)
    INVALID_SELF_CONNECTION   = 11,  // Source and target are same device
    INVALID_PORT_NOT_FOUND    = 12,  // Port doesn't exist on device
    INVALID_PORT_OCCUPIED     = 13,  // Target port already has a wire
    INVALID_SEGMENT_TOO_LONG  = 14,  // Last segment exceeds max
    INVALID_TOTAL_TOO_LONG    = 15,  // Total wire exceeds max
    INVALID_MAX_WAYPOINTS     = 16,  // Too many waypoints
    INVALID_NOT_SOURCE        = 17,  // Source endpoint is not a power source
    INVALID_NOT_CONSUMER      = 18,  // Target endpoint is not a consumer
    INVALID_DEVICE_IN_CARGO   = 19,  // Device is in inventory/cargo
    INVALID_GENERIC           = 20   // Catch-all
};

// Preview colors: UI interprets PreConnect status into ARGB colors.
// These live in Defines (not in the helper) because color = UI concern.
static const int LFPG_PREVIEW_COLOR_OK          = 0xFF00DD00;  // green
static const int LFPG_PREVIEW_COLOR_WARN        = 0xFFFFDD00;  // yellow
static const int LFPG_PREVIEW_COLOR_OVER        = 0xFFD39B00;  // amber (total exceeded)
static const int LFPG_PREVIEW_COLOR_INVALID     = 0xFFFF3333;  // red
static const int LFPG_PREVIEW_COLOR_NO_TARGET   = 0xFF888888;  // grey
static const float LFPG_PREVIEW_LINE_WIDTH     = 3.0;    // v0.7.38 (L1): preview cable width (px)

// ---- Load calculation (v0.7.8, Sprint 4.3: active in graph propagation) ----
// LoadRatio = totalDemand / sourceCapacity.
// v1.0: binary overload (all-off when demand > capacity): LFPG_ElecNode.m_Overloaded.

// Default values (used when device doesn't declare custom values).
// LFPG devices override via LFPG_GetCapacity / LFPG_GetConsumption.
// Vanilla devices: capacity read from CompEM.GetEnergyMax (as rate proxy),
//                  consumption from CompEM.GetEnergyUsage.
static const float LFPG_DEFAULT_SOURCE_CAPACITY    = 50.0;  // units/s
static const float LFPG_DEFAULT_CONSUMER_CONSUMPTION = 10.0; // units/s

// v4.7: Energy pool injected into vanilla consumers' CompEM so CanWork() returns true.
// Vanilla CanWork() requires either internal energy or a plugged source.
// LFPG doesn't use PlugThisInto (crashes), so we inject energy directly.
// 1000 units at 0.1 u/s (Spotlight drain) = ~10000s buffer between refills.
// ValidateConsumerStates tops up periodically as safety net.
static const float LFPG_VANILLA_ENERGY_POOL = 1000.0;

// v5.3: Charge rate (units/s) for car batteries inside a vanilla BatteryCharger.
// Vanilla BatteryCharger requires HasElectricitySource() (PlugThisInto crashes),
// so LFPG charges the battery directly via TickVanillaChargers.
// Uses AddEnergy (not SetEnergy) — this triggers the full vanilla event chain:
//   AddEnergy → OnEnergyAdded → ConvertEnergyToQuantity → SetQuantityNormalized
//   → SetVariableMask(VARIABLE_QUANTITY). The inventory bar reads m_VarQuantity,
//   NOT m_EM.m_Energy. SetEnergy only writes m_Energy without any events.
// Delta-time via m_ChargerLastChargeSec, uncapped; only intervals that were
// powered with the same battery attached are credited.
// Matches vanilla ChargeEnergyPerSecond = 1.0 (config.cpp BatteryCharger).
// CarBattery energyMax = 500 → full charge ~500s (~8.3 min).
// TruckBattery energyMax = 1500 → full charge ~1500s (~25 min).
static const float LFPG_CHARGER_ENERGY_PER_SEC = 1.0;

// v0.7.33 (Fix #22): Default max throughput for PASSTHROUGH devices (splitters).
// Caps how much power a passthrough can relay regardless of input.
// Set to 4x source capacity — generous for splitting networks.
// Devices can override via LFPG_GetCapacity().
static const float LFPG_DEFAULT_PASSTHROUGH_CAPACITY = 200.0; // units/s

// v0.7.10: Client-side wire count limit per owner (DecodeOwner).
// Guards against malformed/malicious JSON payloads flooding the client.
// Raised to the vanilla owner ceiling: LFPG wires stay capped at
// LFPG_MAX_WIRES_PER_DEVICE by LFPG_WireHelper.c:170, but a vanilla owner can hold
// up to LFPG_SETTINGS_MAX_WIRES_DEVICE and server settings never reach the client,
// so a lower ceiling here dropped those wires from the renderer without a trace.
// Literal on purpose: LFPG_Defines.c loads before LFPG_Settings.c, and a
// cross-file static const would resolve to 0.
static const int   LFPG_MAX_WIRES_PER_OWNER_CLIENT = 128;

// Hard cap: maximum total segments rendered per client.
static const int   LFPG_MAX_RENDERED_SEGS    = 512;
// Same cap for the 3D cables, which cut the curve of every span in three times as many pieces:
// whatever fits in 2D fits in 3D too. A 3D piece costs no script per frame, a 2D one does.
static const int   LFPG_MAX_RENDERED_SEGS_3D = 1536;

// ---- Occlusion (raycast-based Z-buffer emulation) ----
// v0.7.26 (Audit 4): Increased from 200 to 350ms to reduce raycast pressure
// in bases with 50+ wires. Combined with stagger and hysteresis, per-wire
// recheck averages ~1s when moving, ~3.5s when static. Minimal visual impact.
static const float LFPG_OCC_INTERVAL_MS      = 250.0;  // v0.7.38: 350→250 (faster base cycle)
static const int   LFPG_OCC_HYSTERESIS_HIDE  = 2;      // v0.7.38: fast to hide (visible→occluded)
static const int   LFPG_OCC_HYSTERESIS_SHOW  = 3;      // v0.7.38: cautious to reveal (prevent pop)
static const float LFPG_OCC_PARTIAL_THRESHOLD = 0.66;  // v0.7.38: blocked ratio above this counts as occluded for hysteresis (2/3 samples)
static const int   LFPG_OCC_MAX_RAYCASTS     = 20;
static const int   LFPG_OCC_RAYCASTS_PER_TICK = 4;
static const float LFPG_OCC_RAYCAST_TICK_MS   = 75.0;  // day-10 C5; hysteresis / forced-recheck paths unchanged
static const float LFPG_OCC_DIST_SCALE_MAX   = 3.0;    // v0.7.38: max recheck interval multiplier
static const float LFPG_OCC_SAMPLE_LIFT_M    = 0.03;   // v0.7.38: sample point Y offset above cable
static const float LFPG_OCC_WALL_PULLBACK_M  = 0.25;   // v0.8.x: camera-aware pullback for wall-mounted devices. Retracts sample 20cm toward camera to escape wall geometry. Tuned for typical wall thickness (15-30cm).
static const float LFPG_OCC_LONG_WIRE_M      = 10.0;
static const float LFPG_OCC_CAM_MOVE_THRESH  = 0.3;
static const float LFPG_OCC_CAM_DIR_THRESH   = 0.02;

// Forced occlusion recheck (v0.7.9): extra delay added to
// occNextCheckMs when camera is stationary. Catches moving
// objects (doors, vehicles) that may occlude/reveal cables
// while the player stands still. Combined with stagger,
// each wire rechecks every ~3s when camera is static.
static const float LFPG_OCC_FORCED_RECHECK_MS = 300.0;  // v0.7.38: 800→300 (less penalty when static)


// ---- Persistence (v0.7.15, Sprint 3) ----
// Schema versions for chained migration. Bump when adding/changing persisted fields.
// See LFPG_Migrators.c for migration chain and compatibility strategy.
static const int   LFPG_PERSIST_VER = 3;  // v4.0: DeviceBase refactor, per-device version — WIPE REQUIRED
static const int   LFPG_VANILLA_PERSIST_VER = 2;
// ParamsWriteContext cannot round-trip a single string over ~1 KB (engine logs
// "String CORRUPTED - FIX OnStoreLoad()" and the device loses its wires).
// Wire JSON up to LFPG_WIRE_LEGACY_MAX keeps the old single-string layout so a
// rolled-back build still reads it; longer payloads are stored as marker +
// chunk count + chunks under LFPG_WIRE_CHUNK_LEN.
// See LFPG_WireHelper.WriteWireJSONChunked / ReadWireJSON.
static const string LFPG_WIRE_CHUNK_MARKER = "LFPG_WIRE_CHUNKS_V1";
static const int   LFPG_WIRE_CHUNK_LEN = 900;
static const int   LFPG_WIRE_LEGACY_MAX = 900;
static const int   LFPG_WIRE_CHUNK_MAX = 4096;
static const int   LFPG_WIRE_JOURNAL_VER = 1;
static const int   LFPG_WIRE_JOURNAL_MAX_ENTRIES = 128;
static const int   LFPG_WIRE_JOURNAL_TTL_MS = 3600000;
static const string LFPG_WIRE_JOURNAL_DIR = "$profile:LF_PowerGrid";
static const string LFPG_WIRE_JOURNAL_FILE = "$profile:LF_PowerGrid\\wire_journal.json";
static const int   LFPG_WJ_CAPTURE_REMOVE = 0;
static const int   LFPG_WJ_CAPTURE_KEEP = 1;
static const int   LFPG_WJ_CAPTURE_STORE = 2;
static const int   LFPG_WJ_SAVE_IGNORE = 0;
static const int   LFPG_WJ_SAVE_FIRST_EMIT = 1;
static const int   LFPG_WJ_SAVE_DURABLE = 2;
static const int   LFPG_WJ_REPLAY_MISSING = 0;
static const int   LFPG_WJ_REPLAY_UNUSABLE = 1;
static const int   LFPG_WJ_REPLAY_UNCHANGED = 2;
static const int   LFPG_WJ_REPLAY_RESTORE = 3;
static const int   LFPG_WJ_REPLAY_STALE = 4;
static const int   LFPG_WJ_FILE_ABSENT = 0;
static const int   LFPG_WJ_FILE_FUTURE = 1;
static const int   LFPG_WJ_FILE_CANDIDATE = 2;
// Safe pruning (A-08/A-10): a persisted vanilla wire entry is only removed
// from the store after this many consecutive deferred passes with a dead
// target. Each deferred pass runs once per server session, so N = 3 demands
// three restarts with the target unresolvable before deletion.
// The strikes ride along as an additive JSON field
// (LFPG_VanillaWireEntry.m_UnresolvedStrikes) with no schema bump, following
// the v0.7.44 precedent: old readers ignore the extra field, new readers
// default a missing field to 0, so both directions stay tolerant.
static const int   LFPG_VANILLA_UNRESOLVED_DELETE_STRIKES = 3;
static const float LFPG_VANILLA_RELINK_RADIUS = 0.40;  // conservative relink scan for shifted vanilla targets (superset of the 0.25 m resolve radius, unique-candidate-only)
static const float LFPG_VANILLA_FLUSH_S = 5.0;
static const int   LFPG_FULLSYNC_SENDS_PER_TICK = 4;
static const int   LFPG_FULLSYNC_EXAMINES_PER_TICK = 128;  // devices checked for range per tick; out of range ones send nothing
static const int   LFPG_STARTUP_VALIDATE_OWNERS_PER_TICK = 16;    // per slice; a tick runs more slices while its budget lasts
static const int   LFPG_STARTUP_VALIDATE_BUDGET_TICKS = 40000;     // TickCount units, about 4 ms
static const int   LFPG_REMOTE_PAIR_CAP = 32;

// World coordinate bounds for waypoint validation (generous for custom maps up to 20km).
// v0.7.16: Absolute bounds are a secondary guard. Primary validation is inter-waypoint
// distance (LFPG_MAX_WIRE_LEN_M). Waypoints outside absolute bounds are discarded (not clamped).
static const float LFPG_COORD_MIN = -500.0;
static const float LFPG_COORD_MAX = 20500.0;

// ---- Port name constants (v0.7.16, H7) ----
// Centralized string constants reduce GC pressure from repeated literals
// and prevent typo-related bugs across the codebase.
static const string LFPG_PORT_OUTPUT_1 = "output_1";
static const string LFPG_PORT_INPUT_1  = "input_1";

// ---- RPC channel and sub-IDs ----
static const int   LFPG_RPC_CHANNEL = 259990;

enum LFPG_RPC_SubId
{
    FINISH_WIRING = 2,
    CUT_WIRES = 3,
    REQUEST_FULL_SYNC = 4,
    SYNC_OWNER_WIRES = 5,
    DIAG_CLIENT_LOG = 7,
    CLIENT_MSG = 8,
    CUT_PORT = 9,
    REQUEST_DEVICE_SYNC = 10,   // v0.7.35 D1: client requests wire sync for a specific device
    INSPECT_DEVICE = 11,        // Sprint 5: client requests wire topology for inspector
    INSPECT_RESPONSE = 12,       // Sprint 5: server sends wire topology back to client
	CAMERA_CYCLE = 13,          // v0.9.0 DEPRECATED — drain-only
	CAMERA_UNLINK = 14,         // v0.9.0 DEPRECATED — drain-only
	REQUEST_CAMERA_LIST = 15,   // Sprint B: client requests camera list for a monitor
	CAMERA_LIST_RESPONSE = 16,  // Sprint B: server sends camera list back to client
	CCTV_EXIT_REQUEST = 17,     // v1.3.0: client requests exit → server does SelectPlayer
	CCTV_EXIT_CONFIRM = 18,     // v1.3.0: server confirms exit → client safe to cleanup
	SEARCHLIGHT_AIM            = 24,  // v1.4.0: Client→Server: yaw+pitch
	SEARCHLIGHT_ENTER          = 25,  // v1.4.0: Client→Server: request enter spectator
	SEARCHLIGHT_ENTER_CONFIRM  = 26,  // v1.4.0: Server→Client: confirm + send yaw/pitch
	SEARCHLIGHT_EXIT_REQUEST   = 27,  // v1.4.0: Client→Server: request exit
	SEARCHLIGHT_EXIT_CONFIRM   = 28,  // v1.4.0: Server→Client: confirm exit
	SORTER_CARGO_REFRESH       = 34,   // v5.0: Server→Client broadcast: nearby containers changed, refresh UI
	// ---- BTC ATM (Sprint BTC) ----
    BTC_OPEN_REQUEST       = 40,
    BTC_OPEN_RESPONSE      = 41,
    BTC_BUY                = 42,
    BTC_SELL               = 43,
    BTC_WITHDRAW           = 44,
    BTC_DEPOSIT            = 45,
    BTC_TX_RESULT          = 46,
    BTC_PRICE_UNAVAILABLE  = 47,
    BTC_WITHDRAW_CASH      = 48,
    BTC_DEPOSIT_CASH       = 49,
    // ---- Server settings sync (v4.5) ----
    SYNC_SERVER_SETTINGS   = 50,  // Server→Client: send config flags on JIP
    // ---- V4 TEST sorter (Sprint 0, 2026-04-26) ----
    // V3 SORTER_* SubIds 19-23 and 29-33 retired. SORTER_CARGO_REFRESH=34 remains live.
    // V4 entity (LFPG_Sorter_TEST) opens LFPG_SorterView_TEST via these.
    SORTER_TEST_CONFIG_REQUEST  = 60,
    SORTER_TEST_CONFIG_RESPONSE = 61,
    SORTER_TEST_CONFIG_SAVE     = 62,
    SORTER_TEST_REQUEST_SORT    = 63,
    SORTER_TEST_SAVE_ACK        = 64,
    SORTER_TEST_RESYNC          = 65,
    SORTER_TEST_RESYNC_ACK      = 66,
    SORTER_TEST_PREVIEW_REQUEST = 67,
    SORTER_TEST_PREVIEW_RESPONSE= 68,
    SORTER_TEST_SORT_ACK        = 69,
    SORTER_TEST_CARGO_REFRESH   = 70,
    REQUEST_DEVICE_SYNC_BATCH  = 71,  // v1.2.3: client->server coalesced missing/stale cable resync
    SYNC_OWNER_WIRES_DELTA      = 72,  // v1.2.3: server->client generation-checked wire mutation delta
    SYNC_OWNER_WIRES_V2         = 73,  // v1.2.3: server->client owner snapshot with explicit generation
    SEARCHLIGHT_EXIT_V2         = 74,  // v1.2.3: client->server final aim plus searchlight exit
    CCTV_AIM                    = 75,  // Client->Server: committed camera PTZ + kind (0 ordinary / 1 final)
    FULL_SYNC_STARTED           = 76   // Server->Client: a full sync begins, with the position it covers
};

enum LFPG_WireDeltaOp
{
    ADD = 1,
    REMOVE = 2,
    UPDATE = 3
};

// ---- Sorter tick constants (Sprint S3) ----
static const int LFPG_SORTER_TICK_MS        = 5000;   // 5s between sorter ticks
static const int LFPG_SORTER_ITEMS_PER_TICK = 3;      // max items moved per sorter per tick
static const int LFPG_SORTER_BATCH_SIZE     = 8;      // max sorters processed per tick
static const int LFPG_SORTER_MAX_EVAL       = 20;     // max rule evaluations per sorter per tick
static const int LFPG_SORTER_RULECHECK_BUDGET = 512;  // max actual rule checks + config cache misses per scheduler tick
static const int LFPG_SORTER_SORT_ITEMS_PER_TICK = 20; // sort button: items looked at per scheduler tick (100 ms)
static const int LFPG_SORTER_SORT_QUEUED    = -2;     // sort button: accepted, the answer is sent when it ends
static const int LFPG_SORTER_PREVIEW_CAP    = 50;     // max items in preview RPC response
static const float LFPG_SORTER_PREVIEW_DEBOUNCE_S = 0.6; // coalesce rapid live-rule edits beyond the server action cooldown
static const float LFPG_SORTER_PREVIEW_INFLIGHT_TIMEOUT_S = 3.0; // recover when a rejected request has no response

// ---- Motion Sensor constants (v1.5.0) ----
// Tick interval removed in v4.1 (absorbed into LFPG_TickPlayerDetection).
static const float LFPG_SENSOR_RANGE_M      = 15.0;   // detection range (metres)
static const float LFPG_SENSOR_RANGE_SQ     = 225.0;  // 15.0² pre-computed (avoids multiply per player)
static const float LFPG_SENSOR_CONSUMPTION  = 5.0;    // self-consumption (u/s)
static const float LFPG_SENSOR_HOLD_SEC     = 5.0;    // gate hold time after last detection (seconds)
static const int   LFPG_SENSOR_SCAN_SLICES  = 10;     // each sensor looks once every 10 detection ticks (3 s)
static const float LFPG_SENSOR_LOS_MARGIN   = 0.3;    // LOS clearance margin (metres, linear)
static const float LFPG_SENSOR_TARGET_HIGH  = 1.0;    // LOS target height: standing torso
static const float LFPG_SENSOR_TARGET_LOW   = 0.4;    // LOS target height: crouching center

// ---- Pressure Pad constants (v1.8.1) ----
// Tick interval removed in v4.1 (absorbed into LFPG_TickPlayerDetection).

// ---- Laser Detector constants (v1.9.0) ----
// Tick intervals removed in v4.1 (absorbed into LFPG_TickPlayerDetection).
// Cross radius widened 0.35→0.5 to close the vertical dead-zone between
// playerLow (Y+0.5) and playerHigh (Y+1.4): radius 0.35 left ~0.41m of
// vertical band where neither check matched, so a stationary player at the
// wrong height failed detection while a walking player coincidentally caught
// the radius. With 0.5 the bands overlap at Y+0.9..1.0. Hold timer added to
// absorb single-tick detection misses (mirrors LFPG_SENSOR_HOLD_SEC pattern).
static const float LFPG_LASER_BEAM_RANGE_M    = 5.0;    // max beam length (metres)
static const float LFPG_LASER_CROSS_RADIUS    = 0.5;    // crossing detection radius (metres)
static const float LFPG_LASER_CROSS_RADIUS_SQ = 0.25;   // 0.5² pre-computed
static const float LFPG_LASER_HOLD_SEC        = 3.0;    // gate hold time after last detection (seconds)
static const float LFPG_LASER_CONSUMPTION     = 5.0;    // self-consumption (u/s)
static const float LFPG_LASER_CAPACITY        = 100.0;  // max throughput (u/s)
static const float LFPG_LASER_VEHICLE_REACH_M = 8.0;    // extra candidate radius so a truck cab still sees a beam on the trailer
static const float LFPG_LASER_VEHICLE_BOX_MARGIN_M = 0.1; // inflate vehicle collision box; shortened beam ends on the hull

// ---- Momentary pulse duration (shared by PushButton, SwitchRemote) ----
static const int LFPG_BUTTON_PULSE_MS = 2000;

// ---- Telemetry (v0.7.13 — Sprint 2.5, G1/G5) ----
// Interval between telemetry log dumps (ms).
// 5000ms = every 5 seconds when active. Low overhead: only increments counters per-frame,
// dumps on interval, then resets. No allocations.
static const float LFPG_TELEM_INTERVAL_MS = 5000.0;

// ---- Logging ----
static const string LFPG_LOG_PREFIX = "[LF_PowerGrid] ";
static const bool   LFPG_LOG_ENABLED  = true;
static const int    LFPG_LOG_LEVEL    = 1;
// v0.7.33 (A4-2/3): Default to false in production. Set true only for debug.
// When false, ServerEcho calls (~15 in CableRenderer hot path) are no-ops.
// Controlled at compile-time — no runtime branch cost when false.
static const bool   LFPG_DIAG_ENABLED = false;
static const bool   LFPG_PERFDIAG_ENABLED = false;
// R-01..R-05 in-game measurement (issue #78). Default OFF: one boolean
// per probe call site, no persistence/RPC/settings. Set true only on a
// debug server, then read RPT lines prefixed LFPG_PERF.
static const bool   LFPG_PERF_PROBE = false;
static const int    LFPG_PERF_PROBE_SUMMARY_MS = 5000;

// ---- Device types (Sprint 4.1) ----
// Determines node behavior in the electrical graph and future propagation.
enum LFPG_DeviceType
{
    UNKNOWN     = 0,   // Fallback — not classified
    SOURCE      = 1,   // Generates energy (generators)
    CONSUMER    = 2,   // Consumes energy (lamps, appliances)
    PASSTHROUGH = 3,   // Retransmits energy (splitter, future switch/fuse)
    CAMERA      = 4    // v0.9.0: security camera (future BFS filter)
};

// ---- Dirty reason masks (Sprint 4.2, active + differentiated) ----
// Bitwise masks for LFPG_ElecNode.m_DirtyMask.
// ProcessDirtyQueue uses these to optimize evaluation per node:
// TOPOLOGY: graph structure changed (wire added/removed) → full re-evaluation
// INPUT:    upstream power delivery changed → re-evaluate inputs from neighbors
// INTERNAL: device-local state changed (source toggled) →
//           sources skip input eval; non-sources treated as INPUT
static const int LFPG_DIRTY_TOPOLOGY = 1;
static const int LFPG_DIRTY_INPUT    = 2;
static const int LFPG_DIRTY_INTERNAL = 4;

// ---- Edge flags (v1.0: simplified to ENABLED only) ----
// v1.0: OVERLOADED and BROWNOUT removed — overload is per-node (m_Overloaded bool),
// not per-edge. All-off policy: if demand > available, ALL downstream gets 0.
static const int LFPG_EDGE_ENABLED    = 1;

// ---- Propagation budget (Sprint 4.2+4.3, active) ----
// ProcessDirtyQueue processes at most NODE_BUDGET nodes per tick.
// At 10Hz tick rate: 640 nodes/second throughput (steady-state).
static const int LFPG_PROPAGATE_NODE_BUDGET   = 64;

// ACTIVE (Sprint 4.3): Edge-level budget for inner loop of ProcessDirtyQueue.
// Limits total edges visited per tick to prevent hot-node fan-out spikes.
// Each incoming edge evaluation and each outgoing dirty-mark counts as 1 edge visit.
// At 10Hz: 2560 edges/second throughput (steady-state).
static const int LFPG_PROPAGATE_EDGE_BUDGET   = 256;

// ACTIVE (Sprint 4.2 S2b, H3): Higher budget during warmup / self-heal drain.
// Used by TickPropagation when m_WarmupActive is true (after startup, bulk cut, self-heal).
// Reduces convergence latency from ~seconds to ~hundreds of ms for medium networks.
// At 10Hz: 1280 nodes/second throughput during warmup.
static const int LFPG_PROPAGATE_WARMUP_BUDGET = 128;

// Sprint 4.3: Edge budget multiplier during warmup. Proportional to node budget ratio.
static const int LFPG_PROPAGATE_EDGE_WARMUP_BUDGET = 512;

// v0.7.26 (Audit 4): Dynamic budget scaling for large dirty queues.
// When remaining dirty queue > this threshold, edge budget is doubled
// temporarily to prevent propagation starvation ("phantom brownout").
// At 10Hz with 2x budget: 5120 edges/second burst throughput.
static const int LFPG_DYNAMIC_BUDGET_QUEUE_THRESHOLD = 128;

// ---- Cycle protection (Sprint 4.2, active) ----
// Max times a node can be re-enqueued within a single epoch (= one ProcessDirtyQueue call).
// Prevents infinite oscillation in feedback topologies.
// H7 note: "epoch" here means one tick-batch (one call to ProcessDirtyQueue),
// NOT a full propagation wave (which may span multiple ticks if queue > budget).
// Requeue counts are reset at the start of each new epoch (targeted, Sprint 4.3).
static const int LFPG_MAX_REQUEUE_PER_EPOCH = 5;

// v0.7.26 (Audit 4): Max nodes visited in cycle detection DFS.
// Prevents excessive traversal in very dense graphs (10k+ edges).
// If reached, conservatively returns true (cycle assumed) to reject the wire.
static const int LFPG_DFS_MAX_VISITED = 2048;

// v0.7.31 (Bloque B): Component Watchdog — per-subnet limits.
// MAX_NODES_PER_COMPONENT: max nodes in a single connected island/subnet.
// Prevents any one subnet from degrading server tick rate without
// blocking unrelated subnets from other players (fixes Audit2 #2).
// There is no limit on the whole server: the graph only walks the subnet it changes.
static const int LFPG_MAX_NODES_PER_COMPONENT = 256;

// v0.7.32 (Bloque C): Consumer Zombie Validation — periodic sweep constants.
// Tick interval between validation batches (ProcessDirtyQueue call count).
// Uses call count (not epoch) so validation fires even during idle periods.
// At 10Hz with 10-tick interval = ~1 second between batches.
// Full sweep of 200 nodes = ceil(200/32) x 1s = ~7 seconds.
static const int LFPG_CONSUMER_VALIDATE_TICK_INTERVAL = 10;

// Entity-resolution retries per round. At most one round every
// LFPG_CONSUMER_VALIDATE_TICK_INTERVAL ProcessDirtyQueue calls.
static const int LFPG_GATE_RETRY_PER_CALL = 4;

// Nodes checked per validation invocation.
// 32 nodes x avg 2 incoming edges = ~64 edge checks per batch. Negligible.
static const int LFPG_VALIDATE_BATCH_SIZE = 32;

// ---- Propagation epsilon (Sprint 4.2, active) ----
// Power changes smaller than epsilon do not propagate downstream.
// Prevents cascading updates from floating point noise.
static const float LFPG_PROPAGATION_EPSILON = 0.001;

// v2.1: Minimum demand for a gated PASSTHROUGH whose gate is closed.
// Used in AllocateOutput cold-start to replace m_MaxOutput inflation.
// Must be > LFPG_PROPAGATION_EPSILON so power reaches the device,
// allowing gate condition re-evaluation when upstream sends power.
// Small enough to never cause overload on any source (min 50 u/s).
static const float LFPG_GATE_PROBE_DEMAND = 1.0;

// ---- Propagation tick interval (Sprint 4.2) ----
// Milliseconds between ProcessDirtyQueue calls. 100ms = 10Hz.
static const float LFPG_PROPAGATE_TICK_MS = 100.0;

// ---- Dirty queue compaction (Sprint 4.2 S2, H4) ----
// Head-index approach: entries are consumed from the front via m_DirtyQueueHead.
// Physical compaction only occurs when head exceeds this threshold and at least
// as many entries were consumed as are pending, so a long queue is not copied over and over.
// Prevents per-tick array copies while bounding memory growth.
static const int LFPG_DIRTY_QUEUE_COMPACT_THRESHOLD = 128;

// ---- Graph limits (Sprint 4.1, audit fix in 4.2) ----
// MAX_FANOUT_PER_PORT: max wires per output port (1 = point-to-point).
// MAX_EDGES_PER_NODE: total edges (in + out) per node.
// Sprint 4.2 fix (Audit #1): AddEdgeInternal now checks BOTH
// outgoing count on source AND incoming count on target.
static const int LFPG_MAX_FANOUT_PER_PORT = 1;
static const int LFPG_MAX_EDGES_PER_NODE  = 12;

// ---- Sprint 4.3: Load telemetry ----
// Interval for per-component load telemetry logging (ms).
// Only logs when load changes exceed this delta since last log.
static const float LFPG_LOAD_TELEM_DELTA = 0.05;

static const string LFPG_VERSION_STR = "1.3.1";

// =========================================================
// Constants that were previously missing definitions.
// v0.7.28 (Refactor): Consolidated all implicitly-used constants.
// =========================================================

// ---- Wire construction (alias for segment limit) ----
static const float LFPG_MAX_SEGMENT_LEN_M    = 50.0;   // max segment length between waypoints
static const float LFPG_NEAR_LIMIT_RATIO     = 0.80;   // 80% threshold for length warnings

// ---- Per-player quotas ----
static const int   LFPG_MAX_WIRES_PER_PLAYER = 128;    // global per-player wire cap

// ---- RPC rate limiting ----
static const float LFPG_RPC_COOLDOWN_S       = 0.5;    // seconds between player RPC actions
static const float LFPG_DEVICE_SYNC_COOLDOWN_S = 30.0;  // v0.7.35 D1: client-side cooldown per device sync request
static const int   LFPG_DEVICE_SYNC_BATCH_DEBOUNCE_MS = 200;
static const int   LFPG_DEVICE_SYNC_CHUNK_SPACING_MS = 150;
static const int   LFPG_DEVICE_SYNC_BATCH_MAX = 16;     // devices answered in one server frame
static const float LFPG_DEVICE_SYNC_RATE_S = 0.1;       // seconds between batches of one player, on average
static const float LFPG_DEVICE_SYNC_BURST_S = 0.5;      // batches the network delivers together are not lost
static const int   LFPG_WIRE_DELTA_MAX_ENTRIES = 64;

// ---- Client repaint after stream-in ----
// The engine puts the config materials back shortly after the first sync of a device (0.1 s measured on LAN).
static const int   LFPG_STREAM_IN_REPAINT_MS = 1000;
static const int   LFPG_STREAM_IN_REPAINT_LATE_MS = 5000;

// ---- Culling and visibility ----
static const float LFPG_CULL_DISTANCE_M      = 50.0;   // max render distance for cables
static const float LFPG_CULL_TICK_S          = 2.0;    // seconds between culling rechecks
static const float LFPG_DEVICE_BUBBLE_M      = 25.0;   // device proximity bubble (server settings default)
static const float LFPG_INTERACT_DIST_M      = 5.0;    // max interaction raycast distance

// ---- Alpha fade ----
static const float LFPG_ALPHA_FADE_START_M   = 35.0;   // distance at which alpha fade begins
static const float LFPG_ALPHA_MIN_THRESHOLD  = 0.02;   // v0.7.38 (M1): skip wire if alpha below this
static const float LFPG_OCC_ALPHA_MIN        = 0.15;   // v0.7.38 (M1): min alpha for occluded wires (ghost)
static const float LFPG_OCC_HIT_MARGIN_M     = 0.10;   // v0.9.2 (M1): occlusion hit margin between camera→surface and cable sample
static const float LFPG_OCC_HIT_MARGIN_WALL_M = 0.25;  // v0.8.x (Fix 3): enhanced margin for short wall-mounted cables. Tolerates wall thickness up to ~0.45m combined with pullback.
static const float LFPG_OCC_SHORT_WIRE_RADIUS_M = 3.0; // v0.8.x (Fix 3): bounding sphere radius threshold. Cables below this use MARGIN_WALL instead of standard margin.
static const float LFPG_OCC_DEVICE_RADIUS_M   = 0.50;  // v0.8.x (Fix 2): device proximity guard. Hits within this distance of either endpoint are treated as device-model self-occlusion.

// ---- Screen margins (v0.7.38 M1) ----
// Margin around screen bounds for Cohen-Sutherland clipping.
// Only needs to cover half the max line width + shadow offset
// (DEPTH_WIDTH_MAX/2 + max shadow offset ≈ 4px) to prevent popping.
// 30px is generous. Previous values (0.25 / 200px) caused visible
// edge artifacts when extreme projections clipped to the margin boundary.
static const float LFPG_SCREEN_MARGIN_RATIO  = 0.03;   // margin as fraction of screen height
static const float LFPG_SCREEN_MARGIN_MIN_PX = 30.0;   // minimum margin in pixels
static const float LFPG_ULTRA_LOD_MARGIN_RATIO = 0.03;  // ultra-LOD margin as fraction of screen height

// ---- Surface clamp ----
static const float LFPG_SURFACE_CLAMP_M      = 0.02;   // v0.7.38 (M1): waypoint min offset above terrain
static const float LFPG_PORT_CLAMP_M         = 0.01;   // same for the two ends, which must reach connectors at ground level

// ---- Player screen-space occlusion (v0.7.38) ----
// Segments behind the player model are alpha-faded so cables don't
// draw on top of the character in 3rd-person view.
// Per-frame cost: 2 GetScreenPos + a few float ops.
// Per-segment cost: 1 line-vs-rect test (~6 float ops) for segments behind player.
static const float LFPG_PLOCC_ALPHA          = 0.08;   // alpha for segments behind player (near-invisible)
static const float LFPG_PLOCC_3P_MIN_DIST    = 0.5;    // cam-to-player dist threshold for 3P detection (m)
static const float LFPG_PLOCC_3P_MIN_DIST_SQ = 0.25;   // squared (avoid per-frame multiply)
static const float LFPG_PLOCC_HEAD_OFFSET_Y  = 1.75;   // Y offset from feet to head (m)
static const float LFPG_PLOCC_WIDTH_RATIO    = 0.38;   // player screen width as fraction of screen height
static const float LFPG_PLOCC_PAD_RATIO      = 0.08;   // vertical padding as fraction of projected height
static const float LFPG_PLOCC_DEPTH_MARGIN   = 0.3;    // Z margin to avoid fading cables at same depth (m)

// ---- LOD alias ----
// v0.7.38 (M2): LOD_MID_M alias removed. Use LFPG_LOD_MEDIUM_M directly.

// ---- Cable visual widths ----
static const float LFPG_CABLE_WIDTH          = 2.0;    // base cable line width (px)
static const float LFPG_DEPTH_WIDTH_MIN      = 1.0;    // min depth-scaled width
static const float LFPG_DEPTH_WIDTH_MAX      = 4.0;    // max depth-scaled width
static const float LFPG_DEPTH_WIDTH_REF      = 20.0;   // reference distance for depth scaling

// v4.5: Width multiplier when player is NOT holding CableReel or Pliers.
// Cables are drawn thinner so they're less intrusive during normal gameplay.
// 0.5 = half width. Applied to both regular and ultra-LOD paths.
static const float LFPG_NO_REEL_WIDTH_MULT   = 0.5;

// ---- Cable shadow ----
static const int   LFPG_SHADOW_COLOR         = 0x40000000;  // semi-transparent black
// v0.7.38: Directional shadow offset (simulates light from upper-left).
// Shadow is drawn at cable width (not wider) but displaced down-right.
// Ratios are multiplied by depthWidth per-segment so the shadow
// stays proportional at all distances (0.25 × 4px = 1px close,
// 0.25 × 1px = 0.25px far — shadow hugs the cable).
static const float LFPG_SHADOW_OFS_X_RATIO  = 0.25;   // horizontal offset as fraction of depthWidth
static const float LFPG_SHADOW_OFS_Y_RATIO  = 0.5;    // vertical offset as fraction of depthWidth

// ---- Highlight / hover ----
static const int   LFPG_HIGHLIGHT_ALPHA      = 0x60;   // alpha for highlight overlay
static const float LFPG_HIGHLIGHT_WIDTH_SUB  = 1.0;    // width subtracted for inner glow

// ---- Endcap (port indicators) ----
static const float LFPG_ENDCAP_SIZE          = 4.0;    // base endcap size (px)
static const float LFPG_ENDCAP_SIZE_MIN      = 2.0;    // min endcap size at distance
static const float LFPG_ENDCAP_SIZE_MAX      = 8.0;    // max endcap size up close
static const float LFPG_ENDCAP_WIDTH         = 2.0;    // endcap stroke width

// ---- Joint (waypoint indicators) ----
static const float LFPG_JOINT_SIZE           = 3.0;    // base joint size (px)
static const float LFPG_JOINT_SIZE_MIN       = 2.0;    // min joint size at distance
static const float LFPG_JOINT_SIZE_MAX       = 6.0;    // max joint size up close
static const int   LFPG_CABLE_DECORATOR_BUDGET = 64;  // endcaps + joints per frame

// ---- Retry system ----
static const int   LFPG_RETRY_MAX            = 5;      // max retry attempts for deferred wires
static const float LFPG_RETRY_TICK_S         = 2.0;    // seconds between retry passes
static const int   LFPG_RETRY_BUILDS_PER_FRAME = 4;    // queued wires built per frame during a pass
static const float LFPG_RETRY_BUDGET_TTL_S   = 60.0;   // v0.7.38 (M11): TTL for BUDGET retries

// ---- Reconciliation system (v0.7.38, Audit #1 mitigation) ----
// Interval for periodic cable reconciliation on client.
// Detects wires that exhausted retry attempts but whose entities
// have since become available. Re-inserts into retry queue.
// 60s = low overhead (O(wires) scan, no raycasts, no entity resolution).
static const int   LFPG_RECONCILE_TICK_MS    = 60000;  // 60 seconds

// ---- Wiring session timeout (v0.7.33, Fix #14) ----
// Maximum duration a wiring session can remain active (ms).
// Auto-cancels to prevent stuck sessions from disconnect, alt-tab, etc.
// 120s generous enough for complex multi-waypoint routes.
static const float LFPG_WIRING_SESSION_TIMEOUT_MS = 120000.0;

// ---- Centralized position polling (v0.7.30, Audit 1+2 closure) ----
// Single global timer in NetworkManager replaces N per-device timers.
// Round-robin batching: processes BATCH_SIZE devices per tick.
// Full cycle latency: (tracked_devices / BATCH_SIZE) * TICK_MS.
// Example: 200 wired devices, batch 32, tick 500ms → 3.1s max latency.
static const int   LFPG_MOVE_DETECT_TICK_MS      = 500;    // tick frequency (ms)
static const int   LFPG_MOVE_DETECT_BATCH_SIZE   = 32;     // devices per tick
static const float LFPG_MOVE_DETECT_THRESHOLD_M  = 0.3;    // drift threshold (meters)
static const float LFPG_MOVE_DETECT_THRESHOLD_SQ = 0.09;   // 0.3² pre-computed (avoids sqrt)

// ---- Cable reel type string (Sprint 5) ----
// Used by DeviceInspector and WiringClient to check held item.
static const string LFPG_CABLE_REEL_TYPE = "LFPG_CableReel";

// ---- Device Inspector UI (Sprint 5, v0.8.0) ----
static const float LFPG_INSPECT_PANEL_W          = 300.0;   // panel width (px)
static const float LFPG_INSPECT_PANEL_BASE_H     = 115.0;   // base height without wires
static const float LFPG_INSPECT_WIRE_ROW_H       = 16.0;    // height per wire slot
static const float LFPG_INSPECT_PANEL_PAD         = 12.0;    // bottom padding
static const int   LFPG_INSPECT_MAX_WIRES         = 8;       // layout slots Wire0..Wire7
static const float LFPG_INSPECT_HEADER_H          = 48.0;    // header bar height
static const float LFPG_INSPECT_COMPACT_H         = 102.0;   // collapsed height (0 wires confirmed)
static const float LFPG_INSPECT_ACCENT_W          = 3.0;     // left accent bar width
static const float LFPG_INSPECT_OFFSET_X          = 45.0;    // px right of device screen pos
static const float LFPG_INSPECT_OFFSET_Y          = -60.0;   // px above device screen pos
static const float LFPG_INSPECT_SCREEN_MARGIN     = 10.0;    // min px from screen edge
static const float LFPG_INSPECT_WORLD_Y_OFFSET    = 1.2;     // metres above device origin
static const float LFPG_INSPECT_REFRESH_MS        = 500.0;   // SyncVar refresh (2Hz)
static const float LFPG_INSPECT_RPC_COOLDOWN_MS   = 1000.0;  // min ms between RPCs
static const float LFPG_INSPECT_POS_LERP          = 0.18;    // position smoothing factor
static const float LFPG_INSPECT_FLIP_HYSTERESIS   = 20.0;    // px deadband for L/R flip

// ---- Sprint 5: PT-Chain diagnostic flag (Bug 1 investigation) ----
// When true, enables detailed logging for PASSTHROUGH chain propagation.
// Search RPT for "[PT-CHAIN]" lines. Set false for production.
static const bool LFPG_DIAG_PT_CHAIN = false;

// ---- v0.8.0: Centralized Solar Timer ----
// Moved from LFPG_SolarPanel per-panel constants to shared defines.
// NetworkManager runs a single timer that updates all solar panels atomically.
static const int   LFPG_SOLAR_CHECK_MS   = 15000;  // check interval (ms)
static const int   LFPG_SOLAR_UPDATES_PER_TICK = 16;  // panels switched per scheduler tick at dawn and dusk
static const int   LFPG_SOLAR_DAWN_HOUR  = 6;      // daylight start hour
static const int   LFPG_SOLAR_DUSK_HOUR  = 20;     // daylight end hour

// ---- v0.9.1: Monitor PASSTHROUGH ----
// Throughput cap = 4 cameras x 15 u/s + 10 u/s self-consumption.
static const float LFPG_MONITOR_THROUGHPUT   = 70.0;   // u/s max output capacity
static const float LFPG_MONITOR_CONSUMPTION  = 10.0;   // u/s self-consumption
static const int   LFPG_MONITOR_MAX_CAMERAS  = 4;      // Sprint B: max cameras per monitor (= OUT ports)
static const int   LFPG_MONITOR_MAX_OUTPUTS  = 4;      // output ports (output_1..4)

// ---- v1.1.0: Water Pump ----
static const int   LFPG_PUMP_CHECK_MS                = 60000;     // Timer interval (ms) — checks tablets + tank
static const float LFPG_PUMP_FILTER_INTERVAL_MS      = 1800000.0; // 30 min in ms (degrade 1 qty unit per interval → 2%/h → 50h total)
static const float LFPG_PUMP_TANK_MAX                = 50.0;      // Max tank capacity (L)
static const float LFPG_PUMP_TANK_FILL_PER_HOUR      = 2.0;       // L per REAL hour (not in-game)
static const float LFPG_PUMP_TANK_DRINK_COST         = 0.25;      // L consumed per sip from tank
static const float LFPG_PUMP_TANK_FILL_COST          = 0.5;       // L consumed per fill cycle from tank
static const float LFPG_PUMP_TANK_WASH_COST          = 0.5;       // L consumed per hand wash from tank
static const float LFPG_PUMP_CONSUMPTION             = 50.0;      // u/s LFPG self-consumption
static const float LFPG_PUMP_CAPACITY                = 100.0;     // u/s max throughput cap (50 self + 50 downstream)
static const int   LFPG_PUMP_UPGRADE_PLATES          = 10;        // MetalPlate required for T1->T2
static const int   LFPG_PUMP_UPGRADE_NAILS           = 50;        // Nails required for T1->T2

// ---- Water Pump Tank HUD (client-side, Sprint W3) ----
static const int    LFPG_TANK_HUD_COLOR_CLEAN        = 0xFF3399FF;  // blue (clean water)
static const int    LFPG_TANK_HUD_COLOR_RIVER        = 0xFF88AA44;  // brown-green (river water)
static const int    LFPG_TANK_HUD_COLOR_EMPTY        = 0xFF555555;  // grey (empty)
static const float  LFPG_TANK_HUD_BAR_W_BASE         = 200.0;      // bar width at 1080p
static const float  LFPG_TANK_HUD_BAR_H_BASE         = 16.0;       // bar height at 1080p

// ---- Water Pump Sound ----
static const string LFPG_PUMP_LOOP_SOUNDSET           = "LFPG_WaterPump_Loop_SoundSet";
static const string LFPG_PUMP_WATER_SOUNDSET           = "LFPG_WaterPump_Water_SoundSet";

// ---- v1.2.0: Furnace (Incinerator SOURCE) ----
static const float LFPG_FURNACE_CAPACITY              = 50.0;    // u/s output while burning
static const int   LFPG_FURNACE_MAX_FUEL              = 2880;    // max fuel squares (= 1 day at 1/30s)
static const int   LFPG_FURNACE_BURN_INTERVAL_MS      = 30000;   // 30 seconds between burns
// LFPG_FURNACE_POLL_MS removed in v4.1 (absorbed into LFPG_TickSimpleDevices)
static const string LFPG_FURNACE_LOOP_SOUNDSET         = "LFPG_Furnace_Loop_SoundSet";

// ---- v1.5.1: Searchlight (CONSUMER, grab system) ----
static const float LFPG_SEARCHLIGHT_CONSUMPTION       = 25.0;    // u/s
static const float LFPG_SEARCHLIGHT_PITCH_MIN         = -90.0;   // degrees (scroll down)
static const float LFPG_SEARCHLIGHT_PITCH_MAX         = 90.0;    // degrees (scroll up)
static const float LFPG_SEARCHLIGHT_SCROLL_STEP       = 1.0;     // degrees per scroll tick
static const float LFPG_SEARCHLIGHT_RPC_THROTTLE_MS   = 150.0;   // ms between aim RPCs
static const float LFPG_SEARCHLIGHT_HEARTBEAT_MS      = 2000.0;  // ms between activity heartbeats
static const int   LFPG_SEARCHLIGHT_LEASE_MS          = 10000;   // server activity lease
static const float LFPG_SEARCHLIGHT_AIM_DEADZONE_DEG  = 0.25;    // client send threshold
static const float LFPG_SEARCHLIGHT_SPLASH_RAYCAST_MS = 500.0;   // server physics cadence
static const float LFPG_SEARCHLIGHT_GRAB_RADIUS_M     = 2.5;     // auto-exit distance
// Server AIM limiter. MUST stay below LFPG_SEARCHLIGHT_RPC_THROTTLE_MS (150 ms):
// two distinct clocks; the client accumulator advances per frame so a legitimate
// packet can arrive at 149 ms. A 0.150 s cooldown would stutter the beam.
static const float LFPG_SEARCHLIGHT_AIM_COOLDOWN_S    = 0.120;
// Caps cached CCTV list re-send. Identification stays free (STOP-SESSION-01);
// the client does not auto-retry, so 1 s does not block recovery.
static const float LFPG_CCTV_REPLAY_COOLDOWN_S        = 1.0;
// CCTV AIM is coalesced on the client (key-up / cycle / exit), not streamed
// per frame. 50 ms is a flood cap, below human WASD key-up cadence.
// Kind 1 (final) skips this bucket for one changing final after each
// accepted ordinary AIM for that camera. Extra finals share the 50 ms
// bucket and can be dropped. A final that does not change stored yaw/pitch
// does not spend that token. Server-initiated teardown (power, timeout,
// death) and disconnect ForceCleanup drop a still-pending ordinary.
static const float LFPG_CCTV_AIM_COOLDOWN_S           = 0.050;
static const int   LFPG_CCTV_AIM_KIND_ORDINARY        = 0;
static const int   LFPG_CCTV_AIM_KIND_FINAL           = 1;
static const float LFPG_CCTV_YAW_LIMIT                = 90.0;
static const float LFPG_CCTV_PITCH_LIMIT              = 45.0;
static const float LFPG_SEARCHLIGHT_SPLASH_RANGE_M    = 100.0;   // server raycast range
static const float LFPG_SEARCHLIGHT_SHADOW_MAX_M      = 60.0;
static const float LFPG_SEARCHLIGHT_FULL_M            = 120.0;

// =========================================================
// v2.0: BATTERY constants (energy storage devices)
// =========================================================
// LFPG_BATTERY_TICK_MS removed in v4.1 (absorbed into LFPG_TickSimpleDevices)
static const float LFPG_BATTERY_DISCHARGE_OFF_PCT     = 0.01;     // 1% — disable discharge below this
static const float LFPG_BATTERY_DISCHARGE_ON_PCT      = 0.05;     // 5% — re-enable discharge above this
static const float LFPG_BATTERY_SELF_DISCHARGE_RATE   = 0.0005;   // 0.05% per hour idle drain
static const float LFPG_BATTERY_SYNC_THRESHOLD_PCT    = 0.01;     // 1% delta for SyncVar update

// Tier 1: Small (portable backup)
static const float LFPG_BATTERY_SMALL_CAPACITY        = 2000.0;   // max stored energy (u)
static const float LFPG_BATTERY_SMALL_CHARGE_RATE     = 30.0;     // max charge rate (u/s)
static const float LFPG_BATTERY_SMALL_DISCHARGE_RATE  = 40.0;     // max discharge rate (u/s)
static const float LFPG_BATTERY_SMALL_EFFICIENCY      = 0.92;     // charge roundtrip efficiency
static const float LFPG_BATTERY_SMALL_MAX_OUTPUT      = 60.0;     // max throughput (u/s)

// Tier 2: Medium (base standard)
static const float LFPG_BATTERY_MEDIUM_CAPACITY       = 720000.0;
static const float LFPG_BATTERY_MEDIUM_CHARGE_RATE    = 50.0;
static const float LFPG_BATTERY_MEDIUM_DISCHARGE_RATE = 70.0;
static const float LFPG_BATTERY_MEDIUM_EFFICIENCY     = 0.90;
static const float LFPG_BATTERY_MEDIUM_MAX_OUTPUT     = 120.0;

// Tier 3: Large (industrial grid bank)
static const float LFPG_BATTERY_LARGE_CAPACITY        = 3600000.0;
static const float LFPG_BATTERY_LARGE_CHARGE_RATE     = 80.0;
static const float LFPG_BATTERY_LARGE_DISCHARGE_RATE  = 120.0;
static const float LFPG_BATTERY_LARGE_EFFICIENCY      = 0.88;
static const float LFPG_BATTERY_LARGE_MAX_OUTPUT      = 200.0;

// =========================================================
// v3.0: INTERCOM / RF BROADCASTER constants (Sprint 2+)
// Note: RVMAT paths, consumption, and HS indices are in LFPG_Intercom.c
// =========================================================
static const float LFPG_INTERCOM_TOGGLE_INPUT_MIN      = 20.0;    // u/s minimum on input_toggle
static const float LFPG_INTERCOM_RF_RANGE              = 50.0;    // metres RF toggle radius
static const float LFPG_INTERCOM_RF_RANGE_SQ           = 2500.0;  // 50^2 pre-computed
static const int   LFPG_INTERCOM_RF_COOLDOWN_MS        = 2000;    // ms between RF toggles
static const int   LFPG_INTERCOM_INSTALL_TIME_MS       = 5000;    // ms for mic install action
static const int   LFPG_INTERCOM_FREQ_COUNT            = 7;       // vanilla frequency count
// LFPG_INTERCOM_TOGGLE_TICK_MS, LFPG_FRIDGE_TICK_MS, LFPG_DC_TICK_MS removed in v4.1
// (absorbed into LFPG_TickSimpleDevices)

// =========================================================
// v4.0: DOOR CONTROLLER constants
// =========================================================
static const float LFPG_DC_PLAYER_NEAR_RADIUS_M       = 50.0;

// =========================================================
// v5.0: SPRINKLER constants (CONSUMER, water delivery)
// =========================================================
static const float  LFPG_SPRINKLER_CONSUMPTION         = 5.0;       // u/s electrical
static const float  LFPG_SPRINKLER_RADIUS              = 4.0;       // metres effect radius
static const float  LFPG_SPRINKLER_DRAIN_PER_HOUR      = 1.0;       // L/hour in-game from T2 tank
static const float  LFPG_SPRINKLER_WATER_AMOUNT         = 50.0;      // water per slot per tick (TUNABLE)
static const float  LFPG_SPRINKLER_WET_AMOUNT           = 0.05;      // wetness per tick to items/clothing (TUNABLE)
static const string LFPG_SPRINKLER_LOOP_SOUNDSET        = "LFPG_Sprinkler_Loop_SoundSet";
