#ifndef NERVE_OBJECT_H
#define NERVE_OBJECT_H

#include <types.h>

/* ============================================================
 * nerve v0.5.0：对象表（命名改造的核心）
 *
 * Unix 用"路径"给对象命名（/a/b/c），路径是全局命名空间，
 * 任何知道路径的人都能尝试打开。nerve 反过来：
 *   对象只有 ID（无路径语义），访问必须持能力句柄（capability）。
 *   路径只是【外部兼容皮】，内核核心不认路径。
 *
 * 对象表静态预分配，运行时不分配、不扩容——沿用事件系统的纪律。
 * ============================================================ */

/* 对象类型（本骨架只做两种，证明模型够用） */
typedef enum {
    OBJ_SERIAL = 1,   /* 串口输出对象，支持 WRITE */
    OBJ_COUNTER       /* 计数器对象，支持 READ / INVOKE */
} object_type_t;

/* 预置对象 ID：内核启动时静态登记，用户态通过能力句柄间接获得 */
#define OID_SERIAL   1u
#define OID_COUNTER  2u
#define OBJ_COUNT    2u

typedef struct {
    uint32_t id;           /* 对象 ID（不是路径、不是地址） */
    uint32_t type;         /* object_type_t */
    const char *compat_path; /* 仅兼容皮用，内核核心不依赖 */
    uint32_t value;        /* OBJ_COUNTER 的累加值 */
} object_t;

/* 初始化静态对象表 */
void object_init(void);

/* 按 ID 取对象（内核内部用；用户态只能走能力句柄） */
object_t *object_by_id(uint32_t id);

/* 兼容皮：路径 -> 对象 ID。找不到返回 0。 */
uint32_t object_path_resolve(const char *path);

/* 反查：对象 ID -> 兼容路径（重放时需要把"按 ID 打开"还原成"按路径打开"）。 */
const char *object_path_of(uint32_t id);

/* 统计：兼容皮被用了几次（证明它是可选外挂） */
uint32_t object_path_resolves(void);

#endif
