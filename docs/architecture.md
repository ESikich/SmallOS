# Build/Boot Layout Ownership

Boot-image layout facts are owned by the files that define them, not by the Makefile:

* `src/boot/boot.asm` owns `BOOT_SECTOR_SIZE`
* `src/boot/boot.asm` owns `LOADER2_SECTORS`
* `src/boot/boot.asm` owns `MBR_PARTITION_TABLE_OFFSET`
* `src/boot/boot.asm` owns `MBR_PARTITION_ENTRY_SIZE`
* `src/boot/loader2.asm` owns `LOADER2_SIZE_BYTES`
* `Makefile` owns the generated stage-2 stack top
* `tools/mkext2.c` owns `TOTAL_SIZE_MB` / `TOTAL_BLOCKS`

The Makefile consumes these declarations while building `smallos.img`, and passes them into `mkimage` for final image assembly.

---

# Architecture Overview

This document describes how SmallOS boots, initializes, and executes programs.
For the ring-3 C runtime contract used by user ELFs, see
[`docs/user-runtime.md`](user-runtime.md).

---

# Boot Flow

```text
BIOS
  ↓
boot.asm (stage 1, 16-bit)
  ↓
loader2.asm (stage 2, 16-bit → 32-bit)
  reads boot-sector metadata, derives kernel LBA, loads kernel → 0x1000
  applies display policy: VBE framebuffer in auto mode, BIOS/VGA text in forced VGA mode
  ↓
kernel_entry.asm (32-bit)
  zeros BSS
  ↓
kernel_main()
  terminal_init()   ← VGA fallback backend + optional serial output
  gdt_init()        ← null, k-code, k-data, u-code, u-data, TSS + ltr
  paging_init()     ← identity-maps first 8 MB, enables CR0.PG
  memory_init()     ← bump allocator after high kernel BSS
  pmm_init()        ← E820-filtered bitmap allocator at 0x200000–0xFFFFFFF
  boot diagnostics  ← display-muted, serial/log PASS/WARN/FAIL checks
  fb_console_init() ← switch to framebuffer terminal when VBE boot info is valid
  keyboard/mouse/timer/idt
  #PF handler      ← logs CR2 / error code, kills user faults, panics on kernel faults
  sched_init()      ← initialise runnable task table
  ata_init()        ← prefer writable ATA storage when sector reads validate
  pci_init()        ← scan PCI config space and log network controllers
  nic_init()        ← bind a supported Ethernet adapter and set up packet IO
  tcp_init()        ← start TCP/network service task
  bootnet task      ← acquire DHCP lease, then best-effort NTP sync
  bootsvc task      ← start default user services after ext2 and splash are ready
  bootseq task      ← mount ext2, save log, preload shell, show splash, finish HID, resume shell
  process_start_reaper() ← create and enqueue zombie reaper task
  sched_start()     ← switch from boot stack into bootseq task with IF masked
  kernel task bootstrap enables IF on the task stack
```

---

## Stage 1 – boot.asm

* Loaded by BIOS at `0x7C00`
* Loads stage 2 via CHS `INT 0x13 AH=0x02` (`LOADER2_SECTORS`, fits within one track) to `0x80000`
* Must be exactly **512 bytes**, ending with `dw 0xAA55`

---

## Stage 2 – loader2.asm

Runs in **real mode**, then switches to **protected mode**.

* Checks `INT 0x13 AH=0x41` for LBA extension support — halts if not available
* Reads partition entry 0 from the MBR partition table, derives the kernel LBA and size from that entry, and loads the kernel to `0x1000` via `INT 0x13 AH=0x42`
* Sets up a generated temporary stack (`SP=0xFF00`, physical top `0x8FF00`), installs a temporary GDT, enables protected mode, and uses a 32-bit far jump into `init_pm`
* In protected mode, switches to `0x3FF000` as the boot/kernel stack top and jumps to kernel entry at `0x1000`

One value injected by Makefile at build time: the generated stack-top constants.

Loader2 GDT is temporary — kernel installs its own immediately.

---

## Kernel Entry – kernel_entry.asm

```asm
extern bss_start
extern bss_end

_start:
    mov edi, bss_start
    mov ecx, bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb            ; zero all BSS including page tables and PMM bitmap

    call kernel_main
```

BSS zeroing is mandatory. The three paging structures and the PMM bitmap live
in `.bss`, which the linker places at `0x100000` as a `NOLOAD` section. That
keeps the flat `kernel.bin` compact and prevents BSS zeroing from overwriting
loader-owned low memory such as boot info at `0x90000`. Without zeroing,
`paging_init()` can triple-fault and the PMM bitmap would falsely show all
frames as used.

---

# Kernel Initialization

Inside `kernel_main()`:

1. `terminal_init()` — VGA fallback backend and optional serial output
2. `gdt_init()` — install GDT with ring-3 segments and TSS; load task register with `ltr`
3. `paging_init()` — enable paging, identity-map 8 MB
4. `memory_init(PAGE_ALIGN(&bss_end))` — bump allocator starts after high kernel BSS
5. `pmm_init()` — bitmap allocator covers 0x200000 through the detected usable E820 ceiling, capped below 0x10000000; E820 usable ranges are freed, then boot/runtime reservations are marked used again
6. `kernel_selfcheck()` — report splash checks for TSS selector, boot stack, heap base after BSS, and PMM baseline
7. `fb_console_init()` — map and select the framebuffer backend when VBE boot info is valid
8. `keyboard_init()`, `mouse_init()`, `timer_init(SMALLOS_TIMER_HZ)`, `idt_init()` — input/timer drivers and interrupt table
9. `sched_init()` — initialise the scheduler data structures
10. `ata_init()` — software reset ATA primary channel (`0x1F0`), poll until ready
11. `pci_init()` — scan PCI config space and log discovered network controllers
12. `nic_init()` — bind a supported Ethernet adapter. QEMU/ESXi use the e1000 driver; the WYSE S10-class Realtek `10EC:8139` path uses the RTL8139 driver.
13. `tcp_init()` — create and enqueue the TCP/network service kernel task
14. `process_create_kernel_task("bootnet", ...)` — if a NIC is present, request DHCP IPv4 configuration from the attached network and then run best-effort NTP through the DHCP gateway. The runtime network config is shared by ARP, TCP, NTP, `netinfo`, and the `/bin/ip` and `/bin/ipconfig` configuration tools. Static IPv4 settings use the same `SYS_NET_OP` path and remain runtime-only.
15. `process_create_kernel_task("bootsvc", ...)` — wait until ext2 is mounted and the splash has been presented, then queue the default FTP, cserve, and TinySSH user services. Service status is appended to `/var/log/boot.txt` without drawing over the splash.
16. `process_create_kernel_task("bootseq", ...)` - create the post-diagnostics boot sequence task. `bootseq` mounts writable ATA, USB mass storage, or loader2 RAM fallback, saves the accumulated boot log to `/var/log/boot.txt` when the filesystem is writable, loads `/bin/login` suspended, and runs `/bin/bootsplash boot/splash.bmp`. While that splash remains visible, `bootseq` probes OHCI boot keyboard/mouse HID, starts the retrying USB HID service, captures input diagnostics, and refreshes the boot log. It then clears the splash, prints the welcome/time/network/memory summary plus `SmallOS ready`, and releases login. The native login prompt uses `/etc/passwd` and `/etc/shadow`, starts `/bin/shell` for the sample empty-shadow `root` account, and is relaunched after logout; if login cannot load, `bootseq` falls back to `/bin/shell` when available.
17. `sched_enqueue(boot_proc)` — make the boot sequence task runnable
18. `process_start_reaper()` — create and enqueue the zombie reaper kernel task
19. `sched_start(boot_proc)` - switch from the boot stack into the boot sequence task with interrupts still masked
20. kernel-task bootstrap enables interrupts before entering the task body

`sched_init()` must still be called before interrupts are enabled, and `sched_start()` must happen only after the first runnable task has been created. The first scheduler handoff is intentionally atomic so early IRQ0/IRQ12 delivery cannot interrupt the stack switch.

---

# GDT Layout

```text
Index 0   selector 0x00   null
Index 1   selector 0x08   kernel code   DPL=0   access=0x9A  gran=0xCF
Index 2   selector 0x10   kernel data   DPL=0   access=0x92  gran=0xCF
Index 3   selector 0x1B   user code     DPL=3   access=0xFA  gran=0xCF
Index 4   selector 0x23   user data     DPL=3   access=0xF2  gran=0xCF
Index 5   selector 0x28   TSS           DPL=0   32-bit available TSS
```

Selector values for ring-3 entries include RPL=3 in the low two bits (`0x18|3=0x1B`, `0x20|3=0x23`).

---

# Process Abstraction

Each user program launch still creates a `process_t` struct allocated from a single PMM frame. The same structure is now also used for kernel tasks such as the shell:

```c
typedef struct {
    u32*            pd;                     /* PMM-allocated page directory        */
    u32             kernel_stack_frame;     /* PMM frame for ring-0 syscall stack  */
    unsigned int    sched_esp;              /* kernel ESP saved on preemption      */
    process_state_t state;                  /* UNUSED / RUNNING / WAITING / ZOMBIE / EXITED */
    void          (*kernel_entry)(void);    /* kernel task entry point             */
    unsigned int    user_entry;             /* first ring-3 EIP for ELF tasks      */
    int             user_argc;              /* saved argc for bootstrap            */
    char*           user_argv[PROCESS_MAX_ARGS + 1]; /* saved argv pointers plus NULL */
    char*           user_arg_data;          /* PMM-backed argv string arena        */
    u32             user_arg_frame;         /* argv arena physical frame           */
    u32             user_arg_frames;        /* argv arena frame count              */
    int             user_envc;              /* saved env count for bootstrap       */
    char*           user_envp[PROCESS_MAX_ENVS + 1];  /* saved env pointers plus NULL  */
    char*           user_env_data;          /* PMM-backed env string arena         */
    u32             user_env_frame;         /* env arena physical frame            */
    u32             user_env_frames;        /* env arena frame count               */
    char            name[32];               /* null-terminated process name        */
    fd_entry_t*     fds;                    /* PMM-backed handle table             */
    unsigned int    fd_capacity;            /* allocated fd slots                  */
    unsigned int    fd_limit;               /* per-process fd limit                */
} process_t;
```

For runnable tasks, `sched_esp` is the saved kernel resume stack pointer used by the scheduler. Kernel tasks and ELF tasks can both have a valid seeded `sched_esp` before their first timer-driven switch.

`process_set_args()` copies argv strings into a PMM-backed `user_arg_data`
arena, populates `user_argv`, and guarantees `user_argv[user_argc] == NULL`.
`process_set_env()` does the same for the environment. This process-owned
storage is independent of syscall caller memory and remains valid until the
process is finally destroyed after exit/reaping.

The handle table is generic rather than file-specific now. `process_create()`
pre-opens fd `0`, `1`, and `2` as console handles for stdin/stdout/stderr;
GUI-launched shells replace those descriptors with a PTY slave so child
programs render inside the shell window. User-opened files and sockets start
at fd `3`. The table starts with 16 slots, grows from PMM-backed contiguous
frames on demand, and defaults to a 128-fd process limit with a 256-fd hard
cap.

Each handle slot carries its own kind and ops table:

```text
read / write / seek / poll / flush / close
```

`process.c` owns descriptor allocation, lifetime, and generic dispatch. The
resource backends own the behavior behind each handle: ext2-backed file
handles are shared open-file descriptions initialized by `vfs_file_init()` and
implemented in `vfs.c`, pipe handles point at refcounted one-page ring buffers
with read/write wait queues, socket handles point at `socket_t` objects
implemented in `socket.c`, and socket blocking readiness is tracked by
socket-owned wait queues. `dup*()` and `fork()` copy descriptors while sharing
file offsets/status flags; `FD_CLOEXEC` is per descriptor and honored by
`execve()`. The TCP
driver owns passive listeners plus outbound active-open streams in a
PMM-backed global 4-tuple connection table, with lazy 4 KiB PMM-backed RX
rings and lazy 16 KiB PMM-backed TX rings for streams; TX payloads remain
queued until ACKed, writable readiness reflects remaining TX capacity, and
global RX/TX caps bound ring allocation. Basic socket `shutdown()` half-close
state is split between the
socket object and TCP stream so `SHUT_RD` reports local EOF and `SHUT_WR`
drains queued TX before sending FIN, with FIN retransmission and late cleanup
on the passive close path. Console handles own terminal writes and
keyboard-buffer reads. PTY handles provide the same fd-facing read/write shape
for GUI shell sessions, with the GUI process holding the master side and the
user shell inheriting the slave side on fd `0`/`1`/`2`; PTYs also carry
kernel-backed termios state, window size, and foreground process-group fields
used by `tcgetattr`, `tcsetattr`, `TIOCGWINSZ`, `TIOCSPGRP`, and `TIOCGPGRP`.
The syscall layer therefore stays focused on user-pointer validation and dispatch
instead of knowing the internals of each resource type.

The user-space view of this fd table, including POSIX wrappers, stdio stream
state, cwd-relative path handling, and directory traversal, is documented in
[`docs/user-runtime.md`](user-runtime.md).

---

# Scheduler

A round-robin preemptive scheduler runs on every timer tick. The hardware rate is `SMALLOS_TIMER_HZ`, and the scheduler quantum is expressed as `SCHED_QUANTUM_MS` rather than a hardcoded tick count.

## Process table

The scheduler uses a PMM-backed dynamic `process_t*` run table. It starts at
32 entries and doubles as needed up to the public hard cap
`SCHED_MAX_PROCS == 128`. The separate process registry is also dynamic: it
starts at 64 entries and grows to 256 entries for lookup, parent/child
tracking, orphan handling, and accounting.

There is **no reserved slot 0** and no static sentinel `process_t`. The scheduler
treats the table as a simple dynamic array:

- `sched_enqueue()` appends a process at index `s_count`
- `sched_dequeue()` removes a process and compacts the array
- `sched_start()` scans the table to locate the requested starting process

All entries are treated uniformly — no index has special meaning.

The `pd == 0` convention still exists, but it is independent of table position:

- If `proc->pd == 0`, the kernel page directory is used
- Otherwise, the process page directory is used

This is handled dynamically when selecting CR3 (see `sched_proc_cr3()` in `scheduler.c`).

## Context switch path

```text
timer fires (IRQ0)
  ↓
irq0_stub — pusha + segment pushes, then push esp, call irq0_handler_main
  ↓
irq0_handler_main(esp)
  timer_handle_irq()
  EOI sent here (before sched_tick — see ordering note below)
  sched_tick(esp)
    ↓
    [if quantum not expired] return
    ↓
    save esp → s_table[current]->sched_esp
    pick next runnable entry (skip if sched_esp == 0 or state != RUNNING)
    sched_switch(&cur->sched_esp, nxt->sched_esp, next_cr3, next_esp0)
      load all args into registers
      *save_esp = current esp
      tss_set_kernel_stack(next_esp0)
      cr3       = next_cr3
      esp       = next_esp
      ret  ← resumes incoming context here
    ↓
    [outgoing context resumes here when switched back to]
  ↓
irq0_handler_main returns
  ↓
irq0_stub — add esp 4, pop segments, popa, iretd → ring 3 resumes
```

**EOI ordering**: EOI is sent before `sched_tick`. If `sched_switch` lands on a different context and the outgoing `irq0_handler_main` never returns through the normal path, the PIC is already unmasked and future timer ticks fire correctly on the new context. Sending EOI after `sched_tick` would permanently mask IRQ0 for the incoming context.

## SYS_YIELD integration

`sys_yield_impl()` no longer calls `sched_yield_now()` directly. It briefly
enables interrupts, executes `hlt`, disables interrupts again, and returns to
the caller. That gives the timer and device IRQ paths a chance to run; timer IRQ0
still owns round-robin switching through `sched_tick()`.

## Lifecycle

```text
foreground command:
  process_create()
  allocate proc->kernel_stack_frame
  seed proc->sched_esp         → first entry via elf_user_task_bootstrap()
  sched_enqueue(proc)
  process_wait(proc)           → shell waits until child is ZOMBIE
  process_destroy(proc)        → called from shell's safe stack on wakeup

bg (background):
  process_create()
  allocate proc->kernel_stack_frame
  seed proc->sched_esp         → first entry via elf_user_task_bootstrap()
  sched_enqueue(proc)
  return immediately           → no explicit waiter

SYS_EXEC (parent-waitable spawn):
  process_create()
  allocate proc->kernel_stack_frame
  seed proc->sched_esp         → first entry via elf_user_task_bootstrap()
  sched_enqueue(proc)
  process_claim_for_wait(proc) → parent owns child until waitpid() or parent exit
  return child pid

SYS_FORK + SYS_EXECVE (POSIX-shaped):
  process_fork_from_syscall()
  clone VM areas and copy-on-write share private user pages
  duplicate fd table entries    → shared open-file descriptions
  parent returns child pid
  child returns 0 from same syscall frame
  child may dup2 pipe ends, close unused fds, then execve()
  execve replaces user image and closes FD_CLOEXEC descriptors

user shell bg (reattachable background):
  process_create()
  allocate proc->kernel_stack_frame
  seed proc->sched_esp         → first entry via elf_user_task_bootstrap()
  sched_enqueue(proc)
  parent shell receives child pid
  user shell job table stores pid → jobs / fg / kill own waitpid/kill flow

Ctrl+Z during fg:
  process_key_consumer()
  if the native shell owns a detachable foreground wait:
    record detach request
    restore shell keyboard consumer
    process_wait_detachable() returns without destroying the job
  otherwise:
    send SIGTSTP to the foreground process group
    mark members stopped and wake waitpid(..., WUNTRACED)

sys_exit:
  paging_switch(kernel_pd)
  sched_exit_current((unsigned int)regs)
  mark task ZOMBIE
  switch to next runnable task
  [foreground] process_destroy() called by process_wait() in shell
  [background] process_destroy() called by process-registry reaper
  [SYS_EXEC/SYS_FORK] process_destroy() called by waitpid(), or by reaper after parent exit
  [user shell job] process_destroy() called by waitpid(), or by reaper after parent exit

reaper task (permanent kernel task):
  loop:
    sched_reap_zombies()       → destroy unclaimed registry ZOMBIE processes
    sti; hlt                   → sleep until next timer tick
```

---

# Interrupt Architecture

## IDT entries

```text
0    → #DE divide error
1    → #DB debug
2    → NMI
3    → #BP breakpoint
4    → #OF overflow
5    → #BR bound range exceeded
6    → #UD invalid opcode
7    → #NM device not available
8    → #DF double fault — VGA `DF!` marker and halt
10   → #TS invalid TSS
11   → #NP segment not present
12   → #SS stack segment
13   → #GP general protection
14   → #PF page fault
16   → #MF x87 floating-point fault
17   → #AC alignment check
19   → #XM SIMD floating-point fault
20   → #VE virtualization exception
32   → IRQ0 (timer, DPL=0)
33   → IRQ1 (keyboard, DPL=0)
44   → IRQ12 (mouse, DPL=0)
128  → syscall int 0x80 (DPL=3 — callable from ring 3)
```

## IRQ0 flow (with scheduler)

```text
timer fires
  ↓
irq0_stub: pusha, push segments, push esp, call irq0_handler_main(esp)
  ↓
irq0_handler_main:
  timer_handle_irq()
  EOI (outb 0x20, 0x20)        ← before sched_tick
  sched_tick(esp)
    [may call sched_switch and not return to this invocation]
  ↓
irq0_stub: add esp 4, pop segments, popa, iretd
```

## IRQ1 flow

```text
irq1_stub: pusha, push segments, push esp
  ↓
irq1_handler_main:
  EOI (outb 0x20, 0x20)        ← sent before handler (consistent with IRQ0 pattern)
  keyboard_handle_irq()
  ↓
irq1_stub: pop segments, popa, iretd
```

## IRQ12 flow

```text
irq12_stub: pusha, push segments, push esp
  ↓
irq12_handler_main:
  EOI slave PIC (outb 0xA0, 0x20)
  EOI master PIC (outb 0x20, 0x20)
  mouse_handle_irq()
  ↓
irq12_stub: pop segments, popa, iretd
```

## Syscall flow (ring 3 → ring 0 → ring 3)

```text
int 0x80 (CPL=3)
  ↓
CPU: load SS0/ESP0 from TSS — switch to per-process kernel stack
CPU: push SS, ESP, EFLAGS, CS, EIP
  ↓
isr128_stub: pusha, push segments, push esp, call syscall_handler_main(regs)
  ↓
regs->eax = result
  ↓
pop segments, popa, iretd → ring 3 resumes
```

The `isr128_stub` frame (pusha + 4 segment pushes + esp) determines
`syscall_regs_t` and is the frame normal syscalls return through. `SYS_YIELD`
parks with `sti; hlt; cli`; scheduler switches are still driven by IRQ paths
such as timer preemption.

Normal syscalls return through this saved interrupt frame. `SYS_EXIT` is the exception: it switches to the kernel page directory, marks the current task `PROCESS_STATE_ZOMBIE` through `sched_exit_current()`, and switches away instead of unwinding through the original `iretd` path.

`SYS_READ` parks the calling process in `PROCESS_STATE_WAITING` and halts with `hlt` until a keypress arrives. It does **not** call `sched_yield_now()` — the process stays on the kernel stack inside `sys_read_impl` and is resumed there by the scheduler after `process_key_consumer()` marks it `RUNNING` again.

---

# Terminal + Shell

## Terminal

`terminal.c` owns terminal semantics and dispatches through an active backend. It provides `terminal_putc`, `terminal_puts`, `terminal_put_uint`, `terminal_put_hex`, cursor control, scrolling behavior, ANSI cursor/clear handling, and runtime `terminal_rows()` / `terminal_cols()` queries. Serial mirrors the original terminal bytes and remains the headless test truth. Display backends receive decoded glyph bytes: `unicode.c` validates UTF-8 streams and maps supported Unicode codepoints onto the CP437/VGA font slots used by both VGA text and the framebuffer console.

The default backend is VGA text mode (`0xB8000`) for early/fallback/debug output. When `DISPLAY_BACKEND=auto` and loader2 provides valid VBE boot info, `fb_console.c` maps the linear framebuffer at `0xD0000000` and switches to a white-on-black 8x16-font framebuffer backend. At 1024x768 this exposes a 128x48 terminal while keeping VGA text available for panic/double-fault markers. With `DISPLAY_BACKEND=vga`, loader2 stays in BIOS/VGA text mode, leaves framebuffer boot info invalid, still collects E820, and the kernel leaves the VGA backend active.

User graphics programs sit above the framebuffer display syscalls. The shared
helper in `src/user/gfx.c` queries display geometry, requires XRGB8888/32 bpp,
acquires exclusive graphics mode, allocates a full-screen user backbuffer,
provides reusable `gfx_surface_t` allocation/copy helpers, and presents that
buffer with `SYS_DISPLAY_BLIT` or sub-rectangles with `SYS_DISPLAY_BLIT_STRIDE`.
Those copy-style blit syscalls keep every framebuffer page coherent when page
flipping is available, so dirty-rectangle applications such as `gui` can keep
using normal backbuffer semantics without exposing stale pixels from a hidden
page.
The GUI layers a clipped canvas, bounded damage collector, reusable controls,
software cursor, and z-order stack over `gfx.c`. Application types receive
keyboard, pointer, wheel, resize, tick, and guarded-close events and return
explicit handled/redraw/close results. Private state exists only while its
window is open. A single descriptor registry owns launcher labels/order, icons,
size constraints, tick policy, and callbacks. Public application callbacks use
`gui_app_context_t`; the public window value is an opaque handle. Files,
Editor, System, Config, About, Viewer, Tasks, and Network are compiled as
application modules, while the desktop loop owns policy rather than
application-specific event branches. Applications draw into clipped,
client-local surfaces and cannot access mutable window or compositor fields.
The theme module owns the fixed bitmap font, retro palette, text renderer, and
shared control styles; preference parsing and persistence remain separate.
The complete window record, fixed eight-slot array, z-order stack, focused
window index, and hit testing are private to the window manager; other desktop
services manipulate them through internal accessors.
Context services provide state and client-size access, focus and pointer
capture, dynamic titles, local invalidation, close requests, registered-app
launching, and framework-owned filtered file-picker and dialog modals.
The framework runtime is the sole constructor of opaque application contexts
and owns descriptor lookup, lifecycle dispatch, timer deadlines, generic wait
FD enumeration, and FD-ready delivery. The desktop shell separately owns
wallpaper, shortcuts, Start, taskbar paging, clock state, and notices. The modal
manager copies requests into bounded storage, captures all desktop input while
active, and keeps result paths or text alive only for the result callback.

The bottom taskbar, generated Start menu, window stacking, minimize/restore,
maximize, snapping, Alt+Tab, and the fixed eight-window limit form the desktop
shell. Scene changes are copied by dirty rectangle; events that
produce no pixel damage never become implicit full-screen repaints. Dirty
scene rectangles are presented around the software cursor footprint before the
cursor overlay is refreshed, preventing application ticks such as editor caret
blinks from briefly replacing the pointer with underlying scene pixels. The mouse
pointer remains an immediate overlay that restores and redraws independently
of the paced scene. The GUI and terminal editors share one line-buffer and
file-persistence model. GUI editor selections are anchor/caret ranges; keyboard
and captured pointer motion update the caret, while range deletion stays in the
shared model. The desktop owns an internal clipboard shared by editor windows,
so no kernel clipboard ABI is required. Reusable layout helpers compute inset,
stacked, and equal-row control geometry. Only one desktop-wide modal is active
at a time. The modal manager owns copied picker/dialog requests, captures input
before the desktop shell, dismisses silently with its owner, and dispatches
transient button/text or picker results. The shared file-picker state owns
directory enumeration, filename input, focus traversal, scrolling, and pointer
capture while the hosting application decides what an accepted Open or Save As
path means. Composition walks windows front-to-back and subtracts opaque frame
and client regions before drawing lower layers. Shadows stay non-opaque, and a
bounded-region overflow safely falls back to the original dirty rectangle.
The current compositor module owns dirty-region storage, rolling and cumulative
performance counters, and paced-frame deadlines. Scene traversal, cursor and
dirty-rectangle presentation, drag overlays, compatibility handoff, and the
combined input/deadline loop still reside in the desktop runtime; they are not
application-visible and remain the principal runtime responsibilities left to
extract.
The second full-screen graphics presentation surface was removed; strided
display blits now present directly from the backbuffer, with bounded scratch
allocation reserved for operations that truly require packed pixels.
When the framebuffer backend can page flip, the display owner can also map the
page-flip aperture with `SYS_DISPLAY_MAP` and present already-rendered hidden
pages with `SYS_DISPLAY_PRESENT_PAGE`. That path is intentionally lower level
than `gfx.c`: ports that already own their frame pacing, such as Wolf3D, can
render directly into mapped VRAM and use the syscall only for the synchronized
page flip instead of copying the full frame through the kernel. The BGA
framebuffer backend waits for a fresh vertical-retrace edge before changing the
scanout offset, which keeps page flips out of active scanout and reduces top-edge
tearing for ports that present frequently.
`src/user/gfx_indexed.c` builds on that base with
an 8-bit shadow pixel plane, a 256-entry XRGB palette, and dirty-rectangle
presentation for programs that still think in indexed color. `src/user/gfx_text.c`
adds a small bitmap font and VGA-style text cell drawing for framebuffer tools
that need their own text overlays. `bmpview` uses the framebuffer path for
scaled/centered BMP presentation, `bin/bootsplash` uses it for the startup
`/boot/splash.bmp` image that stays visible until the welcome screen,
`bin/diskview` uses it for an ext2 used/free allocation map, and
`usr/bin/plasma` uses it as a simple animated graphics smoke demo.
`usr/bin/mandel` uses the same helper for an interactive Mandelbrot view and
polls `SYS_MOUSE_READ` for cursor deltas.

`usr/bin/fractint` is built from upstream Xfractint 20.04p16. The SmallOS port
keeps Fractint's normal calculation engines and classic keyboard/menu behavior.
The SmallOS-owned adapter lives outside the upstream source tree in
`src/user/ports/fractint/`. It supplies the program-facing pieces only: fixed
1024x768 indexed framebuffer video mode, narrow Unix/X compatibility entry
points, and keyboard polling. It uses the shared `gfx_indexed` helper for
palette-backed pixels and dirty presentation, and the shared `gfx_text` cell
drawer for menus while the adapter keeps Fractint's screen-stack semantics.
Generic hosted-C capabilities belong to the SmallOS user runtime instead. C library
pieces live in `src/user/libc/` and build `libc.a`,
math lives in `src/user/libm/` and builds `libm.a`, and POSIX APIs that depend
on descriptors or timers live in `src/user/posix/` and build `libposix.a`.
Fractint's common sources compile against public headers from
`src/user/include/`; the official source release in `third_party/fractint` is not
modified for SmallOS compatibility. The SmallOS adapter also compiles against
the public header surface rather than raw `src/user/internal/` helpers.
The generated Fractint help file is installed under `/usr/share/xfractint`.

The framebuffer path deliberately stays indexed-color rather than translating
Fractint into a native truecolor renderer. Plotting stores the Fractint color
index in a shadow pixel plane, writes the corresponding XRGB8888 value into the
SmallOS `gfx` backbuffer, and recolors the screen when Fractint rewrites the
DAC palette. Palette channels are treated as Fractint/VGA 6-bit DAC values and
expanded at the adapter boundary; preloaded palettes and `map=` state are not
overwritten by the default palette initializer.

Fractint looks for support files by filename under `SRCDIR`, which the SmallOS
build sets to `/usr/share/xfractint`. The guest image stages the generated help
database, `sstools.ini`, and upstream maps, parameter sets, formulas, L-systems,
and IFS files both at the search root and under their canonical upstream
subdirectories. This lets entries such as `map=altern.map` and
`map=maps/altern.map` resolve through normal filesystem paths.

`usr/bin/wolf3d` is the Wolfenstein 3-D source-port integration point. The
upstream id-Software source is tracked as the `third_party/wolf3d` submodule
and is not modified for SmallOS. The shipped command stays a thin launcher:
it changes into `/usr/share/wolf3d`, passes arguments to the renamed upstream
main, and lets SmallOS-owned shims provide the DOS, BIOS, VGA, timer, input,
file, sound, and config surface that the Borland-era code expects. Wolf renders
indexed 320x200 pages in userland, scales them into mapped framebuffer pages
when the display fast path is available, and falls back to normal display
blits otherwise. Digitized effects use the generic sound syscall, which prefers
AC97 PCI bus-master playback when QEMU exposes it and falls back to SB16 only
when needed. AdLib SFX and music use the same syscall surface to stream OPL2
register writes to the
Yamaha-compatible device at port 0x388. The generated upstream objects
now reach the sign-on/title/menu path and early gameplay frames with staged
data, while `usr/libexec/tests/wolf3d-srcprobe` keeps bounded startup,
menu, first-frame, and level-completion intermission probes available for
regression checks.
`CONFIG.` is serialized in the original DOS-width layout, with legacy
host-width config migration and validation in the port shim, and Wolf display
and input ownership is released on normal/error exits. Game data stays outside
git; `make wolf3d-shareware-data` can populate `.state/wolf3d/` with the
shareware `.WL1` data set from Wolf3D.net. Normal builds stage cached files
into `/usr/share/wolf3d`; other lean images can set `WOLF3D_STAGE_DATA=0`.

The level-completion path is a useful OS boundary test. Upstream Wolf resets
its DOS `TimeCount` during some intermission animation loops, so SmallOS-owned
sound completion must not depend on that game-local counter. The port tracks
PC speaker and AdLib effect deadlines against the SmallOS monotonic clock while
letting the original code keep its `SD_SoundPlaying()` waits. Longer term,
that pressure points toward a fuller kernel sound status/wait surface so ports
do not need to mirror playback deadlines in userland.

## Shell

```text
keyboard IRQ → keyboard_handle_irq()
  ↓
  decode scancode → key_event_t
  ↓
  call registered consumer (keyboard_consumer_fn)
  ↓
  [process consumer]
  process_key_consumer()
  ASCII → keyboard_buf_push_char()
  Ctrl+C → raw byte for SYS_READ_RAW prompt readers,
           otherwise signal/terminate foreground group
  ↓
  SYS_READ / SYS_READ_RAW drain kb_buf for the foreground user process
  SYS_POLL / SYS_EPOLL_WAIT on console fd 0 register the same keyboard waiter
```

The active consumer is managed by `keyboard_set_consumer()`:
- `process_set_foreground(proc)` clears `kb_buf` (discarding any stale input, e.g. the Enter that launched the foreground program), records the foreground process group, then registers `process_key_consumer` when a user process takes the foreground
- `process_set_foreground_preserve_input(proc)` keeps already-buffered input while refreshing the same foreground owner; bootseq uses an explicit `process_set_foreground(shell)` before resuming the suspended user shell so PS/2 and USB keyboard events are routed to the prompt immediately
- `process_key_consumer` pushes ASCII into `kb_buf`; after each push it checks `keyboard_get_waiting_process()` and, if a process is parked in `PROCESS_STATE_WAITING`, sets it back to `PROCESS_STATE_RUNNING` and clears the waiter slot so the scheduler picks it up. The waiter may come from blocking `SYS_READ`, `SYS_READ_RAW`, or sleeping `SYS_POLL`/`SYS_EPOLL_WAIT` on a console descriptor.
- Ctrl+C is normally handled by `process_key_consumer` as a terminal interrupt for the foreground process group. Matching signalfds receive `SIGINT`; otherwise the group gets exit status `130`, pending console/socket waits are cleared, and any actively running member is switched away from the IRQ1 frame. If the foreground console owner is parked in `SYS_READ_RAW`, as the user shell is while editing its prompt, Ctrl+C is queued as byte `0x03` so the editor can cancel the current line without killing the shell. An exclusive display/input owner instead consumes the already-queued structured key event, so GUI shortcuts such as copy do not also generate terminal signals.
- Ctrl+Z keeps the native shell's detachable `fg` behavior for shell-owned jobs,
  and otherwise delivers `SIGTSTP` to the foreground process group. Stopped
  tasks remain waitable through `waitpid(..., WUNTRACED)` and resume on
  `SIGCONT`.
- `process_set_foreground(0)` leaves the process input router registered but clears the foreground reader/group, so key events are ignored until a new foreground process is installed

The keyboard driver makes no routing decisions. It decodes scancodes and calls whoever is registered. USB boot keyboards feed this same path by translating HID boot reports into set-1 scancodes and injecting them through `keyboard_inject_scancode()`.

Userland programs that need decoded special keys should use the public
`term_keys.h` helper installed in `/usr/include` and backed by `libc.a`. It
reads fd `0` through `SYS_READ_RAW`/`SYS_POLL` and returns stable `TERM_KEY_*`
values for arrows, Home/End, Insert/Delete, PageUp/PageDown, F1-F4, and common
control keys. Console `SYS_POLL` participates in the keyboard wakeup path, so
nonblocking checks and blocking poll/select-style prompt editors observe the
same keypress stream. Fractint and `mandel` use this shared path instead of
carrying program-local ANSI escape parsers.

The boot sequence launches native `/bin/login` as the interactive gate. The old
kernel shell is no longer linked into the kernel image. A successful shadow-
backed root login starts `/bin/shell`; `/bin/sh` is a tiny launcher for BusyBox
`ash` with basic job control, and `/usr/bin/busybox` fills missing Unix applets
after native `/bin`, `/usr/bin`, and `/usr/sbin` command lookup.

Mouse input is intentionally lower-level today. `mouse.c` initializes the PS/2
auxiliary port, decodes 3-byte relative-motion packets on IRQ12, drains VMware
absolute-pointer events when the VMware backdoor is present, and accepts
relative packets injected by the OHCI USB boot mouse path. All paths store
accumulated `dx`/`dy` plus button bits. User programs can call `SYS_MOUSE_READ`
to copy and clear the accumulated movement, or use `SYS_INPUT_READ` when they
want queued keyboard and mouse events together. GUI-style event loops can use
`SYS_INPUT_FD_WAIT_UNTIL` to sleep until input arrives, one of their poll fds is
ready, or an absolute tick deadline is reached. The older
`SYS_INPUT_WAIT_UNTIL` input/deadline operation and ordinary `poll()` remain
compatible. The GUI uses the combined wait for PTY readiness and application
deadlines, so a quiet desktop or Shell does not require a periodic 60 Hz loop;
60 FPS pacing is retained only for dragging and explicit animation.

OHCI USB boot HID is claimed after storage mount so real USB boots can load the
shell from the same device path first. The first HID probe runs before the shell
is released; if either the boot keyboard or boot mouse is missing, the `usb`
kernel task retries once per second and skips any port already owned by USB
storage or an active HID endpoint. The matcher accepts keyboard and mouse
protocol interfaces even when older firmware does not report the exact boot HID
subclass, then requests boot protocol before polling. USB keyboard reports are translated into
set-1 scancodes; USB mouse reports are injected into the normal mouse state.
The shell-facing USB and mouse diagnostics are userland programs
(`/bin/usbinfo`, `/bin/usbports`, `/bin/usbdiag`,
`/bin/usbpeek`, `/bin/usbpower`, `/bin/usbmouse`, and
`/bin/mousetest`) that call narrow diagnostic syscalls. Passive USB port
views are copied out as structured snapshots and formatted by `usbports` and
the passive half of `usbdiag`; active OHCI descriptor peeks still execute in
the kernel. The kernel still owns OHCI/MMIO access, boot-HID session state, and
mouse report injection.

---

# User Programs

Entry point convention:

```c
void _start(int argc, char** argv, char** envp)
```

That convention is the low-level kernel launch ABI. Hosted-style user programs
can instead link `src/user/crt/crt0.c`, define
`main(int argc, char** argv, char** envp)`, and let the CRT adapter set
`environ` before calling `sys_exit(main(argc, argv, envp))`.

Direct `_start(argc, argv)` programs remain supported for low-level probes and
freestanding tests; the extra cdecl argument is ignored by two-argument
callees.

Static and legacy dynamic programs are linked at fixed virtual address
`0x400000`; selected PIE dynamic programs are linked as base-zero `ET_DYN`
images and loaded at `USER_PIE_BASE` (`0x01000000`). All user mappings are
process-private below `USER_STACK_TOP`, and programs enter CPL=3 through
`iret`. They use the `int 0x80` syscall ABI for kernel services.

---

# Physical Memory Layout

```text
0x00007C00   bootloader stage 1
0x00080000   loader2 stage 2 (done after protected-mode jump)
0x00001000   kernel image
0x00090000   loader-written boot info
0x00091000   copied BIOS font
0x00100000   kernel .bss start (NOLOAD; page tables, PMM bitmap, early buffers)
bss_end      kernel .bss end (depends on static buffers and build profile)
PAGE_ALIGN(bss_end)
             bump allocator base — permanent kernel structures
0x003FF000   KERNEL_BOOT_STACK_TOP (defined in `memory.h`) — boot stack top
             (grows downward; fallback ESP0 for kernel tasks such as the shell)
               kmalloc()      — long-lived kernel-owned data only
0x00200000   PMM base — reclaimable frames
               initialized from E820 usable RAM, with SmallOS reservations
               marked used again
               pmm_alloc_frame() — process_t structs, process PDs,
                                   ELF segment frames, user stack frames,
                                   all process-private page tables,
                                   per-process kernel stack frames
0x10000000   PMM ceiling (256 MB cap, 254 MB managed above 0x200000)
0x00400000   USER_CODE_BASE — user ELF virtual address (per-process mapping)
0x01000000   USER_PIE_BASE — deterministic PIE main executable base
0x04000000   USER_MMAP_BASE — loader DSO / mmap arena base
0x08000000   USER_INTERP_BASE — dynamic interpreter base
0x10000000   USER_HEAP_BASE — user heap base
0xBFFFF000   user stack virtual address (per-process mapping)
```

---

# Virtual Address Layout Per Process

```text
0x00000000 – 0x003FFFFF   shared supervisor-only mappings (inaccessible from ring 3)
0x00400000 – 0x007FFFFF   user ELF segments (private, PAGE_USER | PAGE_WRITE)
0xBFFFF000                user stack page (private, PAGE_USER | PAGE_WRITE)
0xC0000000 – 0xFFFFFFFF   shared kernel mappings (supervisor-only)
0xE0000000 – 0xE7DFFFFF   shared kernel PMM alias, mapping physical
                          0x00200000 – 0x07FFFFFF
```

## Process Paging Ownership

User processes own their paging structures:

* Page directory — PMM-allocated, freed on process exit
* User-space page tables — PMM-allocated, freed on process exit
* User-space frames (ELF, stack) — PMM-allocated, freed on process exit

Kernel mappings remain shared from `kernel_page_directory` and are never reclaimed by per-process teardown.

`process_pd_destroy()` walks the user PDE range, frees all mapped user frames, frees each private user page table, then frees the page directory frame itself.

PMM-owned memory is stored and passed around as physical frame addresses.
Kernel code dereferences that memory through `paging_phys_to_kernel_virt()`;
page tables and CR3 continue to contain physical addresses. The low identity
map remains for boot compatibility and early kernel-owned memory, not as the
PMM-frame access API.

---

# ext2 Partition

A 32 MB ext2 volume is appended to the disk image directly after the kernel.
The seeded tree uses normal ext2 native directory entries under `/bin`,
`/usr/bin`, `/usr/include`, `/usr/lib`, `/usr/libexec/tests`, `/usr/sbin`,
`/usr/share/examples/tinycc`, `/usr/share/man`, `/etc`, `/var`, and `/tmp`.
The `/usr/include` and `/usr/lib` trees are the guest C build sysroot used by
SmallOS-hosted TinyCC and hosted GNU binutils linker flows.

Built by `tools/mkext2.c` — a host C tool with no external filesystem tooling
required. The tool writes the ext2 superblock, group descriptor, block and
inode bitmaps, inode table, directory entries, and file data directly.

Volume layout (within the partition image):

```text
byte offset 1024    ext2 superblock
block 1             block group descriptor table
block 2             block bitmap
block 3             inode bitmap
blocks 4-131        inode table
block 132+          file and directory data blocks
```

The ext2 start LBA is computed during final image assembly by `mkimage` as `kernel_lba + kernel_sectors` and written into partition entry 1 of the MBR partition table. `loader2.asm` reads partition entry 0 to load the kernel. With the default `BOOT_RAMDISK_FALLBACK=never` policy, normal VM/IDE boots skip the fallback preload. `BOOT_RAMDISK_FALLBACK=auto` preloads the used portion of partition entry 1 only when EDD does not identify the boot drive as USB or ATA. USB image and explicit fallback targets force `BOOT_RAMDISK_FALLBACK=always` so hardware-oriented builds retain a BIOS preload path, while direct QEMU USB storage runs keep it disabled to test `usb0` directly. At runtime, the storage policy selects a block backend, reads sector 0 through that backend, extracts the ext2 partition metadata, and uses it to locate the live volume. It tries writable ATA first, then USB mass storage (`usb0`), then the preloaded RAM fallback when one exists.

Verified by `make image-layout-check`: partition entry 1 has type `0x83` and
points at the appended ext2 image; the runtime then validates magic `0xEF53` in
the ext2 superblock.

---

# ATA Disk Driver

`src/drivers/ata.c` provides 28-bit LBA sector reads and writes from the primary
ATA channel. It discovers PCI IDE bus-master registers and uses bounce-buffered
DMA when available, then falls back to the original port-I/O polling path if DMA
is unavailable or fails. QEMU emulates the primary channel at `0x1F0`.

# USB Mass Storage

`src/drivers/usb_storage.c` exposes the first supported OHCI USB mass-storage
device as `usb0` through the same `block_device_t` interface used by ATA. It
implements USB Bulk-Only Transport with INQUIRY, TEST UNIT READY, REQUEST SENSE,
MODE SENSE(6) for write protection, READ CAPACITY(10), READ(10), WRITE(10), and
SYNCHRONIZE CACHE(10). Each command moves at most 4 KiB. Write data passes
through one kernel page because callers may hand over user memory the controller
cannot address. Stalls and transport errors go through BOT reset recovery and up
to three attempts. A device without SYNCHRONIZE CACHE counts as having no cache.

A filesystem call claims the USB bus with `usb_bus_op_begin()` before it starts.
A process killed while the bus is busy, for example by Ctrl+C on a USB keyboard,
leaves its open files to `process_destroy()`, since the kill may be running
inside the task that owns the bus.

`src/drivers/usb.c` also owns OHCI boot HID enumeration. Keyboard and mouse
discovery remain retryable after the first failed pass; failed attempts restore
the controller's next address slot so late or slow devices do not exhaust
address space.

```text
ata_init()
  outb(0x3F6, 0x04)    SRST = 1 (software reset)
  400ns delay
  outb(0x3F6, 0x00)    SRST = 0
  poll BSY until clear

ata_read_sectors(lba, count, buf)
  poll BSY
  write drive register: 0xE0 | (lba >> 24) & 0xF   (master, LBA mode)
  write sector count, LBA0/1/2
  outb(command, 0x20)   READ SECTORS
  for each sector:
    400ns delay
    poll DRQ (abort on ERR/DF)
    inw × 256           read 512 bytes via 16-bit data register
```

---

# ELF Execution Model

```text
usr/bin/hello arg1
  ↓
vfs_load_file_owned("hello", &size, &frame, &frames)
  → backend lookup, follow block chain, load into a private PMM image buffer
  ↓
elf_run_image(data, argc, argv)
  ↓
validate ELF magic
process_create("elf")           → allocate process_t from PMM
process_pd_create()             → fresh physical PD frame (pmm_alloc_frame), kernel entries shared
map ELF segments                → pmm_alloc_frame() per page, PAGE_USER at 0x400000
map user stack                  → pmm_alloc_frame(), PAGE_USER at 0xBFFFF000
alloc kernel stack              → pmm_alloc_frame(), per-process ring-0 stack for syscalls/interrupts
elf_seed_sched_context()        → copy argv into the PMM-backed argv arena, set proc->user_entry, build proc->sched_esp
                                   seeded to re-enter via elf_user_task_bootstrap()
proc->state = RUNNING
sched_enqueue(proc)             → child becomes a runnable task
process_set_foreground(proc)    → foreground reader/group for interactive waits

[foreground commands wait; bg returns immediately]

scheduler enters child via elf_user_task_bootstrap()
  tss_set_kernel_stack(proc->kernel_stack_frame + PAGE_SIZE)
  paging_switch(proc->pd)
  iret → ring 3 with IF set
  ↓
[program runs at CPL=3; timer schedules it normally]
  ↓
sys_exit() → int 0x80 → sched_exit_current((unsigned int)regs)
  paging_switch(kernel_pd)
  proc->state = ZOMBIE
  sched_dequeue(cur)
  switch to next runnable task
  process_destroy(proc) later   → waiter reaps from a safe stack
```

---

# SYS_EXEC / SYS_FORK / SYS_EXECVE

A running user process can invoke a named child through the legacy spawn-style
ELF creation path:

```text
sys_exec("hello", argc, argv)   [ring-3 call via int 0x80]
  ↓
sys_exec_impl()
  copy name from user address space to kernel stack buffer
  ↓
elf_run_named(kname, argc, argv)
  ↓
elf_run_image()                 [create process, allocate kernel stack, seed bootstrap, enqueue]
  process_claim_for_wait(child)
  ↓
sys_exec_impl returns child pid
  ↓
isr128_stub iretd → parent resumes in ring 3 and may waitpid(pid)
```

This is async spawn, not blocking foreground execution. POSIX-shaped userland
uses `fork()` to clone the current process, `dup2()` to wire pipe ends or other
descriptors, and `execve()` / `execvp()` to replace the child image while
preserving pid, cwd, process group, and non-`FD_CLOEXEC` descriptors.
The user shell uses `SYS_EXEC_FG` plus `SYS_WAITPID_FG` for foreground
external commands: the child starts in a new process group, inherits cwd and fd
`0`/`1`/`2`, becomes the foreground terminal owner while it runs, and then
returns control to the shell.

---

# Build System

## Disk image layout

```text
LBA 0                     boot.bin
LBA 1 ... loader2_sectors loader2.bin
LBA kernel_lba ... N      padded kernel region
LBA N+1 ...               ext2.img
```

`kernel.bin` is padded to a sector boundary during final image assembly by `mkimage`. `kernel_lba` is derived from the actual loader2 size, and `ext2_LBA = kernel_lba + kernel_sectors` is written into partition entry 1 of the MBR partition table.

## Key generated artifacts

```text
build/gen/<profile>/loader2.gen.asm
                                stack-top values injected
build/bin/<profile>/ext2.seed.img
                                32 MB seeded ext2 image built by build/tools/mkext2
.state/ext2.img             mutable ext2 working copy used by normal runs
build/tools/mkext2          host tool for ext2 volume construction
build/tools/mkimage          host tool for final disk image assembly
build/obj/<profile>/kernel/setjmp.o
                                assembled from src/kernel/setjmp.asm
build/obj/<profile>/kernel/sched_switch.o
                                assembled from src/kernel/sched_switch.asm
```

---

# Known Limitations

* PIE executable placement is deterministic; ASLR/randomized bases are not implemented yet
* `SYS_EXEC` is legacy async spawn; userland receives a pid and can collect it with `waitpid()`
* `MAP_SHARED` and hardware-enforced execute permissions are not implemented; `PROT_EXEC` is tracked in VM metadata for loader/runtime policy

---

# Debugging Map

| Stage              | Tool                                                    |
| ------------------ | ------------------------------------------------------- |
| boot (real mode)   | BIOS print (int 0x10)                                   |
| early kernel       | VGA direct (0xB8000)                                    |
| kernel             | terminal_puts (active backend, optional serial mirror)  |
| user process       | sys_write / sys_putc / sys_read                         |
| memory accounting  | meminfo command                                         |
| process accounting | top command via scheduler process snapshots             |
| BIOS memory map    | memmap command                                          |
| hardware summary   | cpuz command via CPUID and diagnostic syscalls          |
| disk reads         | ataread <lba> command, via mounted block device         |
| crash analysis     | QEMU -d int,cpu_reset,guest_errors -D qemu.log          |

---

# Summary

SmallOS is currently:

```text
two-stage bootloader (CHS + LBA)
paging enabled (identity-mapped 8 MB)
GDT with ring-3 user segments and TSS
process_t abstraction — per-process struct (PD, kernel stack, exit ctx, sched_esp, argv storage, name)
per-process page directories — address space isolation, fully reclaimed on exit
ring-3 ELF execution (hardware privilege enforcement)
int 0x80 syscall interface (DPL=3 gate, TSS stack switch)
negative errno syscall convention — kernel returns raw `-errno`; POSIX user wrappers translate to `-1` plus `errno`
argv copied into process_t kernel storage before CR3 switches
clean process exit via `PROCESS_STATE_ZOMBIE` transition and later reap from a safe stack
physical memory manager (bitmap, all frames reclaimed on exit — no leak)
per-process kernel stacks (PMM frame per process, freed on exit)
SYS_READ / fd 0 — true blocking keyboard input through the console handle: parks process in PROCESS_STATE_WAITING, woken by keyboard IRQ via process_key_consumer()
SYS_MOUSE_READ — polling mouse state for graphics demos: returns accumulated relative deltas/buttons and clears the movement counters
SYS_USBINFO / SYS_MOUSE_DEBUG / SYS_USB_DIAG_OP / SYS_USB_MOUSE_OP — USB and mouse diagnostic interfaces used by `/bin/usb*` and `/bin/mousetest`; userland owns passive snapshot formatting while controller access and active diagnostic transfers remain in the kernel
SYS_YIELD — cooperative interrupt wait; timer IRQs still own scheduler switches
SYS_SLEEP — timed sleep: parks process in PROCESS_STATE_SLEEPING and wakes via the timer IRQ once the deadline is reached
SYS_EXEC / SYS_FORK / SYS_EXECVE / SYS_WAITPID / SYS_KILL — legacy async ELF spawn plus POSIX-shaped fork/replace; userland can collect exit/signal status or terminate a child by pid
SYS_GETCWD / SYS_CHDIR — per-process cwd state; relative user paths are normalized before VFS or ELF loading
SYS_OPEN / SYS_OPEN_MODE / SYS_OPEN_CREATE_MODE / SYS_OPENAT_CREATE_MODE / SYS_CLOSE / SYS_FREAD — dynamic PMM-backed per-process descriptor table backed by readable/writable handle ops; fd 0/1/2 are console handles, user-opened files start at fd 3+, directory file descriptors can anchor relative `*at()` paths, and VFS-backed file reads cache ext2 data in shared PMM-backed file descriptions until the final close
SYS_BRK / user heap — per-process heap break managed in user space through `SYS_BRK` and a shared user allocator
SYS_OPEN_WRITE / SYS_WRITEFD / SYS_LSEEK / SYS_FSYNC / SYS_UNLINK / SYS_UNLINKAT / SYS_RENAME / SYS_RENAMEAT / SYS_STAT / SYS_STAT_FULL / SYS_FSTATAT_FULL / SYS_LSTAT_FULL / SYS_LINK / SYS_LINKAT / SYS_SYMLINK / SYS_SYMLINKAT / SYS_READLINK / SYS_READLINKAT / SYS_CHMOD / SYS_CHOWN / SYS_UTIMENS / SYS_UTIMENSAT / SYS_MKDIRAT / SYS_MKNOD / SYS_FTRUNCATE / SYS_FCHMOD / SYS_FCHOWN / SYS_FUTIMENS / SYS_GETUID / SYS_SETUID / SYS_GETGID / SYS_SETGID / SYS_UMASK — VFS-backed writable file handles plus path metadata, credentials, umask, directory-fd resolution, and file management for compiler-style tools and BusyBox/POSIX applets; dirty writable handles flush on close, append/read-write modes preserve existing bytes, link counts and symlink traversal are maintained by ext2, permissions are enforced from ext2 mode bits and process credentials, and stdout/stderr writes also use fd-backed console handles
SYS_SOCKET / SYS_BIND / SYS_LISTEN / SYS_ACCEPT / SYS_ACCEPT4 / SYS_CONNECT / SYS_SEND / SYS_RECV / SYS_SHUTDOWN / SYS_GETSOCKNAME / SYS_GETPEERNAME — socket ABI for passive TCP servers, FTP userland, and client-style active opens; fd handles point at kernel socket objects, TCP streams are backed by a global 4-tuple TCP table plus lazy 4 KiB RX rings and 16 KiB TX rings, basic `shutdown()` half-close state is implemented, and socket readiness plugs into the same handle poll path
SYS_PIPE / SYS_PIPE2 / SYS_DUP* / SYS_FCNTL / SYS_POLL / SYS_EPOLL_* / SYS_TIMERFD_* / SYS_SIGNALFD — pipes, descriptor duplication, descriptor flags, and event-loop shims for shell pipelines and cserve-style guest services; socket waits register on socket wait queues, console fd waits register on the keyboard waiter used by `SYS_READ`, timerfd handles register read waiters that timer IRQs can wake when timerfds expire, and signalfd handles can be woken by kernel SIGINT/SIGTERM delivery
SYS_INPUT_READ / SYS_INPUT_WAIT_UNTIL / SYS_INPUT_FD_WAIT_UNTIL — shared keyboard/mouse input plus compatible input/deadline and combined input/poll-fd/deadline waits for event-driven GUI programs
SYS_CLOCK_GETTIME / SYS_CLOCK_SETTIME / SYS_NTP_SYNC — realtime clock syscalls; `CLOCK_MONOTONIC` reports uptime, `CLOCK_REALTIME` is maintained as an offset from uptime and can be set directly or by the tiny NTP client
SYS_PROCINFO — scheduler/process diagnostic snapshot used by `/bin/top` for live CPU tick deltas, process state, and task-owned RAM estimates
CPUID + diagnostic syscalls — `/bin/cpuz` prints CPU vendor/brand/features/cache and combines existing memory, display, USB, network, and storage snapshots into one hardware summary
TCP service task — drains NIC RX, dispatches ARP/IPv4/TCP frames, advertises receive windows from per-connection RX rings, services retransmit timers for control handshakes, buffered TX payloads, active-open SYNs, and FIN paths, reaps idle FIN_WAIT sockets without applying a generic established-connection idle timeout, handles duplicate peer-FIN ACKs and close-driven final writes, and wakes socket wait queues
page-aware copy-from-user validation — syscall pointer arguments are checked against user address space [USER_CODE_BASE, USER_STACK_TOP), mapped user pages, page-crossing buffers/structs, and wrapped variable-length byte counts before dereference
preemptive round-robin scheduler — timer IRQ context switch, `SCHED_QUANTUM_MS` quantum
ATA disk driver — 28-bit LBA reads/writes from primary IDE channel (0x1F0), with bus-master DMA and PIO fallback
USB storage/HID driver — OHCI Bulk-Only Transport/SCSI block device used as `usb0`, plus retrying boot keyboard/mouse polling
ext2 filesystem — user programs loaded from ATA, USB storage, or the boot RAM fallback
run/runimg infrastructure removed — direct shell execution is the primary external program path, and `SYS_EXEC` reuses that same foreground ELF execution machinery
interactive shell with builtin job control plus `/bin` command binaries such as meminfo / memmap / cpuz / top / ataread / ls / tree / fsread / mkdir / rmdir
guest TinyCC compiler path — `usr/bin/tcc` runs inside SmallOS through `crt0` and TinyCC's normal `main`, then compiles guest C samples during `make test`
guest GNU binutils path — hosted `addr2line`, `ar`, `as`, `ld`, `nm`, `objcopy`, `objdump`, `ranlib`, `readelf`, `size`, `strings`, and `strip` are staged under `usr/bin`, with `binutilsprobe` exercising a generated ELF assemble/archive/ranlib/link/inspect/copy/strip/execute round trip
guest BusyBox/TinySSH path — `usr/bin/busybox` is built from unmodified upstream source and provides fallback Unix applets, `/bin/sh` runs BusyBox `ash` with basic job control, the SmallOS libc/sysroot supplies BusyBox-facing POSIX/GNU helper APIs, the root image exposes visible `/proc` and `/dev` mountpoints, virtual `/proc`, `/proc/net`, and `/dev` provide the small Linux-like status/device surface those tools need, ext2 supplies the link/symlink/metadata/node operations used by filesystem applets, kernel termios/session/credential/PTY compatibility backs the basic `init`/`login`/`getty` applet surface and TinySSH forced-PTY sessions, and kernel stopped-job/process-group semantics plus network ioctls/rtnetlink/raw ICMP/ARP-neighbor/UDP DNS/TFTP/IPv4 TCP/native DHCP back `ash`, `ifconfig`, `route`, `arp`, `hostname`, `ipcalc`, `netstat`, `nslookup`, `pscan`, `whois`, `ip`, `ping`, `nc`, plain HTTP `wget`, `ftpget`, `ftpput`, `tftp`, `tcpsvd`, `udpsvd`, `tftpd`, `httpd`, `udhcpc`, and boot-started TinySSH root public-key login
```

Foundation for:

* per-element `argv[]` validation in `SYS_EXEC`
