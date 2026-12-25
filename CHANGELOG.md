# Changelog

Note: older entries preserve the source paths and module names from when each
change landed. The current user-runtime layout is documented in
[`docs/user-runtime.md`](docs/user-runtime.md): public headers live in
`src/user/include`, raw helpers in `src/user/internal`, CRT startup in
`src/user/crt`, libc in `src/user/libc`, libm in `src/user/libm`, and POSIX
wrappers in `src/user/posix`.

## [Current] — ext2 filesystem conversion and regression hardening

### Changed

* **Writable USB boot volume** (`src/drivers/{usb,usb_storage,ext2,block}.c`, `src/kernel/{vfs,process,scheduler,syscall,syscall_fs}.c`, `src/user/{cp,editor_model}.c`, `tools/mkext2.c`, `tools/usb_storage_write_smoke.py`)
  * A system booted from an OHCI USB stick now mounts `usb0` read/write: SCSI WRITE(10) with retries and Bulk-Only recovery, write-protect detection, and SYNCHRONIZE CACHE on `fsync`, rename, halt, and reboot.
  * Filesystem operations hold the volume from start to finish, so the USB input service cannot run in the middle of one.
  * The stick search waits out port resets and retries, which fixes boots that occasionally reported no storage.
  * Added a write-through block cache for USB reads.
  * `usb_storage_init_exclusive()` opens the stick only when it is the one USB disk present. It refuses a second disk, a hub, or a device it cannot identify, for tools that write whole images.
  * Editor saves write a temporary file and rename it over the original. Renaming onto an existing file now replaces it, and both names stay safe to remove if power fails midway.
  * A directory that cannot be read is no longer taken as proof that a name is absent when adding a name or undoing a failed rename.
  * A `close` that cannot write its data returns an error and still releases the descriptor.
  * Rename, unlink, rmdir, chmod, chown, utimes, link, symlink, and mknod now return an error when the volume refuses the change; they could report success.
  * `mkext2` images pass `e2fsck -fn` without findings.
* **Event-driven GUI toolkit and windowed editor** (`src/user/gui/*`, `src/user/editor_model.*`, `src/user/edit.c`, `src/kernel/process.c`, `tools/gui_unit.c`, `tools/gui_smoke.py`, `Makefile`, `docs/`)
  * Replaced the top strip with a responsive bottom taskbar, registry-generated keyboard-accessible Start menu, paged window buttons, realtime clock/free-memory status, minimize/maximize controls, Alt+Tab, snapping, and a visible eight-window-limit notification.
  * Unified built-in applications under one descriptor registry and opaque window handles with `gui_app_context_t` services. Files, Editor, System, Config, About, Viewer, Tasks, and Network now build as application modules instead of living in the desktop event loop.
  * Added framework-owned filtered file-picker completion events plus native Viewer, Tasks, and Network applications with testable scaling, process-sorting/protection, and IPv4-validation models.
  * Removed the full-screen `gfx_context_t` presentation buffer in favor of direct strided blits, added app-local damage and opaque-window subtraction, and added cumulative rendering/wakeup diagnostics through `gui --diagnostics`.
  * Added `SYS_INPUT_FD_WAIT_UNTIL` so the desktop can sleep on input, PTY poll readiness, or application deadlines without a periodic 60 Hz idle loop while preserving older input waits and `poll()`.
  * Reworked desktop applications around explicit keyboard, pointer, wheel, resize, tick, and guarded-close events with handled/redraw/close results, reusable controls, application deadlines, bounded damage, and independent cursor presentation.
  * Added draggable scrollbar thumbs with pointer capture, and routed Files, Shell, Config, System, About, and Editor interactions through the application callback path.
  * Added an in-desktop text editor with shared `/bin/edit` line/file storage, keyboard and mouse navigation, scrolling, selection highlighting, a GUI-wide editor clipboard, save shortcuts, caret blinking, and Save/Discard/Cancel protection for dirty documents.
  * Made Files open text-like entries in Editor windows and added `gui <text-path>` startup support while retaining external BMP/executable launching and the terminal `/bin/edit` interface.
  * Kept terminal Ctrl+C signaling intact while allowing an exclusive display/input owner to consume structured Ctrl+C events for GUI copy shortcuts without a second terminal-side signal.
  * Added host GUI/model unit coverage and expanded `make gui-smoke` to verify editing, selection, copy/paste persistence, Files navigation, resize, guarded close, Start/native apps, Shell integration, diagnostic memory metrics, and cursor/background damage behavior.
  * Made dirty-scene presentation exclude the software cursor footprint, eliminating pointer flicker during editor caret-blink and other application redraws.
  * Made `make gui-smoke` remove its temporary editor files and Files-scrollbar directories before shutting down the guest.
  * Added reusable layout geometry and a shared, keyboard-focusable file picker with directory navigation, filename entry, wheel/page scrolling, and draggable scrollbar support; Editor now provides New, Open, and Save As toolbar actions plus Ctrl+N, Ctrl+O, and Ctrl+Shift+S shortcuts.
* **Kernel footprint and boot profiles** (`Makefile`, `src/drivers/{e1000,rtl8139,nic,ext2,fb_console}.c`, `src/kernel/{kernel,pmm,syscall}.c`, `docs/`)
  * Added `NIC_DRIVER=e1000|rtl8139|all` build profiles; VM builds default to e1000 while RTL8139 remains available for WYSE/Realtek-targeted images.
  * Moved E1000, RTL8139, and ext2 scratch buffers out of static `.bss` into PMM-backed allocations made only after the relevant device/filesystem path is active.
  * Reduced static boot/display memory by promoting the boot log from a 4 KiB early buffer to a 32 KiB heap buffer after `memory_init()`, and by allocating framebuffer console state only when framebuffer init succeeds.
  * Changed the normal loader2 RAM fallback default to `BOOT_RAMDISK_FALLBACK=never`; explicit USB image/run targets still force `always` for hardware resilience.
  * Made `meminfo` and the welcome screen report the real PMM total captured after E820 filtering and boot reservations, instead of the allocator's fixed address-window ceiling.
* **Boot diagnostics and welcome flow** (`src/kernel/kernel.c`, `docs/`)
  * Muted protected-mode diagnostics on the active display while preserving serial output and `/var/log/boot.txt` capture with boot timing prefixes.
  * Queued DHCP/NTP and default service startup as scheduler tasks, with their splash-covered output written to the boot log instead of the display.
  * Preloaded the user shell before showing `/bin/bootsplash.elf boot/splash.bmp`, kept that splash visible through the remaining boot work, then replaced it with the welcome summary and shell prompt.
* **User shell editing fixes** (`src/user/shell/app.c`, `src/user/gui/shell_window.c`, `src/kernel/process.c`, `docs/`)
  * Made tab completion treat duplicate visible candidates as one match, so built-in commands that also exist as `/bin/*.elf` can still complete with the expected trailing space.
  * Recorded shell history before tokenization so recalled commands keep their full argument string, including commands that later fail.
  * Let Ctrl+C at the user shell prompt reach the raw shell editor as byte `0x03` instead of terminating the shell process group; foreground programs still receive normal terminal-interrupt handling.
* **VM regression coverage** (`src/user/cowprobe.c`, `tests/elfs/cowprobe.py`, `docs/`)
  * Added `cowprobe` to the per-ELF QEMU regression suite instead of relying only on the broad shell selftest transcript.
  * Extended `cowprobe` coverage for partial `munmap()` VMA splitting with fixed-address remapping, plus `mprotect()`/`fork()` interactions where read-only private pages can regain write permission independently in parent and child.
  * Added `usr/libexec/tests/lifetimeprobe` coverage for composed process/exec, fd, pipe, file, timerfd/signalfd, mmap/COW, and memory-accounting cleanup cycles.
* **Diagnostic commands as userland ELFs** (`src/user/{meminfo,memmap,cpuz,netinfo,dhcp,netsend,netrecv,arpgw,ping,pinggw,pingpublic,netcheck,ataread,usbinfo,usbports,usbdiag,usbpeek,usbpower,usbmouse,mousetest}.c`, `src/shell/commands.c`, `src/user/shell/app.c`, `Makefile`, `docs/`)
  * Moved memory, E820, network, ATA, USB, and mouse diagnostic command presentation out of the user shell and kernel fallback shell into standalone `/bin/*.elf` programs.
  * Added `/bin/cpuz.elf`, a CPU-Z-style hardware summary that combines CPUID data with existing memory, display, USB, network, and storage diagnostic syscalls.
  * Kept the syscall/device boundary in the kernel while letting both shells resolve these commands through the normal app-command path.
  * Added narrow USB/mouse diagnostic syscalls (`SYS_USBINFO`, `SYS_MOUSE_DEBUG`, `SYS_USB_DIAG_OP`) so userland can print snapshots or request explicit diagnostic actions without owning controller registers directly.
  * Updated the shipped ext2 image manifest and documentation so `/bin/meminfo.elf`, `/bin/memmap.elf`, `/bin/cpuz.elf`, `/bin/netinfo.elf`, `/bin/dhcp.elf`, `/bin/netsend.elf`, `/bin/netrecv.elf`, `/bin/arpgw.elf`, `/bin/ping*.elf`, `/bin/netcheck.elf`, `/bin/ataread.elf`, `/bin/usb*.elf`, and `/bin/mousetest.elf` are built and packed.
* **Live process monitor** (`src/kernel/{scheduler,paging,syscall}.c`, `src/user/top.c`, `docs/`)
  * Added `SYS_PROCINFO` process snapshots with pid, state, accumulated CPU ticks, task-owned RAM estimates, heap usage, and process names.
  * Added `/bin/top.elf`, a live ANSI-updating process monitor that refreshes CPU/RAM rows in place and exits on `q`, Esc, or Ctrl+C.
  * Kept `top -r <count>` for finite shell regression runs while plain `top` behaves like an interactive full-screen monitor.
* **Unicode terminal output** (`src/drivers/unicode.*`, `src/drivers/terminal.c`, `src/user/tree.c`)
  * Added a small UTF-8 decoder and Unicode-to-CP437 compatibility mapper for the active terminal backend, keeping COM1 serial output byte-for-byte UTF-8 for headless logs.
  * Kept ANSI/control handling in `terminal.c` while moving Unicode decoding and glyph mapping into `src/drivers/unicode.*`.
  * Switched `/bin/tree.elf` to print UTF-8 branch glyphs (`├──`, `└──`, `│`) and updated shell regression expectations.
  * Fixed `tree` directory display so entries already returned with a trailing slash do not render as `//`.
* **Terminal output throughput** (`Makefile`, `src/drivers/terminal.c`, `src/drivers/fb_console.c`, `src/user/cat.c`, `src/user/ls.c`, `src/user/tree.c`)
  * Made COM1 serial mirroring opt-in with `SERIAL_CONSOLE=1`; normal interactive builds render only to the active display backend so bulk text output is not UART-throttled.
  * Added `terminal_write()` bulk output hooks so syscall writes can bracket backend updates, letting the framebuffer console erase and redraw its cursor once per write instead of once per byte.
  * Optimized framebuffer glyph drawing, scroll copies, and dirty-cell flushing so large writes update the text buffer first and redraw the visible console in batches.
  * Increased `/bin/cat.elf` to 4 KiB read/write chunks and buffered `/bin/ls.elf` and `/bin/tree.elf` output into 4 KiB writes.
  * Kept paging policy out of the terminal path: long output remains a userland pager/program concern rather than a kernel-side prompt inside `write()`.
* **Directory listing path** (`src/drivers/ext2.*`, `src/kernel/syscall.c`, `src/user/dirent.*`, `src/user/ls.c`, `src/user/tree.c`, `Makefile`)
  * Added a batched directory-list syscall and userland `readdir()` cache so directory traversal no longer rescans from zero for each entry.
  * Removed duplicate `/bin/fsls.elf`; `ls [path|pattern]` is now the single shipped directory listing command.
  * Directory display commands now feed the terminal through buffered bulk writes.
  * Moved directory batch scratch storage off the syscall stack and expanded process kernel stacks for larger real-kernel work.
* **Writable ext2 filesystem** (`src/drivers/ext2.*`, `tools/mkext2.c`, `Makefile`)
  * Replaced the FAT16 runtime and seed image builder with a 16 MB ext2 volume using 4 KiB blocks, native case-sensitive names, direct/single-indirect/double-indirect block mapping, and MBR partition type `0x83`.
  * Preserved the VFS/syscall ABI while routing ELF loading, directory iteration, file writes, mkdir/rmdir, unlink, rename, usage reporting, and allocation maps through the ext2 driver.
  * Added BusyBox/POSIX-facing ext2 metadata support: hard links, symbolic links, `readlink`, final-component `lstat`, symlink-aware traversal, `truncate`/`ftruncate`, chmod/chown/utimens-style updates, and stat-visible FIFO, character, block, and socket nodes.
  * Added kernel-owned process uid/gid/euid/egid and `umask`, enforced ext2 mode bits for path traversal/open/create/remove/link/exec/metadata paths, and added `usr/libexec/tests/permprobe` coverage for root/non-root permission behavior.
  * Added directory-fd `*at()` syscalls and wrappers for open/stat/unlink/mkdir/rename/link/symlink/readlink/utimens, plus `usr/libexec/tests/atprobe` coverage for relative dirfd resolution and no-follow symlink behavior.
  * Added kernel-backed termios and terminal ioctl syscalls for console/PTY fds, including `tcgetattr`, `tcsetattr`, `TIOCGWINSZ`, `TIOCSPGRP`, `TIOCGPGRP`, PTY echo/raw/EOF behavior, and `usr/libexec/tests/ttyprobe` coverage.
  * Added `getrlimit`, `setrlimit`, and `getrusage` syscalls/wrappers, with enforced `RLIMIT_NOFILE` and `usr/libexec/tests/rsrcprobe` coverage for resource/accounting behavior.
  * Added kernel-backed session and process-group syscalls/wrappers for `setsid`, `getsid`, `setpgid`, `getpgid`, `tcgetpgrp`, and `tcsetpgrp`, plus `usr/libexec/tests/sessprobe` coverage.
  * Hardened `getrusage(RUSAGE_CHILDREN)` to report waited-child accounting and extended `usr/libexec/tests/rsrcprobe` coverage.
  * Added a kernel-backed mount table for `/`, `/proc`, and `/dev`, appended `mount`/`umount2`/`statfs`/`fstatfs` syscalls and wrappers, made `/proc/mounts` state-backed, enabled dynamic `proc`/`devtmpfs` pseudo mounts with busy unmount checks, and enabled BusyBox `mount`/`umount` smoke coverage while keeping arbitrary ext2 stacking gated.
  * Added Linux-shaped network compatibility syscalls and headers for BusyBox classic networking: `SYS_SENDTO`, `SYS_RECVFROM`, `SYS_NET_IOCTL`, `struct ifreq`, `struct ifconf`, `struct rtentry`, `SIOCGIF*`, `SIOCSIF*`, `SIOCADDRT`, and `SIOCDELRT`.
  * Exposed the primary NIC as `eth0`, backed BusyBox `ifconfig` and `route` from the existing SmallOS IPv4 state, rendered state-backed `/proc/net/dev` and `/proc/net/route`, and added `usr/libexec/tests/netbbprobe` coverage.
  * Added raw IPv4 ICMP socket send/receive support sufficient for BusyBox `ping`, UDP datagram send/receive for DNS-sized traffic, and libc DNS A-record lookups through the configured DNS server.
  * Enabled basic BusyBox TCP applets (`nc`, plain HTTP `wget`, and `httpd`) and added `make busybox-net-smoke` coverage for guest `httpd`, guest `wget` against a host HTTP server, and guest `nc` against a host echo socket.
  * Added minimal `AF_NETLINK`/`NETLINK_ROUTE` support, Linux rtnetlink headers, `sendmsg`/`recvmsg` wrappers, and BusyBox smoke coverage for `ip link`, `ip addr`, and `ip route` backed by the existing `eth0` IPv4 state.
  * Removed the local BusyBox source patch by growing the SmallOS libc/sysroot compatibility surface with BusyBox-facing string helpers, unlocked stdio, `getline`, `%m` printf formatting, POSIX wrappers, and terminal name helpers; BusyBox now builds from unmodified upstream source.
  * Batched buffered file flushes into 64 KiB ext2 writes so large FTP uploads no longer fall off a 4 KiB-per-inode-update cliff when they grow past the VFS write cache.
  * Switched ext2 block I/O to single 8-sector ATA commands instead of issuing one ATA command per 512-byte sector.
  * Cached ext2 block/inode bitmaps in memory after the first read to avoid repeated bitmap rereads during block-heavy writes.
  * Deferred ext2 bitmap writes across file-range allocation/truncation work so large writes commit allocation metadata once per range instead of once per 4 KiB block.
  * Coalesced contiguous full-block file writes into multi-block ATA transfers, reducing large sequential upload data writes from one command per 4 KiB block to one command per 64 KiB run.
  * Added a fresh-block sequential write fast path that allocates contiguous ext2 block runs, skips redundant zero-writes for fully overwritten data blocks, and updates indirect pointer blocks once per run.
  * Switched ATA PIO sector payload copies to `rep insw`/`rep outsw` bulk transfers instead of one inline I/O instruction per loop iteration.
  * Added ATA bus-master DMA discovery and bounce-buffered READ/WRITE DMA transfers, with automatic fallback to the PIO path when DMA is unavailable or a transfer fails.
  * Made socket readiness checks actively drain pending e1000 RX descriptors before reporting TCP readability, avoiding timer-tick paced FTP uploads when data is already queued in the NIC ring.
  * Renamed build artifacts to `ext2.seed.img` and `.state/ext2.img`; `mkimage` and `image-layout-check` now treat the appended filesystem image generically.
  * Updated shell/user-visible filesystem labels and QEMU expectations for native ext2 names.
* **USB storage boot path** (`src/drivers/block.*`, `src/drivers/usb_storage.*`, `src/drivers/usb.*`, `src/kernel/kernel.c`, `Makefile`)
  * Added a generic block-device layer and an OHCI USB mass-storage path using Bulk-Only Transport plus SCSI `READ(10)`.
  * The kernel now mounts ext2 from writable ATA first, read-only `usb0` second, and the loader2-published RAM fallback last.
  * Kept the public image at 16 MB while letting loader2 preload only the used ext2 prefix and zero-fill the rest of the RAM fallback.
  * Added `make run-usb-storage` and `make usb-storage-smoke` to exercise the same raw image through QEMU USB storage.
  * Generalized raw sector diagnostics from ATA-only reads to the mounted block device via `SYS_BLOCK_READ_SECTOR`, keeping `SYS_ATA_READ_SECTOR` as a legacy alias.
* **Boot timing diagnostics** (`src/drivers/terminal.*`, `src/kernel/kernel.c`, `docs/`)
  * Added visible `[ms=... tick=... cyc=...]` prefixes while boot diagnostics are captured.
  * During early storage probing, the kernel temporarily unmasks only timer IRQ0 so PIT timestamps and USB waits advance without letting keyboard/process IRQ paths run before the scheduler is live.
* **Early boot display polish** (`src/boot/boot.asm`, `src/boot/loader2.asm`, `Makefile`, `docs/`)
  * Replaced the stage-1 text with a compact one-cell-inset boot log and made both stage-1 and stage-2 BIOS teletype output preserve the same left margin after newlines.
  * Changed the default VBE selection to require the preferred 1024x768x32 framebuffer before falling back, while leaving `BOOT_VBE_RELAXED=1` available for firmware diagnostics.
* **FTP upload path** (`third_party/ftp_server/src/ftp_data.c`)
  * Buffered STOR socket reads into 64 KiB file writes so uploads do not turn segment-sized TCP reads into repeated partial-block filesystem writes.
* **Verification workflow** (`Makefile`, `README.md`, `docs/`)
  * Added `verify-display`, `verify-network`, and `verify-full` aggregate targets so visual and network smoke suites can be run deliberately without bloating the standard `make verify` path.
* **Hosted user runtime and guest sysroot** (`Makefile`, `src/user/{crt,include,internal,libc,libm,posix}`, `samples/`, `docs/`, `man/`)
  * Reorganized the user runtime into public headers under `src/user/include`, raw SmallOS helper headers under `src/user/internal`, `src/user/crt/crt0.c`, libc objects in `src/user/libc`, math in `src/user/libm`, and syscall-backed POSIX wrappers in `src/user/posix`.
  * Built the runtime as `libc.a`, `libm.a`, and `libposix.a`, installed those archives plus `crt0.o` under `/usr/lib`, and installed public headers plus kernel UAPI headers under `/usr/include`.
  * Moved guest `tcc` onto unmodified TinyCC sources and exposed the SmallOS contract through the installed sysroot: `/usr/include`, `/usr/lib`, conventional CRT names, `libtcc1.a`, TinyCC `-run` support objects, and hosted/POSIX sample coverage through `tccsysroot.c`, `tccposix.c`, and `tccrun_fault.c`.
  * Added `sigaction`, `sigprocmask`, `sigreturn`, `SA_SIGINFO`, `siginfo_t`, and i386 `ucontext_t` delivery so TinyCC's upstream `tcc -bt -run` runtime can report user faults instead of relying on a TinyCC source patch.
  * Kept low-level probes free to include `src/user/internal/*`, while normal hosted programs and ports can build against the installed public header/library surface.
  * Moved ordinary command ELFs such as `cat`, `cp`, `ls`, `man`, `more`, `tree`, `touch`, and `bmpview` off private `user_lib.h` / `user_syscall.h` includes and onto public libc/POSIX headers.
  * Improved the freestanding `sin`, `cos`, and `tan` implementations and added `mathprobe` coverage for representative quadrants and singular-edge behavior.
* **Shared framebuffer and keyboard helpers** (`src/user/gfx.c`, `src/user/gfx_indexed.c`, `src/user/gfx_text.c`, `src/user/term_keys.c`, `src/user/include/*.h`, `src/user/{bmpview,diskview,edit,mandel,plasma,top}.c`, `src/user/gui/app.c`, `docs/`)
  * Promoted reusable graphics pieces into public helpers: XRGB `gfx_surface_t` allocation/copy/presentation, temporary overlay presentation, 8-bit indexed shadow framebuffer/palette conversion, and VGA-style framebuffer text cells.
  * Added `term_keys.h` for decoded raw keyboard controls and terminal-size queries, and moved ordinary full-screen programs off private ANSI escape parsers or local raw-key polling helpers.
  * Routed GUI cursor and drag-overlay presentation through `gfx_present_surface()` instead of direct display syscall calls in the GUI app.
* **Fractint as a runtime completeness port** (`Makefile`, `src/user/ports/fractint/runtime.c`, `man/man1/fractint.1`, `USER_GUIDE.md`, `docs/`)
  * Moved all SmallOS-owned Fractint glue out of the upstream tree and into `src/user/ports/fractint`, deleting the old `third_party/fractint/smallos` glue directory.
  * Converted the upstream Xfractint source from tracked files to a build-managed official SVN export from `https://svn.fractint.net/tags/fractint-20-04p17` at r1804.
  * Built upstream Xfractint sources against the public SmallOS header/runtime surface, with the port adapter also avoiding `src/user/internal` helpers.
  * Built the upstream Fractint help compiler with a 32-bit host ABI so the generated `fractint.hlp` signature/version layout matches the 32-bit SmallOS binary.
  * Kept Fractint's upstream renderers, menus, keyboard flow, and 256-entry palette model; the adapter supplies only the indexed framebuffer/video table, key translation, palette bridge, and classic text screen-stack behavior.
  * Staged the generated help database, `sstools.ini`, maps, parameter sets, formulas, L-system definitions, and IFS data under `/usr/share/xfractint`, both at the search root and in canonical upstream subdirectories.
* **Wolfenstein 3-D source-port bootstrap** (`third_party/wolf3d`, `src/user/wolf3d.c`, `man/man1/wolf3d.1`, `docs/`)
  * Added `id-Software/wolf3d` as a clean third-party git submodule and wired it into `make deps` / `check-third-party`.
  * Added `usr/bin/wolf3d.elf`, a thin SmallOS command linked against generated upstream Wolf3D objects and compatibility shims; it checks for user-supplied Wolfenstein 3-D data under `/usr/share/wolf3d` and now reaches the original sign-on, title/menu, and early gameplay paths.
  * Added an optional `make wolf3d-shareware-data` helper that downloads Wolfenstein 3-D Shareware v1.4 from Wolf3D.net and extracts the `.WL1` data files into `.state/wolf3d`; normal image builds stage cached data into `/usr/share/wolf3d`, with `WOLF3D_STAGE_DATA=0` available for lean images.
  * Kept config compatibility in SmallOS-owned shims: `CONFIG.` is written in the original DOS-width layout, legacy host-width config files migrate on read, corrupt control config falls back to defaults, and Wolf releases display/input ownership on normal and error exits.
  * Grew the generated ext2 seed image from 16 MB to 32 MB and raised the default QEMU guest RAM to 64 MB so the normal image can carry Wolf3D data without starving write-heavy tests or RAM-disk fallback boots.
  * Documented that remaining polish belongs in SmallOS compatibility surfaces, especially interactive input feel, timing/page-update behavior, and sound, while keeping the upstream engine tree unmodified.

### Added

* **Runtime network configuration tools** (`src/user/ip.c`, `src/user/ipconfig.c`, `src/kernel/syscall.c`, `docs/`)
  * Added `/bin/ip.elf` and `/bin/ipconfig.elf` for viewing link, IPv4 address, route, DNS, DHCP server, lease, socket, and TCP state from userland.
  * Added runtime static IPv4 configure and clear operations to `SYS_NET_OP`; `ip addr add`, `ip route add default`, `ip dns set`, `ip dhcp`, `ip release`, `ip ping`, and `ip arp` all use the same kernel network config as DHCP.
  * Documented that static settings are runtime-only and added shell selftest coverage for `ip`, `ip addr show`, `ip route show`, `ip dns show`, and `ipconfig /all`.
* **Date command and NTP clock sync** (`src/drivers/ntp.*`, `src/kernel/timer.*`, `src/kernel/syscall.c`, `src/user/date.c`, `Makefile`, `docs/`)
  * Added a tiny UDP/NTP client path for QEMU user networking, with boot-time clock synchronization from `129.6.15.28` and a boot diagnostic that prints the synchronized UTC time.
  * Added `/bin/date.elf`; `date` prints the current UTC clock, while `date -s [server-ip]` synchronizes the realtime clock from NTP.
  * Added realtime clock syscalls (`SYS_CLOCK_GETTIME`, `SYS_CLOCK_SETTIME`, `SYS_NTP_SYNC`) and updated `time()`, `gettimeofday()`, and `clock_gettime(CLOCK_REALTIME)` to use the settable clock instead of raw uptime.
* **Userland child process lifecycle** (`src/kernel/process.*`, `src/kernel/syscall.c`, `src/user/posix/core.c`, `src/user/waitprobe.c`)
  * Added a process registry above the scheduler table so exited children can be found by pid after they leave the run queue.
  * Changed `SYS_EXEC` to return the spawned child pid on success and claim the child for parent-side `SYS_WAITPID` collection.
  * Added `SYS_GETPID`, `SYS_WAITPID`, and `SYS_KILL`, plus POSIX-shaped `getpid()`, `waitpid()`, `kill()`, and `sys/wait.h` status macros in the user runtime.
  * Moved automatic zombie cleanup onto the process registry, so unclaimed `runelf_nowait` children are reaped even after the scheduler dequeues them.
  * Added `usr/libexec/tests/waitprobe.elf` coverage for pid return, blocking wait, `WNOHANG`, kill status, and `ECHILD`.
* **Queued input event syscall** (`src/kernel/input.*`, `src/kernel/syscall.c`, `src/drivers/keyboard.c`, `src/drivers/mouse.c`, `src/user/inputprobe.c`)
  * Added a kernel input queue above the raw keyboard and PS/2 mouse drivers, preserving the existing `SYS_MOUSE_READ` accumulator while exposing decoded key and mouse packet events through `SYS_INPUT_READ`.
  * Added blocking and nonblocking reads, foreground queue clearing, stale waiter cleanup on process teardown/termination, and `inputprobe` regression coverage with host-injected keyboard input.
* **Expanded syscall pointer regression coverage** (`src/user/badptrprobe.c`, `tests/elfs/badptrprobe.py`)
  * Added page-boundary probes for user buffers and output structs that begin in mapped user memory but cross into an unmapped page.
  * Covered read/write buffers, path strings, stat/terminal/directory/display/fs outputs, `poll()` / `epoll_*()` arrays, `timerfd_settime()` structs, and `signalfd()` masks.

## [Previous] — Syscall user-pointer hardening

### Changed

* **Page-table-aware syscall validation** (`src/kernel/syscall.c`)
  * Added checked user byte-count validation for variable-length syscall arrays so wrapped sizes cannot make `poll()` or `epoll_wait()` walk past the validated user range.
  * Routed socket address out-parameters, stat outputs, terminal/display/fs outputs, timerfd/signalfd structs, and directory entries through bounded copy helpers instead of open-coded user writes.

### Added

* **Bad pointer regression probe** (`src/user/badptrprobe.c`, `tests/elfs/badptrprobe.py`, `Makefile`)
  * Added `usr/libexec/tests/badptrprobe.elf` to verify unmapped user pointers return `-EFAULT`, oversized poll/epoll requests return `-EINVAL`, and the shell remains alive after rejected syscall inputs.

## [Previous] — Disk usage graphics utility

### Added

* **Disk usage syscalls and viewer** (`src/drivers/fat16.c`, `src/kernel/syscall.c`, `src/user/diskview.c`, `Makefile`)
  * Added `SYS_FSINFO` to report FAT16 total, used, free, and cluster counts from the live FAT.
  * Added `SYS_FSMAP` to expose FAT16 allocation states for the data area.
  * Added `/bin/diskview.elf`, a framebuffer utility that draws a used/free space map where each cell represents one FAT16 cluster, currently 4 disk sectors.

## [Previous] — Userland graphics helper and demo

### Added

* **Userland graphics helper** (`src/user/gfx.c`, `src/user/include/gfx.h`)
  * Added a small XRGB8888 graphics layer over the display syscalls with display acquire/release, a full-screen backbuffer, clear/pixel/rect/blit helpers, and one-shot present.

* **Framebuffer demo app** (`src/user/plasma.c`, `Makefile`)
  * Added `usr/bin/plasma.elf`, an animated framebuffer demo that uses the graphics helper and exits after a fixed frame count or a keypress.

* **Interactive Mandelbrot demo and mouse input** (`src/user/mandel.c`, `src/drivers/mouse.c`, `src/kernel/uapi_input.h`)
  * Added `usr/bin/mandel.elf` with keyboard pan/zoom/reset/quit controls and a software cursor.
  * Added a minimal PS/2 mouse path: IRQ12 packet decoding, accumulated relative deltas/buttons, and `SYS_MOUSE_READ` for user graphics demos.

### Changed

* **BMP viewer graphics path** (`src/user/bmpview.c`)
  * Refactored `bmpview` to render scaled/centered BMPs into the shared `gfx` backbuffer and present the image with one full-screen blit.

* **Build and display docs** (`Makefile`, `README.md`, `docs/`)
  * `USER_CFLAGS` now defaults to `-O2`, and the framebuffer-facing display driver objects use `DISPLAY_DRIVER_CFLAGS=-O2` while the broader kernel stays unoptimized by default.
  * Forced-VGA builds now write `build/img/vga/os-image.bin`, leaving the normal auto/framebuffer image at `build/img/os-image.bin`.
  * Documented the display syscalls, `gfx` helper, `bmpview`, `plasma`, `mandel`, PS/2 mouse polling, IRQ12 handling, and backend-specific image paths.

## [Previous] — Process group foreground cleanup

### Added

* **Lightweight process groups** (`src/kernel/process.*`, `src/kernel/scheduler.*`, `src/exec/elf_loader.c`)
  * Added `pid`/`pgid` fields to `process_t`; user ELFs launched by another user process inherit the parent's process group, while shell-launched ELFs start a new group.
  * Terminal Ctrl+C now targets the foreground group: matching signalfds receive `SIGINT`, otherwise all scheduled group members are terminated with status `130`.
  * Shell `kill <jobid>` now signals or terminates the job's process group instead of only the job's root process.

* **Foreground group regression** (`src/user/pgrpprobe.c`, `tools/qemu_selftest.py`)
  * Added a guest probe that spawns a child with `SYS_EXEC`; the QEMU selftest now proves Ctrl+C kills the foreground parent and child together.

## [Previous] — E820 memory map and expanded PMM

### Added

* **Boot Info 2.0** (`src/boot/loader2.asm`, `src/kernel/boot_info.*`)
  * Added a versioned `SMOS` boot info contract at `0x90000` with magic, version, size, framebuffer fields, and up to 32 BIOS E820 memory-map entries.
  * Loader2 now collects E820 data in both VBE framebuffer and forced-VGA boot paths. If E820 is unavailable, boot continues with the fixed PMM fallback.
  * Kernel boot diagnostics now report whether the BIOS memory map is available, and `meminfo` reports E820 availability/count.

* **Memory-map visibility** (`src/shell/commands.c`, `tests/shell/memmap.py`)
  * Added `memmap` to print the collected E820 entries from the shell.

### Changed

* **E820-backed PMM** (`src/kernel/pmm.*`, `src/kernel/paging.*`)
  * PMM now initializes all frames as used, frees only E820 usable RAM inside the managed window, then re-marks SmallOS-owned boot/runtime regions as used.
  * Expanded the E820-backed PMM cap to `0x200000`–`0x7FFFFFF` with a 128 MB ceiling. The no-E820 fallback remains conservative at the old 30 MB window.
  * Added `QEMU_MEMORY_MB` so tests can boot larger guests, for example `make test QEMU_MEMORY_MB=128`.

## [Previous] — Framebuffer terminal backend

### Added

* **Framebuffer console** (`src/drivers/fb_console.c`, `src/kernel/paging.c`, `src/kernel/kernel.c`)
  * Added a 1024x768x32 linear-framebuffer terminal backend with an 8x16 BIOS font, white-on-black text, software cursor, destructive backspace, wrapping, and framebuffer-row scrolling.
  * Mapped framebuffer device memory into a stable kernel virtual window at `0xD0000000` without handing the physical framebuffer to PMM.
  * Kept VGA text mode as the default early/fallback/debug backend and preserved serial mirroring as the headless test truth.
  * Added `DISPLAY_BACKEND=auto|vga`, `make framebuffer-smoke`, `make vga-smoke`, and `make display-smoke` so the framebuffer path gets a nonblank 1024x768 QEMU screenshot check while forced VGA stays in BIOS text mode and gets its own nonblank screenshot check.

* **VBE boot info plumbing** (`src/boot/boot.asm`, `src/boot/loader2.asm`, `src/kernel/boot_info.h`)
  * Increased stage 2 to 8 sectors / 4096 bytes and made stage 1 load the declared `LOADER2_SECTORS`.
  * Loader2 now queries VBE in auto mode, selects a 1024x768x32 linear framebuffer when available, copies the BIOS 8x16 font to `0x91000`, and writes framebuffer fields to boot info at `0x90000`.
  * If VBE setup fails, boot continues normally with the VGA text backend.

* **Runtime terminal sizing** (`src/kernel/syscall.c`, `src/user/edit.c`, `src/shell/shell.c`, `docs/`)
  * Added `SYS_TERMINAL_SIZE` so full-screen user programs can query active terminal rows/columns.
  * Updated the shell and `edit` to use runtime dimensions instead of classic VGA layout constants.
  * Updated boot/build/architecture/filesystem/syscall docs and layout verifiers for the 4096-byte loader and framebuffer terminal path.

### Changed

* **Terminal backend split** (`src/drivers/terminal.c`, `src/drivers/screen.c`, `src/drivers/terminal.h`)
  * Introduced `terminal_backend_t` and moved ANSI cursor/clear handling into `terminal.c`, so VGA text and framebuffer output share terminal semantics.
  * Converted `screen.c` into the VGA text backend implementation rather than the owner of terminal behavior.

## [Previous] — Socket subsystem foundation

### Changed

* **Socket stress harnesses** (`src/user/tcpecho.c`, `tools/socket_parallel_smoke.py`, `tools/ftp_loop_smoke.py`, `Makefile`, `docs/`)
  * Updated `tcpecho` to poll the listener plus up to 32 active clients so it can serve as a real parallel socket stress target.
  * Added `make socket-parallel-smoke`, which launches `tcpecho`, opens parallel host clients, verifies echoed payloads, and captures `netinfo` before, during, and after the run.
  * Added `make ftp-loop-smoke`, which repeatedly drives fresh FTP control sessions through passive `LIST`, `RETR`, and `STOR` cycles while recording `netinfo` counters.
  * Added QEMU selftest probes for signalfd-backed Ctrl+C delivery and outbound TCP `connect()` through a host echo endpoint.
  * Converted the completed socket rollout plan into a status/reference document.

* **Dynamic process fd tables** (`src/kernel/process.*`, `src/kernel/pmm.*`, `src/user/errnoprobe.c`, `docs/`)
  * Moved fd tables out of `process_t` into PMM-backed allocations that start at 16 slots and grow to the default 128-fd process limit, with a 256-fd hard cap.
  * Added contiguous PMM frame allocation/free helpers so fd tables remain reclaimable at process teardown.
  * Updated `errnoprobe` to exhaust 125 user-open descriptors before `ENFILE`.

* **Socket object layer** (`src/kernel/socket.*`, `src/kernel/wait.*`, `src/kernel/syscall.c`, `src/drivers/tcp.*`)
  * Socket fds now point at `socket_t` objects that own TCP listener/connection state instead of relying on fd-local `socket_port/socket_conn` fields for active behavior.
  * Replaced the per-listener stream arrays with PMM-backed TCP tables: passive listeners live separately from a global connection table keyed by local IP, local port, remote IP, and remote port.
  * Wired `listen(backlog)` through a capped backlog value while keeping connection ids stable as global TCP table indexes.
  * Added a fixed-pool wait queue primitive and socket-level accept/read/write queues; blocking `accept`, `recv`, socket `read`, `poll`, and `epoll_wait` now register on the relevant socket object instead of a single TCP waiter.
  * Moved timerfd/signalfd-style waits onto per-handle read wait queues; expired timerfds are woken by the scheduler timer path, Ctrl+C/SIGTERM can queue to matching signalfds, and `poll()`/`epoll_wait()` now register through generic fd wait hooks.
  * Added lazy PMM-backed 4 KiB TCP receive rings per active connection and advertised the remaining RX window instead of ACKing bytes that were not queued.
  * Added lazy PMM-backed 16 KiB TCP transmit rings per active writing connection; sent bytes are retained until ACKed, payloads are retried from the ring, zero-window probes cover queued unsent data, `POLLOUT` reflects remaining TX capacity, and blocking socket writes wait for TX space while nonblocking writes can short-write or return `EAGAIN`.
  * Implemented outbound TCP active opens for `connect()`, including ephemeral local ports, SYN retransmission, nonblocking `EINPROGRESS`, and `POLLOUT` / `POLLERR` connect readiness.
  * Added TCP half-close behavior for `shutdown()`: `SHUT_RD` reports local EOF, `SHUT_WR` drains queued TX before sending FIN, passive and active FIN paths retransmit/ACK/clean up, duplicate peer FINs are ACKed, and later writes fail with `EPIPE`.
  * Updated `netinfo` so TCP buffers report currently allocated RX/TX ring capacity separately from global RX/TX caps.
  * Raised the sample cserve config to `max_conn = 40`; the default `make cserve-smoke` gate still holds 32 keep-alive clients and adds a slow-reader connection.
  * Expanded the socket EOF smoke to cover host-first half-close, guest response shutdown, and guest `close()` sending FIN after a final write.

## [Previous] — Full-screen userland text editor

### Added

* **`edit` user ELF** (`src/user/edit.c`, `Makefile`, `src/shell/commands.c`)
  * Added `/bin/edit.elf`, a full-screen FAT16 text editor with a title bar, editable viewport, status/help bar, cursor movement, insertion/deletion, Enter line splitting, F2 save, and F3/Esc quit.
  * Kept scripted `-c` command support for regression coverage and simple automation.
  * Added `edit` to app-backed shell help, the seeded FAT16 `/bin` layout, and shell selftest coverage that writes and reads back a file.
  * Reduced full-screen redraw flicker by repainting the viewport only when scrolling or line layout changes, and otherwise redrawing the active line/status/cursor.
  * Fixed an Enter-triggered heap corruption crash by allocating editable line buffers at the editor's maximum line size instead of sizing them to their initial text.
  * Shortened the footer to `F2 Save  F3 Exit` and avoids painting into the final terminal column so the cursor does not wrap to the next row.

* **Raw terminal input and ANSI screen control** (`src/kernel/process.c`, `src/kernel/syscall.c`, `src/drivers/terminal.c`)
  * Added `SYS_READ_RAW` so full-screen user ELFs can read keyboard input without kernel echo.
  * Foreground ELF keyboard input now receives arrow/Home/End/Delete/Page/F-key events as ANSI-style escape sequences.
  * The terminal layer now understands the ANSI cursor/clear subset used by text-mode apps, independent of the active display backend.

## [Previous] — Boot splash diagnostics

### Added

* **Boot splash and startup checks** (`src/kernel/kernel.c`, `tools/qemu_selftest.py`)
  * Added a visible `SmallOS boot diagnostics` splash during kernel startup with PASS/WARN/FAIL rows for terminal, paging, GDT/TSS, heap, PMM, boot stack, keyboard, timer, IDT, scheduler, ATA, PCI, e1000, TCP, FAT16, shell, and reaper bring-up.
  * Critical startup failures now print a splash `FAIL` row with context before halting instead of falling through to later boot work.
  * The QEMU selftest now verifies the splash markers before running the shell and ELF regression suite.

### Changed

* **Init result plumbing** (`src/drivers/ata.*`, `src/drivers/tcp.*`, `src/kernel/process.*`)
  * `ata_init()`, `tcp_init()`, and `process_start_reaper()` now return success/failure so the boot splash can report real status instead of assuming success.

## [Previous] — Documentation and comment refresh

### Changed

* **Shell job control** (`src/shell/commands.c`, `README.md`, `docs/`)
  * Added `bg` / `runelf_bg` for reattachable background ELF launches.
  * Added `jobs`, `fg <jobid>`, and `kill <jobid>` so long-running services such as `usr/sbin/ftpd` can keep the shell usable and still be inspected, reattached, or stopped later.
  * Added Ctrl+Z detach while a shell-owned job is foregrounded, returning it to the background without killing it.
  * Left `runelf_nowait` as the existing fire-and-forget path whose unclaimed exits are handled by the reaper task.

* **Project documentation** (`README.md`, `docs/`)
  * Refreshed the README, build, architecture, filesystem, execution, and syscall docs to match the current FAT16 seed/mutable image split, path-aware file layout, full syscall surface, and TCP service model.
  * Documented the third-party submodule workflow and added a build-time dependency hint for plain clones.
  * Updated the shipped FAT16 program lists to include the current stdio, dirent, errno, preemption-helper, and CRT probes.

* **Source comments and help text** (`src/`, `tools/`)
  * Updated stale comments around `SYS_EXEC`, path-aware FAT16 helpers, socket/TCP service ownership, `mkfat16` destination-path arguments, and the legacy ramdisk tool.
  * Corrected the `fsls` help description now that it accepts directory paths.

## [Previous] — TinyCC guest runtime cleanup

### Changed

* **App-backed shell commands** (`Makefile`, `src/shell/commands.c`, `docs/`)
  * Moved command-style user ELFs into `/bin/` in the FAT16 image.
  * Added ELF implementations for `pwd`, `cat`, `fsread`, `ls`, `fsls`, `touch`, `rm`, `mkdir`, `rmdir`, `cp`, and `mv`, and removed those commands from the kernel dispatch table.
  * Unknown bare commands now resolve through `bin/<name>.elf` before falling back to root-level `<name>.elf`.
  * `commands_execute()` copies the shell cwd into app processes so app-backed commands preserve relative path behavior after `cd`.
  * `shelltest` now exercises app-backed commands through the normal command resolver so they stay honest userland apps.

* **Foreground Ctrl+C termination** (`src/kernel/process.c`, `src/kernel/scheduler.c`, `src/kernel/idt.c`, `src/kernel/interrupts.asm`, `src/drivers/tcp.c`, `docs/`)
  * Ctrl+C is now treated as a terminal interrupt for foreground execution instead of ordinary input.
  * Foreground execution exits with status `130`; `runelf` waits observe the zombie and restore the shell prompt, while a currently running foreground task is switched away directly from the IRQ1 frame.
  * Keyboard waiter pointers and socket wait-queue registrations are cleared on interrupt/destruction so blocked reads, accepts, polls, and receives cannot wake a freed process.
  * `irq1_stub` now passes its saved ESP to C so pending terminal interrupts can use the same safe scheduler exit path as `SYS_EXIT` and user faults.
  * The QEMU selftest now injects `ctrl-c` into a CPU-bound foreground ELF and verifies the shell can accept input afterward.

* **Streaming FAT16 fd writes** (`src/drivers/fat16.*`, `src/kernel/vfs.c`, `src/kernel/syscall.c`, `src/user/fileprobe.c`, `docs/`)
  * Added FAT16 read-at/write-at primitives for fd-backed file IO.
  * VFS writes now stream user chunks directly to FAT16 instead of caching the whole file and rewriting it on flush.
  * Partial-sector writes preserve surrounding bytes, and seek-past-EOF writes zero-fill the gap.
  * Small fd reads keep the PMM read cache; larger fd reads stream directly from FAT16, so practical fd file size is now FAT/free-space bound rather than cache bound.
  * `fileprobe` now covers a 6 MB descriptor write/readback, partial-sector boundary writes, and sparse-style gap zero filling.

* **Filesystem write/readback scaling** (`src/drivers/fat16.*`, `src/kernel/vfs.c`, `src/kernel/process.h`, `src/user/fileprobe.c`, `docs/`)
  * Split FAT16's whole-file load limit from fd-backed IO limits: `fat16_load()` keeps its 1 MB static buffer, while fd-backed reads can cache files up to 4 MB and larger fd IO can use streaming paths.
  * Added a FAT16 sink read path so VFS can stream cluster data into PMM-backed cache pages instead of requiring one contiguous load buffer.
  * VFS now copies PMM cache frames through the kernel page directory when running under a user process page directory, avoiding corruption when cache frames overlap the user ELF virtual window.
  * `fileprobe` added descriptor write/readback coverage through normal descriptor IO.

* **Errno-aware syscall/runtime errors** (`src/kernel/uapi_errno.h`, `src/kernel/syscall.c`, `src/kernel/process.c`, `src/kernel/vfs.c`, `src/user/user_posix.c`, `src/user/user_stdio.c`, `src/user/errnoprobe.c`, `docs/`)
  * Added shared UAPI errno constants and moved kernel failures toward raw negative errno returns without changing the syscall calling convention.
  * POSIX-style user wrappers now translate negative syscall returns to `-1` plus `errno`, while low-level `sys_*` helpers still expose raw kernel values.
  * `strerror()` and `perror()` now report useful messages, and unsupported runtime stubs such as `execvp()` / `dlopen()` set `ENOSYS`.
  * Added `errnoprobe` coverage for raw syscall errors, wrapper `errno`, bad fds, missing paths, directories, cwd errors, unsupported exec, and fd exhaustion.

* **Per-process cwd for userland** (`src/kernel/syscall.c`, `src/kernel/process.h`, `src/user/user_syscall.h`, `src/user/user_lib.h`, `src/user/user_posix.c`, `src/user/cwdprobe.c`, `tests/elfs/cwdprobe.py`, `docs/`)
  * Added `SYS_GETCWD` and `SYS_CHDIR`, plus POSIX/user helper wrappers.
  * User file/path syscalls now normalize relative paths against the calling process cwd before entering VFS or ELF loading.
  * `cwdprobe` is now shipped and tested as a guest ELF.

* **Mode-aware file opens** (`src/kernel/syscall.c`, `src/kernel/process.*`, `src/kernel/vfs.*`, `src/user/user_stdio.c`, `src/user/user_posix.c`, `tests/elfs/fileprobe.py`, `docs/`)
  * Added `SYS_OPEN_MODE` so POSIX `open()` and stdio `fopen()` can express read, write, create, truncate, append, and read/write intent directly.
  * File descriptors now track readable, writable, and dirty state separately; append and read/write opens preserve existing bytes instead of forcing every writable open through truncate semantics.
  * `fileprobe` now covers append and read/write descriptor behavior.

* **Interactive QEMU and scheduler responsiveness** (`Makefile`, `src/kernel/scheduler.h`, `README.md`, `docs/build.md`)
  * The scheduler quantum is now 20 ms, reducing worst-case input echo delay when another runnable task is sharing the CPU.
  * `make run` now accepts `QEMU_DISPLAY=...`, with `make run-gtk` and `make run-sdl` shortcuts for avoiding curses latency on terminal bridges such as WSL/Windows Terminal.

* **Shell input echo path** (`src/shell/shell.c`)
  * Ordinary character appends now echo directly instead of redrawing the full prompt line on every keypress.
  * The shell task now uses an explicit `sti; hlt` idle wait so keyboard interrupts can wake the prompt predictably.

* **Timer frequency ownership** (`src/kernel/uapi_time.h`, `src/kernel/timer.c`, `src/kernel/scheduler.h`, `src/kernel/syscall.c`, `src/user/user_posix.c`)
  * The PIT rate now has a shared `SMALLOS_TIMER_HZ` constant instead of open-coded `100` conversions across kernel and userland.
  * Poll timeouts, TCP/IPv4 retry windows, uptime, and POSIX time shims now derive tick math from the shared timer frequency.
  * The scheduler quantum is expressed as `SCHED_QUANTUM_MS`, with tick count derived from the configured timer rate.

* **Failed `runelf` input recovery** (`src/shell/commands.c`, `tools/qemu_selftest.py`)
  * `runelf <missing>` now restores interrupts before returning to the shell, so the prompt remains interactive after a failed ELF lookup.
  * The QEMU selftest now sends `runelf poop` followed by `pwd` after the main suite to catch regressions where the prompt is visible but keyboard input no longer reaches the shell.

* **Generic user CRT entry adapter** (`src/user/user_crt0.c`, `Makefile`, `docs/build.md`, `docs/execution.md`, `docs/architecture.md`)
  * Hosted-ish user programs can now link `user_crt0` and define `main(argc, argv)` while the kernel launch ABI remains `_start(argc, argv)`.
  * `usr/bin/tcc.elf` now uses that generic CRT adapter and runs TinyCC's normal hosted CLI `main()` path.
  * `process_set_args()` now owns the process-side argc/argv copy, guarantees `argv[argc] == NULL`, and is covered by a CRT-linked `crtprobe` regression.

* **FTP smoke harness** (`Makefile`, `tools/ftp_smoke.py`, `README.md`, `docs/build.md`, `docs/execution.md`)
  * Added `make ftp-smoke`, which boots QEMU with FTP control and passive data host forwarding, launches `usr/sbin/ftpd`, and verifies login, `LIST`, `RETR`, `STOR`, and upload cleanup.
  * Expanded the smoke to cover bad auth/path replies, uploaded-file readback, nested directory upload/delete cleanup, and `RMD`.
  * Documented that passive FTP needs both guest port `2121` and guest port `30000` forwarded when using QEMU user networking.

* **Socket EOF smoke** (`src/drivers/tcp.c`, `src/kernel/process.c`, `src/user/sockeof.c`, `tools/socket_eof_smoke.py`, `Makefile`)
  * TCP sockets now keep peer FIN visible long enough for userland `poll()` to report `POLLHUP` and for `read()` to return buffered data followed by EOF.
  * Added `make socket-eof-smoke`, which sends payload plus a host half-close and verifies guest payload read, EOF read, post-EOF response write, and guest write-side shutdown.

* **User runtime split** (`src/user/user_stdio.c`, `src/user/user_time.c`, `src/user/user_dirent.c`, `src/user/user_crypt.c`, `Makefile`, `docs/`)
  * Moved `strtok_r`, `gmtime_r`, `strftime`, and `opendir` / `readdir` / `closedir` out of the FTP compatibility shim and into normal runtime modules.
  * Deleted the broad `ftp_compat.c` runtime grab-bag and isolated the current `crypt()` auth shim in `user_crypt.c`.

* **Unified fd-backed handles and VFS file backend** (`src/kernel/process.c`, `src/kernel/process.h`, `src/kernel/vfs.c`, `src/kernel/vfs.h`, `src/kernel/syscall.c`, `src/user/user_stdio.c`, `src/user/user_posix.c`, `docs/`)
  * `process_handle_ops_t` now covers `read`, `write`, `seek`, `poll`, `flush`, and `close` for file, socket, and console handles.
  * fd `0`, `1`, and `2` are real console handles; `printf`/`fprintf(stdout, ...)`/`fprintf(stderr, ...)` now route through `SYS_WRITEFD` instead of a stdio-only console special case.
  * `syscall.c` now focuses on user-pointer validation and fd dispatch for read/write/seek/poll paths.
  * FAT16-backed file handles and path operations now sit behind a small `vfs` boundary, leaving `process.c` to own descriptor lifetime and generic handle dispatch.
  * ELF program lookup now uses `vfs_load_file()` instead of calling the FAT16 driver directly.
  * Shell file reads and simple mutations (`fsread`, `cat`, `mkdir`, `rmdir`, `rm`, `touch`, `mv`) now use the same VFS wrappers as the syscall layer.
  * `fileprobe` now covers seek-overwrite and truncate-on-open-write behavior so the fd write path has direct regression coverage.

* **ELF loader page setup** (`src/exec/elf_loader.c`)
  * The ELF loader now preserves already-present page-table entries when preparing a process image and only allocates fresh frames for pages that are not mapped yet.

## [Previous] — Guest TCP smoke path and FTP ELF launcher

### Added

* **Socket ABI + user-space TCP services** (`src/kernel/syscall.c`, `src/drivers/tcp.c`, `src/user/user_posix.c`, `src/user/tcpecho.c`, `src/user/ftpd.c`)
  * The passive socket ABI now reaches a real user-space echo server through QEMU host forwarding
  * `usr/sbin/tcpecho.elf` now serves as the end-to-end smoke test for the TCP path
  * `usr/sbin/ftpd.elf` runs the FTP server package session logic as a normal guest ELF

### Changed

* **Documentation refresh** (`README.md`, `docs/ftp-bring-up-plan.md`, `docs/execution.md`)
  * The README now calls out the socket ABI and the guest-side TCP smoke apps
  * The FTP bring-up plan now records the working hostfwd smoke result and keeps the next FTP step focused on the launcher and passive control/data paths
  * The execution docs now describe the TCP smoke apps as normal ELF launch targets

## [Previous] — TCP bring-up and process handle seam

### Added

* **Minimal kernel TCP listener/echo task** (`src/drivers/tcp.c`, `src/drivers/tcp.h`, `src/kernel/kernel.c`)
  * Phase 1 brings up a passive TCP listener in the kernel so the end-to-end network path can be validated before the socket ABI is exposed to user space
  * The listener keeps the packet path intentionally small and stays inside the kernel for now

### Changed

* **Process-owned handle lifetime** (`src/kernel/process.c`, `src/kernel/process.h`, `src/kernel/syscall.c`)
  * File-backed descriptors now route through a per-handle ops table owned by `process.c`
  * `syscall.c` now validates and dispatches instead of owning fd lifetime directly, which leaves a clean seam for future socket handles
  * `make test` stays green on the refactored handle path

## [Previous] — Internet reachability probes

### Fixed

* **TCP retry delays** (`src/drivers/tcp.c`, `src/drivers/e1000.c`)
  * The e1000 transmit ring has 64 descriptors instead of 8. When it was full, refused SYN-ACK and FIN segments waited a full second to be sent again.
  * Segments the NIC refuses are retried on the next timer tick. Lost segments are resent after 200 ms with exponential backoff, and further gaps are filled as soon as the previous one is acknowledged.

* **Fractint source download** (`Makefile`, `docs/`)
  * `make deps` downloads the official Xfractint 20.04p16 release from fractint.net and verifies its SHA-256. The SVN repository it used no longer exists. `svn` is no longer needed to build.

* **TCP connection close** (`src/drivers/tcp.c`)
  * Connection ids are unique per use of a slot. Closing a socket whose slot had already been reused hung up on the new client, which got an empty reply.
  * A closed connection is kept until its FIN is acknowledged, so a lost FIN is resent instead of leaving the client waiting.
  * The TCP service task handles packets with interrupts off, since syscalls share its state.

* **Oversized TCP segments** (`src/drivers/tcp.c`)
  * Full TCP segments fit a 1500-byte MTU. They were 4 bytes too long because the frame limit counted the CRC that the NIC appends, so ESXi dropped them and large responses stalled.

* **e1000 transmit hang** (`src/drivers/e1000.c`)
  * The transmit ring always keeps one descriptor free. Filling it completely made the tail equal the head, which the NIC reads as an empty ring, so transmission stopped for good under heavy load on ESXi.

* **Network RX ownership** (`src/drivers/net.c`, `src/drivers/arp.c`, `src/drivers/ipv4.c`, `src/drivers/tcp.c`)
  * Added a central receive dispatcher so ARP, ICMP, and TCP no longer race each other by draining the e1000 RX ring from multiple tasks.
  * ARP and ping waiters now observe replies recorded by the dispatcher, even when the background TCP task polls the NIC first.

### Added

* **`pingpublic` and `netcheck`** (`src/shell/commands.c`, `README.md`, `docs/execution.md`)
  * `pingpublic` pings `1.1.1.1` as a best-effort public ICMP probe, but now warns that QEMU user networking often does not support that path
  * `netcheck` runs ARP, gateway ping, and public ping in one pass and prints where the chain fails
  * Public pings are routed through QEMU's gateway instead of ARPing the public IP directly, so the probe matches NAT-mode networking
  * The README and execution docs now explain that `pinggw` and `ping 10.0.2.2` are the supported QEMU user-network checks

## [Previous] — TAP networking option

### Added

* **QEMU TAP/bridge networking** (`Makefile`, `README.md`, `docs/build.md`, `docs/execution.md`)
  * `make run-tap` and `make run-headless-tap` attach the e1000 NIC to a host TAP device instead of QEMU user networking
  * The default `make run` / `make test` path still uses QEMU's built-in NAT so the existing automated suite stays unchanged
  * The README and docs now describe how to point TAP at a bridged host network when you want the guest reachable beyond QEMU's NAT layer

## [Previous] — Shell selftest stack safety

### Fixed

* **Shell/selftest stack overflow** (`src/shell/commands.c`)
  * The scripted shell command tables and ELF argv vectors now live in static storage instead of on the shell task's 4 KB kernel stack
  * That keeps `shelltest`, `selftest`, and `runelf_nowait` from trampling process state while the full regression matrix is running
  * `make test` is green again end to end

## [Previous] — Path-aware compiler output writes

### Added

* **`SYS_WRITEFILE_PATH`** (`src/kernel/syscall.c`, `src/kernel/uapi_syscall.h`, `src/user/user_syscall.h`)
  * New path-aware write syscall for user programs that need to emit artifacts into nested directories
  * Keeps `SYS_WRITEFILE` as the historical root-only compatibility path

* **Compiler bootstrap coverage** (`src/user/compiler_demo.c`, `tests/elfs/compiler_demo.py`, `src/user/ptrguard.c`, `tests/elfs/ptrguard.py`)
  * `compiler_demo` now writes and reads back `/var/tmp/compiler.out` plus `/var/tmp/WORK/compiler.out`
  * Pointer-validation regression now covers the new path-aware write syscall

### Changed

* **Docs refresh** (`README.md`, `docs/syscalls.md`, `docs/build.md`, `docs/filesystem.md`, `src/shell/commands.c`)
  * User-facing docs now describe `SYS_WRITEFILE_PATH` alongside the legacy `SYS_WRITEFILE`
  * Filesystem docs now state that regular file writes can target nested paths
  * Shell command docs now mention the path-aware compiler write flow

## [Previous] — Make-time selftest + loader fallback + dynamic help

### Added

* **Shell file management commands** (`src/shell/commands.c`, `src/drivers/fat16.c`, `src/drivers/fat16.h`)
  * `cat <path>` prints FAT16 file contents directly in the shell
  * `cd <path>` changes the shell working directory and `pwd` reports it
  * `cp <src> <dst>` copies FAT16 files, including into existing directories
  * `mv <src> <dst>` renames or moves FAT16 files and directories
  * `rm <path>` removes FAT16 files in place
  * `touch <path>` creates or truncates FAT16 files
  * `ls [path]` aliases `fsls [path]` for a friendlier directory listing command
  * The command help text and docs now describe the expanded shell surface

* **Nested-path FAT16 writes** (`src/drivers/fat16.c`, `tools/mkfat16.c`)
  * File writes now work against nested FAT16 paths instead of being root-only
  * The image builder keeps directory clusters fully sized so shipped directories have room for new entries

* **Shell regression coverage** (`tests/shell/cp_mv.py`, `tests/shell/help.py`, `src/shell/commands.c`)
  * New shell selftests cover copy, move, remove, and directory-destination behavior
  * Help output now asserts the new command list

### Changed

* **Make-time ELF selftest** (`Makefile`, `tools/qemu_selftest.py`, `src/shell/commands.c`)
  * `make test` boots the image headlessly, launches the shell `selftest` command, feeds the interactive `readline` prompt, and checks every shipped ELF
  * `selftest` runs the full built-in shell command suite and shipped-program matrix from the kernel side, including the fault cases
  * Per-command expectation files now live under `tests/shell/`, and per-ELF expectation files live under `tests/elfs/`, so the suite is split into small, readable modules
  * The host-side QEMU monitor helper watches the serial log and shuts the VM down after the suite reports `PASS`

* **Dynamic `help` output** (`src/shell/commands.c`)
  * Built-in shell commands now render from the actual command table with short descriptions
  * `help` now stays focused on kernel shell commands instead of listing every shipped ELF program
  * The `help` text stays in sync when commands change, instead of being hand-written prose

* **ELF name fallback** (`src/exec/elf_loader.c`)
  * `runelf` / `SYS_EXEC` now accept bare program names and fall back to `name.elf` when needed
  * That keeps the shell examples ergonomic while still loading the real FAT16 `*.ELF` files

* **Permanent fault probe ELF** (`src/user/fault.c`)
  * `fault.elf` provides a repeatable way to trigger `#UD`, `#GP`, `#DE`, `#BR`, and `#PF`
  * Default mode is `ud` so a bare `runelf fault.elf` still exercises the exception path

* **Exception hardening** (`src/kernel/idt.c`, `src/kernel/interrupts.asm`)
  * `#UD`, `#GP`, `#DE`, `#BR`, and `#PF` now log consistent crash records
  * User faults terminate only the offending process and return to the shell
  * Kernel faults still halt so the last error context is preserved
  * `#DF` has a visible `DF!` emergency marker before halting

* **Help and docs refresh**
  * README and build/development docs now describe the built-in command table
  * README and build docs now mention `make test` and the shell `selftest` command
  * Windows / PowerShell debug launch documented with GTK and QEMU logging flags
  * Boot/layout docs updated for the generated stage-2 stack guard and the `0x10000` loader2 placement

* **Reboot/halt smoke targets** (`Makefile`, `tools/qemu_smoke.py`)
  * `make smoke` runs dedicated reboot and halt guest checks without folding them into the full selftest suite
  * `make smoke-reboot` and `make smoke-halt` exercise the shell commands individually
  * The host smoke runner waits for the shell prompt, injects the command through the QEMU monitor, and watches the serial log for the expected reset or halt markers

* **`SYS_SLEEP` timer sleep syscall** (`src/kernel/syscall.c`, `src/kernel/scheduler.c`, `src/user/sleep_test.c`)
  * `SYS_SLEEP` parks the current task in `PROCESS_STATE_SLEEPING` until its timer deadline is reached
  * The scheduler wakes sleeping tasks from timer IRQ context and re-enqueues them when their deadline expires
  * `sleep_test` exercises the new syscall end-to-end through the normal `runelf` path and is covered by the host selftest suite

* **`SYS_FREAD` cache pages** (`src/kernel/syscall.c`, `src/kernel/process.c`)
  * The per-fd `SYS_FREAD` path now caches file contents in PMM-backed pages on first use
  * Repeated reads from the same descriptor reuse that cache until `sys_close()` or process teardown

* **Process exit status plumbing** (`src/kernel/process.c`, `src/kernel/syscall.c`, `src/kernel/idt.c`)
  * Foreground `runelf` calls now preserve the child exit status
  * The shell selftest uses that status to verify normal exits and expected fault terminations

### Changed

* **`reboot` command documentation** — the shell help now labels `reboot` as rebooting the machine, and the docs note the Windows/QEMU debug launch that preserves normal reboot behavior

### Fixed

* **Stale program lists in docs** — the README and build docs now include `fault.elf` and the rest of the shipped ELF catalog
* **Shell help drift** — the help text now reflects the actual built-in command table instead of a hard-coded list

---

## [Previous] — SYS_OPEN / SYS_CLOSE / SYS_FREAD + copy-from-user validation
 
Historical note: this section describes the original fixed fd-table milestone.
Current SmallOS uses PMM-backed dynamic fd tables as described above.

### Added
 
* **Per-process file handle table** (`src/kernel/process.h`)
  * `fd_entry_t` struct: `valid`, `name[16]`, `size`, `offset`
  * Original `fds[PROCESS_FD_MAX]` (8 slots) embedded in `process_t` — zero-initialized by `proc_zero()` in `process_create()`; freed automatically with the process frame; no explicit close-on-exit needed
  * fds 0/1/2 reserved by convention; user-opened files start at fd 3 (`PROCESS_FD_FIRST`)
 
* **`SYS_OPEN (8)`** — open a FAT16 file by name
  * Validates name pointer with `user_str_ok()`, copies into a kernel buffer (bounded by `PROCESS_FD_NAME_MAX = 16`)
  * Calls `fat16_stat()` to confirm existence without loading data
  * Allocates lowest free fd slot; stores name, size, offset=0
  * Returns fd ≥ 3 on success, -1 on failure
 
* **`SYS_CLOSE (9)`** — close an fd, freeing its slot for reuse
 
* **`SYS_FREAD (10)`** — read bytes from an open fd into a user buffer
  * Validates user buffer with `user_buf_ok()`
  * Calls `fat16_load()` to load the full file, copies the slice `[offset, offset+len)` into the user buffer, advances offset
  * Returns bytes copied, 0 at EOF, -1 on error
 
* **`fat16_stat(name, out_size)`** (`src/drivers/fat16.h` / `fat16.c`)
  * Walks the root directory and returns file size without touching the static load buffer
  * Used by `SYS_OPEN` to validate existence cheaply
 
* **Copy-from-user validation** (`src/kernel/syscall.c`)
  * `user_buf_ok(ptr, len)` — rejects any buffer not entirely within `[USER_CODE_BASE, USER_STACK_TOP)` = `[0x400000, 0xC0000000)`; overflow-safe
  * `user_str_ok(ptr)` — validates string pointer base only (length unknown before scan)
  * Applied to all pointer-bearing syscalls: `SYS_WRITE`, `SYS_READ`, `SYS_EXEC` (name + argv array), `SYS_OPEN`, `SYS_FREAD`
 
* **`src/user/fileread.c`** — end-to-end test program
  * Opens itself (`fileread.elf`), reads and hex-dumps first 16 bytes (ELF magic), drains to EOF, closes fd
  * Verifies double-close and bad-fd both return -1
 
### Key design notes
 
* **Original handle table ownership** — this milestone kept the handle table inside `process_t`; that has since been superseded by dynamic PMM-backed fd tables.
* **`SYS_FREAD` cache pages** — per-fd reads now populate PMM-backed cache pages on first use and reuse them until `sys_close()` or process teardown.
* **`fat16_stat` does not disturb `s_load_buf`** — `SYS_OPEN` validation and ELF loading can interleave safely.
* **Copy-from-user is page-table-aware** — syscall validation now checks that every touched user page is present and user-accessible before dereferencing it. Kernel-side fault recovery is still intentionally small; syscall code should validate or copy user memory before use.
 
---
 
## [Previous] — True blocking SYS_READ
 
### Changed
 
* **`src/kernel/syscall.c`** — `sys_read_impl` replaced busy-wait with scheduler-aware blocking
  * When `kb_buf` is empty: sets `proc->state = PROCESS_STATE_WAITING`, registers the process via `keyboard_set_waiting_process(proc)`, and executes `hlt`
  * The timer IRQ fires normally; `sched_tick` skips `WAITING` tasks so other processes run
  * When a keypress arrives, `process_key_consumer()` wakes the waiter by setting its state back to `PROCESS_STATE_RUNNING` and clearing the waiter slot
  * The process resumes inside `sys_read_impl` after the `hlt`, re-checks `keyboard_buf_available()`, and continues draining the buffer
  * `sched_yield_now()` is **not** called from `sys_read_impl` — calling it with the `isr128_stub` resume ESP would bypass the C stack entirely and resume the process in ring-3 user space, abandoning the read loop
 
* **`src/kernel/process.c`** — `process_key_consumer` now wakes the parked process after pushing to `kb_buf`
  * After `keyboard_buf_push_char(c)`, checks `keyboard_get_waiting_process()` and flips state to `RUNNING` if a waiter is present
  * `process_set_foreground(proc)` now calls `keyboard_buf_clear()` before switching the consumer, discarding any stale input (e.g. the Enter keypress that launched `runelf`) that would otherwise pre-fill the first `sys_read` call
  * `process_destroy()` clears the waiter slot if the dying process is the registered waiter, preventing a dangling pointer
 
* **`src/kernel/process.h`** — added `PROCESS_STATE_WAITING = 4` to `process_state_t`
 
* **`src/drivers/keyboard.c`** / **`src/drivers/keyboard.h`**
  * Added `s_waiting_proc` slot and public accessors `keyboard_set_waiting_process()` / `keyboard_get_waiting_process()`
  * `kb_buf_clear()` promoted to public API as `keyboard_buf_clear()`
  * `keyboard_init()` now clears the waiter slot and calls `keyboard_buf_clear()`
 
### Fixed
 
* **Spurious newline after every typed character** — `sched_yield_now(resume_esp)` was called from inside `sys_read_impl` with the `isr128_stub` frame ESP. This caused the scheduler to resume the process directly in ring-3 user space (via `iretd`), abandoning `sys_read_impl`'s C stack. The process re-entered user code as if `sys_read` had returned with garbage in `eax` after every single keypress. Fixed by using `PROCESS_STATE_WAITING` + `hlt` instead of `sched_yield_now`.
 
* **Stale Enter consumed as first input character** — the `'\n'` from the Enter keypress that launched `runelf` was sitting in `kb_buf` when the process first called `sys_read`, causing it to return an empty line immediately. Fixed by calling `keyboard_buf_clear()` in `process_set_foreground()` when handing the consumer to a process.
 
### Key design notes
 
* **`PROCESS_STATE_WAITING` is skipped by `sched_find_next_runnable_from()`** — no change to the scheduler was needed; it already checks `state == PROCESS_STATE_RUNNING`.
* **Wake-up happens in IRQ1 context** — `process_key_consumer` runs with IF=0. The only work it does is a state-flag write and a pointer clear — safe and non-blocking.
* **Single waiter slot** — matches the single active terminal-reader model. Only the foreground reader should be in `PROCESS_STATE_WAITING` on console input at any time.
 
---
 
## [Previous] — Zombie reaper kernel task
 
### Added
 
* **Zombie reaper** — permanent kernel task that automatically reclaims processes with no explicit waiter
  * `sched_reap_zombies()` in `scheduler.c` — walks `s_table` back-to-front, calls `process_destroy()` on every `PROCESS_STATE_ZOMBIE` task that is not the currently running task
  * `reaper_task_main()` in `process.c` — kernel task loop: call `sched_reap_zombies()`, then `sti; hlt` until the next timer tick
  * `process_start_reaper()` — creates and enqueues the reaper; called from `kernel_main()` before `sched_start()`
 
### Fixed
 
* `runelf_nowait` and `SYS_EXEC` children that exited with no waiter leaked their `process_t` frame and kernel stack frame permanently. The reaper now frees them within one scheduler quantum.
 
### Key design notes
 
* The reaper sleeps in `hlt` between scans — CPU overhead is negligible.
* `sched_reap_zombies()` skips the currently running slot, preserving the invariant that a task's kernel stack must not be freed while it is still executing.
* `process_wait()` remains the preferred path for foreground children; the reaper only handles unclaimed zombies.
 
---
 
## [Previous] — SmallOS cleanup pass

### Added

* **`src/kernel/klib.c` / `src/kernel/klib.h`** — shared freestanding kernel utility library
  * consolidates shared string / memory helpers previously duplicated across multiple files
  * exports `k_memcpy`, `k_memset`, `k_strlen`, `k_strcmp`, `k_strncpy`, and `k_starts_with`
  * `Makefile` now builds `klib.o` as part of `KERNEL_OBJS`

### Changed

* **`src/exec/elf_loader.c` / `src/exec/elf_loader.h`**
  * removed dead `elf_process_running()` declarations/implementation from the old foreground-ELF model
  * cleaned include paths to match the rest of the tree, while intentionally keeping `../kernel/elf.h` relative because that header lives under `src/kernel/`
  * `tss_set_kernel_stack()` is no longer called during `elf_run_image()` setup
  * first-process-entry ESP0 setup now happens in `elf_user_task_bootstrap()`, which avoids clobbering the currently running task's TSS ESP0 during async launches such as `runelf_nowait` and `SYS_EXEC`

* **`src/shell/shell.c`**
  * shell task idle loop no longer busy-spins when no keyboard events are queued
  * `shell_task_main()` now executes `hlt` while idle and wakes on the next timer tick or keyboard IRQ

* **`src/kernel/scheduler.c` / `src/kernel/memory.h`**
  * replaced the bare `0x90000u` boot-stack fallback with named constant `KERNEL_BOOT_STACK_TOP`

* **Utility cleanup across the tree**
  * removed now-redundant local string / memory helpers from `elf_loader.c`, `process.c`, `shell.c`, `commands.c`, and `paging.c`

### Removed

* **Private copies of shared string / memory helpers** that are now centralized in `klib`
* **Dead shell helper** `str_starts_with`
* **Dead ELF state query helper** `elf_process_running()`

### Key design notes

* **Shared freestanding primitives now have one canonical home.**
  New general-purpose string and memory helpers should go in `klib`, not as file-local statics.

* **TSS.ESP0 must track the task that will actually return from ring 3 next.**
  Updating it in `elf_user_task_bootstrap()` preserves correctness for asynchronous process creation.

---

## [Previous] — ELF execution promoted to scheduler-owned user tasks

### Added

* **Foreground wait/reap path for scheduler-owned ELF tasks**
  * `process_wait(proc)` — blocks in a `sti; hlt` loop until the child reaches `PROCESS_STATE_ZOMBIE`, then destroys it from a safe stack
  * `runelf_nowait <name> [args]` shell command — enqueues an ELF task and returns immediately
  * foreground input ownership in `process.c`:
    * `process_set_foreground(proc)`
    * `process_get_foreground()`

### Changed

* **`src/exec/elf_loader.c`**
  * `elf_run_image()` no longer uses the old foreground `setjmp`/`longjmp` path
  * now:
    * creates the process
    * builds the process page directory and mappings
    * allocates a per-process kernel stack
    * seeds `proc->sched_esp` with `elf_user_task_bootstrap`
    * marks the task `PROCESS_STATE_RUNNING`
    * enqueues it with `sched_enqueue(proc)`
    * returns `process_t*`
  * `elf_enter_ring3()` now sets IF in the pushed EFLAGS before `iret`

* **`src/kernel/syscall.c`**
  * `SYS_EXIT` is now scheduler-owned:
    * switches to the kernel page directory
    * calls `sched_exit_current((unsigned int)regs)`
    * no longer returns via `elf_process_exit()` / `longjmp`
  * `SYS_EXEC` is now async spawn:
    * copies `name` into a kernel buffer
    * calls `elf_run_named()`
    * returns immediately with `0` / `-1`
  * `SYS_YIELD` now passes the correct scheduler resume base (`esp - 8`), matching the IRQ0/syscall stub contract

* **`src/kernel/scheduler.c` / `src/kernel/scheduler.h`**
  * `sched_exit_current()` now:
    * marks the current task `PROCESS_STATE_ZOMBIE`
    * dequeues it
    * switches directly to the next runnable task
    * does **not** destroy the task there
  * scheduler save/restore path corrected so task `sched_esp` preserves the real interrupt/syscall resume frame instead of being clobbered by the scheduler's own C call-frame ESP
  * timer path now refreshes the shell task's saved `sched_esp` even when it is the only runnable task, so later switches back to the shell resume a real preempted context instead of the stale bootstrap stack

* **`src/kernel/process.h` / `src/kernel/process.c`**
  * added `PROCESS_STATE_ZOMBIE`
  * removed the old hybrid foreground override model
  * `process_get_current()` now returns `sched_current()`
  * `process_t` no longer needs foreground `setjmp`/`longjmp` execution semantics
  * foreground terminal/input ownership is now tracked explicitly and used by blocking `runelf`

* **`src/shell/commands.c`**
  * `runelf` now behaves like the old foreground path from the user's perspective by spawning an ELF task and waiting in `process_wait(proc)`
  * `runelf_nowait` added as the explicit async spawn path

* **`src/drivers/keyboard.c` / `src/drivers/keyboard.h`**
  * removed the old global keyboard “process mode” routing model
  * input routing now uses:
    1. foreground user process owner, if any
    2. otherwise the currently scheduled user task
    3. otherwise the shell/editor
  * this fixes input races for foreground interactive programs such as `readline`

### Removed

* **Old foreground ELF execution path**
  * foreground `setjmp` / `longjmp` launch/return model
  * `elf_process_exit()`
  * parent-tracking statics such as `s_parent_proc` / `s_parent_esp0`
  * `process_set_current()` foreground override semantics
  * global keyboard process-mode switching (`keyboard_set_process_mode`)

### Key design notes

* **ELF programs are now real scheduler-owned tasks.**
  `runelf` preserves old user-visible blocking behavior by waiting on a scheduled child, not by directly foreground-jumping into ring 3.

* **Exit is split into two phases by design.**
  `SYS_EXIT` only transitions the task to `ZOMBIE` and switches away. The actual destroy happens later from a safe stack (`process_wait()`), avoiding freeing the currently executing kernel stack.

* **Foreground interactive correctness now depends on foreground ownership, not just `sched_current()`.**
  This prevents the shell from stealing keystrokes while it is blocked waiting for a foreground child.

* **Background tasks are scheduler-owned but not yet automatically reaped.**
  Foreground runs are cleaned up by `process_wait()`. Async/background runs still need a future reap model if long-lived background execution becomes a first-class feature.

## [Previous] — Remove run/runimg/exec infrastructure

### Removed

* **`src/exec/programs.c` / `src/exec/programs.h`** — kernel-linked builtin programs. Superseded by ELF execution.
* **`src/exec/images.c` / `src/exec/images.h`** — descriptor-based image execution. Superseded by ELF execution.
* **`src/exec/image_programs.c`** — image implementations (`img_hello_main`, `img_args_main`).
* **`src/exec/exec.c` / `src/exec/exec.h`** — `exec_run_entry()` wrapper. No longer called.
* **`run` shell command** — called `programs_run()`.
* **`runimg` shell command** — called `images_run()`.

### Changed

* **`src/shell/commands.c`** — removed `#include "programs.h"`, `#include "images.h"`, `cmd_run()`, `cmd_runimg()`, their command table entries, and their help text lines.
* **`Makefile`** — removed `programs.o`, `exec.o`, `images.o`, `image_programs.o` from `KERNEL_OBJS` and their build rules.

`runelf` is now the only program execution path. `src/exec/` contains only `elf_loader.c/h`.

---

## [Previous] — Ramdisk removal

### Removed

* **`src/kernel/ramdisk.c` / `src/kernel/ramdisk.h`** — deleted entirely. `ramdisk_find()` was the only consumer and has been replaced by `fat16_load()`.
* **`tools/mkramdisk.c`** — deleted. The ramdisk is no longer built.
* **Ramdisk loading from `loader2.asm`** — `load_ramdisk`, `RAMDISK_SECTORS`, `RAMDISK_LBA`, `RAMDISK_TMP_SEG/OFF`, ramdisk debug print, and `ramdisk_loaded_msg` all removed. Loader2 now loads only the kernel.
* **Ramdisk from `kernel.c`** — `#include "ramdisk.h"` and `ramdisk_init()` removed.
* **Ramdisk from Makefile** — `ramdisk.o` from `KERNEL_OBJS`, `RAMDISK_ENTRIES` variable, `mkramdisk` tool rule, `ramdisk.rd` build rule, ramdisk padding logic in `os-image.bin`, and the ramdisk term from the FAT16 LBA calculation all removed.

### Changed

* **`loader2.asm`** — now only loads the kernel. `__KERNEL_SECTORS__` is the only injected placeholder. Boot sequence prints `LBA ok Loading...K` then enters protected mode.

* **`Makefile` `loader2.gen.asm` rule** — simplified; only injects `__KERNEL_SECTORS__`.

* **`Makefile` `os-image.bin` rule** — disk image is now `boot + loader2 + kernel_padded + fat16.img`. FAT16 LBA is derived from the loader span plus `kernel_sectors` (no ramdisk term).

* **Disk image layout** (then-current, now still source-owned by boot layout constants):
  ```text
  LBA 0                     boot.bin              (512 bytes)
  LBA 1 ... loader2_sectors loader2.bin
  LBA kernel_lba ... N      kernel_padded.bin     (sector-aligned)
  LBA N+1 ...               fat16.img             (16 MB FAT16 partition)
  ```
  where `kernel_lba = 1 + loader2_sectors`.

### Key design note

The ramdisk served as a temporary program store while the FAT16 driver was being built. With `fat16_load()` proven and `elf_run_named()` using it, the ramdisk was entirely redundant. Removing it simplifies the boot path, shrinks the disk image by ~13 KB, and eliminates the loader2 overlap risk from the ramdisk padding calculation.

---

## [Previous] — FAT16 parser, ELF loading from disk, loader2 relocation

### Added

* **`src/drivers/fat16.c` / `src/drivers/fat16.h`** — read-only FAT16 filesystem driver
  * `fat16_init(lba)` — reads the FAT16 boot sector at the given absolute LBA, validates the BPB geometry against compile-time constants
  * `fat16_ls()` — prints all non-empty root directory entries (name, size, cluster)
  * `fat16_load(name, out_size)` — finds a file by case-insensitive 8.3 name, follows the FAT16 cluster chain, loads the full file into a static buffer, returns a pointer
  * No `kmalloc` — uses static BSS buffers (`s_load_buf[256 KB]`, `s_cluster_buf[2 KB]`, `s_sector[512]`) so heap stays flat across all calls
  * `fat16_load` is safe to call repeatedly — `elf_run_image` copies data into PMM frames before returning, so the static buffer is reused cleanly

* **`fsls` shell command** — calls `fat16_ls()`, lists FAT16 root directory
* **`fsread <n>` shell command** — calls `fat16_load()`, dumps first 16 bytes; used to verify ELF magic (`7F 45 4C 46`) before trusting FAT16 loading

### Changed

* **`src/exec/elf_loader.c`** — `elf_run_named()` now calls `fat16_load()` instead of `ramdisk_find()`. ELF programs are loaded from the FAT16 partition on disk. Ramdisk is no longer used for ELF execution (still loaded by loader2 but now dead code pending removal).

* **`src/boot/boot.asm`** — loader2 load address changed from `0x8000` to `0xA000`

* **`src/boot/loader2.asm`** — origin changed from `0x8000` to `0xA000`

  **Root cause:** kernel grew beyond 56 sectors (~29 KB), causing the kernel LBA read (physical `0x1000`) to overwrite loader2 at `0x8000` while the BIOS INT 0x13 transfer was still in progress. The read hung silently mid-transfer.

  Safe kernel ceiling with loader2 at `0xA000`: `(0xA000 - 0x1000) / 512 = 72 sectors = 36 KB`. If the kernel exceeds this, move loader2 to `0xB000`.

* **`kernel.c`** — `fat16_init(FAT16_LBA)` called after `ata_init()`, before shell task creation

* **`Makefile`**
  * `fat16_lba.h` generated as a standalone rule from `kernel.bin` and `ramdisk.rd` sizes; only `kernel.c` includes it — `fat16.c` has no generated-header dependency
  * FAT16 LBA patched into boot sector offset 504 as a little-endian u32 using `dd conv=notrunc` after image assembly
  * `elf_loader.o` dependency updated from `ramdisk.h` to `fat16.h`
  * `fat16.o` dependency on `memory.h` removed
  * `boot.asm` and `loader2.asm` updated for new loader2 address

### Key design notes

**Static load buffer:** `fat16_load` writes into `s_load_buf[FAT16_MAX_FILE_BYTES]` (256 KB BSS). ELF programs run sequentially in the foreground so the buffer is never aliased. `elf_run_image` copies all segment data into PMM frames during loading, so the buffer is safe to reuse. Heap stays flat across all `runelf` calls.

**Loader2 relocation invariant:** `loader2_address - 0x1000 > kernel_sectors * 512`. At `0xA000` this permits kernels up to 72 sectors.

**FAT16 LBA delivery:** `fat16_init(lba)` takes the LBA as a parameter passed from `kernel_main()`. `fat16.c` has no generated-header dependency.

---

## [Previous] — ATA PIO driver + FAT16 disk image

### Added

* **`src/drivers/ata.c` / `src/drivers/ata.h`** — ATA PIO driver (primary channel, master drive)
  * `ata_init()` — software reset via device control register, polls BSY until ready
  * `ata_read_sectors(lba, count, buf)` — 28-bit LBA polling read; loads task-file registers, issues `READ SECTORS (0x20)`, reads 256 16-bit words per sector via `inw`; returns 1 on success, 0 on ERR/DF/timeout
  * No DMA, no IRQ — pure polling; QEMU IDE controller emulates the primary channel at `0x1F0`
  * `inw` issued inline since `ports.h` only provides `inb`/`outb`

* **`tools/mkfat16.c`** — host tool that builds a raw FAT16 disk image with no external dependencies (no `mkfs.vfat`, no `mtools`)
  * Fixed 16 MB volume (32768 × 512-byte sectors)
  * Layout: 4 reserved sectors, 2 × 32-sector FATs, 32-sector root directory (512 entries), data region from sector 100
  * Writes BPB, both FAT copies, root directory entries, and file data entirely in C
  * Filenames converted to 8.3 uppercase format
  * Built by host `gcc` into `build/tools/mkfat16`

* **`build/gen/fat16_lba.h`** — generated header with `FAT16_LBA` and `FAT16_SECTORS` as compile-time constants; written by the `os-image.bin` Makefile rule so kernel C code can `#include "fat16_lba.h"` without any runtime detection

* **`ataread <lba>` shell command** — dumps the first 32 bytes of any sector as hex; also prints the boot signature bytes at offsets 510–511 when LBA 0 is requested. Used to verify ATA reads and FAT16 placement.

### Changed

* **Makefile**
  * Added `$(OBJ_DIR)/ata.o` to `KERNEL_OBJS`
  * Added `$(TOOLS_DIR)/mkfat16` host tool rule
  * Added `$(BIN_DIR)/fat16.img` rule — calls `mkfat16` with all user ELFs
  * `os-image.bin` rule now pads **both** `kernel.bin` and `ramdisk.rd` to 512-byte sector boundaries before `cat`; previously only the kernel was padded, which caused the FAT16 LBA calculation to be off by up to 511 bytes
  * `os-image.bin` rule appends `fat16.img` after the padded ramdisk and writes `fat16_lba.h`
  * Added `-I$(GEN_DIR)` to `CFLAGS` so generated headers are findable
  * Added `exec_test` to `USER_PROGS`

* **Disk image layout** — then included a FAT16 partition after the ramdisk:
  ```text
  LBA 0                     boot.bin              (512 bytes)
  LBA 1 ... loader2_sectors loader2.bin
  after loader              kernel_padded.bin     (sector-aligned)
  after kernel              ramdisk_padded.rd     (sector-aligned, temporary)
  after ramdisk             fat16.img             (16 MB FAT16 volume)
  ```

### Key design notes

**Ramdisk sector padding:** The ramdisk is a flat binary with no alignment guarantee. Before this fix, `cat` appended the FAT16 image starting mid-sector, so `FAT16_LBA` was computed correctly but the data on disk was offset by the ramdisk's fractional sector. Both binary blobs must be padded to sector boundaries before concatenation.

**No external FS tools:** `mkfat16` writes the FAT16 BPB, FAT tables, and directory entries directly. The layout constants (`DATA_START = 100`, `ROOT_DIR_SECTORS = 32`, `FAT_SECTORS = 32`) are verified against the actual on-disk byte offsets — cluster 2 maps to sector 100, confirmed by finding ELF magic bytes at `ataread <FAT16_LBA + 100>`.

**`FAT16_LBA` is a compile-time constant**, not detected at runtime. It is recomputed and the header regenerated on every `make` so it stays in sync with the actual image layout.

---

## [Previous] — SYS_YIELD + SYS_EXEC

### Added

* **`SYS_YIELD` (syscall 6)** — voluntary preemption
  * `uapi_syscall.h` — added `SYS_YIELD = 6`
  * `user_syscall.h` — added `sys_yield()` inline wrapper using `syscall0`
  * `scheduler.c` / `scheduler.h`
    * Extracted shared switch core into `sched_do_switch(esp)` — used by both `sched_tick` and `sched_yield_now`
    * Added `sched_yield_now(esp)`: resets `s_tick_count` to 0 and calls `sched_do_switch(esp)`, bypassing the quantum guard
  * `syscall.c` — `sys_yield_impl(esp)` receives `(unsigned int)regs` and calls `sched_yield_now(esp)`; the `isr128_stub` frame is structurally identical to `irq0_stub` so the resume point is valid for `sched_switch`
  * `yield_test.c` — new ramdisk program: calls `sys_yield()` in a counted loop, prints tick-stamped output before and after each yield

* **`SYS_EXEC` (syscall 7)** — user process spawns a named child ELF
  * `uapi_syscall.h` — added `SYS_EXEC = 7`
  * `user_syscall.h` — added `sys_exec(name, argc, argv)` inline wrapper using `syscall3`
  * `syscall.c` — added `sys_exec_impl(name, argc, argv)`: copies name from user address space to a kernel stack buffer (required because `ramdisk_find` runs after CR3 switches to child's PD), then calls `elf_run_named()`
  * `elf_loader.c` — parent context save/restore:
    * Added `s_parent_proc` and `s_parent_esp0` statics
    * `elf_run_image()` saves `process_get_current()` and the parent's `kernel_stack_frame + PAGE_SIZE` (or `0x90000` for the shell) before installing the child
    * `elf_process_exit()` switches CR3 to `s_parent_proc->pd` (not the kernel PD) before `longjmp` — required because the parent's ring-3 EIP at `0x400000` is only mapped in the parent's page directory; switching to the kernel PD first causes an immediate page fault on `iretd`
    * `elf_process_exit()` restores TSS ESP0 to `s_parent_esp0` and calls `process_set_current(s_parent_proc)`
    * `elf_enter_ring3()` now uses `proc->user_argc` / `proc->user_argv` (kernel-side copies) instead of the raw `argc`/`argv` — the raw pointers may be from user space and are invalid after CR3 switches
  * `exec_test.c` — new ramdisk program: calls `sys_exec("hello", ...)`, verifies control returns, tests a nonexistent name returns -1, exits cleanly

### Key design notes

**SYS_YIELD frame compatibility:** The `int 0x80` gate builds the same register frame layout as `irq0_stub` (pusha + 4 segment pushes + esp push). Passing `regs` directly to `sched_yield_now` as the resume ESP is therefore safe — no special frame construction needed.

**SYS_EXEC CR3 rule:** `elf_process_exit` must switch to the parent's page directory, not the kernel PD, before `longjmp`. The `longjmp` itself traverses kernel code (visible in all PDs), but the `iretd` at the bottom of `isr128_stub` jumps to the parent's ring-3 EIP at `0x400000` — only mapped in the parent's PD.

**argv pre-copy:** All argv strings must be in `process_t.user_arg_data` before CR3 switches. `elf_enter_ring3` must use `proc->user_argv` (kernel-side pointers), not the original `argv` argument.

---

## [Previous]

### Added

* `elf_loader.c` / `process.h`
  * Added scheduler-ready bootstrap state for ELF processes:
    * `user_entry`, `user_argc`, `user_argv`, and in-process argv storage
    * `elf_user_task_bootstrap()` for future scheduler-driven first entry
  * Added `elf_seed_sched_context()` to prepare a process for scheduler-owned execution
  * Arguments are now copied into `process_t` instead of relying on shell buffer pointers

### Notes

This is a preparatory step toward scheduler-owned ELF tasks.

* ELF processes still execute through the foreground `setjmp`/`longjmp` path
* The new scheduler bootstrap state is not yet used for execution

---

## [Previous] — shell promoted to a real kernel task (transitional execution model)

### Added

* `shell.c` / `shell.h`
  * Added a small shell event queue and `shell_poll()`
  * `shell_input_char()`, cursor movement, delete/backspace, and history navigation now enqueue work instead of mutating shell/editor state directly from IRQ1
  * Added `shell_task_main()` so the shell can run as an explicit schedulable kernel task

* `process.c` / `process.h`
  * Added `process_create_kernel_task(name, entry)`
  * Added `kernel_entry` to `process_t` and kernel-task bootstrap logic that seeds an initial `sched_esp` for first entry via `sched_switch()`

* `scheduler.c` / `scheduler.h`
  * Added `sched_start(first_proc)` to switch from the boot stack into the first runnable kernel task

### Changed

* `kernel.c`
  * Boot now creates the shell as an explicit kernel task and enters it with `sched_start()` instead of calling `shell_init()` directly on the boot stack

* `keyboard.c` / shell path
  * IRQ1 now feeds the shell through queued events; shell editing logic runs in task context instead of interrupt context

* `elf_loader.c` / `process.c`
  * Kept `runelf` on the older foreground `setjmp`/`longjmp` path for this increment
  * `process_get_current()` now prefers the explicit foreground process pointer while one is set, so `SYS_EXIT` tears down the user ELF process instead of the shell task
  * `elf_process_exit()` now executes `sti` before `longjmp()` so the shell resumes with interrupts enabled and keyboard IRQs continue to fire

### Notes

This is an intentional hybrid stage:

* the **shell** is scheduler-owned
* **ELF user processes** are still foreground-only

The next architectural step is to make `runelf` create real scheduler-owned user tasks and remove the remaining `setjmp`/`longjmp` foreground return path.

---

## [Previous] — zero-allocation shell command parsing

### Changed

* `parse.h` / `parse.c`
  * `command_t` now stores arguments in a fixed-size `argv[MAX_ARGS]` array instead of a heap-allocated `char**`
  * `parse_command()` now tokenizes the mutable input buffer in place instead of allocating argv storage and token copies

### Fixed

* **Per-command shell heap leak** — repeated commands such as `runelf hello` no longer grow `heap used` through parser-side `kmalloc()` allocations

### Documentation

* Updated `development.md` to document the zero-allocation parsing rule and clarify that bump-allocator memory is for permanent kernel structures only

---

## [Previous] — process-private page tables moved to PMM

### Changed

* `paging.c` / `paging.h`
  * `paging_map_page()` now allocates process-private page tables from `pmm_alloc_frame()` instead of `kmalloc_page()`
  * The kernel master page directory still keeps its long-lived kernel-owned mappings
  * `process_pd_destroy()` now frees every process-private page table it encounters in the user PDE range, not just the ELF-region table

### Fixed

* **Per-process paging leak** — process-private page tables, including the user stack page table, are now PMM-backed and reclaimed on process exit instead of accumulating in the kernel bump allocator

### Documentation

* Updated `README.md`, `architecture.md`, `memory.md`, `development.md`, and `execution.md` to describe the new paging ownership model and teardown behavior

---

## [Previous] — Preemptive round-robin scheduler

### Added

* `src/kernel/scheduler.h` / `src/kernel/scheduler.c` — round-robin scheduler
  * Fixed-size process table (`SCHED_MAX_PROCS = 8`); slot 0 is always the shell/idle context
  * `sched_init()` — registers the shell as slot 0, wires `tss_esp0_ptr` for the assembly switch helper; must be called before `sti`
  * `sched_enqueue(proc)` — adds a process to the run queue; called by `elf_run_image` just before `iret`
  * `sched_dequeue(proc)` — removes a process and resets to slot 0; called by `elf_process_exit` before `longjmp`
  * `sched_tick(esp)` — called from `irq0_handler_main` on every timer tick; after `SCHED_TICKS_PER_QUANTUM` ticks (10 = 100 ms at 100 Hz) picks the next runnable slot and calls `sched_switch`
  * `sched_current()` — returns the active `process_t*`
  * Guard: slots with `sched_esp == 0` are skipped — a brand-new process is not scheduled until its kernel stack has a valid resume point from its first preemption

* `src/kernel/sched_switch.asm` — low-level context switch
  * `sched_switch(save_esp, next_esp, next_cr3, next_esp0)` — loads all four arguments into registers before modifying ESP, then: writes current ESP to `*save_esp`; updates `tss.esp0` via `tss_esp0_ptr`; loads `next_cr3` into CR3 (flushing TLB); sets ESP to `next_esp`; `ret` (which pops the incoming context's return address and resumes it)
  * Resume path: `sched_switch ret` → `sched_tick` → `irq0_handler_main` → `irq0_stub iretd` → ring 3

* `src/kernel/process.h` — added `sched_esp` field to `process_t`
  * Holds the kernel ESP saved at the point of preemption; `0` means the process has never been preempted

* `src/kernel/gdt.h` / `src/kernel/gdt.c` — added `tss_get_esp0_ptr()`
  * Returns `&tss.esp0` so `sched_switch.asm` can update it directly without knowing the TSS struct layout

### Changed

* `src/kernel/interrupts.asm` — `irq0_stub` now passes ESP to C (identical pattern to `isr128_stub`)
  * `push esp` before `call irq0_handler_main`; `add esp, 4` after
  * The pushed ESP value points at the full register frame on the kernel stack — the scheduler saves this as the resume point

* `src/kernel/idt.h` / `src/kernel/idt.c` — `irq0_handler_main` signature changed to `void irq0_handler_main(unsigned int esp)`
  * Sends PIC EOI **before** calling `sched_tick` — critical: if `sched_switch` lands on a different context and `irq0_handler_main` never returns through the normal path, the PIC must already be unmasked so future timer ticks fire on the new context
  * `irq0_handler_main` calls `timer_handle_irq()`, sends EOI, then `sched_tick(esp)`

* `src/kernel/kernel.c` — calls `sched_init()` after `idt_init()` and before `sti`

* `src/exec/elf_loader.c`
  * `elf_run_image()` calls `sched_enqueue(proc)` after setting `proc->state = RUNNING` and before `setjmp`/`iret`
  * `elf_process_exit()` calls `sched_dequeue(proc)` before `paging_switch` and `process_destroy`; also restores TSS ESP0 to `0x90000` (static kernel stack top for the shell context)

* `Makefile` — added `sched_switch.o` (asm) and `scheduler.o` (C) to `KERNEL_OBJS` with correct header dependencies

### Design notes

The shell context (slot 0) uses a static `process_t s_shell_proc` with `pd = 0` as a sentinel meaning "kernel PD". Its `sched_esp` is written the first time the timer preempts the shell. Switching back to the shell from a user process goes through `sched_switch` in the normal round-robin path; process *exit* still uses `longjmp` as before, bypassing `sched_switch` entirely.

There is no `sched_yield` syscall yet — processes run until preempted by the timer or until they call `sys_exit`.

---

## [Previous] — process_t abstraction + PD heap leak closed

### Added

* `src/kernel/process.h` / `src/kernel/process.c` — process abstraction layer
  * `process_t` struct consolidates all per-process kernel state:
    * `pd`                  — PMM-allocated page directory pointer
    * `kernel_stack_frame`  — PMM frame used as the ring-0 syscall stack
    * `exit_ctx`            — `jmp_buf` for `setjmp`/`longjmp` exit path
    * `state`               — `process_state_t` enum (`UNUSED`, `RUNNING`, `EXITED`)
    * `name[32]`            — null-terminated process name (truncated to 31 chars)
  * `process_create(name)` — allocates a `process_t` from the PMM (one 4 KB frame),
    zeroes it, sets `state = UNUSED`, copies name; returns pointer or 0 on failure
  * `process_destroy(proc)` — frees `pd` (via `process_pd_destroy`), `kernel_stack_frame`
    (via `pmm_free_frame`), then the `process_t` frame itself; safe on null input
  * `process_set_current(proc)` / `process_get_current()` — track the one running process;
    returns 0 when the kernel is running outside any user process

### Changed

* `src/exec/elf_loader.c` — refactored to use `process_t`
  * Replaced scattered file-scope statics (`s_exit_ctx`, `s_current_pd`,
    `s_kernel_stack_frame`, `s_process_running`) with a single `process_t*` managed
    via `process_get_current()` / `process_set_current()`
  * `elf_run_image()` calls `process_create("elf")`, fills `pd` and
    `kernel_stack_frame`, saves `setjmp` into `proc->exit_ctx`, then launches ring 3
  * `elf_process_exit()` reads `proc->exit_ctx` address before calling
    `process_destroy()` (which frees the containing frame), then `longjmp`s safely
  * `elf_process_running()` now delegates to `process_get_current()` and checks `state`

* `src/kernel/paging.c` — `process_pd_create()` switched from `kmalloc_page()` to
  `pmm_alloc_frame()`
  * The PD is now PMM-allocated and identity-mapped (phys == virt), matching all
    other user-process frames
  * `process_pd_destroy()` now frees the PD frame itself via `pmm_free_frame((u32)pd)`
    as its final step, closing the 4 KB-per-`runelf` heap leak

* `src/kernel/paging.h` — updated `process_pd_create()` and `process_pd_destroy()`
  doc comments to reflect PMM allocation and full cleanup

* `Makefile` — added `process.o` to `KERNEL_OBJS` with correct header dependencies;
  updated `elf_loader.o` rule to declare `process.h` dependency

### Fixed

* **4 KB heap leak per `runelf` invocation** — the process page directory was
  allocated from `kmalloc_page()` (bump allocator, no free) and was never reclaimed.
  Moving PD allocation to the PMM and freeing it in `process_pd_destroy()` closes this.
  `meminfo` should now show an identical free frame count before and after any number
  of `runelf` calls (previously decreased by 1 per call).

### Architecture note

`process_t` is the foundation for the scheduler. When preemptive scheduling is
added, the timer IRQ handler will save register state into the current `process_t`,
pick the next runnable process, and restore its state. The `exit_ctx` field may be
repurposed or supplemented by a full register save area at that point.

---

## [Previous] — SYS_READ + keyboard input buffer

### Added

* `SYS_READ (5)` syscall — blocking keyboard input for ring-3 user programs (`syscall.c`)
  * Reads up to `len` bytes into a user buffer, blocking (STI + HLT loop) until input arrives
  * Echoes each character to the terminal as it is received
  * Terminates early on newline (`\n`)
  * Re-enables interrupts (`sti`) on entry and restores `cli` before returning — required
    because the syscall gate is an interrupt gate (IF cleared on entry by CPU)

* Keyboard input ring buffer — 256-byte circular buffer in `keyboard.c`
  * `keyboard_set_process_mode(1)` redirects ASCII keystrokes into the buffer instead of
    the shell; `keyboard_set_process_mode(0)` restores shell routing and clears the buffer
  * `keyboard_buf_available()` / `keyboard_buf_pop()` — polled by `sys_read_impl`
  * New public API declared in `keyboard.h`

* `s_process_running` flag and `elf_process_running()` in `elf_loader.c`
  * Set to 1 just before `paging_switch` + `iret` into ring 3
  * Cleared to 0 as the first action in `elf_process_exit()`, before PD teardown

* `SYS_READ` wired end-to-end: `uapi_syscall.h` (number) → `syscall.c` (impl) →
  `user_syscall.h` (`sys_read` wrapper) → `user_lib.h` (`u_readline` helper)

* `readline` user program — interactive test for `SYS_READ`
  * Prompts for name and a free-form line, echoes both back with length
  * Added to `USER_PROGS` in Makefile; lives in `src/user/readline.c`

### Fixed

* **IRQ1 permanently blocked during process execution** (`idt.c`)
  * Root cause: `irq1_handler_main` sent the PIC EOI *after* `keyboard_handle_irq` returned.
    When the Enter keypress that launched a process arrived via IRQ1, the call chain
    `keyboard_handle_irq → shell_input_char → shell_execute → elf_run_named → iret`
    never returned — so the EOI was never sent. The 8259 left IRQ1 in-service for the
    entire lifetime of the process, blocking all further keyboard interrupts.
  * Fix: send EOI at the **top** of `irq1_handler_main`, before calling `keyboard_handle_irq`,
    so it is always delivered regardless of whether the handler returns.
  * Note: `irq0_handler_main` (timer) was not affected because `timer_handle_irq` always
    returns; the EOI ordering there is fine either way.

---

## [Previous] — Per-process kernel stacks + PMM frame leak fix

### Added

* Per-process kernel stacks (`elf_loader.c`)
  * Each `runelf` allocates a dedicated 4 KB PMM frame for the kernel stack
  * `tss_set_kernel_stack(frame + PAGE_SIZE)` called before `setjmp` — no window where TSS ESP0 is invalid
  * Frame freed by `elf_process_exit()` via `pmm_free_frame(s_kernel_stack_frame)`
  * Replaces the fragile `esp_now + 64` hack which pointed TSS ESP0 into the live C call frame

### Fixed

* ELF frame leak — user ELFs linked with `-Ttext` placed a PT_LOAD segment at `0x3FF000`
  (PD index 0), which shares the kernel page table. `process_pd_destroy` skipped it as
  a shared kernel entry, leaking one PMM frame per `runelf`. Fixed by switching all user
  program link rules to `-Ttext-segment 0x400000`, which places the entire PT_LOAD segment
  at `0x400000` (PD index 1 — the private ELF region).
* `meminfo` now shows 1536/1536 frames free after any number of `runelf` invocations.

---

## [Previous] — Physical memory manager

### Added
- Added `runelf_test` user program for ELF regression testing
- Added `args` user program for argv/argc validation
- Introduced repeatable user-mode test workflow via `runelf`

### Changed
- Refactored Makefile to use `USER_PROGS` for user ELF builds and ramdisk inclusion
- Ramdisk is now generated dynamically from user program list

### Fixed
- Fixed ELF loader PT_LOAD handling:
  - Correctly handles non-page-aligned segments
  - Properly copies `.data` (file-backed region)
  - Preserves `.bss` zeroing behavior
- Fixed `.data` initialization bug (was always zero)

### Added

* `pmm.h` / `pmm.c` — bitmap-based physical page frame allocator
  * Manages physical frames in the range `0x200000`–`0x7FFFFF` (6 MB, 1536 frames)
  * `pmm_init()` — initially zeroed the bitmap so all frames started free; current PMM initialization is E820-filtered instead
  * `pmm_alloc_frame()` — returns a 4 KB-aligned physical address; linear scan from a
    search hint for O(n) worst case; returns 0 and prints a message on exhaustion
  * `pmm_free_frame(addr)` — returns a frame to the pool; detects and warns on double-free
  * `pmm_free_count()` — returns current free frame count; used by `meminfo`
  * 192-byte bitmap in BSS — zero runtime cost, zeroed before `kernel_main` by
    `kernel_entry.asm`

* `terminal_put_uint(value)` / `terminal_put_hex(value)` added to `terminal.h` / `terminal.c`
  * Shared decimal and hex integer printers available to all kernel modules
  * Eliminates the multiple private `static void terminal_put_uint` copies that existed
    in `shell.c`, `commands.c`, and `image_programs.c`

* `memory_get_heap_top()` added to `memory.h` / `memory.c`
  * Exposes the bump allocator's current pointer
  * Used by the `meminfo` shell command

* `meminfo` shell command
  * Prints heap base, top, and used KB
  * Prints PMM free/used/total frame counts and KB equivalents
  * Validates that frames are being reclaimed after `runelf` (used for regression testing)

### Changed

* `process_pd_destroy()` in `paging.c` — no longer a stub
  * Walks all PD entries that differ from the kernel PD (i.e., privately owned by the process)
  * For each private PDE: frees every present PTE's physical frame via `pmm_free_frame()`
  * For PD index 1 (the ELF region): also frees the page table itself via `pmm_free_frame()`
  * Clears each freed PDE to prevent stale CR3 access after destruction

* `paging_map_page()` in `paging.c` — page table allocator split by PD index
  * PD index 1 (ELF region, `USER_PD_INDEX`): page table allocated from PMM so
    `process_pd_destroy()` can free it
  * All other PD indices (including index 767 for the user stack at `0xBFFFF000`):
    page table allocated from `kmalloc_page()` — kernel-owned bookkeeping
  * The physical frames that PTEs point to are always freed by `process_pd_destroy()`
    regardless of which allocator provided the page table

* `elf_loader.c` — user frame allocation moved from bump allocator to PMM
  * ELF segment frames: `pmm_alloc_frame()` instead of `kmalloc_page()`
  * User stack frame: `pmm_alloc_frame()` instead of `kmalloc_page()`
  * These frames are now reclaimed by `process_pd_destroy()` on process exit

* `kernel_main()` — `pmm_init()` called after `memory_init()`

* Physical address space split formalised:

  ```text
  0x100000 – 0x1FFFFF   bump allocator (process PDs, page tables, parse buffers)
  0x200000 – 0x7FFFFF   PMM (user ELF frames, user stack frames)
  ```

  The two ranges are disjoint — `pmm_alloc_frame()` and `kmalloc_page()` can never
  return the same address.

### Fixed

* `process_pd_destroy()` was a stub — physical frames leaked on every `runelf` call.
  The system would exhaust heap memory after repeated executions. Now fully implemented.

* Private `static void terminal_put_uint` in `shell.c` and `image_programs.c` conflicted
  with the new shared declaration in `terminal.h`. Removed from both files.

---

## [Previous] – Ring 3 user mode

### Added

* Ring-3 GDT segments
  * User code descriptor (index 3, DPL=3, selector `0x1B`)
  * User data descriptor (index 4, DPL=3, selector `0x23`)
  * TSS descriptor (index 5, selector `0x28`) — 32-bit available TSS
  * GDT grown from 3 to 6 entries
* TSS (`tss_t`) in `gdt.c`
  * `ss0 = 0x10` (kernel stack segment)
  * `esp0` set per-process via `tss_set_kernel_stack()` before each `iret`
  * `iomap_base = sizeof(tss)` — no I/O permission bitmap
* `tss_set_kernel_stack(esp0)` — updates TSS ESP0; called before every ring-3 launch
* `tss_flush(selector)` in `interrupts.asm` — executes `ltr ax`; called once from `gdt_init()`
* Segment selector constants in `gdt.h`: `SEG_KERNEL_CODE`, `SEG_KERNEL_DATA`, `SEG_USER_CODE`, `SEG_USER_DATA`, `SEG_TSS`
* `elf_process_exit()` in `elf_loader.c`
  * Called by `sys_exit()` from inside the syscall handler
  * Restores kernel CR3, destroys process PD, longjmps back to shell
* Freestanding `setjmp`/`longjmp` (`src/kernel/setjmp.asm`, `src/kernel/setjmp.h`)
  * Saves/restores `ebx`, `esi`, `edi`, `ebp`, `esp`, `eip`
  * Used by `elf_run_image()` to save kernel context before `iret`, restored on `sys_exit`

### Changed

* `elf_run_image()` completely rewritten for ring-3 launch
  * Saves kernel context with `setjmp` before `iret`
  * Sets `TSS.ESP0` to top of dedicated PMM kernel stack frame before switching CR3
  * Launches ELF via `iret` into ring 3 instead of direct function call
  * Returns to shell via `longjmp` triggered by `sys_exit`
* `elf_enter_ring3()` — new internal function
  * Copies argv strings into user stack memory (ring-3 accessible)
  * Builds argv pointer array on user stack
  * Builds cdecl call frame (`argv`, `argc`, fake return address)
  * Loads user data selector into DS/ES/FS/GS
  * Pushes iret frame (SS, ESP, EFLAGS, CS, EIP) and executes `iret`
* `sys_exit()` in `syscall.c` — no longer a stub; calls `elf_process_exit()`
* `int 0x80` IDT gate changed from `IDT_FLAG_INT_GATE_KERNEL` (DPL=0) to `IDT_FLAG_INT_GATE_USER` (DPL=3)

### Fixed

* argv strings were in kernel heap memory — inaccessible to ring-3 code
* Programs previously ran in ring 0 with no privilege enforcement

---

## Per-process page directories

### Added

* Per-process page directories (`process_pd_create`, `process_pd_destroy`)
* `kmalloc_page()` in `memory.c`
* `paging_switch(pd)`, `paging_get_kernel_pd()`
* User stack allocation per process — one page at `USER_STACK_TOP - PAGE_SIZE`

### Changed

* `elf_loader.c` rewritten to use per-process page directories
* All user ELFs linked at `0x400000`
* `paging_map_page()` signature changed: first argument is now `u32* pd`

### Fixed

* User programs previously ran in the kernel's flat address space with no isolation

---

## Paging, ramdisk, LBA boot

### Added

* x86 paging — identity-maps first 8 MB
* Ramdisk — flat ELF archive loaded from disk, no kernel rebuild to add programs
* LBA extended disk reads in loader2 (INT 0x13 AH=0x42)
* BSS zeroing in `kernel_entry.asm`
* `mkramdisk` build tool (C)

### Fixed

* Triple fault on boot — BSS not zeroed before `paging_init()`
* Disk read error — CHS limit, real-mode 1MB limit, sector alignment
* "ramdisk: bad magic" — all three root causes resolved

---

## Syscalls, GDT stabilization, project reorganization

### Added

* Kernel-owned GDT
* Syscall interface (`int 0x80`): `SYS_WRITE`, `SYS_EXIT`, `SYS_GET_TICKS`, `SYS_PUTC`
* Userspace syscall wrapper (`user_syscall.h`)
* ELF execution via syscalls
* Structured project layout

### Fixed

* Triple fault after `sti` — kernel GDT not installed
* Syscall breakage — `syscall_regs_t` mismatch with ISR stack layout

---

## ELF loader and shell stabilization

### Added

* ELF loader, `runelf` command
* `runimg` execution layer
* Line editor, command parser, command dispatcher

---

## [Initial] – Core system bring-up

### Added

* Bootloader (real → protected mode)
* Kernel entry and initialization
* IDT, PIC remap, timer (PIT), keyboard driver
* VGA text output, terminal abstraction, basic shell

---

## Future Milestones

* `SYS_READ` + keyboard input buffer for user programs
* Process abstraction (`process_t` struct, process table)
* Preemptive scheduler (timer IRQ triggers context switch)
* Filesystem-backed ELF loading (FAT12 or custom FS via ATA PIO)
