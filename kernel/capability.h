#ifndef NERVE_CAPABILITY_H
#define NERVE_CAPABILITY_H

#include <types.h>

/* ============================================================
 * nerve v0.5.0：能力表（capability-based access control）
 *
 * 设计依据（2026-12-20 查证）：
 *   - seL4 Reference Manual §2.1：capability 是"unforgeable token"，
 *     引用内核对象并携带 rights；可 mint 派生【原权限子集】（不能更多），
 *     可 revoke 递归撤销；CSpace 由内核管理，slot 0 保留为空。
 *   - Capsicum (USENIX Security 2010)：rights mask 限制可调用操作；
 *     cap_new 派生能力时 rights 必须是原句柄的子集。
 *
 * nerve 取这套语义，但保持自己的纪律：静态表、零堆、事件化。
 * 一个 handle 不是指针、不是路径，而是【能力表 slot + tag】：
 *   handle = (tag << 16) | (slot_index + 1)
 *   用户猜不出 tag，伪造 handle 会被 cap_check 拒绝；
 *   撤销后 tag 失效，旧 handle 即使 slot 被复用也对不上。
 * ============================================================ */

/* 权限位 */
#define CAP_READ   0x1u
#define CAP_WRITE  0x2u
#define CAP_GRANT  0x4u   /* 允许派生新能力（seL4 的 mint 权） */
#define CAP_ALL    (CAP_READ | CAP_WRITE | CAP_GRANT)

/* 能力表容量（静态）；slot 0 保留为空，故可用 handle 从 1 起 */
#define CAP_SLOTS  8u
#define CAP_NONE   0u

/* 初始化能力表 */
void cap_init(void);

/* 造一个能力：关联对象 id，带 rights。返回 handle，0=失败（表满/对象不存在） */
uint32_t cap_mint(uint32_t object_id, uint32_t rights);

/* 派生能力：从 parent 造一个权限更少（rights ⊆ parent.rights）的能力。
 * 要求 parent 带 CAP_GRANT；否则返回 0。权限【只能缩小，不能放大】。 */
uint32_t cap_derive(uint32_t parent, uint32_t rights);

/* 撤销能力：使 handle 失效（tag 作废）。返回 1=成功, 0=handle 无效 */
uint32_t cap_revoke(uint32_t handle);

/* 校验 handle 有效且含所需权限。返回 1=允许, 0=拒绝 */
uint32_t cap_check(uint32_t handle, uint32_t need);

/* 解析有效 handle 指向的对象 id / 权限。无效返回 0 */
uint32_t cap_object_id(uint32_t handle);
uint32_t cap_rights(uint32_t handle);

/* 统计（供验证/演示） */
uint32_t cap_live_count(void);      /* 当前有效能力数 */
uint32_t cap_denied_count(void);    /* 累计被拒的校验次数 */

/* 能力表状态指纹（v0.6.0）：按 slot 顺序把 (live,tag,object_id,rights)
 * 混入 FNV-1a。口径与 replay.c 的影子状态指纹【完全一致】，
 * 因此两边算出的值可以直接比——这就是对账的依据。 */
uint32_t cap_state_digest(void);

#endif
