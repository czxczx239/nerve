#ifndef NERVE_HASH_H
#define NERVE_HASH_H

#include <types.h>

/* FNV-1a 32 位：状态指纹的通用累加器。
 *
 * nerve v0.6.0 用它给"影子状态"和"真实状态"算【同一口径】的校验和，
 * 从而可以逐项对比"状态能否由事件流重建"。
 * 参考：Wikipedia《State machine replication》"Auditing and Failure Detection"
 * —— 副本间的状态比对通常就是比对状态校验和。 */

#define FNV1A_OFFSET 0x811c9dc5u
#define FNV1A_PRIME  0x01000193u

static inline uint32_t fnv1a_init(void)
{
    return FNV1A_OFFSET;
}

/* 把一个 32 位字按 4 个字节混入指纹 */
static inline uint32_t fnv1a_step(uint32_t h, uint32_t v)
{
    h ^= (v & 0xFFu);         h *= FNV1A_PRIME;
    h ^= ((v >> 8) & 0xFFu);  h *= FNV1A_PRIME;
    h ^= ((v >> 16) & 0xFFu); h *= FNV1A_PRIME;
    h ^= ((v >> 24) & 0xFFu); h *= FNV1A_PRIME;
    return h;
}

#endif
