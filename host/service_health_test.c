#include <assert.h>
#include <stdio.h>

#include "../src/service_health_policy.h"

static void waiting_printer_does_not_restart(void)
{
    health_policy_t s = {0};
    for (uint32_t t = 0; t < 86400; t += 5)
        assert(health_step(&s, HEALTH_OK, t, 90, true) == HEALTH_NO_ACTION);
    assert(s.phase == HEALTH_MONITORING);
}

static void temporary_failure_clears(void)
{
    health_policy_t s = {0};
    assert(health_step(&s, HEALTH_IPP, 90, 90, true) == HEALTH_NO_ACTION);
    assert(health_step(&s, HEALTH_OK, 95, 90, true) == HEALTH_NO_ACTION);
    assert(health_step(&s, HEALTH_OK, 100, 90, true) == HEALTH_NO_ACTION);
    assert(s.phase == HEALTH_MONITORING);
}

static void repair_before_restart(void)
{
    for (health_fault_t f = HEALTH_IPP; f < HEALTH_FAULT_COUNT; f++) {
        health_policy_t s = {0};
        assert(health_step(&s, f, 90, 90, true) == HEALTH_NO_ACTION);
        assert(health_step(&s, f, 95, 90, true) == HEALTH_NO_ACTION);
        assert(health_step(&s, f, 100, 90, true) == HEALTH_REPAIR);
        assert(health_step(&s, f, 125, 90, true) == HEALTH_NO_ACTION);
        assert(health_step(&s, f, 130, 90, true) == HEALTH_RESTART);
    }
    health_policy_t s = {.fault = HEALTH_USB_TRANSFER, .phase = HEALTH_RECOVERING, .attempted = true};
    assert(health_step(&s, HEALTH_OK, 110, 90, true) == HEALTH_NO_ACTION);
    assert(health_step(&s, HEALTH_OK, 115, 90, true) == HEALTH_RECOVERED);
    assert(s.phase == HEALTH_MONITORING);
}

static void recovery_respects_work_and_cooldown(void)
{
    health_policy_t s = {0};
    for (uint32_t t = 90; t < 150; t += 5)
        assert(health_step(&s, HEALTH_IPP, t, 1800, false) == HEALTH_NO_ACTION);
    assert(s.phase == HEALTH_WAITING);
    assert(health_step(&s, HEALTH_IPP, 150, 1800, true) == HEALTH_REPAIR);
    assert(health_step(&s, HEALTH_IPP, 180, 1800, true) == HEALTH_NO_ACTION);
    assert(s.phase == HEALTH_COOLDOWN);
    for (uint32_t t = 185; t < 1800; t += 5)
        assert(health_step(&s, HEALTH_IPP, t, 1800, true) != HEALTH_RESTART);
    assert(health_step(&s, HEALTH_IPP, 1835, 1800, false) == HEALTH_NO_ACTION);
    assert(health_step(&s, HEALTH_IPP, 1870, 1800, true) == HEALTH_RESTART);
}

int main(void)
{
    waiting_printer_does_not_restart();
    temporary_failure_clears();
    repair_before_restart();
    recovery_respects_work_and_cooldown();
    puts("Print service recovery policy tests passed");
    return 0;
}
