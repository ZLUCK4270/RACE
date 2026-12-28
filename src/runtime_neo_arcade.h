#ifndef BB_RUNTIME_NEO_ARCADE_H
#define BB_RUNTIME_NEO_ARCADE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NeoArcadeHudState {
    int enabled;
    int race_active;
    int in_pit_zone;
    int fuel_empty;
    int nitro_active;
    int nitro_charges;
    int nitro_max_charges;
    int lap;
    float fuel;
    float nitro_remaining;
    float nitro_duration;
    float speed;
    float track_ratio;
    float spline_distance;
    float speed_scale;
} NeoArcadeHudState;

int runtime_neo_arcade_start(unsigned char *image, size_t size);
void runtime_neo_arcade_tick(void);
float runtime_neo_arcade_speed_scale(const void *kart);
int runtime_neo_arcade_hud_state(NeoArcadeHudState *out);
void runtime_neo_arcade_audio(float *stereo, unsigned frames);
int runtime_neo_arcade_far_camera(void);
float runtime_neo_arcade_steer_scale(void);
float runtime_neo_arcade_drift_grip(const void *kart);

#ifdef __cplusplus
}
#endif

#endif
