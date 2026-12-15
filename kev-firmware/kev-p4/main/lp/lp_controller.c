/*
 * LP-core peripheral controller: main loop + mailbox dispatch.
 *
 * The controller owns the HP<->LP command ring (lp_periph.h) and the
 * 10 ms tick. Peripherals are plain modules (lp/periph/*.c) registered in
 * the table below; each one only touches its own device.
 */

#include <stdbool.h>
#include <stdint.h>

#include "ulp_lp_core_utils.h"

#include "lp/lp_controller.h"
#include "lp_periph.h"

/* the shared mailbox - lives in LP RAM, exported to HP via ulp_periph.h */
lp_periph_shared_t periph_shared;

/* Drivers on the panel bus, in tick/dispatch order. */
static const lp_periph_t *const DRIVERS[] = {
    &lp_periph_attiny,
    &lp_periph_touch,
    &lp_periph_camera,
    &lp_periph_audio,
};
#define DRIVER_N (sizeof(DRIVERS) / sizeof(DRIVERS[0]))

/* HPP/LP cross-domain stores are weakly ordered; the fence pins the
 * argument writes before the seq publish (HP side) and after the seq
 * read (LP side), so a command never executes with stale args. */
#define lp_fence() __asm__ volatile ("fence" ::: "memory")

/* Consume every pending ring entry. The first driver that claims a
 * command handles it; result commands publish rd_result, then ack.
 * Fence order: entries and results are written before the ack counter
 * that publishes them. */
static void cmd_execute(void)
{
    for (;;) {
        uint32_t acked = periph_shared.cmd_acked;
        if ((uint32_t)(periph_shared.cmd_seq - acked) == 0) {
            break;
        }
        lp_periph_cmd_t *e = &periph_shared.queue[acked % LP_CMD_QUEUE_LEN];
        lp_fence(); /* slot content was published under the seq bump */

        uint32_t result = 0;
        for (size_t i = 0; i < DRIVER_N; i++) {
            if (DRIVERS[i]->cmd &&
                DRIVERS[i]->cmd(e->cmd, e->arg0, e->arg1, &result)) {
                break;
            }
        }

        periph_shared.rd_result = result;
        lp_fence(); /* result visible before the ack publishes it */
        periph_shared.cmd_acked = acked + 1;
    }
}

int main(void)
{
    periph_shared.lp_ready = 1;
    periph_shared.touch_seq = 0;

    for (size_t i = 0; i < DRIVER_N; i++) {
        if (DRIVERS[i]->init) {
            DRIVERS[i]->init();
        }
    }

    for (;;) {
        if (periph_shared.cmd_seq != periph_shared.cmd_acked) {
            cmd_execute();
        }
        for (size_t i = 0; i < DRIVER_N; i++) {
            if (DRIVERS[i]->tick) {
                DRIVERS[i]->tick();
            }
        }
        ulp_lp_core_delay_us(10000); /* 10 ms cadence = controller period */
    }
}
