#ifndef NERVE_USERLAND_H
#define NERVE_USERLAND_H

#include <types.h>
#include <idt.h>       /* registers_t */

/* ============================================================
 * nerve 的"系统调用"不是函数，而是事件。
 *
 * Unix：用户 int 0x80 -> 内核 switch(call) 直接执行 -> eax 返回结果。
 * nerve：用户 int 0x80 -> isr128 -> syscall_dispatch 先把请求
 *        post 成 EVT_SYSCALL 事件（进入统一事件流、被 trace 记录、
 *        可被事件循环观测），再同步执行服务并把结果写回 eax。
 *
 * 这样做的好处：系统调用和按键/定时器/缺页走的是同一条事件总线，
 * 每一次用户请求都可追溯、可统计——没有"特殊的系统调用通道"。
 * 硬件约束同 #PF：int 0x80 是同步陷阱，结果必须在 iret 前写回 eax，
 * 所以"执行服务"是同步的；异步的是"请求进入事件流被观测"这一面。
 * ============================================================ */

/* 调用号（eax）。命名去掉 Unix 味：nerve 的 call 是"投递一种意图" */
#define NCALL_PUTS    1u   /* ebx = 用户字符串地址，输出并返回长度 */
#define NCALL_GETPID  2u   /* 返回当前任务 id（nerve 单任务，固定 1） */
#define NCALL_PING    3u   /* ebx = 载荷；post EVT_USER_PING，证明用户是事件生产者 */
#define NCALL_EXIT    4u   /* ebx = 退出码；用户态结束，回到内核事件循环 */

/* v0.5.0 命名改造：能力系统调用（取代 Unix 的 open/read/write）
 * nerve 不 open 路径，而是 mint 一个指向对象 ID 的能力句柄。 */
#define NCALL_CAP_MINT   5u   /* ebx = 对象ID, ecx = rights -> eax = handle */
#define NCALL_CAP_DERIVE 6u   /* ebx = 父handle, ecx = 子rights -> eax = handle（权限只能缩小） */
#define NCALL_CAP_REVOKE 7u   /* ebx = handle -> eax = 1/0（撤销） */
#define NCALL_CAP_INVOKE 8u   /* ebx = handle, ecx = 操作, edx = 参数 -> eax = 结果 */
#define NCALL_PATH_OPEN  9u   /* ebx = 路径串, ecx = rights -> eax = handle（外部兼容皮） */

/* CAP_INVOKE 的操作码 */
#define COP_READ   1u   /* 读对象值（OBJ_COUNTER） */
#define COP_INC    2u   /* 递增对象值（OBJ_COUNTER） */
#define COP_WRITE  3u   /* 输出字符串（OBJ_SERIAL，edx=用户栈字符串地址） */

/* 能力调用：内核侧的实际执行体。
 * v0.7.0 把它暴露出来，是为了让重放器能【真的重新执行】一次 INVOKE，
 * 而不是只重演影子状态——否则"状态可由事件重建"就只是循环论证。 */
uint32_t cap_invoke(uint32_t handle, uint32_t op, uint32_t arg);

/* 初始化 TSS + int0x80 门 + 用户页权限 */
void userland_init(void);

/* 构造 Ring3 帧并 iret 进入用户态（由 kmain 在事件循环前调用） */
void userland_start(void);

/* 由 isr128 调用（Ring0） */
void syscall_dispatch(registers_t *regs);

#endif
