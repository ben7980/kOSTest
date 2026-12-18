#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/atomic.h"
#include "arch/barrier.h"
#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/mmu.h"
#include "arch/psci.h"
#include "arch/spinlock.h"
#include "arch/trap.h"
#include "bsp/gic.h"
#include "kernel/kprintf.h"
#include "kernel/smp.h"
#include "kernel/timer.h"

#define SMP_ONLINE_TIMEOUT_MS 500U
#define SMP_WORK_TIMEOUT_MS 500U
#define SMP_IPI_TIMEOUT_MS 500U

extern char secondary_entry[];

static struct spinlock smp_work_lock = SPINLOCK_INITIALIZER;
static volatile uint32_t smp_online_mask_state;
static volatile uint32_t smp_work_seq;
static volatile uint32_t smp_work_done_mask;
static smp_work_fn_t smp_work_fn;
static void *smp_work_arg;
static volatile uint32_t smp_ipi_ping_sent;
static volatile uint32_t smp_ipi_ping_rx;
static volatile uint32_t smp_ipi_pong_tx;
static volatile uint32_t smp_ipi_pong_rx;

static uint64_t smp_counter(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value) :: "memory");
    return value;
}

static uint64_t smp_counter_hz(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value) :: "memory");
    return value != 0 ? value : 62500000ULL;
}

static uint64_t smp_deadline_after_ms(uint32_t ms)
{
    return smp_counter() + smp_counter_hz() * (uint64_t)ms / 1000ULL;
}

static inline void smp_relax(void)
{
    __asm__ volatile("yield" ::: "memory");
}

static inline void smp_wfe(void)
{
    __asm__ volatile("wfe" ::: "memory");
}

static inline void smp_sev(void)
{
    __asm__ volatile("sev" ::: "memory");
}

static uint32_t smp_popcount(uint32_t mask)
{
    uint32_t count = 0U;

    while (mask != 0U) {
        mask &= mask - 1U;
        count++;
    }
    return count;
}

static bool smp_wait_online(uint32_t id)
{
    uint32_t bit = 1U << id;
    uint64_t deadline = smp_deadline_after_ms(SMP_ONLINE_TIMEOUT_MS);

    while ((arch_atomic_load_acquire_u32(&smp_online_mask_state) & bit) == 0U) {
        if (smp_counter() >= deadline) {
            return false;
        }
        smp_relax();
    }
    return true;
}

uint32_t smp_online_mask(void)
{
    return arch_atomic_load_acquire_u32(&smp_online_mask_state);
}

uint32_t smp_online_count(void)
{
    return smp_popcount(smp_online_mask());
}

uint32_t smp_init(void)
{
    spin_lock_init(&smp_work_lock);
    smp_work_seq = 0U;
    smp_work_done_mask = 0U;
    smp_work_fn = NULL;
    smp_work_arg = NULL;
    smp_ipi_ping_sent = 0U;
    smp_ipi_ping_rx = 0U;
    smp_ipi_pong_tx = 0U;
    smp_ipi_pong_rx = 0U;

    struct cpu_local *cpu0 = arch_cpu_local();
    if (cpu0 != NULL) {
        cpu0->id = 0U;
        cpu0->online = 1U;
        cpu0->irq_nest = 0U;
    }
    arch_atomic_store_release_u32(&smp_online_mask_state, 1U);

    uint32_t last_probe = 0U;
    int64_t last_ret = PSCI_RET_SUCCESS;
    for (uint32_t id = 1U; id < ARCH_MAX_CPUS; id++) {
        last_probe = id;
        last_ret = psci_cpu_on(id, (uint64_t)(uintptr_t)secondary_entry, id);
        if (last_ret != PSCI_RET_SUCCESS) {
            break;
        }
        if (!smp_wait_online(id)) {
            kprintf("[smp] ERROR: CPU %u did not report online (ret=%lld)\n",
                    (unsigned)id, (long long)last_ret);
            break;
        }
    }

    uint32_t mask = smp_online_mask();
    uint32_t count = smp_popcount(mask);
    kprintf("[smp] online=%u mask=0x%x max=%u psci_probe=%u ret=%lld\n",
            (unsigned)count, (unsigned)mask, (unsigned)ARCH_MAX_CPUS,
            (unsigned)last_probe, (long long)last_ret);
    return count;
}

void smp_ipi_handler(uint32_t intid)
{
    struct cpu_local *cpu = arch_cpu_local();
    if (cpu != NULL) {
        cpu->ipi_rx++;
    }

    if (intid == GIC_SGI_IPI_PING) {
        arch_atomic_fetch_add_u32(&smp_ipi_ping_rx, 1U);
        if (cpu != NULL && cpu->id != 0U) {
            cpu->ipi_tx++;
            arch_atomic_fetch_add_u32(&smp_ipi_pong_tx, 1U);
            gic_send_sgi(1U, GIC_SGI_IPI_PONG);
        }
    } else if (intid == GIC_SGI_IPI_PONG) {
        arch_atomic_fetch_add_u32(&smp_ipi_pong_rx, 1U);
    } else if (intid == GIC_SGI_SMP_WORK) {
        /* WFE 事件在 IRQ 返回后唤醒从核检查 work_seq。
         * Set the WFE event so the secondary rechecks work_seq after IRQ return. */
        smp_sev();
    }
}

bool smp_ipi_ping_all(uint32_t *sent_out, uint32_t *pong_out)
{
    uint32_t targets = smp_online_mask() & ~1U;
    uint32_t sent = smp_popcount(targets);

    arch_atomic_store_release_u32(&smp_ipi_ping_sent, sent);
    arch_atomic_store_release_u32(&smp_ipi_ping_rx, 0U);
    arch_atomic_store_release_u32(&smp_ipi_pong_tx, 0U);
    arch_atomic_store_release_u32(&smp_ipi_pong_rx, 0U);

    if (sent != 0U) {
        gic_send_sgi((uint8_t)targets, GIC_SGI_IPI_PING);
    }

    uint64_t deadline = smp_deadline_after_ms(SMP_IPI_TIMEOUT_MS);
    while (arch_atomic_load_acquire_u32(&smp_ipi_pong_rx) < sent) {
        if (smp_counter() >= deadline) {
            break;
        }
        smp_relax();
    }

    uint32_t pongs = arch_atomic_load_acquire_u32(&smp_ipi_pong_rx);
    if (sent_out != NULL) {
        *sent_out = sent;
    }
    if (pong_out != NULL) {
        *pong_out = pongs;
    }
    return pongs == sent;
}

uint32_t smp_parallel_run(smp_work_fn_t fn, void *arg)
{
    if (fn == NULL) {
        return 0U;
    }

    irq_state_t state = spin_lock_irqsave(&smp_work_lock);
    uint32_t targets = smp_online_mask() & ~1U;
    uint32_t seq = smp_work_seq + 1U;
    if (seq == 0U) {
        seq = 1U;
    }

    smp_work_fn = fn;
    smp_work_arg = arg;
    arch_atomic_store_release_u32(&smp_work_done_mask, 0U);
    arch_dsb_sy();
    arch_atomic_store_release_u32(&smp_work_seq, seq);
    smp_sev();
    if (targets != 0U) {
        gic_send_sgi((uint8_t)targets, GIC_SGI_SMP_WORK);
    }

    fn(arg);

    uint32_t participants = 1U;
    if (targets != 0U) {
        uint64_t deadline = smp_deadline_after_ms(SMP_WORK_TIMEOUT_MS);
        while ((arch_atomic_load_acquire_u32(&smp_work_done_mask) & targets) != targets) {
            if (smp_counter() >= deadline) {
                break;
            }
            smp_relax();
        }
        uint32_t done = arch_atomic_load_acquire_u32(&smp_work_done_mask) & targets;
        participants += smp_popcount(done);
    }

    spin_unlock_irqrestore(&smp_work_lock, state);
    return participants;
}

void smp_secondary_main(uint64_t cpu_id)
{
    uint32_t id = (uint32_t)cpu_id;
    if (id == 0U || id >= ARCH_MAX_CPUS) {
        return;
    }

    arch_cpu_local_init(id);
    struct cpu_local *cpu = arch_cpu_local();
    if (cpu == NULL) {
        return;
    }
    cpu->timer_context = (uint32_t)SOFT_TIMER_CTX_NONE;

    arch_trap_init();
    arch_mmu_init_secondary();
    gic_init_cpu(id);
    arch_dsb_sy();
    arch_isb();
    arch_irq_enable();

    cpu->online = 1U;
    arch_dsb_sy();
    arch_atomic_fetch_or_u32(&smp_online_mask_state, 1U << id);
    smp_sev();

    for (;;) {
        uint32_t seq = arch_atomic_load_acquire_u32(&smp_work_seq);
        if (seq != 0U && seq != cpu->handled_work_seq) {
            smp_work_fn_t fn = smp_work_fn;
            void *arg = smp_work_arg;

            if (fn != NULL) {
                fn(arg);
            }
            arch_atomic_store_release_u32(&cpu->handled_work_seq, seq);
            arch_atomic_fetch_or_u32(&smp_work_done_mask, 1U << id);
            smp_sev();
        } else {
            smp_wfe();
        }
    }
}

void smp_diag_print(void)
{
    uint32_t mask = smp_online_mask();

    kprintf("[smp] online=%u mask=0x%x ipi_ping_sent=%u ping_rx=%u pong_tx=%u pong_rx=%u work_seq=%u done=0x%x\n",
            (unsigned)smp_popcount(mask), (unsigned)mask,
            (unsigned)arch_atomic_load_acquire_u32(&smp_ipi_ping_sent),
            (unsigned)arch_atomic_load_acquire_u32(&smp_ipi_ping_rx),
            (unsigned)arch_atomic_load_acquire_u32(&smp_ipi_pong_tx),
            (unsigned)arch_atomic_load_acquire_u32(&smp_ipi_pong_rx),
            (unsigned)arch_atomic_load_acquire_u32(&smp_work_seq),
            (unsigned)arch_atomic_load_acquire_u32(&smp_work_done_mask));
    kprintf("CPU ONLINE IRQ_NEST WORK_SEQ IPI_RX IPI_TX\n");
    for (uint32_t id = 0U; id < ARCH_MAX_CPUS; id++) {
        struct cpu_local *cpu = arch_cpu_local_for(id);
        if (cpu == NULL || (id != 0U && (mask & (1U << id)) == 0U)) {
            continue;
        }
        kprintf("%-3u %-6s %8u %8u %6u %6u\n",
                (unsigned)id,
                cpu->online ? "yes" : "no",
                (unsigned)cpu->irq_nest,
                (unsigned)cpu->handled_work_seq,
                (unsigned)cpu->ipi_rx,
                (unsigned)cpu->ipi_tx);
    }
}
