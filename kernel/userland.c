#include <userland.h>
#include <gdt.h>
#include <idt.h>
#include <tss.h>
#include <paging.h>
#include <event.h>
#include <object.h>
#include <capability.h>
#include <printk.h>
#include <serial.h>
#include <types.h>

/* TSS 结构在 tss.c 定义；这里引用内核栈顶作为 Ring0 中断栈 */
extern uint32_t _stack_top;

/* 汇编桥（arch/user.S） */
extern void tss_load(uint16_t sel);
extern void jump_to_user(uint32_t code, uint32_t stack);
extern void isr128(void);
extern void event_run(void);

/* 用户程序放 .user 段（链接脚本 4KB 对齐独占页） */
__attribute__((section(".user")))
static void user_program(void);

#define USER_STACK_TOP  0x90000u   /* 低 2MB identity map 内，设 USER 位 */

static uint32_t user_pid = 1;

/* ---- 初始化：TSS + int0x80 门(DPL=3) + 用户页权限 ---- */
void userland_init(void)
{
    /* 1. TSS：Ring3->Ring0 中断时 CPU 取 SS0:ESP0 切换内核栈 */
    tss_init((uint32_t)(uintptr_t)&_stack_top);

    /* 2. int 0x80 门，type_attr=0xEE = P(1) DPL(11=3) 0 中断门(1110)
     *    DPL=3 才能被 Ring3 的 int 指令调用（0x8E 是 DPL=0，用户态会 #GP） */
    idt_set_gate(0x80, (uint32_t)(uintptr_t)isr128, GDT_KERNEL_CODE, 0xEE);
    printk("[OK] int 0x80 gate installed (DPL=3)\n");

    /* 3. 用户代码页 + 用户栈页设 USER 位，否则 Ring3 取指/访问栈触发 #PF */
    paging_mark_user_page((uint32_t)(uintptr_t)user_program);
    paging_mark_user_page(USER_STACK_TOP - 0x1000u);
    printk("[OK] User pages marked (code+stack)\n");
}

/* ---- 能力操作：Ring0，由 syscall_dispatch 调用 ----
 * 每个操作先 post(EVT_CAP) 进入事件流，再执行，结果写回 eax。
 * 关键：nerve 的用户 NOT open 路径直接访问对象——必须先拿到能力句柄，
 *       每次 INVOKE 都经 cap_check 校验，权限不足/伪造/撤销一律拒绝。 */
static uint32_t do_cap_invoke(uint32_t handle, uint32_t op, uint32_t arg)
{
    uint32_t obj_id = cap_object_id(handle);   /* 无效 handle -> 0 */
    uint32_t need = 0;
    object_t *obj;

    if (op == COP_READ) need = CAP_READ;
    else if (op == COP_INC) need = CAP_WRITE;
    else if (op == COP_WRITE) need = CAP_WRITE;
    else return (uint32_t)-1;                  /* 未知操作 */

    if (!cap_check(handle, need)) return (uint32_t)-1;
    obj = object_by_id(obj_id);
    if (!obj) return (uint32_t)-1;

    if (op == COP_READ && obj->type == OBJ_COUNTER) return obj->value;
    if (op == COP_INC && obj->type == OBJ_COUNTER) return ++obj->value;
    if (op == COP_WRITE && obj->type == OBJ_SERIAL) {
        const char *s = (const char *)(uintptr_t)arg;
        uint32_t len = 0;
        /* 边界校验：字符串必须落在用户栈页，防读内核内存 */
        if (arg < USER_STACK_TOP - 0x1000u || arg >= USER_STACK_TOP) {
            return (uint32_t)-1;
        }
        while (s[len] && len < 256u) len++;
        serial_write(s);
        return len;
    }
    return (uint32_t)-1;
}

/* ---- 系统调用：运行在 Ring0，由 isr128 调用 ---- */
void syscall_dispatch(registers_t *regs)
{
    uint32_t call = regs->eax;

    /* 每一次系统调用都作为事件进入统一事件流 */
    event_post_ex(EVT_SYSCALL, call, regs->ebx, regs->ecx);

    switch (call) {
    case NCALL_PUTS: {
        const char *s = (const char *)(uintptr_t)regs->ebx;
        uint32_t len = 0;
        if (regs->ebx < USER_STACK_TOP - 0x1000u ||
            regs->ebx >= USER_STACK_TOP) {
            printk("[SYSCALL] PUTS %x rejected (not user stack)\n", regs->ebx);
            regs->eax = (uint32_t)-1;
            break;
        }
        while (s[len] && len < 256u) len++;
        serial_write(s);
        regs->eax = len;
        break;
    }
    case NCALL_GETPID:
        regs->eax = user_pid;
        break;

    case NCALL_PING: {
        event_post_ex(EVT_USER_PING, regs->ebx, NCALL_PING, 0);
        regs->eax = 0;
        break;
    }

    /* ---- v0.5.0：能力系统调用 ----
     * v0.6.0：能力事件额外携带 arg3（权限位 / 子操作），
     * PATH_OPEN 事件里的 arg1 改为【解析出的对象ID】而非路径指针——
     * 影子状态要靠它重建"能力指向哪个对象"。 */
    case NCALL_CAP_MINT: {
        uint32_t h = cap_mint(regs->ebx, regs->ecx);
        event_post_ex4(EVT_CAP, NCALL_CAP_MINT, regs->ebx, h, regs->ecx);
        regs->eax = h;
        break;
    }
    case NCALL_CAP_DERIVE: {
        uint32_t h = cap_derive(regs->ebx, regs->ecx);
        event_post_ex4(EVT_CAP, NCALL_CAP_DERIVE, regs->ebx, h, regs->ecx);
        regs->eax = h;
        break;
    }
    case NCALL_CAP_REVOKE: {
        uint32_t r = cap_revoke(regs->ebx);
        event_post_ex4(EVT_CAP, NCALL_CAP_REVOKE, regs->ebx, r, 0);
        regs->eax = r;
        break;
    }
    case NCALL_CAP_INVOKE: {
        uint32_t r = do_cap_invoke(regs->ebx, regs->ecx, regs->edx);
        event_post_ex4(EVT_CAP, NCALL_CAP_INVOKE, regs->ebx, r, regs->ecx);
        regs->eax = r;
        break;
    }
    case NCALL_PATH_OPEN: {
        /* 兼容皮：路径 -> 对象ID -> 能力句柄。核心仍是句柄，不是路径。 */
        uint32_t h = 0;
        uint32_t id = 0;
        const char *path = (const char *)(uintptr_t)regs->ebx;
        if (regs->ebx >= USER_STACK_TOP - 0x1000u && regs->ebx < USER_STACK_TOP) {
            id = object_path_resolve(path);
            if (id) h = cap_mint(id, regs->ecx);
        }
        event_post_ex4(EVT_CAP, NCALL_PATH_OPEN, id, h, regs->ecx);
        regs->eax = h;
        break;
    }

    case NCALL_EXIT:
        printk("[event] user exit(code=%d) -> back to kernel event loop\n",
               regs->ebx);
        event_run();
        break;                 /* 不可达 */

    default:
        regs->eax = (uint32_t)-1;
        break;
    }
}

/* ---- 用户态程序（Ring3）----
 * 只用普通用户指令 + int 0x80；不引用任何内核全局符号/函数。
 * 字符串放用户栈（局部数组），长度 <= 31 字节以便 -O2 用 mov 立即数展开，
 * 不生成对 memcpy 的外部调用（Ring3 无 libc）。
 *
 * v0.5.0 演示完整能力生命周期：
 *   1. PATH_OPEN 兼容皮打开 counter（拿到句柄）
 *   2. INVOKE INC 两次 + READ（证明句柄可用）
 *   3. DERIVE 派生只读能力（rights 缩小）-> 用它 INC 应被拒
 *   4. 伪造 handle -> 被拒
 *   5. REVOKE 原句柄 -> 再用被拒
 *   6. 直接 CAP_MINT(OID_SERIAL) 绕过路径，输出成功（路径不是必需的）
 */
__attribute__((section(".user")))
static void user_program(void)
{
    char msg[] = "U:Ring3 hello via event\n";
    char pong[] = "U:posted PING event\n";
    char path[] = "/dev/counter";
    int pid;

    uint32_t h, ro, r;
    uint32_t all = CAP_ALL;        /* 7 */
    uint32_t only_read = CAP_READ; /* 1 */

    /* 1. 基础：事件化输出 + PING + PID（保留 v0.3 链路） */
    __asm__ volatile ("int $0x80" :: "a"(NCALL_PUTS), "b"(msg) : "memory");
    __asm__ volatile ("int $0x80" :: "a"(NCALL_PING), "b"(0xC0FFEEu) : "memory");
    __asm__ volatile ("int $0x80" :: "a"(NCALL_PUTS), "b"(pong) : "memory");
    __asm__ volatile ("int $0x80" : "=a"(pid) : "a"(NCALL_GETPID) : "memory");

    /* 2. 通过兼容皮路径拿到 counter 的完全能力句柄 */
    __asm__ volatile ("int $0x80" : "=a"(h) :
                      "a"(NCALL_PATH_OPEN), "b"(path), "c"(all) : "memory");
    __asm__ volatile ("int $0x80" : "=a"(r) :
                      "a"(NCALL_CAP_INVOKE), "b"(h), "c"(COP_INC) : "memory");
    __asm__ volatile ("int $0x80" : "=a"(r) :
                      "a"(NCALL_CAP_INVOKE), "b"(h), "c"(COP_INC) : "memory");

    /* 3. 派生只读能力，尝试 INC —— 应被 cap_check 拒绝 */
    __asm__ volatile ("int $0x80" : "=a"(ro) :
                      "a"(NCALL_CAP_DERIVE), "b"(h), "c"(only_read) : "memory");
    __asm__ volatile ("int $0x80" : "=a"(r) :
                      "a"(NCALL_CAP_INVOKE), "b"(ro), "c"(COP_INC) : "memory");

    /* 4. 伪造 handle（0xdead0001）尝试 INC —— 应被拒绝 */
    __asm__ volatile ("int $0x80" : "=a"(r) :
                      "a"(NCALL_CAP_INVOKE), "b"(0xdead0001u), "c"(COP_INC) : "memory");

    /* 5. 撤销原句柄，再 READ —— 应被拒绝 */
    __asm__ volatile ("int $0x80" :: "a"(NCALL_CAP_REVOKE), "b"(h) : "memory");
    __asm__ volatile ("int $0x80" : "=a"(r) :
                      "a"(NCALL_CAP_INVOKE), "b"(h), "c"(COP_READ) : "memory");

    /* 6. 绕过路径：直接按对象 ID mint 串口能力并输出（证明路径非必需） */
    {
        uint32_t sh;
        char direct[] = "U:cap via OID (no path)\n";
        __asm__ volatile ("int $0x80" : "=a"(sh) :
                          "a"(NCALL_CAP_MINT), "b"(1u), "c"(CAP_WRITE) : "memory");
        __asm__ volatile ("int $0x80" ::
                          "a"(NCALL_CAP_INVOKE), "b"(sh), "c"(COP_WRITE),
                          "d"(direct) : "memory");
    }

    /* 退出：回到内核事件循环 */
    __asm__ volatile ("int $0x80" :: "a"(NCALL_EXIT), "b"(pid) : "memory");

    for (;;) { }   /* 不可达 */
}

/* 启动用户态：构造 Ring3 帧并 iret。由 kmain 在事件循环外调用一次。 */
void userland_start(void)
{
    printk("[OK] Entering Ring 3 user mode...\n");
    jump_to_user((uint32_t)(uintptr_t)user_program, USER_STACK_TOP);
}
