#ifndef NERVE_EVENT_H
#define NERVE_EVENT_H

#include <types.h>

/* ============================================================
 * nerve 的核心抽象：事件（event）—— v0.4.0
 *
 * 不变量（与 v0.1 一致，本版只是增强"订阅"和"载荷"）：
 *   1. ISR 只入队，不处理；
 *   2. run-to-completion：一个事件的所有订阅者跑完才取下一个；
 *   3. 静态预分配，运行时零分配，队列满则丢弃不覆盖。
 *
 * v0.4.0 新增（检索依据见 docs/DESIGN.md，2026-12-20）：
 *   - 多订阅者 + 优先级（大者先，稳定排序）  —— Townbell Bus / lancet/eventbus
 *   - 事件过滤 filter（返回非 0 才投递）      —— darkit/eventbus / TiebEvent
 *   - 通配符 EVT_ALL（审计/监控所有事件）      —— Townbell Bus topic pattern
 *   - 事件载体从单 param 扩展为 param/arg1/arg2（一次携带完整上下文）
 * ============================================================ */

/* 事件类型：只描述"发生了什么"，不描述"要做什么" */
typedef enum {
    EVT_NONE = 0,
    EVT_BOOT,          /* 系统启动完成 */
    EVT_TIMER_TICK,    /* param = tick 计数 */
    EVT_KEYDOWN,       /* param = 归一化扫描码, arg1 = 原始扫描码 */
    EVT_KEYUP,         /* param = 归一化扫描码, arg1 = 原始扫描码 */
    EVT_PAGEFAULT,     /* param = CR2, arg1 = error code */
    EVT_SYSCALL,       /* param = 调用号, arg1 = ebx, arg2 = ecx */
    EVT_USER_PING,     /* param = 载荷, arg1 = 来源调用号 */
    EVT_CAP,           /* 能力操作：param=操作, arg1=句柄, arg2=结果/权限 */
    EVT_COUNT          /* 哨兵：事件类型总数 */
} event_type_t;

/* 通配符订阅：接收所有事件（用于审计/监控 handler） */
#define EVT_ALL 0xFFFFFFFFu

/* 事件载体：类型 + 4 个 32 位载荷（仍足够小，队列静态预分配）
 * v0.6.0 新增 arg3：能力事件需要同时带「对象ID + 结果句柄 + 权限位」，
 * 否则影子状态无法从事件流重建能力表。 */
typedef struct {
    uint32_t type;
    uint32_t param;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
} event_t;

/* handler / filter 都收到完整事件，便于按字段决策 */
typedef void (*event_handler_t)(const event_t *e);
typedef int  (*event_filter_t)(const event_t *e);

#define EVENT_MAX_SUBS 4   /* 每个类型（含 EVT_ALL）最多 4 个订阅者 */

/* ---- 投递 ---- */
/* 便捷投递（兼容旧调用）：arg1=arg2=0。ISR-safe。 */
int event_post(uint32_t type, uint32_t param);
/* 完整投递：带两个附加载荷，ISR-safe，不阻塞、不分配。
 * 返回 1=成功入队，0=队列满（丢弃，记 dropped）。 */
int event_post_ex(uint32_t type, uint32_t param, uint32_t arg1, uint32_t arg2);
/* 四载荷投递（v0.6.0）：再多带一个 arg3。event_post_ex 等价于 arg3=0。 */
int event_post_ex4(uint32_t type, uint32_t param, uint32_t arg1,
                   uint32_t arg2, uint32_t arg3);

/* ---- 订阅 ---- */
/* 便捷订阅（兼容旧调用）：priority=0, 无过滤。 */
void event_subscribe(uint32_t type, event_handler_t handler);
/* 完整订阅：priority 大者先执行；相同 priority 按订阅先后（稳定）；
 * filter 非 NULL 且返回 0 时该订阅者被跳过（记 filtered）；
 * type=EVT_ALL 表示订阅所有事件。返回 1=成功, 0=该类型订阅表已满。 */
int event_subscribe_ex(uint32_t type, uint32_t priority,
                       event_filter_t filter, event_handler_t handler);

/* 初始化事件系统（清队列/订阅表/统计/trace） */
void event_init(void);
/* 事件循环：取事件 -> 分发，永不返回；空闲 sti;hlt。 */
void event_run(void);

/* 统计（供验证脚本/演示读取） */
uint32_t event_posted_count(void);
uint32_t event_dropped_count(void);
uint32_t event_delivered_count(void);  /* handler 实际被调用次数 */
uint32_t event_filtered_count(void);   /* 被 filter 拒绝的投递次数 */
/* 队列中已入队但尚未分发的事件数（v0.6.0）。
 * 事件流完整性不变量：posted == delivered_to_loop + dropped + pending */
uint32_t event_pending_count(void);
/* 一次性原子读取三个计数（v0.6.0）：必须在同一个关中断区间里取，
 * 否则读取之间挤进新事件会导致不自洽（这正是对账系统抓出来的坑）。 */
void event_stream_stats(uint32_t *posted, uint32_t *dropped, uint32_t *pending);

/* 事件历史 trace：环形缓冲记录最近 N 个事件，满则覆盖最旧 */
#define EVENT_TRACE_SIZE 16
typedef struct {
    uint32_t seq;
    uint32_t type;
    uint32_t param;
} event_trace_t;

uint32_t event_trace_snapshot(event_trace_t *out, uint32_t cap);
uint32_t event_trace_total(void);
const char *event_name(uint32_t type);

#endif
