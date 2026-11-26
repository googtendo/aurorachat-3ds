#include <3ds.h>
#include <3ds/services/ndm.h>
#include "exclusiveMode.h"

static bool active = false;

void exclusiveModeEnter(void) {
    if (active)
        return;

    aptSetSleepAllowed(false);

    Result res = ndmuInit();
    if (R_FAILED(res))
        goto fail;

    res = NDMU_EnterExclusiveState(NDM_EXCLUSIVE_STATE_INFRASTRUCTURE);
    if (R_FAILED(res)) {
        ndmuExit();
        goto fail;
    }

    res = NDMU_LockState();
    if (R_FAILED(res)) {
        NDMU_LeaveExclusiveState();
        ndmuExit();
        goto fail;
    }

    active = true;
    return;
    fail:
    aptSetSleepAllowed(true);
}

void exclusiveModeExit(void) {
    if (active) {
        Result res = NDMU_LeaveExclusiveState();
        if (R_SUCCEEDED(res))
            NDMU_LockState();
        ndmuExit();
        active = false;
    }

    aptSetSleepAllowed(true);
}
