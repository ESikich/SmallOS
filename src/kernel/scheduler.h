#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "process.h"
#include "uapi_time.h"

/*
 * scheduler.h — Preemptive round-robin scheduler
 *
 * The scheduler maintains a fixed-size table of runnable process_t
 * pointers. On every timer tick it checks whether a context switch is
 * due and, if so, calls the assembly helper sched_switch() to swap
 * kernel stacks and CR3.
 *
 * Scheduling policy: simple round-robin.
 * SCHED_TICKS_PER_QUANTUM controls how many IRQ0 ticks a process
 * runs before being preempted.
 */

#define SCHED_MAX_PROCS         128
#define SCHED_INITIAL_PROCS     32
#define SCHED_QUANTUM_MS        20u
#define SCHED_TICKS_PER_QUANTUM \
    ((SMALLOS_TIMER_HZ * SCHED_QUANTUM_MS + (SMALLOS_MS_PER_SECOND - 1u)) / SMALLOS_MS_PER_SECOND)

/*
 * sched_init()
 *
 * Initialise the scheduler.  Must be called from kernel_main() after
 * paging and PMM are ready, before sti.
 */
void sched_init(void);

/*
 * sched_enqueue(proc)
 *
 * Add a process to the run queue.
 *
 * The process must have a valid first-entry or resume scheduler stack in
 * sched_esp before it is eligible to run:
 *
 *   - Kernel tasks: process_create_kernel_task() seeds sched_esp
 *   - ELF tasks:    elf_seed_sched_context() seeds sched_esp
 *
 * Returns 1 on success, 0 if the table is full.
 */
int sched_enqueue(process_t* proc);

/*
 * sched_dequeue(proc)
 *
 * Remove a process from the run queue.
 */
void sched_dequeue(process_t* proc);

/*
 * sched_tick(esp)
 *
 * Called from irq0_handler_main() on every timer interrupt, with the
 * current kernel ESP as argument (i.e. the top of the interrupted
 * context's register frame on the kernel stack).
 *
 * Saves esp into the current slot's sched_esp, advances the round-robin
 * counter, and calls sched_switch() if a new process should run.
 *
 * Must be called with interrupts disabled (inside IRQ handler — they
 * already are).
 */
void sched_tick(unsigned int esp);

/*
 * sched_yield_now(esp)
 *
 * Immediately switch to the next runnable process from a caller that already
 * owns a valid scheduler resume frame.
 *
 * This is used by scheduler-aware kernel paths, not by SYS_YIELD.  SYS_YIELD
 * parks with sti; hlt; cli and lets interrupt handling drive any scheduler
 * switch.  esp must point to the saved return address for sched_switch.
 * Interrupt stubs resume through iretd. A parked kernel task resumes
 * through sched_park_kernel_task's register restore and return.
 *
 * Resets the tick counter so the next process gets a full quantum.
 *
 * Must be called with interrupts disabled (the int 0x80 gate clears IF).
 */
void sched_yield_now(unsigned int esp);

/* Called with interrupts disabled after a kernel task marks itself asleep.
 * Returns immediately if nothing else can run. Recheck the wait condition
 * before idling. Never use this from an interrupt or a user task. */
void sched_park_kernel_task(void);

/*
 * sched_exit_current(esp)
 *
 * Terminate the current scheduled task without returning to it.
 *
 * The scheduler marks the task ZOMBIE, removes it from the run queue,
 * and switches directly to the next runnable task.  It does NOT call
 * process_destroy(); the waiter/reaper is responsible for freeing the
 * process later from a safe stack.
 */
void sched_exit_current(unsigned int esp);

/*
 * sched_kill(proc, esp)
 *
 * Asynchronously terminate a scheduled task.  If proc is the current task,
 * this follows the same no-return switch-away path as sched_exit_current().
 * If proc is not current, it is marked ZOMBIE and removed from the run queue;
 * a waiter that already owns the process_t remains responsible for destroying
 * it from a safe stack.
 */
void sched_kill(process_t* proc, unsigned int esp);

/*
 * sched_current()
 *
 * Returns the process_t* in the scheduler's current slot, or 0 when no
 * current slot has been selected.
 */
process_t* sched_current(void);

/*
 * sched_snapshot_process_group(pgid, out, max)
 *
 * Copy currently scheduled members of a process group into caller-provided
 * storage.  This lets process/terminal code decide what to signal or kill
 * without mutating the scheduler table while walking it.
 */
int sched_snapshot_process_group(unsigned int pgid, process_t** out, int max);

/*
 * sched_snapshot_all(out, max)
 *
 * Copy the current scheduler table into caller-provided storage. The snapshot
 * is intended for diagnostics and does not transfer ownership.
 */
int sched_snapshot_all(process_t** out, int max);
int sched_count(void);
int sched_capacity(void);

/*
 * sched_start(first_proc)
 *
 * Enter the scheduler for the first time by switching away from the
 * boot stack to first_proc's saved kernel stack.
 */
void sched_start(process_t* first_proc);

/*
 * sched_reap_zombies()
 *
 * Walk the run-queue table and destroy every process in ZOMBIE state
 * that is not the currently executing task.  Called from the reaper
 * kernel task; must not be called from an interrupt context.
 *
 * Returns the number of processes reaped.
 */
int sched_reap_zombies(void);

#endif /* SCHEDULER_H */
