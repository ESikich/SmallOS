#include "scheduler.h"
#include "process.h"
#include "paging.h"
#include "gdt.h"
#include "kalloc.h"
#include "klib.h"
#include "terminal.h"
#include "memory.h"
#include "timer.h"
#include "ext2.h"

extern void sched_switch(unsigned int* save_esp,
                         unsigned int  next_esp,
                         unsigned int  next_cr3,
                         unsigned int  next_esp0);

static process_t**  s_table       = 0;
static int          s_count       = 0;
static int          s_capacity    = 0;
static int          s_current_idx = -1;
static unsigned int s_tick_count  = 0;
static unsigned int s_boot_esp    = 0;

static unsigned int sched_proc_cr3(process_t* proc) {
    if (!proc || proc->pd == 0) {
        return (unsigned int)paging_get_kernel_pd();
    }
    return (unsigned int)proc->pd;
}

static unsigned int sched_proc_esp0(process_t* proc) {
    if (!proc || proc->kernel_stack_frame == 0) {
        return KERNEL_BOOT_STACK_TOP;
    }
    return (unsigned int)paging_phys_to_kernel_virt(proc->kernel_stack_frame) +
           proc->kernel_stack_frames * PAGE_SIZE;
}

static int sched_find_next_runnable_from(int start_idx) {
    if (s_count <= 0) return -1;

    int next = start_idx;
    for (int tries = 0; tries < s_count; tries++) {
        if (next >= s_count) next = 0;

        process_t* candidate = s_table[next];
        if (candidate &&
            candidate->state == PROCESS_STATE_RUNNING &&
            candidate->sched_esp != 0) {
            return next;
        }

        next++;
    }

    return -1;
}

/*
 * Save the current task's real resume ESP, as supplied by the IRQ/syscall
 * path.  Do NOT let sched_switch() overwrite that field with its own C
 * call-frame ESP; use a throwaway local for the assembly save slot.
 */
static void sched_do_switch(unsigned int esp) {
    if (s_current_idx < 0 || s_current_idx >= s_count) return;

    s_table[s_current_idx]->sched_esp = esp;

    if (s_count <= 1) return;

    int next = sched_find_next_runnable_from((s_current_idx + 1) % s_count);
    if (next < 0 || next == s_current_idx) return;

    int prev = s_current_idx;
    s_current_idx = next;

    process_t* cur = s_table[prev];
    process_t* nxt = s_table[next];
    unsigned int ignored_save_esp = 0;

    (void)cur; /* cur->sched_esp already saved above */

    sched_switch(&ignored_save_esp,
                 nxt->sched_esp,
                 sched_proc_cr3(nxt),
                 sched_proc_esp0(nxt));

    /* Execution resumes here only when this task is switched back to. */
}

static void sched_wake_sleepers(unsigned int now) {
    for (int i = 0; i < s_count; i++) {
        process_t* proc = s_table[i];
        if (!proc) continue;

        process_wake_timerfds(proc, now);

        if (proc->state != PROCESS_STATE_SLEEPING) continue;

        /*
         * Unsigned wrap-safe deadline check:
         * once now has reached or passed sleep_until, the signed
         * difference becomes non-negative.
         */
        if ((int)(now - proc->sleep_until) >= 0) {
            proc->state = PROCESS_STATE_RUNNING;
            proc->sleep_until = 0;
        }
    }
}

void sched_init(void) {
    s_table = (process_t**)kcalloc(SCHED_INITIAL_PROCS, sizeof(process_t*));
    if (!s_table) {
        terminal_puts("sched: failed to allocate run queue\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    s_count = 0;
    s_capacity = SCHED_INITIAL_PROCS;
    s_current_idx = -1;
    s_tick_count = 0;
    s_boot_esp = 0;
}

static int sched_grow(void) {
    int new_capacity;
    process_t** new_table;

    if (s_capacity >= SCHED_MAX_PROCS) return 0;
    new_capacity = s_capacity * 2;
    if (new_capacity < SCHED_INITIAL_PROCS) new_capacity = SCHED_INITIAL_PROCS;
    if (new_capacity > SCHED_MAX_PROCS) new_capacity = SCHED_MAX_PROCS;

    new_table = (process_t**)kcalloc((unsigned int)new_capacity, sizeof(process_t*));
    if (!new_table) return 0;
    if (s_table && s_count > 0) {
        k_memcpy(new_table, s_table, (k_size_t)s_count * sizeof(process_t*));
        kfree(s_table);
    }
    s_table = new_table;
    s_capacity = new_capacity;
    return 1;
}

int sched_enqueue(process_t* proc) {
    if (!proc) return 0;
    if (s_count >= s_capacity && !sched_grow()) {
        terminal_puts("sched: table full\n");
        return 0;
    }
    s_table[s_count] = proc;
    s_count++;
    return 1;
}

void sched_dequeue(process_t* proc) {
    if (!proc) return;

    int idx = -1;
    for (int i = 0; i < s_count; i++) {
        if (s_table[i] == proc) { idx = i; break; }
    }
    if (idx < 0) return;

    for (int i = idx; i < s_count - 1; i++) {
        s_table[i] = s_table[i + 1];
    }
    s_table[s_count - 1] = 0;
    s_count--;

    if (s_count == 0) {
        s_current_idx = -1;
    } else if (idx < s_current_idx) {
        s_current_idx--;
    } else if (s_current_idx >= s_count) {
        s_current_idx = 0;
    }

    s_tick_count = 0;
}

void sched_start(process_t* first_proc) {
    if (!first_proc) {
        terminal_puts("sched: no first process\n");
        return;
    }

    for (int i = 0; i < s_count; i++) {
        if (s_table[i] == first_proc) {
            s_current_idx = i;
            break;
        }
    }

    if (s_current_idx < 0) {
        terminal_puts("sched: first process not enqueued\n");
        return;
    }

    sched_switch(&s_boot_esp,
                 first_proc->sched_esp,
                 sched_proc_cr3(first_proc),
                 sched_proc_esp0(first_proc));

    terminal_puts("sched: unexpected return from sched_start\n");
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

void sched_tick(unsigned int esp) {
    int relinquished = 0;
    s_tick_count++;

    /* Always refresh the current task's saved resume point. */
    if (s_current_idx >= 0 && s_current_idx < s_count) {
        process_t* current = s_table[s_current_idx];
        current->sched_esp = esp;
        current->cpu_ticks++;
        /* Snapshot before waking sleepers. A task that parked until this
           tick has surrendered the remainder of its quantum, even if its
           deadline makes it runnable again on this very interrupt. */
        relinquished = current->state != PROCESS_STATE_RUNNING;
    }

    sched_wake_sleepers(timer_get_ticks());

    if (relinquished) {
        s_tick_count = 0;
        sched_do_switch(esp);
        return;
    }

    if (s_tick_count < SCHED_TICKS_PER_QUANTUM) return;
    s_tick_count = 0;

    sched_do_switch(esp);
}

void sched_yield_now(unsigned int esp) {
    s_tick_count = 0;
    sched_do_switch(esp);
}

/*
 * Closing files may write to the volume. A Ctrl+C can get here from an
 * interrupt, or from the USB keyboard service while it owns the bus the volume
 * needs, and waiting would then never end. In that case leave the files to
 * process_destroy(), which always runs from a task that can wait.
 */
static void sched_release_exit_resources(process_t* proc) {
    if (!ext2_lock_busy()) process_release_exit_resources(proc);
}

void sched_exit_current(unsigned int esp) {
    if (s_current_idx < 0 || s_current_idx >= s_count) {
        terminal_puts("sched: no current task to exit\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    process_t* cur = s_table[s_current_idx];
    if (!cur) {
        terminal_puts("sched: current slot empty on exit\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    cur->sched_esp = esp;
    sched_release_exit_resources(cur);
    cur->state = PROCESS_STATE_ZOMBIE;
    process_wake_parent_waiter(cur);
    sched_dequeue(cur);

    if (s_count <= 0 || s_current_idx < 0) {
        terminal_puts("sched: no runnable task after exit\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    int next = sched_find_next_runnable_from(s_current_idx);
    if (next < 0) {
        terminal_puts("sched: no eligible next task after exit\n");
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    s_current_idx = next;

    process_t* nxt = s_table[next];
    unsigned int dead_ignored_save_esp = 0;

    sched_switch(&dead_ignored_save_esp,
                 nxt->sched_esp,
                 sched_proc_cr3(nxt),
                 sched_proc_esp0(nxt));

    terminal_puts("sched: unexpected return from sched_exit_current\n");
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

void sched_kill(process_t* proc, unsigned int esp) {
    if (!proc) return;

    if (proc == sched_current()) {
        sched_exit_current(esp);
        for (;;) {
            __asm__ __volatile__("cli; hlt");
        }
    }

    sched_release_exit_resources(proc);
    proc->state = PROCESS_STATE_ZOMBIE;
    process_wake_parent_waiter(proc);
    sched_dequeue(proc);
}

process_t* sched_current(void) {
    if (s_current_idx < 0 || s_current_idx >= s_count) {
        return 0;
    }
    return s_table[s_current_idx];
}

int sched_snapshot_process_group(unsigned int pgid, process_t** out, int max) {
    int copied = 0;

    if (pgid == 0 || !out || max <= 0) {
        return 0;
    }

    for (int i = 0; i < s_count && copied < max; i++) {
        process_t* proc = s_table[i];
        if (!proc || proc->pgid != pgid) {
            continue;
        }
        out[copied++] = proc;
    }

    return copied;
}

int sched_snapshot_all(process_t** out, int max) {
    int copied = 0;

    if (!out || max <= 0) {
        return 0;
    }

    for (int i = 0; i < s_count && copied < max; i++) {
        if (s_table[i]) {
            out[copied++] = s_table[i];
        }
    }

    return copied;
}

int sched_count(void) {
    return s_count;
}

int sched_capacity(void) {
    return s_capacity;
}

int sched_reap_zombies(void) {
    return process_reap_unclaimed_zombies();
}
