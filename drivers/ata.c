/* nerve v0.8.0 - ATA PIO 模式驱动（LBA28 读写）
 * 轮询方式（不依赖 IRQ14），依据 OSDev Wiki <ATA_PIO_Mode>。
 * 读部分移植自已验证的 aster-kernel；写部分为 v0.8.0 新增。 */
#include <ata.h>
#include <io.h>
#include <printk.h>

#define ATA_DATA       0x1F0u
#define ATA_SECCOUNT   0x1F2u
#define ATA_LBA_LO     0x1F3u
#define ATA_LBA_MID    0x1F4u
#define ATA_LBA_HI     0x1F5u
#define ATA_DRIVE      0x1F6u
#define ATA_STATUS     0x1F7u
#define ATA_COMMAND    0x1F7u
#define ATA_ALTSTATUS  0x3F6u
#define ATA_DEVCTRL    0x3F6u

#define ATA_SR_ERR  0x01u
#define ATA_SR_DRQ  0x08u
#define ATA_SR_DF   0x20u
#define ATA_SR_RDY  0x40u
#define ATA_SR_BSY  0x80u

#define ATA_CMD_IDENTIFY   0xECu
#define ATA_CMD_READ_PIO   0x20u   /* READ SECTORS, LBA28 */
#define ATA_CMD_WRITE_PIO  0x30u   /* WRITE SECTORS, LBA28 */

static int ata_present = 0;

/* 400ns 延迟：选盘后读 Alternate Status 15 次（OSDev 推荐），只用最后一次 */
static uint8_t ata_poll_delay(void)
{
    uint8_t s = 0;
    for (int i = 0; i < 15; i++) s = inb(ATA_ALTSTATUS);
    return s;
}

/* 等待 BSY 清除，然后等 DRQ 置位（或 ERR/DF）。0=就绪，负=错误 */
static int ata_wait_drq(void)
{
    uint8_t s;
    uint32_t guard = 0;

    do {
        s = inb(ATA_STATUS);
        if (++guard > 2000000u) return -1;
    } while (s & ATA_SR_BSY);

    guard = 0;
    while (!(s & ATA_SR_DRQ)) {
        if (s & (ATA_SR_ERR | ATA_SR_DF)) {
            printk("[ATA] wait_drq: ERR/DF status=%x\n", s);
            return -2;
        }
        s = inb(ATA_STATUS);
        if (++guard > 2000000u) {
            printk("[ATA] wait_drq: timeout, status=%x\n", s);
            return -3;
        }
    }
    return 0;
}


/* 传输结束后的 400ns 延迟（OSDev: "give the drive a 400ns delay to reset
 * its DRQ bit"）。少了这一步，紧接着的【写】命令会因为 DRQ 还挂着而被
 * 设备忽略——表现就是 DRQ 永远不来。 */
static void ata_settle(void)
{
    for (int i = 0; i < 5; i++) (void)inb(ATA_ALTSTATUS);
}

/* 发命令前的就绪检查：BSY 与 DRQ 都必须是 0（OSDev 的轮询模板要求）。 */
static int ata_ready(void)
{
    uint32_t guard = 0;
    for (;;) {
        uint8_t s = inb(ATA_STATUS);
        if (!(s & (ATA_SR_BSY | ATA_SR_DRQ))) return 0;
        if (++guard > 2000000u) return -1;
    }
}

/* Cache Flush（0xE7）：OSDev 要求每次写命令后刷新硬件写缓存，
 * 否则后续写命令可能"静默失败"。 */
static void ata_flush_cache(void)
{
    uint32_t guard = 0;
    outb(ATA_COMMAND, 0xE7u);
    while (inb(ATA_STATUS) & ATA_SR_BSY) {
        if (++guard > 2000000u) return;
    }
    ata_settle();
}

int ata_init(void)
{
    uint8_t s;

    outb(ATA_DEVCTRL, 0x00);
    io_wait();

    outb(ATA_DRIVE, 0xE0);
    uint8_t st = ata_poll_delay();

    if (st == 0) { ata_present = 0; return 0; }

    outb(ATA_SECCOUNT, 0);
    outb(ATA_LBA_LO, 0);
    outb(ATA_LBA_MID, 0);
    outb(ATA_LBA_HI, 0);
    outb(ATA_COMMAND, ATA_CMD_IDENTIFY);

    s = inb(ATA_STATUS);
    if (s == 0) { ata_present = 0; return 0; }

    uint32_t guard = 0;
    while (s & ATA_SR_BSY) {
        s = inb(ATA_STATUS);
        if (++guard > 50000000u) { ata_present = 0; return 0; }
    }

    if (inb(ATA_LBA_MID) != 0 || inb(ATA_LBA_HI) != 0) {
        ata_present = 0;   /* ATAPI，不是 ATA 硬盘 */
        return 0;
    }

    if (ata_wait_drq() < 0) { ata_present = 0; return 0; }

    for (int i = 0; i < 256; i++) (void)inw(ATA_DATA);   /* IDENTIFY 数据丢弃 */

    ata_present = 1;
    return 1;
}

int ata_read_sectors(uint32_t lba, uint8_t count, void *buf)
{
    if (!ata_present) return -10;
    if (count == 0 || !buf) return -11;
    if (lba > 0x0FFFFFFFu) return -12;

    /* 寄存器顺序按 OSDev Wiki <ATA_PIO_Mode>（读写一致）：
     * Drive/Head -> SECCOUNT -> LBAlo -> LBAmid -> LBAhi -> Command。
     * 先选设备再填 LBA，最后发命令。 */
    if (ata_ready() != 0) return -13;   /* BSY/DRQ 未清 -> 设备还在忙 */
    outb(ATA_DRIVE, 0xE0u | ((lba >> 24) & 0x0Fu));
    (void)ata_poll_delay();
    outb(ATA_SECCOUNT, count);
    outb(ATA_LBA_LO,  (uint8_t)(lba & 0xFFu));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFFu));
    outb(ATA_LBA_HI,  (uint8_t)((lba >> 16) & 0xFFu));
    outb(ATA_COMMAND, ATA_CMD_READ_PIO);

    uint16_t *dst = (uint16_t *)buf;
    for (uint8_t sec = 0; sec < count; sec++) {
        if (ata_wait_drq() < 0) return -20 - (int)sec;
        for (int i = 0; i < 256; i++) dst[i] = inw(ATA_DATA);
        dst += 256;
    }
    ata_settle();   /* 让设备清掉 DRQ，下一条命令才不会被忽略 */
    return 0;
}

int ata_write_sectors(uint32_t lba, uint8_t count, const void *buf)
{
    if (!ata_present) return -10;
    if (count == 0 || !buf) return -11;
    if (lba > 0x0FFFFFFFu) return -12;

    /* 顺序同读：Drive/Head -> SECCOUNT -> LBA -> Command */
    if (ata_ready() != 0) return -13;   /* BSY/DRQ 未清 -> 设备还在忙 */
    outb(ATA_DRIVE, 0xE0u | ((lba >> 24) & 0x0Fu));
    (void)ata_poll_delay();
    outb(ATA_SECCOUNT, count);
    outb(ATA_LBA_LO,  (uint8_t)(lba & 0xFFu));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFFu));
    outb(ATA_LBA_HI,  (uint8_t)((lba >> 16) & 0xFFu));
    outb(ATA_COMMAND, ATA_CMD_WRITE_PIO);

    const uint16_t *src = (const uint16_t *)buf;
    for (uint8_t sec = 0; sec < count; sec++) {
        int rc = ata_wait_drq();
        if (rc < 0) {
            printk("[ATA] write sec=%d rc=%d status=%x\n", sec, rc, inb(ATA_STATUS));
            return -30 - (int)sec;
        }
        /* OSDev: 写 PIO 不要用 REP OUTSW，每个 word 之间要有微小延迟
         * （等价于 jmp $+2）——这里用一个端口读充当该延迟。 */
        for (int i = 0; i < 256; i++) {
            outw(ATA_DATA, src[i]);
            (void)inb(ATA_ALTSTATUS);
        }
        src += 256;
    }
    ata_settle();
    ata_flush_cache();   /* 刷新硬件写缓存，否则后续写可能静默失败 */
    return 0;
}

int ata_is_present(void) { return ata_present; }
