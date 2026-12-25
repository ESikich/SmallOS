bits 32
section .text

global sched_switch
global sched_park_kernel_task

extern tss_set_kernel_stack
extern sched_yield_now

; A kernel task can voluntarily give up the CPU without an interrupt frame.
; Like the IRQ stubs, save the address of the return PC that sched_switch
; will pop. Both a direct return (no other runnable task) and a later
; resumption unwind the same stack. Interrupts stay disabled throughout.
sched_park_kernel_task:
    pushad
    lea eax, [esp-8]        ; argument and call return address
    push eax
    call sched_yield_now
    add esp, 4
    popad
    ret

sched_switch:
    ; Load all arguments before touching ESP.
    mov  eax, [esp+4]      ; save_esp
    mov  ebx, [esp+8]      ; next_esp
    mov  ecx, [esp+12]     ; next_cr3
    mov  edx, [esp+16]     ; next_esp0

    ; Save current ESP
    mov  [eax], esp

    ; Update TSS.ESP0 via C helper (keeps TSS encapsulated)
    push edx
    call tss_set_kernel_stack
    add  esp, 4

    ; Switch page directory
    mov  cr3, ecx

    ; Switch to next kernel stack
    mov  esp, ebx
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
