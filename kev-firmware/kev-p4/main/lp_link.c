/* HP side of the LP peripheral-controller mailbox (see lp_link.h). */

#include "lp_link.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lp_periph.h"

/* Result commands wait this long for the LP ack (10 ms ticks, so this is
 * ~200 ticks; only reached when the LP core has stopped). */
#define LP_LINK_ACK_TIMEOUT_MS  2000

static volatile bool s_running;

void lp_link_set_running(bool on)
{
    s_running = on;
}

bool lp_link_running(void)
{
    return s_running;
}

/* Ring full = the LP stalled a whole ring: bounded wait, then post anyway
 * (the oldest slot is overwritten only after cmd_acked catches up). */
uint32_t lp_link_cmd(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                     bool need_result)
{
    volatile lp_periph_shared_t *sh = lp_periph_shared();

    uint32_t seq = sh->cmd_seq;
    for (int i = 0; i < 100 && (uint32_t)(seq - sh->cmd_acked) >= LP_CMD_QUEUE_LEN; i++) {
        vTaskDelay(pdMS_TO_TICKS(1));
        seq = sh->cmd_seq;
    }
    lp_periph_cmd_t *e = (lp_periph_cmd_t *)&sh->queue[seq % LP_CMD_QUEUE_LEN];
    e->cmd = cmd;
    e->arg0 = arg0;
    e->arg1 = arg1;
    __asm__ volatile ("fence" ::: "memory"); /* slot visible before seq */
    sh->cmd_seq = seq + 1;

    if (!need_result) {
        return 0;
    }

    for (int i = 0; i < LP_LINK_ACK_TIMEOUT_MS / 10; i++) {
        if ((int32_t)(sh->cmd_acked - (seq + 1)) >= 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return sh->rd_result;
}
