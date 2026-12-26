// Shared layout and helpers for the GPU cockpit canopy droplet compute passes (#1148).
// Mirrors mech3::CanopyField (src/mech3/world_rain.cpp) on device-local buffers.

const uint K_CANOPY_WIDTH = 768u;
const uint K_RENDER_SCALE = 2u;
const uint K_MAX_DROPS = 4000u;
const uint K_DROP_CAPACITY = 4608u;
const uint K_CELL_SIZE = 16u;
const uint K_GRID_COLS = 48u;
const uint K_MAX_GRID_ROWS = 40u;
const uint K_MAX_GRID_CELLS = 1920u;
const uint K_CELL_MAX_DROPS = 32u;
const uint K_HIST_BINS = 64u;
const float K_FILM_FIXED_SCALE = 65536.0;
const float K_BEAD_RADIUS_RANGE = 24.0;

// Physics constants matching mech3/world_rain.cpp.
const float K_MIST_PER_SECOND = 1800.0;
const float K_DROPS_PER_SECOND = 80.0;
const float K_RUN_RADIUS = 3.0;
const float K_RUN_RADIUS_SPREAD = 1.2;
const float K_STOP_RADIUS = 2.2;
const float K_RUN_SPEED = 30.0;
const float K_RUN_RESPONSE = 0.2;
const float K_LOSS_PER_PIXEL = 0.008;
const float K_BEAD_SPACING = 5.0;
const float K_FILM_LIFE = 7.0;
const float K_DRY_RATE = 0.08;
const float K_AIRFLOW_START = 6.0;
const float K_AIRFLOW_PUSH = 0.6;
const float K_TURN_PUSH = 8.0;

// Sub-pass modes for canopy_sim.comp.
const uint K_PASS_CLEAR_GRID = 0u;
const uint K_PASS_SPAWN = 1u;
const uint K_PASS_BIN_CENTER = 2u;
const uint K_PASS_MERGE_FIND = 3u;
const uint K_PASS_MERGE_APPLY = 4u;
const uint K_PASS_MOVE = 5u;
const uint K_PASS_PREP_RENDER_GRID = 6u;
const uint K_PASS_CAP_AND_BIN_RENDER = 7u;
const uint K_PASS_COPY_BACK = 8u;

struct CanopyDrop {
    float x;
    float y;
    float r;
    float vx;
    float vy;
    float travel;
    uint seed;
    uint flags;  // bit 0: running
};

layout(push_constant) uniform CanopyPush {
    float dt;
    float rain;
    float speed;
    float turn;
    uint field_w;
    uint field_h;
    uint grid_cols;
    uint grid_rows;
    uint seed;
    uint step_index;
    uint reset;
    uint pass_mode;
} pc;

layout(std430, set = 0, binding = 0) buffer CanopyDropsA {
    CanopyDrop drops[4608];
} dropsA_buf;

layout(std430, set = 0, binding = 1) buffer CanopyDropsB {
    CanopyDrop drops[4608];
} dropsB_buf;

layout(std430, set = 0, binding = 2) buffer CanopyScratch {
    uint count;
    uint next_count;
    uint cut_bin;
    uint cut_allow;
    uint cut_taken;
    uint pad0;
    uint pad1;
    uint pad2;
    uint hist[64];
    int merge_target[4608];
    uint cell_counts[1920];
    uint cell_indices[61440];
} scratch;

layout(std430, set = 0, binding = 3) buffer CanopyFilm {
    uint film[];
} film_buf;

uint canopy_hash(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float canopy_rand(inout uint state) {
    state = canopy_hash(state);
    return float(state >> 8u) * (1.0 / 16777216.0);
}

void canopy_stamp_film(float x, float y, float radius, float amount) {
    int x0 = max(0, int(floor(x - radius)));
    int x1 = min(int(pc.field_w) - 1, int(floor(x + radius)));
    int y0 = max(0, int(floor(y - radius)));
    int y1 = min(int(pc.field_h) - 1, int(floor(y + radius)));
    float inv_r2 = 1.0 / max(radius * radius, 0.25);
    for (int py = y0; py <= y1; ++py) {
        for (int px = x0; px <= x1; ++px) {
            float dx = float(px) + 0.5 - x;
            float dy = float(py) + 0.5 - y;
            float fall = 1.0 - (dx * dx + dy * dy) * inv_r2;
            if (fall <= 0.0) continue;
            uint add_val = uint(amount * fall * K_FILM_FIXED_SCALE + 0.5);
            if (add_val > 0u) {
                uint idx = uint(py) * pc.field_w + uint(px);
                atomicAdd(film_buf.film[idx], add_val);
            }
        }
    }
}
