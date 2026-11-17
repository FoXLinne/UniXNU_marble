// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compiled against the native kernel's private layout, like its IRQ helpers.
#define MACH_KERNEL_PRIVATE 1
#include <kern/ast.h>
#include <kern/processor.h>
#include <kern/thread.h>
#include <arm/cpu_data.h>
#include <arm/cpu_data_internal.h>
#include <mach/arm/thread_status.h>
#include <mach/vm_param.h>

volatile uint64_t marble_cpu_power_ancestors[8][64][5];
extern volatile uint64_t armcpu_power_pc_count[8];

uint64_t native_marble_power_interrupted_lr(void);
uint64_t native_marble_power_interrupted_lr(void)
{
    const arm_saved_state_t *state=getCpuDatap()->cpu_int_state;
    if(!state || !is_saved_state64(state))return 0;
    const arm_saved_state64_t *saved=const_saved_state64(state);
    const unsigned cpu=getCpuDatap()->cpu_number;
    if(cpu<8) {
        const uint64_t sequence=armcpu_power_pc_count[cpu];
        volatile uint64_t *row=marble_cpu_power_ancestors[cpu][sequence&63];
        row[0]=0;row[1]=saved->lr;
        for(unsigned i=2;i<5;++i)row[i]=0;
        const uintptr_t stack=current_thread()->kernel_stack;
        uintptr_t fp=saved->fp;
        for(unsigned i=2;i<5 && stack && !(fp&15) && fp>=stack &&
            fp<=stack+KERNEL_STACK_SIZE-16;++i) {
            const uint64_t *frame=(const uint64_t *)fp;
            const uintptr_t next=frame[0];
            row[i]=frame[1];
            if(next<=fp)break;
            fp=next;
        }
        __atomic_store_n(&row[0],sequence,__ATOMIC_RELEASE);
    }
    return saved->lr;
}

/* Native retained suspend. XNU owns the CPU shutdown/resume contexts; this
 * board hook supplies a wakeable WFI/WFE state without an Apple PMGR reset.
 * CPU1 (resident USB) is outside XNU's CPU table and stays firmware-owned. */
#include <pexpert/pexpert.h>
#include <arm/machine_routines.h>

extern void arm_init_cpu(cpu_data_t *, uint64_t) __attribute__((noreturn));
extern void native_marble_cpu_idle(unsigned, _Bool);
extern void native_marble_cpu_l3_sleep(_Bool);
extern _Bool native_resident_wake_requested(void);
volatile uint64_t marble_system_sleep[24];
volatile uint64_t marble_system_sleep_wait[8];
extern int armcpu_retained_standby(void);
extern void armcpu_clear_virtual_timer_pending(void);
static unsigned retained_sleep_enabled;
static unsigned retained_parked[8], retained_release[8];

void native_marble_system_sleep_configure(void);
int native_marble_cpu_sleep_ready(void);
int native_marble_cpu_resume_request(unsigned);
void native_marble_retained_sleep(void *) __attribute__((noreturn));

void native_marble_system_sleep_configure(void)
{
    unsigned enabled=0;
    PE_parse_boot_argn("marble-sleep", &enabled, sizeof(enabled));
    __atomic_store_n(&retained_sleep_enabled,enabled==1,__ATOMIC_RELEASE);
    marble_system_sleep[0]=enabled==1;
}
int native_marble_cpu_sleep_ready(void)
{
    return __atomic_load_n(&retained_sleep_enabled,__ATOMIC_ACQUIRE)!=0;
}
int native_marble_cpu_resume_request(unsigned cpu)
{
    if(cpu>=8 || !__atomic_load_n(&retained_parked[cpu],__ATOMIC_ACQUIRE))return 0;
    __atomic_store_n(&retained_release[cpu],1,__ATOMIC_RELEASE);
    __asm__ volatile("dsb ishst; sev":::"memory");
    return 1;
}
static void publish_retained_sleep(void)
{
    const uintptr_t first=(uintptr_t)marble_system_sleep & ~(uintptr_t)63;
    const uintptr_t end=(uintptr_t)marble_system_sleep+sizeof(marble_system_sleep);
    for(uintptr_t line=first;line<end;line+=64)__asm__ volatile("dc cvac,%0"::"r"(line):"memory");
    const uintptr_t wait_first=(uintptr_t)marble_system_sleep_wait & ~(uintptr_t)63;
    const uintptr_t wait_end=(uintptr_t)marble_system_sleep_wait+sizeof(marble_system_sleep_wait);
    for(uintptr_t line=wait_first;line<wait_end;line+=64)__asm__ volatile("dc cvac,%0"::"r"(line):"memory");
    __asm__ volatile("dsb sy":::"memory");
}

void native_marble_retained_sleep(void *opaque)
{
    cpu_data_t *cdp=(cpu_data_t *)opaque;
    const unsigned cpu=cdp->cpu_number;
    uint64_t mpidr,start,frequency;
    __asm__ volatile("mrs %0,mpidr_el1":"=r"(mpidr));
    const unsigned physical=(mpidr>>8)&0xff;
    if(cpu>=8)__builtin_trap();
    __atomic_store_n(&retained_release[cpu],0,__ATOMIC_RELAXED);
    native_marble_cpu_idle(physical,1);
    ++marble_system_sleep[8+cpu];
    // Publish readiness after the CPU's final clock vote and entry record.
    __atomic_store_n(&retained_parked[cpu],1,__ATOMIC_RELEASE);
    if(cdp==&BootCpuData) {
        const int maximum=ml_get_max_cpu_number();
        for(int i=0;i<=maximum;++i) {
            if(i==(int)cpu || !CpuDataEntries[i].cpu_data_vaddr)continue;
            while(!__atomic_load_n(&retained_parked[i],__ATOMIC_ACQUIRE))__asm__ volatile("yield");
        }
        __asm__ volatile("mrs %0,cntpct_el0; mrs %1,cntfrq_el0":"=r"(start),"=r"(frequency));
        native_marble_cpu_l3_sleep(1);
        marble_system_sleep[0]=2;++marble_system_sleep[1];marble_system_sleep[4]=start;
        // Bring the shared entry-count line to this CPU before publishing it
        // to the retained firmware's memory reader.
        marble_system_sleep[8]=marble_system_sleep[8];
        publish_retained_sleep();
        // A one-second architectural timer is a mailbox wake check. It never
        // dispatches scheduler work while the system remains suspended.
        uint64_t next=0;
        int standby=1;
        for(;;) {
            uint64_t now,irq;
            __asm__ volatile("mrs %0,cntvct_el0":"=r"(now));
            if(!next || now>=next) {
                next=now+frequency;
                __asm__ volatile("msr cntv_cval_el0,%0; msr cntv_ctl_el0,%1; isb"::"r"(next),"r"(1ULL):"memory");
                armcpu_clear_virtual_timer_pending();
                ++marble_system_sleep_wait[3];
            }
            if(native_resident_wake_requested()) {marble_system_sleep[3]=0x10000;break;}
            __asm__ volatile("mrs %0,icc_hppir1_el1":"=r"(irq));irq&=0xffffff;
            if(irq<1020 && irq!=27) {marble_system_sleep[3]=irq;break;}
            uint64_t before,after;
            __asm__ volatile("mrs %0,cntpct_el0":"=r"(before));
            if(standby) {
                const int status=armcpu_retained_standby();
                ++marble_system_sleep_wait[0];marble_system_sleep_wait[2]=(uint64_t)(int64_t)status;
                __asm__ volatile("mrs %0,cntpct_el0":"=r"(after));
                if(status<0 || after-before<frequency/10000)standby=0;
                else ++marble_system_sleep_wait[1];
            } else __asm__ volatile("dsb sy; wfi":::"memory");
            __asm__ volatile("mrs %0,icc_hppir1_el1":"=r"(irq));irq&=0xffffff;
            if(irq<1020 && irq!=27) {marble_system_sleep[3]=irq;break;}
            ++marble_system_sleep[6];
            if(!(marble_system_sleep[6]&1023)) {
                uint64_t value;
                __asm__ volatile("mrs %0,icc_rpr_el1":"=r"(value));marble_system_sleep_wait[4]=value;
                __asm__ volatile("mrs %0,icc_pmr_el1":"=r"(value));marble_system_sleep_wait[5]=value;
                __asm__ volatile("mrs %0,icc_hppir1_el1":"=r"(value));marble_system_sleep_wait[6]=value;
                __asm__ volatile("mrs %0,isr_el1":"=r"(value));marble_system_sleep_wait[7]=value;
            }
        }
        __asm__ volatile("msr cntv_ctl_el0,%0; isb"::"r"(2ULL):"memory");
        uint64_t end;__asm__ volatile("mrs %0,cntpct_el0":"=r"(end));
        native_marble_cpu_l3_sleep(0);
        marble_system_sleep[5]=end-start;++marble_system_sleep[2];marble_system_sleep[0]=3;
        publish_retained_sleep();
    } else {
        while(!__atomic_load_n(&retained_release[cpu],__ATOMIC_ACQUIRE))__asm__ volatile("wfe":::"memory");
    }
    native_marble_cpu_idle(physical,0);
    __atomic_store_n(&retained_parked[cpu],0,__ATOMIC_RELEASE);
    arm_init_cpu(cdp,0);
    __builtin_unreachable();
}

/* IOCPU's public IOKit headers expose opaque processor handles. Keep the
 * native scheduler affinity operations in this private-layout translation unit. */
#include <kern/sched_prim.h>
void *native_marble_suspend_bind_boot(void);
void native_marble_suspend_restore_binding(void *);
void *native_marble_suspend_bind_boot(void)
{
    processor_t previous=thread_bind(master_processor);
    thread_block(THREAD_CONTINUE_NULL);
    return (void *)previous;
}
void native_marble_suspend_restore_binding(void *previous)
{
    thread_bind((processor_t)previous);
}
