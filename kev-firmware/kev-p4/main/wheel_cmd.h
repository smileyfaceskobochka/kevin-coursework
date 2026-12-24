#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WHEEL_CMD_MOVE_LINEAR_MPS 0.25f
#define WHEEL_CMD_SPIN_YAW_RADPS 2.5f
#define WHEEL_CMD_FACE_FAR_NW 180
#define WHEEL_CMD_FACE_NEAR_NW 350
#define WHEEL_CMD_FACE_MOVE_MAX_MS 3000u

typedef struct {
    uint32_t face_since_ms;
    int face_dir;
    bool timed_out;
} wheel_cmd_state_t;

typedef struct {
    float linear_mps;
    float yaw_rate_radps;
} wheel_cmd_t;

void wheel_cmd_init(wheel_cmd_state_t *st);
wheel_cmd_t wheel_cmd_update(wheel_cmd_state_t *st, uint32_t now_ms,
                             bool movement_enabled, bool action_active,
                             bool face_locked, int face_nw);

#ifdef __cplusplus
}
#endif
