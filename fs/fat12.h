#ifndef NERVE_FAT12_H
#define NERVE_FAT12_H

#include <types.h>

/* nerve v0.8.0 - FAT12 文件系统（读 + 写）
 * 依据 OSDev Wiki <FAT> Programming Guide：
 *   BPB 偏移：bytes/sector=11, sectors/cluster=13, reserved=14,
 *             numFATs=16, rootEntries=17, totalSectors16=19, sectorsPerFAT=22
 *   根目录项 32 字节：name=0..10, attr=11, firstClusterHi=20..21,
 *                     firstClusterLo=26..27, fileSize=28..31
 *   FAT12 项：offset = cluster + cluster/2; 偶取 value&0xFFF, 奇取 value>>4
 *   簇->LBA：dataStart + (cluster-2)*sectorsPerCluster
 *   >=0xFF8 结束链；0xFF7 坏簇
 *
 * 读部分移植自已验证的 aster-kernel；写支持为 v0.8.0 新增：
 * 建文件、分配簇链、更新 FAT 两份副本与目录项——跨重启重放需要把
 * 事件日志真正写进 FAT12 卷。 */

typedef struct {
    uint8_t  name[12];        /* 8.3 名，已转为主名.扩展名，NUL 结尾 */
    uint32_t size;            /* 文件字节数 */
    uint16_t first_cluster;
    uint16_t dir_lba;         /* 目录项所在扇区（写回时需要） */
    uint16_t dir_index;       /* 扇区内目录项下标 */
} fat12_file_t;

/* 挂载 LBA0 上的 FAT12 卷（读 BPB）。返回 0=成功，负=失败 */
int fat12_init(void);

/* 在根目录按 8.3 名查找文件（如 "HELLO   TXT"，11 字节，空格填充）。
 * 返回 0=找到，负=未找到/错误 */
int fat12_find(const char *name11, fat12_file_t *out);

/* 读整个文件到 buf（调用方保证 >= size 字节）。返回实际字节数，负=错误 */
int fat12_read(const fat12_file_t *file, void *buf, uint32_t max);

/* 在根目录创建（或截断）一个文件。返回 0=成功，负=错误 */
int fat12_create(const char *name11, fat12_file_t *out);

/* 顺序写（追加到文件尾）。自动扩展簇链并更新目录项的 size。
 * 返回写入字节数，负=错误。 */
int fat12_write(fat12_file_t *file, const void *buf, uint32_t len);

/* 打印卷信息（BPB 解析结果），用于验证 */
void fat12_dump_info(void);

#endif
