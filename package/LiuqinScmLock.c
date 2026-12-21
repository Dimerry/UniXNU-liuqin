// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel-wide Qualcomm TrustZone SMC and PAS transaction serialization so
// AdspProbe (PAS 1) and LiuqinAdreno ZAP (PAS 13) never race inside TZ.
#include <IOKit/IOLib.h>

static volatile int liuqin_scm_lock_state;
static volatile int liuqin_pas_lock_state;

void native_liuqin_scm_lock(void)
{
    while (__atomic_exchange_n(&liuqin_scm_lock_state, 1, __ATOMIC_ACQUIRE))
        IOSleep(5);
}

void native_liuqin_scm_unlock(void)
{
    __atomic_store_n(&liuqin_scm_lock_state, 0, __ATOMIC_RELEASE);
}

void native_liuqin_pas_lock(void)
{
    while (__atomic_exchange_n(&liuqin_pas_lock_state, 1, __ATOMIC_ACQUIRE))
        IOSleep(10);
}

void native_liuqin_pas_unlock(void)
{
    __atomic_store_n(&liuqin_pas_lock_state, 0, __ATOMIC_RELEASE);
}
