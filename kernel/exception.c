#include <idt.h>
#include <printk.h>
#include <vga.h>
#include <event.h>
#include <paging.h>

/* CPU 异常名称表，依据 Intel SDM 与 OSDev Wiki Exceptions */
static const char *exception_messages[32] = {
    "Division By Zero", "Debug", "Non Maskable Interrupt", "Breakpoint",
    "Into Overflow", "Out Of Bounds", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Segment Overrun", "Invalid TSS",
    "Segment Not Present", "Stack-Segment Fault", "General Protection Fault",
    "Page Fault", "Reserved", "Floating Point Exception", "Alignment Check",
    "Machine Check", "SIMD Floating Point Exception", "Virtualization Exception",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved"
};

/* ============================================================
 * #PF（缺页）与 Unix 式异常处理的根本区别
 *
 * Unix 教学内核：#PF -> IDT 直接 panic 死循环。
 * nerve：#PF -> 同步做最小修复 + post EVT_PAGEFAULT 事件，
 *        事件循环里的 handler 统一观测、统计、打印。
 *
 * 硬件约束（必须如实说明，不能假装纯异步）：
 *   x86 缺页是 fault 类异常，iret 返回后 CPU 会【重新执行】出错的那条指令。
 *   因此映射必须在中断返回前完成，否则会再次 fault -> 无限循环。
 *   所以"建立映射"这一步是同步的（硬件强制），
 *   而"缺页的观测/统计/日志"由事件循环异步处理——异常由此汇入统一事件流。
 * ============================================================ */
static void handle_page_fault(registers_t *regs)
{
    uint32_t cr2;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));

    /* 同步最小修复：分配物理页 + 建映射 + post 事件（在 paging_handle_fault 内）。
     * error code 一并传入，随 EVT_PAGEFAULT.arg1 投递给订阅者。 */
    if (paging_handle_fault(cr2, regs->err_code)) {
        return;   /* iret 后 fault 指令重执行，这次成功 */
    }

    /* 非预期缺页（越界 / 权限错误）：才走 panic */
    printk_set_color(VGA_WHITE, VGA_RED);
    printk("\n[NERVE PANIC] Unexpected Page Fault: CR2=%x ERR=%x EIP=%x\n",
           cr2, regs->err_code, regs->eip);
    printk_set_color(VGA_LIGHT_GRAY, VGA_BLACK);
    __asm__ volatile ("cli");
    for (;;) { __asm__ volatile ("hlt"); }
}

void exception_dispatch(registers_t *regs)
{
    if (regs->int_no == 14) {
        handle_page_fault(regs);
        return;
    }

    printk_set_color(VGA_WHITE, VGA_RED);
    printk("\n[NERVE PANIC] Exception %d (0x%x): %s\n",
           regs->int_no, regs->int_no,
           regs->int_no < 32 ? exception_messages[regs->int_no] : "Unknown");
    printk("  EIP=0x%x  CS=0x%x  EFLAGS=0x%x  ERR=0x%x\n",
           regs->eip, regs->cs, regs->eflags, regs->err_code);
    printk_set_color(VGA_LIGHT_GRAY, VGA_BLACK);

    __asm__ volatile ("cli");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}
