/* Neo-Arcade Top Gear mechanics module.
 * Isolated behind neo_arcade_mode=1 in bbport.ini (BB_CONFIG) or BB_NEO_ARCADE=1.
 * When disabled (default 0), tick() returns immediately and speed_scale() returns 1.0f.
 *
 * Reads CTR:NF v1.21 (USA/EU) native racer telemetry:
 *   racer_manager: [image + 0x2ad4b70] + 0x10 (igVector: +0xc count, +0x20 items)
 *   CRacer: +0x10 player handle, +0x20 kart entity handle, +0x40 AI flag,
 *           +0x44 track ratio (0..1), +0x48 spline distance, +0x4c lap,
 *           +0x8c finished flag, +0xb0 local-control flag.
 *   Entity: +0x60/+0x64 planar velocity (vx, vy).
 *   EU 1.21 text functions sit 0x10 lower than USA 1.21; data offsets match. */

#define _GNU_SOURCE
#include "runtime_neo_arcade.h"
#include "runtime.h"
#include "gpu/bbgpu.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

extern float rr_race_clock(void);

#define MAX_RACERS 8
#define NITRO_COOLDOWN_SEC 0.5f
#define LOW_FUEL_THRESHOLD 20.0f
#define NITRO_MIN_FUEL 5.0f
#define REF_SPEED 2000.0f

/* PlayStation Pad BTN_* bits (must match src/runtime_pad.c). */
enum {
    NA_BTN_L3       = 0x2u,
    NA_BTN_R3       = 0x4u,
    NA_BTN_L2       = 0x100u,
    NA_BTN_R2       = 0x200u,
    NA_BTN_L1       = 0x400u,
    NA_BTN_R1       = 0x800u,
    NA_BTN_TRIANGLE = 0x1000u,
    NA_BTN_CIRCLE   = 0x2000u,
    NA_BTN_CROSS    = 0x4000u,
    NA_BTN_SQUARE   = 0x8000u,
    NA_BTN_TOUCHPAD = 0x100000u,
};

typedef void (ABI *NaResolveHandle)(void **);
typedef void (ABI *NaPlaySound)(void *, const char *, void **, void **);

typedef struct NeoArcadeConfig {
    int enabled;
    uint32_t nitro_mask;
    int nitro_max_charges;
    float nitro_duration;
    float nitro_scale;
    float fuel_burn;
    float nitro_burn_mult;
    float empty_scale;
    float pit_min;
    float pit_max;
    float pit_refuel_rate;
    int pit_nitro_refill;
} NeoArcadeConfig;

static NaResolveHandle resolve_handle;
static NaPlaySound play_sound;
static void **racer_manager;
static int installed;
static int game_eu;

static NeoArcadeConfig cfg;
static int cfg_loaded;
static time_t cfg_last_check;
static time_t cfg_mtime;
static long long cfg_size = -1;

/* Per-race state (game thread only). */
static void *race_seen;
static void *racer_seen;
static float clock_seen;
static float fuel = 100.0f;
static int nitro_charges;
static float nitro_timer;
static float nitro_cooldown;
static int fuel_empty;
static int low_fuel_warned;
static int last_pit_lap = -1;
static int prev_lap;
static float prev_spline;
static uint32_t prev_buttons;

/* Cross-thread state for runtime_race_options.c speed scaling. */
static int active_enabled;
static void *local_entity;
static uint32_t applied_speed_scale_bits;

/* Thread-safe HUD snapshot for Fase 2 ImGui overlay. */
static pthread_mutex_t hud_lock = PTHREAD_MUTEX_INITIALIZER;
static NeoArcadeHudState hud_state;

static inline uint32_t float_to_bits(float v) {
    uint32_t b;
    memcpy(&b, &v, sizeof b);
    return b;
}

static inline float bits_to_float(uint32_t b) {
    float v;
    memcpy(&v, &b, sizeof v);
    return v;
}

static inline void *rd_ptr(const void *p, size_t off) {
    void *v;
    memcpy(&v, (const unsigned char *)p + off, sizeof v);
    return v;
}

static inline int rd_int(const void *p, size_t off) {
    int v;
    memcpy(&v, (const unsigned char *)p + off, sizeof v);
    return v;
}

static inline float rd_float(const void *p, size_t off) {
    float v;
    memcpy(&v, (const unsigned char *)p + off, sizeof v);
    return v;
}

static inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static int ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

static char *trim_whitespace(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static uint32_t parse_nitro_button(const char *name) {
    if (!name || !*name) return NA_BTN_L3;
    if (ascii_ieq(name, "l3"))       return NA_BTN_L3;
    if (ascii_ieq(name, "r3"))       return NA_BTN_R3;
    if (ascii_ieq(name, "l2"))       return NA_BTN_L2;
    if (ascii_ieq(name, "r2"))       return NA_BTN_R2;
    if (ascii_ieq(name, "l1"))       return NA_BTN_L1;
    if (ascii_ieq(name, "r1"))       return NA_BTN_R1;
    if (ascii_ieq(name, "triangle")) return NA_BTN_TRIANGLE;
    if (ascii_ieq(name, "circle"))   return NA_BTN_CIRCLE;
    if (ascii_ieq(name, "square"))   return NA_BTN_SQUARE;
    if (ascii_ieq(name, "touchpad")) return NA_BTN_TOUCHPAD;
    return NA_BTN_L3;
}

static void default_config(NeoArcadeConfig *out) {
    out->enabled           = 0;
    out->nitro_mask        = NA_BTN_L3;
    out->nitro_max_charges = 3;
    out->nitro_duration    = 2.5f;
    out->nitro_scale       = 1.30f;
    out->fuel_burn         = 1.60f;
    out->nitro_burn_mult   = 2.40f;
    out->empty_scale       = 0.45f;
    out->pit_min           = 0.96f;
    out->pit_max           = 0.04f;
    out->pit_refuel_rate   = 45.0f;
    out->pit_nitro_refill  = 1;
}

static void load_config(void) {
    NeoArcadeConfig fresh;
    default_config(&fresh);
    int saw_mode_key = 0;

    const char *path = getenv("BB_CONFIG");
    FILE *f = (path && *path) ? fopen(path, "r") : NULL;
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char *p = trim_whitespace(line);
            if (!*p || *p == '#' || *p == ';') continue;
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = '\0';
            char *key = trim_whitespace(p);
            char *val = trim_whitespace(eq + 1);
            if (strcmp(key, "neo_arcade_mode") == 0) {
                saw_mode_key = 1;
                fresh.enabled = atoi(val) != 0 ? 1 : 0;
            } else if (strcmp(key, "neo_arcade_nitro_btn") == 0) {
                fresh.nitro_mask = parse_nitro_button(val);
            } else if (strcmp(key, "neo_arcade_nitro_charges") == 0) {
                fresh.nitro_max_charges = clampi(atoi(val), 1, 10);
            } else if (strcmp(key, "neo_arcade_nitro_duration") == 0) {
                fresh.nitro_duration = clampf((float)atof(val), 0.5f, 10.0f);
            } else if (strcmp(key, "neo_arcade_nitro_scale") == 0) {
                fresh.nitro_scale = clampf((float)atof(val), 1.05f, 2.00f);
            } else if (strcmp(key, "neo_arcade_fuel_burn") == 0) {
                fresh.fuel_burn = clampf((float)atof(val), 0.1f, 20.0f);
            } else if (strcmp(key, "neo_arcade_nitro_burn_mult") == 0) {
                fresh.nitro_burn_mult = clampf((float)atof(val), 1.0f, 6.0f);
            } else if (strcmp(key, "neo_arcade_empty_scale") == 0) {
                fresh.empty_scale = clampf((float)atof(val), 0.20f, 0.90f);
            } else if (strcmp(key, "neo_arcade_pit_min") == 0) {
                fresh.pit_min = clampf((float)atof(val), 0.0f, 1.0f);
            } else if (strcmp(key, "neo_arcade_pit_max") == 0) {
                fresh.pit_max = clampf((float)atof(val), 0.0f, 1.0f);
            } else if (strcmp(key, "neo_arcade_pit_refuel_rate") == 0) {
                fresh.pit_refuel_rate = clampf((float)atof(val), 5.0f, 200.0f);
            } else if (strcmp(key, "neo_arcade_pit_nitro_refill") == 0) {
                fresh.pit_nitro_refill = clampi(atoi(val), 0, 10);
            }
        }
        fclose(f);
    }

    if (!saw_mode_key) {
        const char *env_mode = getenv("BB_NEO_ARCADE");
        if (env_mode && strcmp(env_mode, "1") == 0) {
            fresh.enabled = 1;
        }
    }

    const int changed = !cfg_loaded || memcmp(&cfg, &fresh, sizeof cfg) != 0;
    cfg = fresh;
    cfg_loaded = 1;
    if (changed) {
        printf("Neo-Arcade: mode=%d charges=%d dur=%.2fs scale=%.2f burn=%.2f%%/s "
               "nitro_mult=%.2f empty=%.2f pit=[%.2f..%.2f] refuel=%.1f%%/s refill=%d\n",
               cfg.enabled, cfg.nitro_max_charges, cfg.nitro_duration, cfg.nitro_scale,
               cfg.fuel_burn, cfg.nitro_burn_mult, cfg.empty_scale,
               cfg.pit_min, cfg.pit_max, cfg.pit_refuel_rate, cfg.pit_nitro_refill);
    }
}

static void refresh_config(void) {
    const time_t now = time(NULL);
    if (cfg_loaded && now == cfg_last_check) return;
    cfg_last_check = now;

    const char *path = getenv("BB_CONFIG");
    if (!path || !*path) {
        if (!cfg_loaded) load_config();
        return;
    }

    struct stat st;
    if (stat(path, &st) != 0) {
        if (!cfg_loaded) load_config();
        return;
    }

    const long long size = (long long)st.st_size;
    if (cfg_loaded && st.st_mtime == cfg_mtime && size == cfg_size) return;
    cfg_mtime = st.st_mtime;
    cfg_size = size;
    load_config();
}

static unsigned char *handle_object(void **slot) {
    for (int depth = 0; slot && depth < 16 && (uintptr_t)*slot >= 0x10000u; ++depth) {
        unsigned flags;
        memcpy(&flags, *slot, 4);
        if (flags & 0x10000000u) resolve_handle(slot);
        if (!*slot) return NULL;
        memcpy(&flags, *slot, 4);
        unsigned char *object = rd_ptr(*slot, 0x28);
        if (!(flags & 0x20000000u) || !object) return object;
        slot = (void **)(object + 0x10);
    }
    return NULL;
}

static int collect_racers(unsigned char ***items_out) {
    if (!racer_manager || !*racer_manager) return 0;
    void *list = rd_ptr(*racer_manager, 0x10);
    if (!list) return 0;
    const int count = rd_int(list, 0xc);
    unsigned char **items = rd_ptr(list, 0x20);
    if (!items || count < 1 || count > MAX_RACERS) return 0;
    *items_out = items;
    return count;
}

static unsigned char *find_local_human(unsigned char **items, int count) {
    for (int i = 0; i < count; ++i) {
        unsigned char *r = items[i];
        if (r && r[0xb0] && !r[0x40] && rd_ptr(r, 0x10)) {
            return r;
        }
    }
    return NULL;
}

static void publish_speed_state(int enabled, void *entity, float scale) {
    __atomic_store_n(&local_entity, entity, __ATOMIC_RELEASE);
    __atomic_store_n(&applied_speed_scale_bits, float_to_bits(scale), __ATOMIC_RELEASE);
    __atomic_store_n(&active_enabled, enabled, __ATOMIC_RELEASE);
}

static void publish_hud_state(const NeoArcadeHudState *state) {
    pthread_mutex_lock(&hud_lock);
    hud_state = *state;
    pthread_mutex_unlock(&hud_lock);
}

static void reset_race_state(void *items, unsigned char *racer, float game_clock,
                             int lap, float spline_dist) {
    race_seen       = items;
    racer_seen      = racer;
    clock_seen      = game_clock;
    fuel            = 100.0f;
    nitro_charges   = cfg.nitro_max_charges;
    nitro_timer     = 0.0f;
    nitro_cooldown  = 0.0f;
    fuel_empty      = 0;
    low_fuel_warned = 0;
    last_pit_lap    = -1;
    prev_lap        = lap;
    prev_spline     = spline_dist;
    prev_buttons    = 0u;
    printf("Neo-Arcade: race reset (fuel=100%%, nitro=%d/%d)\n",
           nitro_charges, cfg.nitro_max_charges);
}

int runtime_neo_arcade_start(unsigned char *image, size_t size) {
    static const unsigned char finish_prologue[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x54, 0x53, 0x48, 0x89, 0xf3
    };
    static const unsigned char std_prologue[] = {0x55, 0x48, 0x89, 0xe5};

    installed = 0;
    applied_speed_scale_bits = float_to_bits(1.0f);
    if (!image || size < 0x2ad4b78u) return 1;

    if (memcmp(image + 0xf351b0u, finish_prologue, sizeof finish_prologue) == 0) {
        game_eu = 0;
    } else if (memcmp(image + 0xf351a0u, finish_prologue, sizeof finish_prologue) == 0) {
        game_eu = 1;
    } else {
        puts("Neo-Arcade: unrecognized executable signature (expected USA/EU 1.21); mode disabled");
        return 1;
    }

    const size_t shift = game_eu ? 0x10u : 0u;
    const size_t resolve_off = 0x149fca0u - shift;
    const size_t sound_off   = 0x1024340u - shift;

    if (memcmp(image + resolve_off, std_prologue, sizeof std_prologue) != 0) {
        printf("Neo-Arcade: unexpected prologue at resolve_handle (0x%zx); mode disabled\n", resolve_off);
        return 1;
    }

    resolve_handle = (NaResolveHandle)(uintptr_t)(image + resolve_off);
    if (memcmp(image + sound_off, std_prologue, sizeof std_prologue) == 0) {
        play_sound = (NaPlaySound)(uintptr_t)(image + sound_off);
    } else {
        play_sound = NULL;
    }
    racer_manager = (void **)(image + 0x2ad4b70u);

    load_config();
    installed = 1;
    printf("Neo-Arcade: ready (%s 1.21, neo_arcade_mode=%d, sfx=%s)\n",
           game_eu ? "EU" : "USA", cfg.enabled, play_sound ? "on" : "off");
    return 1;
}

void runtime_neo_arcade_tick(void) {
    refresh_config();

    if (!installed || !cfg.enabled) {
        race_seen = NULL;
        racer_seen = NULL;
        clock_seen = 0.0f;
        publish_speed_state(0, NULL, 1.0f);
        NeoArcadeHudState off;
        memset(&off, 0, sizeof off);
        off.speed_scale = 1.0f;
        publish_hud_state(&off);
        return;
    }

    unsigned char **items = NULL;
    const int count = runtime_replay_race_active() ? collect_racers(&items) : 0;
    unsigned char *racer = count > 0 ? find_local_human(items, count) : NULL;
    unsigned char *entity = racer ? handle_object((void **)(racer + 0x20)) : NULL;

    if (!racer || !entity) {
        race_seen = NULL;
        racer_seen = NULL;
        clock_seen = 0.0f;
        publish_speed_state(1, NULL, 1.0f);
        NeoArcadeHudState idle;
        memset(&idle, 0, sizeof idle);
        idle.enabled = 1;
        idle.nitro_max_charges = cfg.nitro_max_charges;
        idle.nitro_duration = cfg.nitro_duration;
        idle.speed_scale = 1.0f;
        publish_hud_state(&idle);
        return;
    }

    const float game_clock  = rr_race_clock();
    const float vx          = rd_float(entity, 0x60);
    const float vy          = rd_float(entity, 0x64);
    const float speed       = hypotf(vx, vy);
    const float track_ratio = rd_float(racer, 0x44);
    const float spline_dist = rd_float(racer, 0x48);
    const int   lap         = rd_int(racer, 0x4c);
    const int   finished    = racer[0x8c] != 0;

    if ((void *)items != race_seen || (void *)racer != racer_seen ||
        (clock_seen > 2.0f && game_clock < clock_seen - 1.0f)) {
        reset_race_state(items, racer, game_clock, lap, spline_dist);
    }

    const float raw_dt = (game_clock > clock_seen && game_clock - clock_seen <= 0.25f)
                             ? (game_clock - clock_seen)
                             : 0.0f;
    clock_seen = game_clock;

    const uint32_t buttons = bbgpu_overlay_captures_input() ? 0u : runtime_pad_host_buttons();
    const int nitro_edge = ((buttons & cfg.nitro_mask) != 0u) &&
                           ((prev_buttons & cfg.nitro_mask) == 0u);
    prev_buttons = buttons;

    const int in_window = (cfg.pit_min > cfg.pit_max)
                              ? (track_ratio >= cfg.pit_min || track_ratio <= cfg.pit_max)
                              : (track_ratio >= cfg.pit_min && track_ratio <= cfg.pit_max);
    const int reversing = (lap == prev_lap) && (spline_dist < prev_spline - 5.0f);
    const int in_pit = !finished && in_window && !reversing;
    prev_lap = lap;
    prev_spline = spline_dist;

    if (raw_dt > 0.0f && !finished) {
        if (nitro_cooldown > 0.0f) {
            nitro_cooldown -= raw_dt;
            if (nitro_cooldown < 0.0f) nitro_cooldown = 0.0f;
        }
        if (nitro_timer > 0.0f) {
            nitro_timer -= raw_dt;
            if (nitro_timer <= 0.0f) {
                nitro_timer = 0.0f;
                nitro_cooldown = NITRO_COOLDOWN_SEC;
            }
        }

        if (nitro_edge && nitro_charges > 0 && nitro_timer <= 0.0f &&
            nitro_cooldown <= 0.0f && fuel > NITRO_MIN_FUEL) {
            --nitro_charges;
            nitro_timer = cfg.nitro_duration;
            printf("Neo-Arcade: NITRO engaged (%d/%d left, fuel=%.1f%%)\n",
                   nitro_charges, cfg.nitro_max_charges, fuel);
        }

        if (in_pit) {
            fuel = fminf(100.0f, fuel + cfg.pit_refuel_rate * raw_dt);
            if (fuel > 1.0f) {
                fuel_empty = 0;
                low_fuel_warned = 0;
            }
            if (cfg.pit_nitro_refill > 0 && lap > 0 && last_pit_lap != lap) {
                last_pit_lap = lap;
                const int next_charges = nitro_charges + cfg.pit_nitro_refill;
                nitro_charges = next_charges > cfg.nitro_max_charges
                                    ? cfg.nitro_max_charges
                                    : next_charges;
                printf("Neo-Arcade: PIT STOP lap=%d (fuel=%.1f%%, nitro=%d/%d)\n",
                       lap, fuel, nitro_charges, cfg.nitro_max_charges);
            }
        } else {
            const int throttle = ((buttons & NA_BTN_CROSS) != 0u) || speed > 150.0f;
            const float speed_norm = clampf(speed / REF_SPEED, 0.0f, 1.5f);
            float burn = throttle
                             ? cfg.fuel_burn * (0.25f + 0.75f * speed_norm)
                             : cfg.fuel_burn * 0.05f;
            if (nitro_timer > 0.0f) {
                burn *= cfg.nitro_burn_mult;
            }
            fuel = fmaxf(0.0f, fuel - burn * raw_dt);
            if (fuel <= 0.0f) {
                fuel_empty = 1;
                nitro_timer = 0.0f;
            }
            if (fuel <= LOW_FUEL_THRESHOLD && !low_fuel_warned) {
                low_fuel_warned = 1;
                if (play_sound) {
                    void *sound = NULL;
                    void *callback[2] = {NULL, NULL};
                    play_sound(entity, "UI_Timer_Low_Warning", &sound, callback);
                }
            }
        }
    }

    const float scale = finished ? 1.0f
                      : (fuel_empty ? cfg.empty_scale
                      : (nitro_timer > 0.0f ? cfg.nitro_scale : 1.0f));

    publish_speed_state(1, entity, scale);

    NeoArcadeHudState snap;
    snap.enabled           = 1;
    snap.race_active       = !finished;
    snap.in_pit_zone       = in_pit;
    snap.fuel_empty        = fuel_empty;
    snap.nitro_active      = nitro_timer > 0.0f;
    snap.nitro_charges     = nitro_charges;
    snap.nitro_max_charges = cfg.nitro_max_charges;
    snap.lap               = lap;
    snap.fuel              = fuel;
    snap.nitro_remaining   = nitro_timer;
    snap.nitro_duration    = cfg.nitro_duration;
    snap.speed             = speed;
    snap.track_ratio       = track_ratio;
    snap.spline_distance   = spline_dist;
    snap.speed_scale       = scale;
    publish_hud_state(&snap);
}

float runtime_neo_arcade_speed_scale(const void *kart) {
    if (!__atomic_load_n(&active_enabled, __ATOMIC_RELAXED) || !kart) return 1.0f;
    void *entity = rd_ptr(kart, 0x18);
    void *target = __atomic_load_n(&local_entity, __ATOMIC_RELAXED);
    if (!entity || entity != target) return 1.0f;
    return bits_to_float(__atomic_load_n(&applied_speed_scale_bits, __ATOMIC_RELAXED));
}

int runtime_neo_arcade_hud_state(NeoArcadeHudState *out) {
    if (!out) return 0;
    pthread_mutex_lock(&hud_lock);
    *out = hud_state;
    pthread_mutex_unlock(&hud_lock);
    return out->enabled;
}
