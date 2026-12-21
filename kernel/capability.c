#include <capability.h>
#include <object.h>
#include <hash.h>

/* 能力表项：静态 8 项。tag 每次分配递增，撤销后旧 handle 因 tag 不匹配而失效。 */
typedef struct {
    uint32_t tag;        /* 0 = 空槽 */
    uint32_t object_id;
    uint32_t rights;
} cap_entry_t;

static cap_entry_t caps[CAP_SLOTS];
static uint32_t next_tag = 1;      /* tag 从 1 递增，永不为 0 */
static uint32_t live = 0;
static uint32_t denied = 0;

void cap_init(void)
{
    for (uint32_t i = 0; i < CAP_SLOTS; i++) {
        caps[i].tag = 0;
        caps[i].object_id = 0;
        caps[i].rights = 0;
    }
    next_tag = 1;
    live = 0;
    denied = 0;
}

/* 把 handle 拆成 slot 下标；校验 tag 与保留槽 0。失败返回 CAP_SLOTS。 */
static uint32_t decode(uint32_t handle)
{
    if (handle == CAP_NONE) return CAP_SLOTS;       /* 0 无效 */
    uint32_t slot = (handle & 0xFFFFu);
    if (slot == 0 || slot >= CAP_SLOTS) return CAP_SLOTS;
    uint32_t tag = handle >> 16;
    if (tag == 0 || caps[slot].tag != tag) return CAP_SLOTS;
    return slot;
}

static uint32_t encode(uint32_t slot, uint32_t tag)
{
    return (tag << 16) | slot;
}

/* 在空槽里造一个能力条目（内部helper） */
static uint32_t alloc(uint32_t object_id, uint32_t rights)
{
    for (uint32_t i = 1; i < CAP_SLOTS; i++) {   /* 从 1 开始，槽 0 保留 */
        if (caps[i].tag == 0) {
            uint32_t tag = next_tag++;
            caps[i].tag = tag;
            caps[i].object_id = object_id;
            caps[i].rights = rights;
            live++;
            return encode(i, tag);
        }
    }
    return CAP_NONE;   /* 表满 */
}

uint32_t cap_mint(uint32_t object_id, uint32_t rights)
{
    if (!object_by_id(object_id)) return CAP_NONE;   /* 不存在的对象 */
    return alloc(object_id, rights);
}

uint32_t cap_derive(uint32_t parent, uint32_t rights)
{
    uint32_t slot = decode(parent);
    if (slot == CAP_SLOTS) { denied++; return CAP_NONE; }
    if (!(caps[slot].rights & CAP_GRANT)) { denied++; return CAP_NONE; }
    /* 关键不变量：派生权限必须是父权限的子集，绝不能放大 */
    if (rights & ~caps[slot].rights) { denied++; return CAP_NONE; }
    return alloc(caps[slot].object_id, rights);
}

uint32_t cap_revoke(uint32_t handle)
{
    uint32_t slot = decode(handle);
    if (slot == CAP_SLOTS) { denied++; return 0; }
    caps[slot].tag = 0;              /* tag 作废：旧 handle 永久失效 */
    caps[slot].object_id = 0;
    caps[slot].rights = 0;
    if (live) live--;
    return 1;
}

uint32_t cap_check(uint32_t handle, uint32_t need)
{
    uint32_t slot = decode(handle);
    if (slot == CAP_SLOTS) { denied++; return 0; }
    if ((caps[slot].rights & need) != need) { denied++; return 0; }
    return 1;
}

uint32_t cap_object_id(uint32_t handle)
{
    uint32_t slot = decode(handle);
    return slot == CAP_SLOTS ? 0 : caps[slot].object_id;
}

uint32_t cap_rights(uint32_t handle)
{
    uint32_t slot = decode(handle);
    return slot == CAP_SLOTS ? 0 : caps[slot].rights;
}

uint32_t cap_live_count(void)   { return live; }
uint32_t cap_denied_count(void) { return denied; }

/* 状态指纹：与 replay.c 的 shadow_digest() 同口径。
 * 槽 0 也参与（恒为空槽），保证"槽位顺序"本身影响指纹。 */
uint32_t cap_state_digest(void)
{
    uint32_t h = fnv1a_init();
    for (uint32_t i = 0; i < CAP_SLOTS; i++) {
        h = fnv1a_step(h, caps[i].tag ? 1u : 0u);   /* live */
        h = fnv1a_step(h, caps[i].tag);
        h = fnv1a_step(h, caps[i].object_id);
        h = fnv1a_step(h, caps[i].rights);
    }
    return h;
}
