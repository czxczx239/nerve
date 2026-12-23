#ifndef NERVE_ATA_H
#define NERVE_ATA_H

#include <types.h>

/* nerve v0.8.0 - ATA PIO 模式驱动（LBA28 读写）
 * 依据 OSDev Wiki <ATA_PIO_Mode>：
 *   Primary bus I/O base 0x1F0..0x1F7, control 0x3F6
 *   Data=+0, SecCount=+2, LBAlo=+3, LBAmid=+4, LBAhi=+5,
 *   Drive/Head=+6, Status=+7(读)/Command=+7(写)
 *   LBA28: Drive/Head = 0xE0 | (drive<<4) | ((lba>>24)&0x0F)
 *   READ SECTORS = 0x20, WRITE SECTORS = 0x30
 *   状态位 BSY=0x80 DRQ=0x08 ERR=0x01 DF=0x20
 *   每扇区 256 个 16-bit word = 512 字节
 *
 * 读部分移植自已验证的 aster-kernel；写部分为 v0.8.0 新增——
 * 跨重启重放需要把事件日志落盘。 */

/* 检测并初始化 Primary master。返回 1=检测到 ATA 硬盘，0=无盘/是 ATAPI */
int ata_init(void);

/* LBA28 读 count 个扇区（count<=255）到 buf。返回 0=成功，负=失败 */
int ata_read_sectors(uint32_t lba, uint8_t count, void *buf);

/* LBA28 写 count 个扇区。返回 0=成功，负=失败 */
int ata_write_sectors(uint32_t lba, uint8_t count, const void *buf);

/* 是否已检测到 ATA 硬盘 */
int ata_is_present(void);

#endif
