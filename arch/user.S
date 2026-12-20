/* nerve - 用户态切换与系统调用存根
 * 依据 OSDev Wiki: Task State Segment / GDT Tutorial / IDT（2026-12-20 查证），
 * 结构对齐 aster-kernel 中已在 QEMU 验证过的实现。
 */

.extern syscall_dispatch

.section .text

/* tss_load(selector) —— ltr 加载任务状态段 */
.global tss_load
.type tss_load, @function
tss_load:
    mov 4(%esp), %ax
    ltr %ax
    ret
.size tss_load, . - tss_load

/* jump_to_user(code_addr, stack_addr)
 * 用 iret 从 Ring0 切换到 Ring3：
 * CPU 在 iret 时按 [SS][ESP][EFLAGS][CS][EIP] 顺序弹出（从高地址往低）。
 * 代码中 push 的逆序即为弹出序，故从高到低压：SS, ESP, EFLAGS, CS, EIP。 */
.global jump_to_user
.type jump_to_user, @function
jump_to_user:
    mov 4(%esp), %eax       /* code_addr */
    mov 8(%esp), %edx       /* stack_addr */

    pushl $0x23             /* SS  = 用户数据段 selector (RPL=3) */
    pushl %edx              /* ESP = 用户栈 */
    pushfl                  /* EFLAGS */
    popl %edx
    orl  $0x200, %edx       /* IF=1：用户态允许中断 */
    pushl %edx
    pushl $0x1B             /* CS  = 用户代码段 selector (RPL=3) */
    pushl %eax              /* EIP = 用户代码入口 */
    iret
.size jump_to_user, . - jump_to_user

/* int 0x80 系统调用存根
 * 与 isr_common_stub 同构：CPU 从 Ring3 经中断门(DPL=3)进 Ring0 时，
 * 自动用 TSS.ESP0 切换内核栈，并压入 SS/ESP/EFLAGS/CS/EIP；
 * 本存根再压寄存器，使栈布局与 registers_t 严格一致，供 syscall_dispatch 读取。 */
.global isr128
.type isr128, @function
isr128:
    pushl $0                /* err_code 占位 */
    pushl $128              /* int_no */
    pusha
    mov %ds, %ax
    push %eax
    mov $0x10, %ax          /* 内核数据段 */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs

    push %esp
    call syscall_dispatch
    add $4, %esp

    pop %eax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    popa
    add $8, %esp            /* 丢弃 int_no/err_code */
    iret
.size isr128, . - isr128
