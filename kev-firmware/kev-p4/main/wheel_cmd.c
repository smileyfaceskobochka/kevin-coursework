#include "wheel_cmd.h"

static void wheel_cmd_reset(wheel_cmd_state_t *st)
{
    st->face_since_ms = 0;
    st->face_dir = 0;
    st->timed_out = false;
}

void wheel_cmd_init(wheel_cmd_state_t *st)
{
    wheel_cmd_reset(st);
}

wheel_cmd_t wheel_cmd_update(wheel_cmd_state_t *st, uint32_t now_ms,
                             bool movement_enabled, bool action_active,
                             bool face_locked, int face_nw)
{
    const wheel_cmd_t stop = {0.0f, 0.0f};

    if (!movement_enabled) {
        wheel_cmd_reset(st);
        return stop;
    }

    if (action_active) {
        wheel_cmd_reset(st);
        const wheel_cmd_t spin = {0.0f, WHEEL_CMD_SPIN_YAW_RADPS};
        return spin;
    }

    int requested = 0;
    if (face_locked) {
        if (face_nw > 0 && face_nw < WHEEL_CMD_FACE_FAR_NW) {
            requested = 1;
        } else if (face_nw > WHEEL_CMD_FACE_NEAR_NW) {
            requested = -1;
        }
    }

    if (requested == 0) {
        wheel_cmd_reset(st);
        return stop;
    }

    if (requested != st->face_dir) {
        st->face_since_ms = now_ms;
        st->face_dir = requested;
        st->timed_out = false;
    }

    if ((uint32_t)(now_ms - st->face_since_ms) >= WHEEL_CMD_FACE_MOVE_MAX_MS) {
        st->timed_out = true;
    }

    if (st->timed_out) {
        return stop;
    }

    const wheel_cmd_t move = {
        .linear_mps = (float)st->face_dir * WHEEL_CMD_MOVE_LINEAR_MPS,
        .yaw_rate_radps = 0.0f,
    };
    return move;
}
