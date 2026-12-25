#ifndef PROCESS_H
#define PROCESS_H

#include "paging.h"
#include "uapi_syscall.h"

/* ------------------------------------------------------------------ */
/* Process state                                                      */
/* ------------------------------------------------------------------ */

typedef enum {
    PROCESS_STATE_UNUSED  = 0,
    PROCESS_STATE_RUNNING = 1,
    PROCESS_STATE_EXITED  = 2,
    PROCESS_STATE_ZOMBIE  = 3,
    PROCESS_STATE_WAITING = 4,  /* blocked in SYS_READ, skipped by scheduler */
    PROCESS_STATE_SLEEPING = 5,  /* blocked in SYS_SLEEP, woken by timer */
    PROCESS_STATE_STOPPED = 6    /* job-control stop, resumed by SIGCONT */
} process_state_t;

/* ------------------------------------------------------------------ */
/* Per-process descriptor handle table                                */
/* ------------------------------------------------------------------ */

/*
 * File descriptors 0, 1, 2 are reserved for stdin/stdout/stderr.
 * User-opened files start at fd 3. The fd table is PMM-backed process state:
 * it starts small and grows up to the per-process limit.
 */
#define PROCESS_FD_INITIAL_CAPACITY 16
#define PROCESS_FD_LIMIT_DEFAULT    128
#define PROCESS_FD_LIMIT_HARD       256
#define PROCESS_FD_MAX              PROCESS_FD_LIMIT_DEFAULT
#define PROCESS_FD_FIRST            3        /* first allocatable fd */
#define PROCESS_FD_NAME_MAX         128      /* max path length stored in fd entry */
#define PROCESS_FD_CACHE_PAGES      1024     /* 4 MB small-file read cache / 4 KB pages */

#define PROCESS_VM_PROT_READ  1u
#define PROCESS_VM_PROT_WRITE 2u
#define PROCESS_VM_PROT_EXEC  4u

#define PROCESS_VM_AREA_INITIAL 32u
#define PROCESS_VM_AREA_MAX     512u

typedef enum {
    PROCESS_VM_KIND_ANON = 1,
    PROCESS_VM_KIND_HEAP = 2,
    PROCESS_VM_KIND_STACK = 3,
    PROCESS_VM_KIND_FILE_PRIVATE = 4,
    PROCESS_VM_KIND_ELF = 5
} process_vm_kind_t;

typedef struct process_vm_area {
    u32 start;
    u32 end;
    u32 prot;
    u32 max_prot;
    u32 kind;
    u32 flags;
    u32 file_start;
    u32 file_end;
    u32 file_offset;
    u32 file_size;
    char path[PROCESS_FD_NAME_MAX];
} process_vm_area_t;

typedef struct fd_entry fd_entry_t;
typedef struct socket socket_t;

typedef enum {
    PROCESS_HANDLE_KIND_NONE  = 0,
    PROCESS_HANDLE_KIND_FILE  = 1,
    PROCESS_HANDLE_KIND_SOCKET = 2,
    PROCESS_HANDLE_KIND_CONSOLE = 3,
    PROCESS_HANDLE_KIND_EPOLL = 4,
    PROCESS_HANDLE_KIND_TIMERFD = 5,
    PROCESS_HANDLE_KIND_SIGNALFD = 6,
    PROCESS_HANDLE_KIND_PIPE = 7,
    PROCESS_HANDLE_KIND_PTY_MASTER = 8,
    PROCESS_HANDLE_KIND_PTY_SLAVE = 9,
    PROCESS_HANDLE_KIND_VIRTUAL = 10
} process_handle_kind_t;

typedef enum {
    PROCESS_VIRTUAL_REGULAR = 1,
    PROCESS_VIRTUAL_NULL = 2,
    PROCESS_VIRTUAL_ZERO = 3,
    PROCESS_VIRTUAL_TTY = 4,
    PROCESS_VIRTUAL_URANDOM = 5,
    PROCESS_VIRTUAL_CARTRIDGE = 6
} process_virtual_type_t;

typedef enum {
    PROCESS_SOCKET_STATE_NONE      = 0,
    PROCESS_SOCKET_STATE_OPEN      = 1,
    PROCESS_SOCKET_STATE_BOUND     = 2,
    PROCESS_SOCKET_STATE_LISTENER  = 3,
    PROCESS_SOCKET_STATE_CONNECTING = 4,
    PROCESS_SOCKET_STATE_CONNECTED = 5
} process_socket_state_t;

typedef struct process_sigaction {
    u32 handler;
    u32 sigaction;
    u32 restorer;
    u32 mask;
    u32 flags;
} process_sigaction_t;

typedef struct process_handle_ops {
    int  (*read)(fd_entry_t* ent, char* buf, unsigned int len);
    int  (*write)(fd_entry_t* ent, const char* buf, unsigned int len);
    int  (*seek)(fd_entry_t* ent, int offset, int whence);
    short (*poll)(fd_entry_t* ent, short events);
    int  (*flush)(fd_entry_t* ent);
    void (*close)(fd_entry_t* ent);
} process_handle_ops_t;

struct fd_entry {
    int  valid;                            /* 1 if this slot is open */
    int  kind;                             /* PROCESS_HANDLE_KIND_* */
    const process_handle_ops_t* ops;       /* resource-specific lifetime hooks */
    int  readable;                         /* 1 if reads are permitted */
    int  writable;                         /* 1 if writes should buffer */
    int  dirty;                            /* 1 if buffered file writes need flush */
    int  is_dir;                           /* 1 for directory descriptors */
    u32  flags;                            /* SYS_FD_FLAG_* descriptor status flags */
    u32  fd_flags;                         /* per-descriptor flags, e.g. FD_CLOEXEC */
    u32  socket_state;                     /* PROCESS_SOCKET_STATE_* */
    u32  socket_port;                      /* listener or peer port */
    u32  socket_conn;                      /* global accepted TCP stream id */
    socket_t* socket;                      /* kernel socket object for socket fds */
    u32  aux_frame;                        /* kind-specific PMM frame */
    u32  timer_deadline;                   /* timerfd next expiry tick, 0 if disarmed */
    u32  timer_interval;                   /* timerfd periodic interval in ticks */
    char name[PROCESS_FD_NAME_MAX];        /* normalized path for file handles */
    u32  size;                             /* file size in bytes */
    u32  offset;                           /* current read position */
    u32  cache_page_count;                 /* number of cached 4 KB pages */
    u32  cache_pages_frame;                /* PMM frame holding cached page frame numbers */
};

/* ------------------------------------------------------------------ */
/* process_t                                                          */
/* ------------------------------------------------------------------ */

#define PROCESS_NAME_MAX  32
#define PROCESS_MAX_ARGS  64
#define PROCESS_ARG_BYTES 1536
#define PROCESS_MAX_ENVS  32
#define PROCESS_ENV_BYTES 1024
#define PROCESS_AUXV_MAX  16
#define PROCESS_CWD_MAX   PROCESS_FD_NAME_MAX
#define PROCESS_KERNEL_STACK_FRAMES 8u
#define PROCESS_KERNEL_STACK_BYTES  (PROCESS_KERNEL_STACK_FRAMES * PAGE_SIZE)

typedef struct process {
    u32*            pd;                 /* PMM physical page-directory frame */
    u32             kernel_stack_frame; /* first PMM physical kernel-stack frame */
    u32             kernel_stack_frames;
    u32             pid;                /* kernel process id, unique until wrap */
    u32             parent_pid;         /* process that spawned this task, if any */
    u32             pgid;               /* lightweight process group id */
    u32             sid;                /* session id */
    u32             session_leader;     /* nonzero when pid == sid */
    u32             uid;
    u32             gid;
    u32             euid;
    u32             egid;
    u32             supp_gid;
    u32             supp_gid_count;
    u32             umask;
    unsigned int    sched_esp;
    unsigned int    cpu_ticks;
    unsigned int    child_cpu_ticks;
    unsigned int    child_wait_count;
    volatile process_state_t state;
    int             exit_status;
    int             stop_reported;
    volatile int    reaper_claimed;  /* 1 once a waiter owns zombie cleanup */
    unsigned int    sleep_until;
    void          (*kernel_entry)(void);
    unsigned int    user_entry;
    unsigned int    user_stack_esp;
    int             user_argc;
    char*           user_argv[PROCESS_MAX_ARGS + 1];
    char*           user_arg_data;
    u32             user_arg_frame;
    u32             user_arg_frames;
    int             user_envc;
    char*           user_envp[PROCESS_MAX_ENVS + 1];
    char*           user_env_data;
    u32             user_env_frame;
    u32             user_env_frames;
    int             user_auxc;
    unsigned int    user_auxv[PROCESS_AUXV_MAX * 2 + 2];
    unsigned int    heap_base;
    unsigned int    heap_brk;
    unsigned int    mmap_base;
    unsigned int    mmap_next;
    unsigned int    signal_mask;
    process_sigaction_t signal_actions[32];
    char            cwd[PROCESS_CWD_MAX];  /* canonical path without leading slash */
    char            name[PROCESS_NAME_MAX];
    fd_entry_t*     fds;                /* PMM-backed per-process open handles */
    unsigned int    fd_capacity;        /* allocated slots in fds */
    unsigned int    fd_limit;           /* maximum allowed slots for this proc */
    u32             fd_table_frame;     /* first PMM frame backing fds */
    u32             fd_table_frames;    /* contiguous frame count backing fds */
    process_vm_area_t* vm_areas;        /* PMM-backed VM-area metadata */
    u32             vm_area_frame;
    u32             vm_area_frames;
    unsigned int    vm_area_count;
    unsigned int    vm_area_capacity;
} process_t;

typedef struct process_accounting {
    unsigned int process_count;
    unsigned int process_capacity;
    unsigned int process_pages;
    unsigned int kernel_stack_pages;
    unsigned int fd_table_pages;
    unsigned int vm_area_pages;
    unsigned int private_mapping_pages;
    unsigned int heap_bytes;
} process_accounting_t;

/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

process_t* process_create(const char* name);
process_t* process_create_kernel_task(const char* name, void (*entry)(void));
void       process_destroy(process_t* proc);
void       process_release_exit_resources(process_t* proc);
fd_entry_t* process_fd_get(process_t* proc, int fd);
int        process_fd_open_file(process_t* proc,
                                const char* name,
                                u32 size,
                                int writable);
int        process_fd_open_file_mode(process_t* proc,
                                     const char* name,
                                     u32 size,
                                     int readable,
                                     int writable);
int        process_fd_open_socket(process_t* proc, const char* name);
int        process_fd_open_socket_kind(process_t* proc,
                                       const char* name,
                                       int socket_kind);
int        process_fd_open_special(process_t* proc, int kind, const char* name);
int        process_fd_open_virtual(process_t* proc,
                                   const char* name,
                                   unsigned int type,
                                   const char* data,
                                   unsigned int size,
                                   int readable,
                                   int writable);
int        process_fd_pipe(process_t* proc, int fds[2], unsigned int flags);
int        process_fd_pty(process_t* proc, int fds[2], unsigned int master_flags);
int        process_fd_pty_set_size(fd_entry_t* ent, unsigned int rows, unsigned int cols);
int        process_fd_terminal_size(fd_entry_t* ent, unsigned int* out_rows, unsigned int* out_cols);
int        process_fd_pty_set_foreground(fd_entry_t* ent, u32 pgid);
u32        process_fd_pty_get_foreground(fd_entry_t* ent);
int        process_fd_is_terminal(fd_entry_t* ent);
int        process_fd_terminal_getattr(fd_entry_t* ent, sys_termios_t* out);
int        process_fd_terminal_setattr(fd_entry_t* ent, const sys_termios_t* in);
int        process_fd_terminal_get_pgrp(fd_entry_t* ent, u32 fallback_pgid, u32* out_pgid);
int        process_fd_terminal_set_pgrp(fd_entry_t* ent, u32 pgid);
int        process_fd_dup(process_t* proc, int oldfd, int minfd, unsigned int fd_flags);
int        process_fd_dup2(process_t* proc, int oldfd, int newfd, unsigned int fd_flags, int reject_same);
int        process_fd_dup_from(process_t* dst, int newfd, process_t* src, int oldfd, unsigned int fd_flags);
void       process_fd_close(fd_entry_t* ent);
int        process_fd_read(fd_entry_t* ent, char* buf, unsigned int len);
int        process_fd_read_raw(fd_entry_t* ent, char* buf, unsigned int len);
int        process_fd_write(fd_entry_t* ent, const char* buf, unsigned int len);
short      process_fd_poll(fd_entry_t* ent, short events);
int        process_fd_wait(fd_entry_t* ent, process_t* proc, short events);
int        process_fd_flush(fd_entry_t* ent);
int process_sync_files(void);
int        process_fd_seek(fd_entry_t* ent, int offset, int whence);
int        process_fd_set_flags(fd_entry_t* ent, unsigned int flags);
unsigned int process_fd_get_flags(fd_entry_t* ent);
int        process_fd_set_fd_flags(fd_entry_t* ent, unsigned int flags);
unsigned int process_fd_get_fd_flags(fd_entry_t* ent);
void       process_close_cloexec_fds(process_t* proc);
int        process_copy_fd_table(process_t* dst, process_t* src);
process_t* process_fork_from_syscall(unsigned int regs_esp, unsigned int frame_top);
int        process_fd_set_signalfd_mask(fd_entry_t* ent, unsigned int mask);
void       process_wake_timerfds(process_t* proc, unsigned int now);
void       process_claim_for_wait(process_t* proc);
process_t* process_find_by_pid(u32 pid);
process_t* process_find_by_pgid(u32 pgid);
void       process_accounting_snapshot(process_accounting_t* out);
void       process_wake_parent_waiter(process_t* child);
int        process_wait_pid(process_t* parent,
                            int pid,
                            int options,
                            int* out_pid,
                            int* out_status);
int        process_kill_pid(int pid, int status, unsigned int esp);
int        process_reap_unclaimed_zombies(void);
int        process_set_args(process_t* proc, int argc, char** argv);
int        process_set_env(process_t* proc, int envc, char** envp);
int        process_set_auxv(process_t* proc, int auxc, const unsigned int* auxv_pairs);
int        process_set_default_env(process_t* proc);

int        process_vm_init(process_t* proc);
void       process_vm_free(process_t* proc);
void       process_vm_clear(process_t* proc);
int        process_vm_clone(process_t* dst, process_t* src);
int        process_vm_add(process_t* proc,
                          u32 start,
                          u32 end,
                          u32 prot,
                          u32 max_prot,
                          u32 kind,
                          u32 flags,
                          const char* path,
                          u32 file_start,
                          u32 file_end,
                          u32 file_offset,
                          u32 file_size);
int        process_vm_range_free(process_t* proc, u32 start, u32 end);
int        process_vm_remove_range(process_t* proc, u32 start, u32 end);
int        process_vm_protect(process_t* proc, u32 start, u32 end, u32 prot);
int        process_vm_remove_range_errno(process_t* proc, u32 start, u32 end);
int        process_vm_protect_errno(process_t* proc, u32 start, u32 end, u32 prot);
int        process_vm_handle_fault(process_t* proc, u32 fault_addr, u32 err);
int        process_vm_fault_in_page(process_t* proc, u32 addr, int write);
int        process_vm_page_may_write(void* ctx, u32 virt);

process_t* process_get_current(void);

/*
 * Foreground terminal/input owner.
 *
 * Keyboard bytes are routed to one foreground reader, but terminal-generated
 * signals such as Ctrl+C target the reader's process group.  Children spawned
 * by a foreground user process inherit that group, so terminal interrupts can
 * cover the small async process trees SmallOS supports today.
 */
void       process_init_user_group(process_t* proc);
void       process_set_foreground(process_t* proc);
void       process_set_foreground_preserve_input(process_t* proc);
void       process_set_display_input_owner(process_t* proc, int enabled);
process_t* process_get_foreground(void);
u32        process_get_foreground_group(void);
int        process_getsid(process_t* caller, int pid);
int        process_setsid(process_t* proc);
int        process_getpgid(process_t* caller, int pid);
int        process_setpgid(process_t* caller, int pid, int pgid);
int        process_signal_deliver(process_t* proc, int signum);
int        process_group_signal_deliver(u32 pgid, int signum);
int        process_user_fault_signal(process_t* proc,
                                     unsigned int frame_esp,
                                     unsigned int vector,
                                     unsigned int has_err,
                                     unsigned int err,
                                     unsigned int signal,
                                     unsigned int code,
                                     unsigned int fault_addr);
int        process_group_kill(u32 pgid, int status);
int        process_stop_pid(int pid, int signum, unsigned int esp);
int        process_continue_pid(int pid);
int        process_group_stop(u32 pgid,
                              int signum,
                              process_t* defer_current,
                              int mark_terminal_stop);
int        process_group_continue(u32 pgid);

/*
 * Terminal interrupt delivery.
 *
 * Ctrl+C is interpreted by the foreground input consumer as a request
 * to signal or terminate the current foreground process group with the
 * conventional status 130.  IRQ1 calls
 * process_deliver_pending_terminal_interrupt() after the keyboard consumer
 * returns so a currently running foreground member can be switched away using
 * the IRQ frame ESP.
 */
void       process_deliver_pending_terminal_interrupt(unsigned int esp);

/*
 * Wait for a process to reach ZOMBIE, then destroy it from the current
 * safe stack and return its exit status.
 */
int        process_wait(process_t* proc);
int        process_wait_detachable(process_t* proc, int* detached);
int        process_wait_restore_foreground(process_t* proc, process_t* restore_proc);

/*
 * process_start_reaper()
 *
 * Create and enqueue the kernel reaper task.  The reaper wakes on every
 * timer tick, calls sched_reap_zombies() to free any unclaimed ZOMBIE
 * processes (e.g. background launches or SYS_EXEC children), then halts until
 * the next interrupt.  Call once from kernel_main() before sched_start().
 * Returns 1 on success, 0 if the task could not be created or queued.
 */
int        process_start_reaper(void);

#endif /* PROCESS_H */
