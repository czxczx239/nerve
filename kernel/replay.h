#ifndef NERVE_REPLAY_H
#define NERVE_REPLAY_H

#include <types.h>
#include <event.h>
#include <multiboot.h>

/* ============================================================
 * nerve v0.6.0：事件日志 + 影子状态对账（"可重放内核"的第一刀）
 *
 * 命题：系统状态应当可以由事件流完全重建——即 state = fold(events)。
 *
 * 做法（参考查证依据，见 docs/DESIGN.md）：
 *   - rr 的方法论：*"Most of an application's execution is deterministic.
 *     rr records the nondeterministic parts."* 只记录输入，不记录执行。
 *     nerve 里"输入"就是事件——外部时钟(tick)、键盘、系统调用都已经是事件，
 *     不是藏在状态里的隐式依赖。
 *   - MIT 6.033 状态机复现的三条要求：相同初始状态、相同顺序的输入、
 *     操作本身确定。nerve 的初始状态由 replay_init() 取基线快照固定。
 *   - Wikipedia《State machine replication》：审计靠比对状态校验和。
 *
 * 本版做的是【对账】而不是【重放】：
 *   影子状态 = 只靠事件流 fold 出来的状态（纯数据，不参与真实操作）；
 *   真实状态 = 内核各子系统的实际状态；
 *   两者按同一口径算指纹并比对。
 *   若每一次事件处理后两者都一致，就证明"状态确实由事件流决定"。
 *   全量重放（清空 -> 重放日志 -> 重建）留到下一版。
 * ============================================================ */

/* 事件日志容量（静态预分配，运行时零分配） */
#define REPLAY_LOG_SIZE 512

/* 一条日志记录：事件的完整快照（比 event_trace_t 更全，含 arg3） */
typedef struct {
    uint32_t seq;
    uint32_t type;
    uint32_t param;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
} replay_rec_t;

/* 影子能力槽：与 capability.c 的真实表项同构，但由事件流 fold 得出 */
typedef struct {
    uint32_t live;
    uint32_t tag;
    uint32_t object_id;
    uint32_t rights;
} shadow_cap_t;

/* 初始化：清日志、清影子状态、取内存基线快照 */
void replay_init(multiboot_info_t *mbi);

/* 影子状态 fold：把一个事件应用到影子状态上（事件循环上下文调用） */
void replay_apply(const event_t *e);

/* 事件日志 */
uint32_t replay_log_count(void);      /* 已记录的事件数 */
uint32_t replay_log_snapshot(replay_rec_t *out, uint32_t cap);
void replay_log_tail(uint32_t n);     /* 打印最后 n 条 */
void replay_log_tail_of_type(uint32_t type, uint32_t n);  /* 按类型看最近 n 条 */

/* 影子状态观测 */
uint32_t shadow_digest(void);        /* 影子能力表指纹 */
uint32_t shadow_live_count(void);     /* 影子有效能力数 */
uint32_t shadow_pages_used(void);     /* 影子预测的已用物理页数 */
uint32_t shadow_fault_count(void);    /* 影子统计的缺页次数 */

/* 对账：影子 vs 真实。返回 1=一致，0=发现不一致。
 * verbose=1 打印完整结果（手动对账用）；verbose=0 时只有不一致才出声
 * ——自动对账必须静默，否则每 320ms 一行会把 VGA 启动画面整个刷掉。 */
int replay_check(int verbose);
uint32_t replay_checks(void);         /* 累计对账次数 */
uint32_t replay_mismatches(void);     /* 累计不一致次数 */

/* ============================================================
 * v0.7.0：能力子系统全量重放
 *
 * v0.6.0 证明了"影子状态 == 真实状态"（持续验证 fold 关系成立）。
 * 这一版更进一步：把真实状态【清空】，只靠事件日志把它【重建】出来，
 * 再与重建前的状态逐项比对。
 *
 * 范围（刻意收窄，1 小时内可完成且命题完整）：
 *   - 重置：能力表（cap_init）+ 对象表（object_init）
 *   - 重放：事件日志里的 EVT_CAP 事件，【真的调用内核 API】
 *     （cap_mint / cap_derive / cap_revoke / cap_invoke）
 *   - 不重放：EVT_PAGEFAULT（PMM 与页表不重置）、EVT_SYSCALL、
 *     EVT_TIMER_TICK / EVT_KEYDOWN / EVT_USER_PING（不改状态）
 *   - 对比：能力表指纹、有效能力数、counter 值、path_resolves 计数，
 *     以及【重放后的影子指纹 == 重放后的真实指纹】
 *
 * 关键：重放执行的是真实操作，不是只重演影子——否则"状态可由事件重建"
 * 就成了循环论证（同一批输入 fold 两次当然相等）。
 * ============================================================ */
int replay_full(void);

/* v0.8.0：跨重启持久化。
 * 日志写进 FAT12 卷的根目录文件 NERVE.LOG；
 * replay_from_disk() 在【新实例】里读回日志、重放、并与落盘时保存的
 * 状态指纹比对——这是"跨重启"的真正验证。 */
int replay_save_to_disk(void);
int replay_from_disk(void);
void shadow_reset_all(void);           /* 清影子全部（能力 + 缺页 + 页数基线） */
uint32_t replay_cap_events(void);      /* 日志里的能力事件条数 */
uint32_t replay_fault_events(void);    /* 日志里的缺页事件条数 */

#endif
