// SPDX-License-Identifier: BSD-2-Clause-Patent
// 24C101 powerexperienced only. libpthread disposes the thread's last
// cached FIFO semaphore after TSD destructors. Release its sole send right
// during TSD cleanup instead. XNU semaphore_no_senders drops the donated
// reference and destroys the unused semaphore. No task policy changes.
#include <mach/mach.h>
#include <pthread.h>
#include <pthread/introspection.h>
#include <stdint.h>

static pthread_key_t cleanupKey;
static pthread_introspection_hook_t previous;

static void releaseCachedSemaphore(void *unused)
{
    (void)unused;
    // Darwin arm64 __TSD_SEMAPHORE_CACHE (os/tsd.h), offset 0x48.
    uintptr_t *slots;
    __asm__("mrs %0, tpidrro_el0" : "=r"(slots));
    uintptr_t port = slots[9];
    if (!MACH_PORT_VALID((mach_port_t)port)) return;
    slots[9] = 0;
    if (mach_port_deallocate(mach_task_self(), (mach_port_t)port) != KERN_SUCCESS)
        slots[9] = port;
}

static void threadLifecycle(unsigned event, pthread_t thread, void *addr, size_t size)
{
    if (event == PTHREAD_INTROSPECTION_THREAD_START)
        pthread_setspecific(cleanupKey, &cleanupKey);
    if (previous) previous(event, thread, addr, size);
}

__attribute__((constructor)) static void installPowerCleanup(void)
{
    if (pthread_key_create(&cleanupKey, releaseCachedSemaphore) == 0)
        previous = pthread_introspection_hook_install(threadLifecycle);
}
