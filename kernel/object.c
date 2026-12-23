#include <object.h>
#include <string.h>

/* 静态对象表：两个对象，无堆分配。 */
static object_t objects[OBJ_COUNT] = {
    { OID_SERIAL,  OBJ_SERIAL,  "/dev/serial0", 0 },
    { OID_COUNTER, OBJ_COUNTER, "/dev/counter", 0 }
};

static uint32_t path_resolves = 0;

void object_init(void)
{
    objects[0].value = 0;
    objects[1].value = 0;
    path_resolves = 0;
}

object_t *object_by_id(uint32_t id)
{
    for (uint32_t i = 0; i < OBJ_COUNT; i++) {
        if (objects[i].id == id) return &objects[i];
    }
    return 0;
}

/* ---- 外部兼容皮：把 Unix 风格路径映射到对象 ID ----
 * 关键：这只是"翻译层"，返回的是 ID，之后仍必须走能力句柄才能访问。
 * 内核核心 object_by_id 从不认路径——路径不是 nerve 的命名方式。 */
uint32_t object_path_resolve(const char *path)
{
    if (!path) return 0;
    for (uint32_t i = 0; i < OBJ_COUNT; i++) {
        const char *p = objects[i].compat_path;
        uint32_t a = 0, b = 0;
        while (p[a]) a++;
        while (path[b]) b++;
        if (a == b) {
            uint32_t j = 0;
            while (j < a && p[j] == path[j]) j++;
            if (j == a) {
                path_resolves++;
                return objects[i].id;
            }
        }
    }
    return 0;
}

uint32_t object_path_resolves(void) { return path_resolves; }

const char *object_path_of(uint32_t id)
{
    for (uint32_t i = 0; i < OBJ_COUNT; i++) {
        if (objects[i].id == id) return objects[i].compat_path;
    }
    return 0;
}
