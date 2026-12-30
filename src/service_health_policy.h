#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    HEALTH_OK, HEALTH_IPP, HEALTH_USB_TASK, HEALTH_USB_TRANSFER, HEALTH_USB_DISCONNECT,
    HEALTH_FAULT_COUNT,
} health_fault_t;

typedef enum {
    HEALTH_MONITORING, HEALTH_CHECKING, HEALTH_WAITING, HEALTH_RECOVERING, HEALTH_COOLDOWN,
    HEALTH_PHASE_COUNT,
} health_phase_t;

typedef enum { HEALTH_NO_ACTION, HEALTH_REPAIR, HEALTH_RECOVERED, HEALTH_RESTART } health_action_t;

typedef struct {
    health_fault_t fault;
    health_phase_t phase;
    unsigned failed, passed;
    bool attempted;
    uint32_t retry_at;
} health_policy_t;

// A repair must have time to finish before escalation. Time is monotonic seconds.
static inline health_action_t health_step(health_policy_t *s, health_fault_t fault,
                                         uint32_t now, uint32_t reboot_after, bool safe)
{
    if (fault == HEALTH_OK) {
        if (s->fault != HEALTH_OK && ++s->passed >= 2) {
            bool attempted = s->attempted;
            *s = (health_policy_t){0};
            return attempted ? HEALTH_RECOVERED : HEALTH_NO_ACTION;
        }
        s->failed = 0;
        return HEALTH_NO_ACTION;
    }
    s->passed = 0;
    if (s->fault != fault) {
        *s = (health_policy_t){.fault = fault, .phase = HEALTH_CHECKING};
    }
    if (s->failed < 3)
        s->failed++;
    if (s->failed < 3 || now < s->retry_at)
        return HEALTH_NO_ACTION;
    if (!safe) {
        s->phase = HEALTH_WAITING;
        return HEALTH_NO_ACTION;
    }
    if (!s->attempted || s->phase == HEALTH_COOLDOWN) {
        s->attempted = true;
        s->phase = HEALTH_RECOVERING;
        s->retry_at = now + 30;
        return HEALTH_REPAIR;
    }
    if (now >= reboot_after)
        return HEALTH_RESTART;
    s->phase = HEALTH_COOLDOWN;
    // Retry locally at most every two minutes while whole-box reboot is limited.
    s->retry_at = now + 120 < reboot_after ? now + 120 : reboot_after;
    return HEALTH_NO_ACTION;
}
