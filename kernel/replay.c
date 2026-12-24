#include <replay.h>
#include <capability.h>
#include <userland.h>
#include <multiboot.h>
#include <pmm.h>
#include <paging.h>
#include <object.h>
#include <fat12.h>
#include <ata.h>
#include <printk.h>
#include <string.h>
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

static multiboot_info_t *g_mbi = 0;   /* 保存 multiboot 信息：重放时重置 PMM 要用 */

void replay_init(multiboot_info_t *mbi)
{
    g_mbi = mbi;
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

/* ============================================================
 * v0.7.0：能力子系统全量重放
 * ============================================================ */

/* 重置影子【全部】：能力 + 缺页计数 + 页数基线。
 * 页数基线必须取【重置 PMM 之后】的实际已用页数——原实例的基线也是
 * pmm_init 之后的同一值（PMM 初始化是确定性的），两者必然相等。 */
void shadow_reset_all(void)
{
    for (uint32_t i = 0; i < CAP_SLOTS; i++) {
        shcap[i].live = 0;
        shcap[i].tag = 0;
        shcap[i].object_id = 0;
        shcap[i].rights = 0;
    }
    sh_next_tag = 1;
    sh_live = 0;
    sh_faults = 0;
    sh_pages_base = pmm_total_pages() - pmm_free_pages();
    sh_pages_used = sh_pages_base;
}

uint32_t replay_cap_events(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < log_count; i++) {
        if (log_buf[i].type == EVT_CAP) n++;
    }
    return n;
}

uint32_t replay_fault_events(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < log_count; i++) {
        if (log_buf[i].type == EVT_PAGEFAULT) n++;
    }
    return n;
}

/* v0.8.0：状态指纹（跨重启时随日志一起落盘，重启后用来比对） */
typedef struct {
    uint32_t digest, live, counter, resolves, pages, faults;
} replay_fp_t;

/* 取当前状态的指纹 */
static void replay_snapshot(replay_fp_t *fp)
{
    object_t *ctr;
    uint32_t flags = irq_disable();
    fp->digest   = cap_state_digest();
    fp->live     = cap_live_count();
    ctr          = object_by_id(OID_COUNTER);
    fp->counter  = ctr ? ctr->value : 0;
    fp->resolves = object_path_resolves();
    fp->pages    = pmm_total_pages() - pmm_free_pages();
    fp->faults   = paging_demand_faults();
    irq_restore(flags);
}

/* 重放核心：给定事件序列，重建状态并与【期望指纹】比对。
 * expect=NULL 时用重放前的当前状态作基准（内存内重放）；
 * 否则与调用方给出的期望指纹比对（跨重启重放：期望值来自磁盘）。 */
static int replay_run(const replay_rec_t *recs, uint32_t count,
                      const replay_fp_t *expect, int verbose,
                      int reset_memory, int compare_memory)
{
    uint32_t before_digest, before_live, before_counter, before_resolves;
    uint32_t before_pages, before_faults;
    uint32_t after_digest, after_live, after_counter, after_resolves;
    uint32_t after_pages, after_faults;
    uint32_t sd, sl, sf, sp;
    uint32_t replayed_cap = 0, replayed_pf = 0;
    uint32_t flags;
    int ok = 1;
    object_t *ctr;
    (void)verbose;   /* 两个入口都要完整输出，暂不区分 */

    /* 1) 快照原状态（关中断读，避免 IRQ 落在快照与重置之间） */
    flags = irq_disable();
    before_digest   = cap_state_digest();
    before_live     = cap_live_count();
    ctr             = object_by_id(OID_COUNTER);
    before_counter  = ctr ? ctr->value : 0;
    before_resolves = object_path_resolves();
    before_pages    = pmm_total_pages() - pmm_free_pages();
    before_faults   = paging_demand_faults();
    irq_restore(flags);

    printk("[replay] === full replay: capability + memory ===\n");
    printk("[replay] before : digest=%08x live=%d counter=%d resolves=%d pages=%d faults=%d (cap=%d pf=%d)\n",
           before_digest, before_live, before_counter, before_resolves,
           before_pages, before_faults, replay_cap_events(), replay_fault_events());

    /* 2) 全部重置：PMM + 页表 + 能力表 + 对象表 + 影子
     * PMM 初始化是确定性的（同样的 multiboot 信息 → 同样的 bitmap），
     * 所以重置后的已用页数必然等于原实例的基线。 */
    if (reset_memory) {
        pmm_reset(g_mbi);
        paging_reset();
    }
    cap_init();
    object_init();
    shadow_reset_all();

    /* 3) 按日志顺序重放所有【改变状态】的事件 */
    for (uint32_t i = 0; i < count; i++) {
        const replay_rec_t *r = &recs[i];
        event_t ev;

        if (r->type == EVT_PAGEFAULT) {
            /* 重放缺页：真的重建映射。post_event=0——若继续投递，就会往
             * 正在被重放的输入流里塞新事件。返回 0 表示没能建立映射
             * （地址已映射或非预期），此时真实页数不变，影子也不该加。 */
            if (paging_handle_fault_ex(r->param, r->arg1, 0)) {
                sh_faults++;
                sh_pages_used++;
            }
            replayed_pf++;
            continue;
        }
        if (r->type != EVT_CAP) continue;

        replayed_cap++;
        ev.type = r->type;
        ev.param = r->param;
        ev.arg1 = r->arg1;
        ev.arg2 = r->arg2;
        ev.arg3 = r->arg3;

        switch (r->param) {
        case NCALL_CAP_MINT:
            /* arg1 = 对象 ID, arg3 = 权限位 */
            cap_mint(r->arg1, r->arg3);
            break;

        case NCALL_CAP_DERIVE:
            /* arg1 = 父句柄, arg3 = 子权限位（权限只能缩小） */
            cap_derive(r->arg1, r->arg3);
            break;

        case NCALL_CAP_REVOKE:
            cap_revoke(r->arg1);
            break;

        case NCALL_CAP_INVOKE:
            /* arg1 = 句柄, arg3 = 子操作。真的执行一次——这是重放与
             * "只重演影子"的关键区别。
             * COP_WRITE 例外：它唯一的实际效果是往串口写一段字符串，
             * 既不改状态、又会在重放语境下把【新实例里未初始化的用户栈
             * 垃圾】输出到串口（还可能没有换行，扰乱输出流）。
             * 重放要的是"状态被重建"，副作用必须跳过。 */
            if (r->arg3 == COP_WRITE) {
                /* 只做权限校验，保持"调用发生过"的语义，不产生副作用 */
                cap_check(r->arg1, CAP_WRITE);
            } else {
                cap_invoke(r->arg1, r->arg3, 0);
            }
            break;

        case NCALL_PATH_OPEN: {
            /* 事件里记的是【解析出的对象 ID】。这里还原成走兼容皮按路径
             * 打开，这样 path_resolves 计数也能一并重建。 */
            const char *pth = object_path_of(r->arg1);
            if (pth) {
                uint32_t id = object_path_resolve(pth);
                if (id) cap_mint(id, r->arg3);
            }
            break;
        }
        default:
            break;
        }

        /* 影子同步 fold：重放之后，影子也应当等于重建出来的真实状态 */
        shadow_apply_cap(&ev);
    }

    /* 4) 对比：重建后的真实状态 vs 原快照；影子 vs 重建后的真实 */
    after_digest   = cap_state_digest();
    after_live     = cap_live_count();
    ctr            = object_by_id(OID_COUNTER);
    after_counter  = ctr ? ctr->value : 0;
    after_resolves = object_path_resolves();
    after_pages    = pmm_total_pages() - pmm_free_pages();
    after_faults   = paging_demand_faults();
    sd = shadow_digest();
    sl = shadow_live_count();
    sf = shadow_fault_count();
    sp = shadow_pages_used();

    if (expect) {
        before_digest   = expect->digest;
        before_live     = expect->live;
        before_counter  = expect->counter;
        before_resolves = expect->resolves;
        before_pages    = expect->pages;
        before_faults   = expect->faults;
    }

    if (after_digest != before_digest)     ok = 0;
    if (after_live != before_live)         ok = 0;
    if (after_counter != before_counter)   ok = 0;
    if (after_resolves != before_resolves) ok = 0;
    if (compare_memory) {
        if (after_pages != before_pages)   ok = 0;
        if (after_faults != before_faults) ok = 0;
    }
    if (sd != after_digest)                ok = 0;
    if (sl != after_live)                  ok = 0;
    if (sf != after_faults)                ok = 0;
    if (sp != after_pages)                 ok = 0;

    printk("[replay] replayed %d capability + %d pagefault events\n",
           replayed_cap, replayed_pf);
    printk("[replay] after  : digest=%08x live=%d counter=%d resolves=%d pages=%d faults=%d%s\n",
           after_digest, after_live, after_counter, after_resolves,
           after_pages, after_faults,
           compare_memory ? "" : "   (memory not compared: needs a checkpoint)");
    printk("[replay] shadow : digest=%08x live=%d pages=%d faults=%d\n",
           sd, sl, sp, sf);
    printk("[replay] RESULT: %s\n",
           ok ? "REPLAY OK - state rebuilt from the event log"
              : "REPLAY FAILED - rebuilt state differs from the original");
    return ok;
}

/* 内存内重放：用当前内存日志重建状态，并与重放前的快照比对。 */
int replay_full(void)
{
    replay_fp_t snap;
    replay_snapshot(&snap);
    return replay_run(log_buf, log_count, &snap, 1, 1, 1);
}

/* ============================================================
 * v0.8.0：跨重启持久化
 *
 * 日志文件 NERVE.LOG 的布局（FAT12 根目录，8.3 名）：
 *   [0]    magic 'N''L''G''0'
 *   [4]    事件条数
 *   [8]    原实例指纹：digest / live / counter / resolves / pages / faults
 *   [32]   count 条 replay_rec_t（每条 6 个 u32 = 24 字节）
 * ============================================================ */
#define NERVE_LOG_MAGIC 0x30474C4Eu   /* 'N''L''G''0' 小端 */
#define NERVE_LOG_NAME  "NERVE LOG"   /* FAT 8.3 名（空格填充） */
#define NERVE_LOG_MAX   512u

static replay_rec_t disk_recs[NERVE_LOG_MAX];
static uint8_t log_buf_bytes[32 + NERVE_LOG_MAX * 24];

int replay_save_to_disk(void)
{
    replay_fp_t fp;
    uint32_t count = log_count;
    if (count > NERVE_LOG_MAX) count = NERVE_LOG_MAX;

    replay_snapshot(&fp);

    uint32_t *h = (uint32_t *)log_buf_bytes;
    h[0] = NERVE_LOG_MAGIC;
    h[1] = count;
    h[2] = fp.digest;
    h[3] = fp.live;
    h[4] = fp.counter;
    h[5] = fp.resolves;
    h[6] = fp.pages;
    h[7] = fp.faults;
    memcpy(log_buf_bytes + 32, log_buf, count * sizeof(replay_rec_t));

    fat12_file_t f;
    int rc = fat12_create(NERVE_LOG_NAME, &f);
    if (rc != 0) {
        printk("[disk] create %s failed rc=%d\n", NERVE_LOG_NAME, rc);
        return rc;
    }
    uint32_t len = 32 + count * (uint32_t)sizeof(replay_rec_t);
    rc = fat12_write(&f, log_buf_bytes, len);
    if (rc < 0) {
        printk("[disk] write failed rc=%d\n", rc);
        return rc;
    }
    printk("[disk] saved %d events to %s (%d bytes), digest=%08x pages=%d faults=%d\n",
           count, NERVE_LOG_NAME, len, fp.digest, fp.pages, fp.faults);
    return 0;
}

int replay_from_disk(void)
{
    fat12_file_t f;
    int rc = fat12_find(NERVE_LOG_NAME, &f);
    if (rc != 0) {
        printk("[disk] no %s on volume (rc=%d)\n", NERVE_LOG_NAME, rc);
        return -1;
    }
    if (f.size < 32 || f.size > sizeof(log_buf_bytes)) {
        printk("[disk] bad log size %d\n", f.size);
        return -2;
    }
    rc = fat12_read(&f, log_buf_bytes, f.size);
    if (rc < 32) {
        printk("[disk] read failed rc=%d\n", rc);
        return -3;
    }

    uint32_t *h = (uint32_t *)log_buf_bytes;
    if (h[0] != NERVE_LOG_MAGIC) {
        printk("[disk] bad magic %08x\n", h[0]);
        return -4;
    }
    uint32_t count = h[1];
    if (count > NERVE_LOG_MAX) count = NERVE_LOG_MAX;

    replay_fp_t expect;
    expect.digest   = h[2];
    expect.live     = h[3];
    expect.counter  = h[4];
    expect.resolves = h[5];
    expect.pages    = h[6];
    expect.faults   = h[7];

    memcpy(disk_recs, log_buf_bytes + 32, count * sizeof(replay_rec_t));

    printk("[disk] loaded %d events from %s; expected digest=%08x pages=%d faults=%d\n",
           count, NERVE_LOG_NAME, expect.digest, expect.pages, expect.faults);

    printk("[replay] === replay across restart (from disk) ===\n");
    return replay_run(disk_recs, count, &expect, 1, 0, 0);
}
