#include <replay.h>
#include <capability.h>
#include <userland.h>
#include <pmm.h>
#include <paging.h>
#include <object.h>
#include <printk.h>
#include <io.h>
#include <hash.h>

/* ============================================================
 * v0.6.0：事件日志 + 影子状态对账
 *
 * 影子状态（shadow state）是【纯数据】：它不参与任何真实操作，
 * 只由事件流 fold 出来。真实状态由各子系统自己维护。
 * 两者按同一口径算 FNV-1a 指纹并比对——一致就证明
 * "系统状态确实由事件流决定"（state = fold(events)）。
 * ============================================================ */

/* ---- 事件日志（环形，静态预分配） ---- */
static replay_rec_t log_buf[REPLAY_LOG_SIZE];
static uint32_t log_head = 0;          /* 下一个写位置 */
static uint32_t log_count = 0;         /* 已记录条数（封顶后不再增长） */
static uint32_t events_seen = 0;       /* 累计被分发的事件数（可超过日志容量） */

/* ---- 影子状态 ---- */
static shadow_cap_t shcap[CAP_SLOTS];
static uint32_t sh_next_tag = 1;       /* 影子侧自增的 tag 序列（与真实侧同规则） */
static uint32_t sh_live = 0;           /* 影子侧有效能力数 */
static uint32_t sh_faults = 0;         /* 影子侧统计的缺页次数 */
static uint32_t sh_pages_base = 0;     /* 基线：init 时的已用页数 */
static uint32_t sh_pages_used = 0;     /* 影子预测的已用页数 */

/* ---- 对账统计 ---- */
static uint32_t checks = 0;
static uint32_t mismatches = 0;

/* 每处理多少个事件自动对账一次（0 = 只手动对账） */
#define REPLAY_CHECK_INTERVAL 32u

/* ---- 影子 fold：能力事件 ----
 *
 * v0.6.0 事件载荷约定（EVT_CAP）：
 *   param = 操作码（NCALL_CAP_MINT / DERIVE / REVOKE / INVOKE / PATH_OPEN）
 *   arg1  = MINT:对象ID  DERIVE:父句柄  REVOKE:句柄  INVOKE:句柄  PATH_OPEN:解析出的对象ID
 *   arg2  = MINT/DERIVE/PATH_OPEN:结果句柄(0=失败)  REVOKE:1/0  INVOKE:操作结果
 *   arg3  = MINT/DERIVE/PATH_OPEN:权限位  INVOKE:子操作  REVOKE:0
 *
 * 影子侧据此完整重建能力表：槽位、tag 序列、对象ID、权限位。
 * handle 的低 16 位就是槽位（1-based，槽 0 保留），所以不必模拟
 * "找第一个空槽"的分配策略——直接用句柄里的槽位，更稳。
 *
 * 注意槽位口径必须与真实表一致：capability.c 里 caps[0] 是保留的空槽、
 * caps[1..7] 才是能力，所以影子表同样按 1..7 索引（不减 1），
 * 两边才能逐槽对齐算指纹。
 */
static void shadow_apply_cap(const event_t *e)
{
    uint32_t slot, pslot;

    switch (e->param) {
    case NCALL_CAP_MINT:
    case NCALL_PATH_OPEN:
        if (e->arg2 == 0) break;                 /* 失败：不占槽、不消耗 tag */
        slot = e->arg2 & 0xFFFFu;
        if (slot == 0 || slot >= CAP_SLOTS) break;
        shcap[slot].live = 1;
        shcap[slot].tag = sh_next_tag++;
        shcap[slot].object_id = e->arg1;
        shcap[slot].rights = e->arg3;
        sh_live++;
        break;

    case NCALL_CAP_DERIVE:
        if (e->arg2 == 0) break;
        slot = e->arg2 & 0xFFFFu;
        pslot = e->arg1 & 0xFFFFu;
        if (slot == 0 || slot >= CAP_SLOTS) break;
        if (pslot == 0 || pslot >= CAP_SLOTS) break;
        shcap[slot].live = 1;
        shcap[slot].tag = sh_next_tag++;
        shcap[slot].object_id = shcap[pslot].object_id;  /* 派生继承父的对象 */
        shcap[slot].rights = e->arg3;
        sh_live++;
        break;

    case NCALL_CAP_REVOKE:
        if (e->arg2 == 0) break;
        slot = e->arg1 & 0xFFFFu;
        if (slot == 0 || slot >= CAP_SLOTS) break;
        if (shcap[slot].live) sh_live--;
        shcap[slot].live = 0;
        shcap[slot].tag = 0;
        shcap[slot].object_id = 0;
        shcap[slot].rights = 0;
        break;

    default:
        break;                 /* INVOKE 不改变能力表本身 */
    }
}

void replay_init(void)
{
    log_head = 0;
    log_count = 0;
    events_seen = 0;
    for (uint32_t i = 0; i < CAP_SLOTS; i++) {
        shcap[i].live = 0;
        shcap[i].tag = 0;
        shcap[i].object_id = 0;
        shcap[i].rights = 0;
    }
    sh_next_tag = 1;
    sh_live = 0;
    sh_faults = 0;
    /* 初始状态基线：MIT 6.033 要求"相同的初始状态"。
     * 这里把启动时已占用的物理页数作为基线记下来。 */
    sh_pages_base = pmm_total_pages() - pmm_free_pages();
    sh_pages_used = sh_pages_base;
    checks = 0;
    mismatches = 0;
}

void replay_apply(const event_t *e)
{
    /* 1) 记日志 */
    if (log_count < REPLAY_LOG_SIZE) {
        replay_rec_t *r = &log_buf[log_head];
        r->seq = log_count + 1u;
        r->type = e->type;
        r->param = e->param;
        r->arg1 = e->arg1;
        r->arg2 = e->arg2;
        r->arg3 = e->arg3;
        log_head = (log_head + 1u) % REPLAY_LOG_SIZE;
        log_count++;
    }
    events_seen++;

    /* 2) 影子状态 fold */
    switch (e->type) {
    case EVT_PAGEFAULT:
        /* 每次成功缺页恰好分配一页（见 paging_handle_fault），
         * 事件是在分配成功之后才投递的，所以可以直接累加。 */
        sh_faults++;
        sh_pages_used++;
        break;
    case EVT_CAP:
        shadow_apply_cap(e);
        break;
    default:
        break;
    }

    /* 3) 定期自动对账（静默：只有不一致才出声，避免刷屏） */
    if (REPLAY_CHECK_INTERVAL && (events_seen % REPLAY_CHECK_INTERVAL) == 0) {
        if (!replay_check(0)) {
            printk("[replay] *** MISMATCH at event #%d ***\n", events_seen);
        }
    }
}

uint32_t replay_log_count(void) { return log_count; }

uint32_t replay_log_snapshot(replay_rec_t *out, uint32_t cap)
{
    uint32_t n = log_count < cap ? log_count : cap;
    uint32_t start = log_count - n;
    for (uint32_t i = 0; i < n; i++) {
        out[i] = log_buf[(start + i) % REPLAY_LOG_SIZE];
    }
    return n;
}

void replay_log_tail(uint32_t n)
{
    uint32_t total = log_count;
    uint32_t cnt = n < total ? n : total;
    uint32_t start = total - cnt;

    printk("[replay] event log: showing %d of %d (capacity %d)\n",
           cnt, total, REPLAY_LOG_SIZE);
    for (uint32_t i = 0; i < cnt; i++) {
        replay_rec_t *r = &log_buf[(start + i) % REPLAY_LOG_SIZE];
        printk("  #%d %s param=%x arg1=%x arg2=%x arg3=%x\n",
               r->seq, event_name(r->type), r->param, r->arg1, r->arg2, r->arg3);
    }
}

/* 按类型看最近 n 条（从早到晚打印）。
 * 动机：定时器事件每 10ms 就来一条，只看"最后 N 条"永远只能看到 tick，
 * 真正关键的能力事件会被刷走——所以要能按类型捞。 */
void replay_log_tail_of_type(uint32_t type, uint32_t n)
{
    uint32_t total = log_count;
    uint32_t idxs[16];
    uint32_t found = 0;

    if (n > 16u) n = 16u;
    for (uint32_t i = total; i > 0 && found < n; i--) {
        uint32_t k = i - 1u;
        if (log_buf[k % REPLAY_LOG_SIZE].type == type) idxs[found++] = k;
    }
    printk("[replay] last %d %s events:\n", found, event_name(type));
    for (uint32_t i = found; i > 0; i--) {
        replay_rec_t *r = &log_buf[idxs[i - 1u] % REPLAY_LOG_SIZE];
        printk("  #%d %s param=%x arg1=%x arg2=%x arg3=%x\n",
               r->seq, event_name(r->type), r->param, r->arg1, r->arg2, r->arg3);
    }
}

/* ---- 影子状态指纹：与 cap_state_digest() 同一口径 ---- */
uint32_t shadow_digest(void)
{
    uint32_t h = fnv1a_init();
    for (uint32_t i = 0; i < CAP_SLOTS; i++) {
        h = fnv1a_step(h, shcap[i].live);
        h = fnv1a_step(h, shcap[i].tag);
        h = fnv1a_step(h, shcap[i].object_id);
        h = fnv1a_step(h, shcap[i].rights);
    }
    return h;
}

uint32_t shadow_live_count(void) { return sh_live; }
uint32_t shadow_pages_used(void) { return sh_pages_used; }
uint32_t shadow_fault_count(void) { return sh_faults; }

/* ---- 对账 ---- */
int replay_check(int verbose)
{
    uint32_t sd, rd, slive, rlive, spages, rpages, sfault, rfault;
    uint32_t seen, posted, dropped, pending;
    int ok = 1;

    /* 三个计数必须在【同一个关中断区间】里读，否则读取之间挤进新事件，
     * 不变量 seen+dropped+pending==posted 就会假失配。
     * 这是对账系统自己抓出来的第二个口径 bug（第一个是漏了 pending）。 */
    event_stream_stats(&posted, &dropped, &pending);

    sd    = shadow_digest();
    rd    = cap_state_digest();
    slive = shadow_live_count();
    rlive = cap_live_count();
    spages = shadow_pages_used();
    rpages = pmm_total_pages() - pmm_free_pages();
    sfault = shadow_fault_count();
    rfault = paging_demand_faults();
    seen  = events_seen;

    /* 维度 4：事件流完整性——精确不变量：
     *   入队总数 == 已分发 + 已丢弃 + 在途（队列里还没分发的）
     * 早期版本漏了"在途"这一项，会把"队列里还排着一个事件"误判成
     * 事件丢失——这是对账系统自己抓出来的口径错误。 */
    if (seen + dropped + pending != posted) ok = 0;
    if (sd != rd)      ok = 0;
    if (slive != rlive) ok = 0;
    if (spages != rpages) ok = 0;
    if (sfault != rfault) ok = 0;

    checks++;
    if (!ok) mismatches++;

    /* 只有手动对账（verbose）或发现不一致时才出声——自动对账若每 320ms
     * 打印一行，会把 VGA 上的正常输出整个刷掉。 */
    if (verbose || !ok) {
        printk("[replay] %s  cap:%08x/%08x live:%d/%d pages:%d/%d faults:%d/%d events:%d+%d+%d=%d\n",
               ok ? "MATCH   " : "MISMATCH",
               sd, rd, slive, rlive, spages, rpages, sfault, rfault,
               seen, dropped, pending, posted);
    }

    if (!ok) {
        printk("[replay]   diff: cap %s, live %s, pages %s, faults %s, stream %s\n",
               (sd == rd) ? "ok" : "BAD",
               (slive == rlive) ? "ok" : "BAD",
               (spages == rpages) ? "ok" : "BAD",
               (sfault == rfault) ? "ok" : "BAD",
               (seen + dropped + pending == posted) ? "ok" : "BAD");
    }
    return ok;
}

uint32_t replay_checks(void)     { return checks; }
uint32_t replay_mismatches(void) { return mismatches; }
