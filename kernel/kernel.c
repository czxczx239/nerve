#include <types.h>
#include <multiboot.h>
#include <printk.h>
#include <vga.h>
#include <serial.h>
#include <gdt.h>
#include <idt.h>
#include <pic.h>
#include <pit.h>
#include <keyboard.h>
#include <event.h>
#include <pmm.h>
#include <paging.h>
#include <object.h>
#include <capability.h>
#include <replay.h>
#include <ata.h>
#include <fat12.h>
#include <userland.h>

extern uint32_t _stack_top;

static void demo_page_fault(void);   /* 前置声明：'t' 键触发 */
static void demo_trace_dump(void);   /* 前置声明：'q' 键触发 */
static void demo_filter_dump(void);  /* 前置声明：'f' 键触发 */
static void demo_cap_dump(void);     /* 前置声明：'k' 键触发 */
static void demo_replay_check(void); /* 前置声明：'r' 键触发 */
static void demo_replay_full(void);  /* 前置声明：'p' 键触发 */

/* ============================================================
 * 事件处理器：全部运行在事件循环上下文中（非中断上下文）。
 * 每个 handler 遵循 run-to-completion：进来就跑完，不重入、不打断。
 *
 * v0.4.0：handler 收到完整 event_t（type/param/arg1/arg2），
 * 同一类型可有多个订阅者，按优先级降序执行，可选 filter 过滤。
 * ============================================================ */

/* 启动事件：打印 banner 和使用说明 */
static void on_boot(const event_t *e)
{
    (void)e;
    printk_set_color(VGA_LIGHT_CYAN, VGA_BLACK);
    printk("\n");
    printk("  _   _  _____ _____ _____ ___  ___ \n");
    printk(" | \\ | |/  ___/  ___/  ___/ _ \\/ _ \\ \n");
    printk(" |  \\| | |\\___ \\___ \\___ \\ | | | | | |\n");
    printk(" | |\\  | |___) |___) |___) | |_| | |_| |\n");
    printk(" |_| \\_|\\____/\\____/\\____/ \\___/ \\___/ \n");
    printk_set_color(VGA_LIGHT_GRAY, VGA_BLACK);

    printk("\nnerve v0.7.0 - an event-driven kernel, not a Unix clone.\n");
    printk("No fork. No signals. No paths (core). Everything is an event.\n\n");
    printk("[event] Ticks -> EVT_TIMER_TICK, keys -> EVT_KEYDOWN.\n");
    printk("[event] Page faults -> EVT_PAGEFAULT, syscalls -> EVT_SYSCALL.\n");
    printk("[cap]   Objects by ID + capability handles (no path in core).\n");
    printk("[cap]   Mint/derive/revoke/invoke all -> EVT_CAP.\n");
    printk("[replay] Event log + shadow state: state = fold(events).\n");
    printk("[replay] 'p' replays the log and rebuilds the state.\n");
    printk("[replay] 's' saves the log to FAT12 (NERVE.LOG).\n");
    printk("[test] 't'=page fault, 'q'=trace, 'f'=stats, 'k'=cap, 'r'=check, 'p'=replay, 's'=save.\n\n");
}

/* 定时器事件：每秒（100 tick @ 100Hz）打印一次 uptime。 */
static void on_timer_tick(const event_t *e)
{
    uint32_t ticks = e->param;
    if (ticks % 100u == 0u) {
        printk("[event] EVT_TIMER_TICK  uptime=%d s  (posted=%d dropped=%d)\n",
               ticks / 100u, event_posted_count(), event_dropped_count());
    }
}

/* ---- v0.4.0 订阅增强演示：同一 EVT_KEYDOWN，多个订阅者 ---- */

/* 过滤器：只放行数字键扫描码（scancode 集 1 的 2..11 = 1..9,0）。
 * 返回 0 时该订阅者被跳过（记 filtered++），事件本身仍继续分发。 */
static int filter_digit_key(const event_t *e)
{
    uint8_t sc = (uint8_t)e->param;
    return (sc >= 2u && sc <= 11u) ? 1 : 0;
}

/* 高优先级(20)订阅者：只处理数字键，演示"过滤 + 优先级"。
 * 它会在普通 handler(priority=0) 之前执行。 */
static void on_keydown_digit_high(const event_t *e)
{
    char c = keyboard_scancode_to_ascii((uint8_t)e->param);
    printk("[sub prio=20] digit '%c' accepted by filter, raw_sc=%x\n", c, e->arg1);
}

/* 普通订阅者(priority=0)：基础按键打印 + 热键处理。 */
static void on_keydown(const event_t *e)
{
    char c = keyboard_scancode_to_ascii((uint8_t)e->param);
    if (c) {
        printk("[event] EVT_KEYDOWN  sc=%d char='%c'\n", e->param, c);
    }
    if (c == 't') {
        demo_page_fault();   /* 't' = 触发一次缺页演示 */
    }
    if (c == 'q') {
        demo_trace_dump();   /* 'q' = dump 最近事件历史 */
    }
    if (c == 'f') {
        demo_filter_dump();  /* 'f' = dump 订阅/过滤统计 */
    }
    if (c == 'k') {
        demo_cap_dump();     /* 'k' = dump 能力系统状态（k for capability） */
    }
    if (c == 'r') {
        demo_replay_check(); /* 'r' = 对账：影子状态 vs 真实状态 */
    }
    if (c == 'p') {
        demo_replay_full();  /* 'p' = play：清空能力系统，按事件日志重建 */
    }
    if (c == 's') {
        replay_save_to_disk();  /* 's' = save：把事件日志写进 FAT12 */
    }
}

static void on_keyup(const event_t *e)
{
    (void)e;   /* 松开事件订阅了但不显示，证明 keyup 也走事件通道 */
}

/* 缺页事件：由 #PF 中断 post，事件循环里统一观测/统计/打印。
 * v0.4.0：arg1 = error code（bit0=P, bit1=W/R, bit2=U/S）。 */
static void on_pagefault(const event_t *e)
{
    printk("[event] EVT_PAGEFAULT addr=%x err=%x  demand-mapped=%d  free=%d pages\n",
           e->param, e->arg1, paging_demand_faults(), pmm_free_pages());
}

/* 系统调用事件：v0.4.0 一次带 call + arg1(ebx) + arg2(ecx)。 */
static void on_syscall(const event_t *e)
{
    static const char *call_names[] = {
        "?", "PUTS", "GETPID", "PING", "EXIT",
        "CAP_MINT", "CAP_DERIVE", "CAP_REVOKE", "CAP_INVOKE", "PATH_OPEN"
    };
    printk("[event] EVT_SYSCALL call=%d (%s) arg1=%x arg2=%x\n",
           e->param, e->param <= NCALL_PATH_OPEN ? call_names[e->param] : "?",
           e->arg1, e->arg2);
}

/* 能力操作事件：v0.5.0 把权限操作也汇入统一事件流。
 * 每次 mint/derive/revoke/invoke 都留下事件，可被 trace 追溯、被 EVT_ALL 审计。
 * 下标按【调用号】对齐（NCALL_CAP_MINT=5 .. NCALL_PATH_OPEN=9），
 * 不用 0 基紧凑数组——否则 param=5..9 会越界读到 (null)。 */
static void on_cap(const event_t *e)
{
    static const char *cap_ops[] = {
        "?", "?", "?", "?", "?",        /* 0..4 非能力调用 */
        "MINT", "DERIVE", "REVOKE", "INVOKE", "PATH_OPEN"  /* 5..9 */
    };
    printk("[cap] %s arg1=%x result=%x detail=%x\n",
           e->param <= NCALL_PATH_OPEN ? cap_ops[e->param] : "?",
           e->arg1, e->arg2, e->arg3);
}

/* 用户主动投递的事件：param=载荷, arg1=来源调用号。 */
static void on_user_ping(const event_t *e)
{
    printk("[event] EVT_USER_PING payload=%x via call=%d <- from Ring3\n",
           e->param, e->arg1);
}

/* 通配符订阅者(EVT_ALL)：审计所有事件，验证"事件流本身就是可观测面"。
 * 每类事件都记一次计数，按 'f' dump。 */
static volatile uint32_t audit_total = 0;
static volatile uint32_t audit_by_type[EVT_COUNT];
static void on_all_events(const event_t *e)
{
    audit_total++;
    if (e->type < EVT_COUNT) audit_by_type[e->type]++;
}

/* v0.6.0 影子状态订阅者：另一个 EVT_ALL 通配订阅者（priority=5，先于审计）。
 * 它把每个事件喂给重放模块——记日志 + fold 影子状态 + 定期对账。
 * 证明 nerve 的可重放路线不是空话：事件流本身就是系统的输入日志。 */
static void on_replay_event(const event_t *e)
{
    replay_apply(e);
}

/* 演示：读一个未映射地址（2MB 区，初始未映射），故意触发缺页。 */
static void demo_page_fault(void)
{
    volatile uint32_t *probe = (volatile uint32_t *)0x00200000u;
    printk("[test] reading unmapped 0x00200000 ...\n");
    uint32_t v = *probe;                 /* 触发 #PF -> 同步映射 -> 重执行成功 */
    printk("[test] read OK value=%x (no panic)\n", v);
}

/* 演示：dump 最近事件历史——展示"事件流可追溯"这一可观测性能力 */
static void demo_trace_dump(void)
{
    event_trace_t snap[EVENT_TRACE_SIZE];
    uint32_t n = event_trace_snapshot(snap, EVENT_TRACE_SIZE);
    printk("[trace] last %d events (total=%d):\n", n, event_trace_total());
    for (uint32_t i = 0; i < n; i++) {
        printk("  #%d %s param=%x\n",
               snap[i].seq, event_name(snap[i].type), snap[i].param);
    }
}

/* 演示：dump v0.4.0 订阅增强的统计——多订阅者/过滤/通配符都被观测到 */
static void demo_filter_dump(void)
{
    printk("[filter] posted=%d delivered=%d filtered=%d dropped=%d\n",
           event_posted_count(), event_delivered_count(),
           event_filtered_count(), event_dropped_count());
    printk("[filter] EVT_ALL audit: total=%d BOOT=%d TICK=%d KEYDN=%d KEYUP=%d PF=%d SC=%d PING=%d CAP=%d\n",
           audit_total, audit_by_type[EVT_BOOT], audit_by_type[EVT_TIMER_TICK],
           audit_by_type[EVT_KEYDOWN], audit_by_type[EVT_KEYUP],
           audit_by_type[EVT_PAGEFAULT], audit_by_type[EVT_SYSCALL],
           audit_by_type[EVT_USER_PING], audit_by_type[EVT_CAP]);
}

/* 演示：dump 能力系统状态——对象按 ID、句柄按能力表，路径只是可选外挂 */
static void demo_cap_dump(void)
{
    object_t *serial = object_by_id(OID_SERIAL);
    object_t *counter = object_by_id(OID_COUNTER);
    printk("[cap] objects: OID_SERIAL(compat=%s) OID_COUNTER(compat=%s)\n",
           serial ? serial->compat_path : "?", counter ? counter->compat_path : "?");
    printk("[cap] counter value=%d  live=%d denied=%d path_resolves=%d\n",
           counter ? counter->value : 0, cap_live_count(),
           cap_denied_count(), object_path_resolves());
}

/* 演示：v0.6.0 对账——影子状态（纯由事件流 fold 出来）vs 真实内核状态。
 * 两者按同一口径算指纹：能力表 (live,tag,oid,rights) 逐槽 FNV-1a。
 * 一致 = "系统状态确实由事件流决定"，这是可重放内核的前提。 */
static void demo_replay_check(void)
{
    printk("[replay] === manual reconciliation ===\n");
    replay_check(1);
    printk("[replay] checks=%d mismatches=%d\n",
           replay_checks(), replay_mismatches());
    replay_log_tail(8);
    replay_log_tail_of_type(EVT_CAP, 8);   /* 关键事件不会被 tick 刷走 */
}

/* 演示：v0.7.0 全量重放——清空能力子系统，只靠事件日志把它重建出来，
 * 再与重建前的状态逐项比对。若一致，就证明"状态确实由事件流决定"。 */
static void demo_replay_full(void)
{
    printk("[replay] === manual full replay ===\n");
    replay_full();
}

/* IRQ0 中断 handler：只 post 事件，不做任何其他事 */
static void timer_irq_handler(registers_t *regs)
{
    (void)regs;
    pit_tick();
    event_post(EVT_TIMER_TICK, pit_get_ticks());
}

void kmain(uint32_t magic, multiboot_info_t *mbi)
{
    (void)mbi;
    serial_init();

    if (magic != MULTIBOOT_BOOTLOADER_MAGIC) {
        serial_write("nerve: Invalid multiboot magic!\n");
        for (;;) { __asm__ volatile ("hlt"); }
    }

    vga_init();

    /* CPU 基础：GDT / IDT / PIC */
    gdt_init();
    idt_init();
    printk("[OK] GDT + IDT + PIC ready\n");

    /* 内存地基：PMM + 分页（在开中断前完成，避免分页未就绪时触发 #PF） */
    pmm_init(mbi);
    paging_init();

    /* 命名地基：对象表 + 能力表（v0.5.0，静态分配，开中断前完成） */
    object_init();
    cap_init();
    printk("[OK] Objects (by ID) + capabilities (by handle) ready\n");

    /* v0.6.0：重放模块（事件日志 + 影子状态）。取内存基线快照，所以
     * 必须排在 pmm_init/paging_init 之后——初始状态要一致才能对账。 */
    replay_init(mbi);
    printk("[OK] Replay log (512) + shadow state ready\n");

    /* v0.8.0：存储栈（ATA PIO + FAT12 读写）。若盘上已有 NERVE.LOG，
     * 说明这是一次【重启后的新实例】——读回日志、重放、比对指纹。 */
    if (ata_init()) {
        printk("[OK] ATA disk present\n");
        if (fat12_init() == 0) {
            fat12_dump_info();
            replay_from_disk();   /* 有日志就跨重启重放，没有就静默跳过 */
        } else {
            printk("[disk] FAT12 mount failed\n");
        }
    } else {
        printk("[disk] no ATA disk (running without storage)\n");
    }

    /* 事件系统：先初始化队列，再订阅 handler，最后才开中断 */
    event_init();

    /* 基础订阅（兼容旧 API，priority=0） */
    event_subscribe(EVT_BOOT,        on_boot);
    event_subscribe(EVT_TIMER_TICK,  on_timer_tick);
    event_subscribe(EVT_KEYDOWN,     on_keydown);
    event_subscribe(EVT_KEYUP,       on_keyup);
    event_subscribe(EVT_PAGEFAULT,   on_pagefault);
    event_subscribe(EVT_SYSCALL,     on_syscall);
    event_subscribe(EVT_USER_PING,   on_user_ping);
    event_subscribe(EVT_CAP,         on_cap);

    /* v0.4.0 订阅增强：
     * - 同一 EVT_KEYDOWN 再加一个高优先级订阅者，带数字键 filter；
     * - EVT_ALL 通配符订阅者审计所有事件。 */
    event_subscribe_ex(EVT_KEYDOWN, 20, filter_digit_key, on_keydown_digit_high);
    event_subscribe_ex(EVT_ALL, 0, 0, on_all_events);
    /* v0.6.0：影子状态订阅者（priority=5，先于审计跑） */
    event_subscribe_ex(EVT_ALL, 5, 0, on_replay_event);
    printk("[OK] Event queue ready (cap=64, multi-subscriber, priority+filter)\n");

    /* 定时器 100Hz，IRQ0 只 post 事件 */
    pit_init(100);
    irq_register_handler(0, timer_irq_handler);
    pic_unmask_irq(0);
    printk("[OK] PIT 100Hz -> EVT_TIMER_TICK\n");

    /* 键盘 IRQ1 只 post 事件 */
    keyboard_init();
    printk("[OK] Keyboard -> EVT_KEYDOWN / EVT_KEYUP\n");

    /* 用户态子系统：TSS + int0x80 门 + 用户页权限 */
    userland_init();

    /* 投递启动事件（用户态退出后进入事件循环时统一处理） */
    event_post(EVT_BOOT, 0);

    printk("[OK] Entering Ring 3 user program...\n\n");

    /* 开中断：用户态 int 0x80 / 定时器 / 键盘都汇入事件流 */
    __asm__ volatile ("sti");

    /* iret 进入 Ring3 用户程序。用户程序 exit 时会在 syscall_dispatch
     * 内调用 event_run() 接管，所有事件（含 BOOT）在那里统一处理，不返回。 */
    userland_start();
}
