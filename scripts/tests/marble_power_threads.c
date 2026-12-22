// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <mach/mach.h>
#include <pthread.h>
#include "MarblePowerThreads.c"
static mach_port_t saved;
static void *worker(void *arg) {
    assert(pthread_getspecific(cleanupKey) == &cleanupKey);
    uintptr_t *slots;
    __asm__("mrs %0, tpidrro_el0" : "=r"(slots));
    assert(!slots[9]);
    assert(semaphore_create(mach_task_self(), &saved, SYNC_POLICY_FIFO, 0) == KERN_SUCCESS);
    slots[9] = saved;
    return arg;
}
int main(void) {
    for (int i=0;i<256;i++) {
        pthread_t t;
        assert(!pthread_create(&t, NULL, worker, NULL));
        assert(!pthread_join(t, NULL));
        mach_port_type_t type;
        assert(mach_port_type(mach_task_self(), saved, &type) == KERN_INVALID_NAME);
    }
    puts("256 cached semaphore send rights released");
}
