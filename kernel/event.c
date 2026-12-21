#include <event.h>
#include <io.h>

/* 事件环形缓冲：容量固定，静态预分配，运行时零分配。
 * 多生产者（多个 IRQ）+ 单消费者（事件循环），关中断保护 head/tail。 */
#define EVENT_QUEUE_SIZE 64

static event_t event_queue[EVENT_QUEUE_SIZE];
static volatile uint32_t q_head = 0;   /* 写位置（生产者更新） */
static volatile uint32_t q_tail = 0;   /* 读位置（事件循环更新） */

/* ---- 订阅表：每类型 EVENT_MAX_SUBS 个槽，按优先级降序（稳定排序） ---- */
typedef struct {
    uint32_t priority;
    event_filter_t filter;      /* NULL = 不过滤 */
    event_handler_t handler;
} event_sub_t;

static event_sub_t subs[EVT_COUNT][EVENT_MAX_SUBS];
static uint32_t sub_count[EVT_COUNT];

/* 通配符订阅（EVT_ALL）：每次分发都额外跑一遍 */
static event_sub_t any_subs[EVENT_MAX_SUBS];
static uint32_t any_count = 0;

static volatile uint32_t posted = 0;
static volatile uint32_t dropped = 0;
static volatile uint32_t delivered = 0;
static volatile uint32_t filtered = 0;

/* ---- trace 环形缓冲（与事件队列同一临界区保护） ---- */
static event_trace_t trace_buf[EVENT_TRACE_SIZE];
static uint32_t trace_head = 0;
static volatile uint32_t trace_total = 0;

static const char *event_names[EVT_COUNT] = {
    "NONE", "BOOT", "TIMER_TICK", "KEYDOWN", "KEYUP",
    "PAGEFAULT", "SYSCALL", "USER_PING", "CAP"
};

const char *event_name(uint32_t type)
{
    if (type == EVT_ALL) return "ALL";
    return type < EVT_COUNT ? event_names[type] : "UNKNOWN";
}

void event_init(void)
{
    q_head = 0;
    q_tail = 0;
    posted = 0;
    dropped = 0;
    delivered = 0;
    filtered = 0;
    trace_head = 0;
    trace_total = 0;
    for (int i = 0; i < EVT_COUNT; i++) {
        sub_count[i] = 0;
        for (int j = 0; j < EVENT_MAX_SUBS; j++) {
            subs[i][j].priority = 0;
            subs[i][j].filter = 0;
            subs[i][j].handler = 0;
        }
    }
    any_count = 0;
    for (int j = 0; j < EVENT_MAX_SUBS; j++) {
        any_subs[j].priority = 0;
        any_subs[j].filter = 0;
        any_subs[j].handler = 0;
    }
}

int event_post_ex4(uint32_t type, uint32_t param, uint32_t arg1,
                   uint32_t arg2, uint32_t arg3)
{
    int ok = 0;
    uint32_t flags = irq_disable();       /* 临界区：保护 head 更新 */

    uint32_t next = (q_head + 1u) % EVENT_QUEUE_SIZE;
    if (next != q_tail) {                  /* 满则丢弃，绝不覆盖未读事件 */
        event_queue[q_head].type  = type;
        event_queue[q_head].param = param;
        event_queue[q_head].arg1  = arg1;
        event_queue[q_head].arg2  = arg2;
        event_queue[q_head].arg3  = arg3;
        q_head = next;
        posted++;

        /* 同步记一条 trace（同一临界区） */
        trace_buf[trace_head].seq   = posted;
        trace_buf[trace_head].type  = type;
        trace_buf[trace_head].param = param;
        trace_head = (trace_head + 1u) % EVENT_TRACE_SIZE;
        trace_total++;

        ok = 1;
    } else {
        dropped++;
    }

    irq_restore(flags);
    return ok;
}

int event_post_ex(uint32_t type, uint32_t param, uint32_t arg1, uint32_t arg2)
{
    return event_post_ex4(type, param, arg1, arg2, 0);
}

int event_post(uint32_t type, uint32_t param)
{
    return event_post_ex4(type, param, 0, 0, 0);
}

/* 按优先级降序插入；相同优先级保持订阅先后 → 稳定排序（参考 lancet/eventbus） */
static void sub_insert(event_sub_t *table, uint32_t *count,
                       uint32_t priority, event_filter_t filter,
                       event_handler_t handler)
{
    uint32_t pos = *count;
    while (pos > 0 && table[pos - 1].priority < priority) {
        table[pos] = table[pos - 1];       /* 后移一位 */
        pos--;
    }
    table[pos].priority = priority;
    table[pos].filter   = filter;
    table[pos].handler  = handler;
    (*count)++;
}

int event_subscribe_ex(uint32_t type, uint32_t priority,
                       event_filter_t filter, event_handler_t handler)
{
    if (!handler) return 0;
    if (type == EVT_ALL) {
        if (any_count >= EVENT_MAX_SUBS) return 0;
        sub_insert(any_subs, &any_count, priority, filter, handler);
        return 1;
    }
    if (type < EVT_COUNT) {
        if (sub_count[type] >= EVENT_MAX_SUBS) return 0;
        sub_insert(subs[type], &sub_count[type], priority, filter, handler);
        return 1;
    }
    return 0;
}

void event_subscribe(uint32_t type, event_handler_t handler)
{
    event_subscribe_ex(type, 0, 0, handler);
}

/* ---- 分发：一个事件的所有订阅者（含通配）按优先级跑完，再取下一个 ----
 *
 * v0.6.0 修正：EVT_ALL 通配订阅者【先于】类型专属订阅者执行。
 * 原因：通配订阅者的语义是"全局观察者/审计者"，它应该看到事件的
 * 【原始时刻】。若排在类型专属订阅者之后，它看到的会是滞后一条的
 * 事件流——实测导致在类型专属 handler 里做对账时，
 * "已分发数"少算当前事件，事件流不变量假失配。
 */
static void dispatch_event(const event_t *e)
{
    /* 1) 通配订阅者（EVT_ALL）优先：全局视角先落地 */
    for (uint32_t i = 0; i < any_count; i++) {
        event_sub_t *s = &any_subs[i];
        if (s->filter && !s->filter(e)) {
            filtered++;
            continue;
        }
        s->handler(e);
        delivered++;
    }

    /* 2) 类型专属订阅者（按优先级降序） */
    if (e->type < EVT_COUNT) {
        for (uint32_t i = 0; i < sub_count[e->type]; i++) {
            event_sub_t *s = &subs[e->type][i];
            if (s->filter && !s->filter(e)) {
                filtered++;
                continue;
            }
            s->handler(e);
            delivered++;
        }
    }
}

void event_run(void)
{
    for (;;) {
        event_t e;

        /* 临界区：安全取一个事件 */
        uint32_t flags = irq_disable();
        if (q_tail == q_head) {
            /* 队列空：开中断并 hlt，等下一个中断唤醒。
             * 先 sti 再 hlt，保证 hlt 前中断已开，不会漏唤醒。 */
            __asm__ volatile ("sti; hlt");
            irq_restore(flags);
            continue;
        }
        e.type  = event_queue[q_tail].type;
        e.param = event_queue[q_tail].param;
        e.arg1  = event_queue[q_tail].arg1;
        e.arg2  = event_queue[q_tail].arg2;
        e.arg3  = event_queue[q_tail].arg3;
        q_tail = (q_tail + 1u) % EVENT_QUEUE_SIZE;
        irq_restore(flags);

        /* run-to-completion：所有订阅者在此事件上彻底跑完，杜绝重入 */
        dispatch_event(&e);
    }
}

uint32_t event_posted_count(void)   { return posted; }
uint32_t event_dropped_count(void)  { return dropped; }
uint32_t event_delivered_count(void){ return delivered; }
uint32_t event_filtered_count(void) { return filtered; }
uint32_t event_trace_total(void)    { return trace_total; }

uint32_t event_pending_count(void)
{
    uint32_t flags = irq_disable();
    uint32_t n = (q_head + EVENT_QUEUE_SIZE - q_tail) % EVENT_QUEUE_SIZE;
    irq_restore(flags);
    return n;
}

void event_stream_stats(uint32_t *out_posted, uint32_t *out_dropped,
                        uint32_t *out_pending)
{
    uint32_t flags = irq_disable();
    if (out_posted)  *out_posted  = posted;
    if (out_dropped) *out_dropped = dropped;
    if (out_pending) *out_pending = (q_head + EVENT_QUEUE_SIZE - q_tail) % EVENT_QUEUE_SIZE;
    irq_restore(flags);
}

uint32_t event_trace_snapshot(event_trace_t *out, uint32_t cap)
{
    uint32_t flags = irq_disable();
    uint32_t n = trace_total < cap ? trace_total : cap;

    /* 从最旧到最新 copy：trace_head 指向下一个写位置，往前数 n 条 */
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = (trace_head + EVENT_TRACE_SIZE - n + i) % EVENT_TRACE_SIZE;
        out[i] = trace_buf[idx];
    }
    irq_restore(flags);
    return n;
}
