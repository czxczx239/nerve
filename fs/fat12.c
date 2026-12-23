/* nerve v0.8.0 - FAT12 文件系统（读 + 写）
 * 依据 OSDev Wiki <FAT> Programming Guide (FAT12/FAT16)。
 * 只按 LBA0 起的一个 FAT12 卷处理（QEMU 挂 raw 镜像，无分区表）。
 * 读部分移植自已验证的 aster-kernel；写支持为 v0.8.0 新增。 */
#include <fat12.h>
#include <ata.h>
#include <printk.h>
#include <string.h>

static uint16_t g_bytes_per_sector;
static uint8_t  g_sectors_per_cluster;
static uint16_t g_reserved_sectors;
static uint8_t  g_num_fats;
static uint16_t g_root_entries;
static uint16_t g_sectors_per_fat;
static uint32_t g_fat_lba;
static uint32_t g_root_dir_lba;
static uint32_t g_data_lba;
static int      g_mounted = 0;

static uint8_t sector_buf[512];
static uint8_t fat_buf[512];
static uint32_t fat_buf_lba = 0xFFFFFFFFu;

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)((v >> 24) & 0xFF);
}

int fat12_init(void)
{
    if (!ata_is_present()) return -1;
    if (ata_read_sectors(0, 1, sector_buf) != 0) return -2;

    g_bytes_per_sector   = rd16(sector_buf + 11);
    g_sectors_per_cluster = sector_buf[13];
    g_reserved_sectors   = rd16(sector_buf + 14);
    g_num_fats           = sector_buf[16];
    g_root_entries       = rd16(sector_buf + 17);
    g_sectors_per_fat    = rd16(sector_buf + 22);

    if (g_bytes_per_sector != 512) return -3;
    if (!g_sectors_per_cluster || !g_sectors_per_fat || !g_root_entries) return -4;

    uint16_t total16 = rd16(sector_buf + 19);
    uint32_t total_sectors = total16 ? total16 : rd32(sector_buf + 32);
    uint32_t root_dir_sectors = ((uint32_t)g_root_entries * 32 + g_bytes_per_sector - 1)
                                / g_bytes_per_sector;
    uint32_t data_sectors = total_sectors -
        (g_reserved_sectors + (uint32_t)g_num_fats * g_sectors_per_fat + root_dir_sectors);
    uint32_t total_clusters = data_sectors / g_sectors_per_cluster;
    if (total_clusters >= 4085) return -5;      /* 不是 FAT12 */

    g_fat_lba      = g_reserved_sectors;
    g_root_dir_lba = g_reserved_sectors + (uint32_t)g_num_fats * g_sectors_per_fat;
    g_data_lba     = g_root_dir_lba + root_dir_sectors;
    fat_buf_lba    = 0xFFFFFFFFu;
    g_mounted = 1;
    return 0;
}

static int fat_load_sector(uint32_t fat_lba)
{
    if (fat_buf_lba == fat_lba) return 0;
    if (ata_read_sectors(fat_lba, 1, fat_buf) != 0) return -1;
    fat_buf_lba = fat_lba;
    return 0;
}

/* 取簇 cluster 的下一簇。返回下一簇号，0xFF8+=链尾，负=错误 */
static int fat12_next(uint16_t cluster)
{
    uint32_t fat_offset = cluster + (cluster / 2);
    uint32_t fat_sector = g_fat_lba + fat_offset / g_bytes_per_sector;
    uint32_t ent_offset = fat_offset % g_bytes_per_sector;

    uint8_t pair[2];
    if (ent_offset + 1 < g_bytes_per_sector) {
        if (fat_load_sector(fat_sector) != 0) return -1;
        pair[0] = fat_buf[ent_offset];
        pair[1] = fat_buf[ent_offset + 1];
    } else {
        if (fat_load_sector(fat_sector) != 0) return -1;
        pair[0] = fat_buf[ent_offset];
        if (fat_load_sector(fat_sector + 1) != 0) return -1;
        pair[1] = fat_buf[0];
    }
    uint16_t value = (uint16_t)(pair[0] | ((uint16_t)pair[1] << 8));
    return (cluster & 1) ? (int)(value >> 4) : (int)(value & 0x0FFFu);
}

/* ---- 写支持（v0.8.0 新增） ---- */

/* 把修改过的 FAT 扇区写回磁盘的【所有 FAT 副本】 */
static int fat_flush(void)
{
    if (fat_buf_lba == 0xFFFFFFFFu) return 0;
    uint32_t sec = fat_buf_lba - g_fat_lba;
    for (uint32_t f = 0; f < g_num_fats; f++) {
        uint32_t lba = g_fat_lba + f * g_sectors_per_fat + sec;
        if (ata_write_sectors(lba, 1, fat_buf) != 0) return -1;
    }
    return 0;
}

/* 设置簇的 FAT 项（12 位）。改完立即写回——保持 fat_buf 与磁盘一致，
 * 避免后续读别的 FAT 扇区时把未落盘的修改顶掉。 */
static int fat12_set(uint16_t cluster, uint16_t value)
{
    uint32_t fat_offset = cluster + (cluster / 2);
    uint32_t fat_sector = g_fat_lba + fat_offset / g_bytes_per_sector;
    uint32_t ent_offset = fat_offset % g_bytes_per_sector;

    if (fat_load_sector(fat_sector) != 0) return -1;
    if (ent_offset + 1 < g_bytes_per_sector) {
        uint16_t old = (uint16_t)(fat_buf[ent_offset] | ((uint16_t)fat_buf[ent_offset + 1] << 8));
        uint16_t nv;
        if (cluster & 1) nv = (uint16_t)((old & 0x000F) | ((value & 0x0FFF) << 4));
        else            nv = (uint16_t)((old & 0xF000) | (value & 0x0FFF));
        fat_buf[ent_offset] = (uint8_t)(nv & 0xFF);
        fat_buf[ent_offset + 1] = (uint8_t)(nv >> 8);
    } else {
        /* 12 位项跨扇区边界：需要读改写相邻两个扇区——本版本不覆盖
         * 这种边界情况（日志文件通常不超过一个 FAT 扇区的簇范围）。 */
        return -2;
    }
    int rc = fat_flush();
    if (rc != 0) printk("[FAT12] fat_flush failed rc=%d\n", rc);
    return rc;
}

/* 分配一个空闲簇（FAT 项为 0）。返回簇号，负=错误 */
static int fat12_alloc_cluster(void)
{
    uint32_t total_clusters = (2880u - (g_reserved_sectors +
        (uint32_t)g_num_fats * g_sectors_per_fat + 14u)) / g_sectors_per_cluster;
    for (uint32_t cl = 2; cl < total_clusters; cl++) {
        uint32_t fat_offset = cl + (cl / 2);
        uint32_t fat_sector = g_fat_lba + fat_offset / g_bytes_per_sector;
        uint32_t ent_offset = fat_offset % g_bytes_per_sector;
        if (fat_load_sector(fat_sector) != 0) return -1;
        uint16_t value;
        if (ent_offset + 1 < g_bytes_per_sector) {
            value = (uint16_t)(fat_buf[ent_offset] | ((uint16_t)fat_buf[ent_offset + 1] << 8));
            value = (cl & 1) ? (uint16_t)(value >> 4) : (uint16_t)(value & 0x0FFF);
        } else {
            value = 0xFFFF;   /* 跨界处保守视为占用 */
        }
        if (value == 0) {
            int rc = fat12_set((uint16_t)cl, 0xFFF);
            if (rc != 0) { printk("[FAT12] fat12_set(%d) failed rc=%d\n", cl, rc); return -2; }
            return (int)cl;
        }
    }
    return -3;   /* 磁盘满 */
}

/* 把目录项的 firstCluster 与 size 写回磁盘 */
static int fat12_update_dir(fat12_file_t *file)
{
    uint8_t buf[512];
    if (ata_read_sectors(file->dir_lba, 1, buf) != 0) return -1;
    uint8_t *e = buf + file->dir_index * 32;
    wr16(e + 20, 0);                          /* first cluster high（FAT12 = 0） */
    wr16(e + 26, file->first_cluster);
    wr32(e + 28, file->size);
    return ata_write_sectors(file->dir_lba, 1, buf);
}

int fat12_create(const char *name11, fat12_file_t *out)
{
    if (!g_mounted || !name11 || !out) return -1;

    uint32_t entries_per_sector = g_bytes_per_sector / 32;
    for (uint32_t done = 0; done < g_root_entries; ) {
        uint32_t lba = g_root_dir_lba + done / entries_per_sector;
        if (ata_read_sectors(lba, 1, sector_buf) != 0) return -2;
        uint32_t in_sec = done % entries_per_sector;
        for (uint32_t j = in_sec; j < entries_per_sector && done < g_root_entries; j++, done++) {
            uint8_t *e = sector_buf + j * 32;
            if (e[0] == 0x00) {
                int cl = fat12_alloc_cluster();
                if (cl < 2) { printk("[FAT12] alloc_cluster failed rc=%d\n", cl); return cl; }
                memset(e, 0, 32);
                memcpy(e, name11, 11);
                e[11] = 0x20;                 /* archive 属性 */
                wr16(e + 20, 0);
                wr16(e + 26, (uint16_t)cl);
                wr32(e + 28, 0);
                if (ata_write_sectors(lba, 1, sector_buf) != 0) return -4;

                out->first_cluster = (uint16_t)cl;
                out->size = 0;
                out->dir_lba = (uint16_t)lba;
                out->dir_index = (uint16_t)j;
                int i, n = 0;
                for (i = 0; i < 8 && name11[i] != ' '; i++) out->name[n++] = (char)name11[i];
                if (name11[8] != ' ') {
                    out->name[n++] = '.';
                    for (i = 8; i < 11 && name11[i] != ' '; i++) out->name[n++] = (char)name11[i];
                }
                out->name[n] = '\0';
                return 0;
            }
        }
    }
    return -5;   /* 根目录已满 */
}

int fat12_write(fat12_file_t *file, const void *buf, uint32_t len)
{
    if (!g_mounted || !file || !buf) return -1;

    const uint8_t *src = (const uint8_t *)buf;
    uint32_t written = 0;
    uint32_t chunk = (uint32_t)g_sectors_per_cluster * g_bytes_per_sector;
    uint16_t cluster = file->first_cluster;
    uint32_t pos_in_cluster = 0;
    uint8_t sbuf[512];

    while (written < len) {
        if (pos_in_cluster == chunk) {
            int next = fat12_next(cluster);
            if (next < 0) return -2;
            if (next >= 0xFF8) {
                /* 链尾：接一个新簇 */
                int nc = fat12_alloc_cluster();
                if (nc < 2) return -3;
                if (fat12_set(cluster, (uint16_t)nc) != 0) return -4;
                next = nc;
            }
            cluster = (uint16_t)next;
            pos_in_cluster = 0;
        }

        uint32_t n = len - written;
        if (n > g_bytes_per_sector) n = g_bytes_per_sector;
        if (n > chunk - pos_in_cluster) n = chunk - pos_in_cluster;

        memset(sbuf, 0, g_bytes_per_sector);
        memcpy(sbuf, src + written, n);
        uint32_t sec_index = pos_in_cluster / g_bytes_per_sector;
        uint32_t lba = g_data_lba + (uint32_t)(cluster - 2) * g_sectors_per_cluster + sec_index;
        if (ata_write_sectors(lba, 1, sbuf) != 0) return -5;

        written += n;
        pos_in_cluster += n;
    }

    file->size += written;
    if (fat12_update_dir(file) != 0) return -6;
    return (int)written;
}

/* ---- 读部分（移植自已验证实现） ---- */

static void fmt_name(const uint8_t *raw, uint8_t *out)
{
    int i, n = 0;
    for (i = 0; i < 8 && raw[i] != ' '; i++) out[n++] = (char)raw[i];
    if (raw[8] != ' ') {
        out[n++] = '.';
        for (i = 8; i < 11 && raw[i] != ' '; i++) out[n++] = (char)raw[i];
    }
    out[n] = '\0';
}

int fat12_find(const char *name11, fat12_file_t *out)
{
    if (!g_mounted || !name11 || !out) return -1;

    uint32_t entries_per_sector = g_bytes_per_sector / 32;
    uint32_t total_entries = g_root_entries;
    uint32_t done = 0;

    while (done < total_entries) {
        uint32_t lba = g_root_dir_lba + done / entries_per_sector;
        if (ata_read_sectors(lba, 1, sector_buf) != 0) return -2;

        uint32_t in_sec = done % entries_per_sector;
        for (uint32_t j = in_sec; j < entries_per_sector && done < total_entries; j++, done++) {
            const uint8_t *e = sector_buf + j * 32;
            if (e[0] == 0x00) return -3;
            if (e[0] == 0xE5) continue;
            if (e[11] & 0x08) continue;
            if (memcmp((const char *)e, name11, 11) == 0) {
                fmt_name(e, out->name);
                out->size = rd32(e + 28);
                out->first_cluster = rd16(e + 26);
                out->dir_lba = (uint16_t)lba;
                out->dir_index = (uint16_t)j;
                return 0;
            }
        }
    }
    return -4;
}

int fat12_read(const fat12_file_t *file, void *buf, uint32_t max)
{
    if (!g_mounted || !file || !buf) return -1;
    uint32_t want = file->size < max ? file->size : max;
    uint8_t *dst = (uint8_t *)buf;
    uint32_t written = 0;
    uint16_t cluster = file->first_cluster;
    uint32_t guard = 0;

    while (written < want && cluster >= 2 && cluster < 0xFF8u) {
        uint32_t lba = g_data_lba + (uint32_t)(cluster - 2) * g_sectors_per_cluster;
        uint32_t chunk = (uint32_t)g_sectors_per_cluster * g_bytes_per_sector;
        if (chunk > want - written) chunk = want - written;

        uint32_t sec = 0;
        uint32_t remain = chunk;
        while (remain > 0) {
            if (ata_read_sectors(lba + sec, 1, sector_buf) != 0) return -2;
            uint32_t c = remain < g_bytes_per_sector ? remain : g_bytes_per_sector;
            memcpy(dst + written, sector_buf, c);
            written += c;
            remain -= c;
            sec++;
        }

        int next = fat12_next(cluster);
        if (next < 0) return -3;
        cluster = (uint16_t)next;
        if (++guard > 100000u) return -4;
    }
    return (int)written;
}

void fat12_dump_info(void)
{
    if (!g_mounted) { printk("[FAT12] not mounted\n"); return; }
    printk("[FAT12] mounted: bps=%d spc=%d reserved=%d fats=%d rootentries=%d spfat=%d\n",
           g_bytes_per_sector, g_sectors_per_cluster, g_reserved_sectors,
           g_num_fats, g_root_entries, g_sectors_per_fat);
    printk("[FAT12] fat_lba=%d root_lba=%d data_lba=%d\n",
           g_fat_lba, g_root_dir_lba, g_data_lba);
}
