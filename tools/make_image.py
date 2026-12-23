#!/usr/bin/env python3
"""
nerve - FAT12 磁盘镜像生成器

生成 1.44MB FAT12 卷（裸镜像，LBA0 起是 BPB，无分区表），供 QEMU 以 IDE
硬盘挂载。用法：
    python tools/make_image.py build-llvm/disk.img

默认放入一个测试文件 HELLO.TXT（顺带验证 FAT12 读取）。可用 --add 追加文件：
    python tools/make_image.py build-llvm/disk.img --add USER.ELF path/to/user.elf

FAT12 参数（标准 1.44MB 软盘布局，OSDev Wiki <FAT>）：
    512 B/sector, 1 sector/cluster, 1 reserved, 2 FATs,
    224 root entries, 2880 sectors, 9 sectors/FAT
    root dir sectors = 224*32/512 = 14
    data sectors     = 2880 - 1 - 2*9 - 14 = 2847 -> clusters < 4085 => FAT12
    fat_lba=1, root_lba=19, data_lba=33
"""
import argparse
import struct
import sys

BPS = 512
SPC = 1
RESERVED = 1
NUM_FATS = 2
ROOT_ENTRIES = 224
TOTAL_SECTORS = 2880
SPFAT = 9
BYTES_PER_CLUSTER = BPS * SPC

FAT_LBA = RESERVED
ROOT_LBA = RESERVED + NUM_FATS * SPFAT
ROOT_SECTORS = (ROOT_ENTRIES * 32 + BPS - 1) // BPS
DATA_LBA = ROOT_LBA + ROOT_SECTORS
TOTAL_CLUSTERS = (TOTAL_SECTORS - (RESERVED + NUM_FATS * SPFAT + ROOT_SECTORS)) // SPC


def make_8_3(name):
    """把文件名转成 11 字节 8.3 名（大写、空格填充）"""
    base, _, ext = name.upper().partition('.')
    b = base[:8].ljust(8)
    e = ext[:3].ljust(3)
    return (b + e).encode('ascii')


def build_image(entries):
    img = bytearray(TOTAL_SECTORS * BPS)

    # ---- Boot sector / BPB ----
    bs = img[0:BPS]
    bs[0:3] = b'\xEB\x3C\x90'          # JMP + NOP
    bs[3:11] = b'NERVE   '             # OEM name
    struct.pack_into('<H', bs, 11, BPS)
    bs[13] = SPC
    struct.pack_into('<H', bs, 14, RESERVED)
    bs[16] = NUM_FATS
    struct.pack_into('<H', bs, 17, ROOT_ENTRIES)
    struct.pack_into('<H', bs, 19, TOTAL_SECTORS)
    bs[21] = 0xF0                      # media descriptor (floppy)
    struct.pack_into('<H', bs, 22, SPFAT)
    struct.pack_into('<H', bs, 24, 63) # sectors per track
    struct.pack_into('<H', bs, 26, 16) # number of heads
    bs[38] = 0x29                      # extended boot signature
    struct.pack_into('<I', bs, 39, 0xA5A5A5A5)
    bs[43:54] = b'NERVE VOL  '.ljust(11)
    bs[54:62] = b'FAT12   '
    bs[510] = 0x55
    bs[511] = 0xAA
    img[0:BPS] = bs              # 切片是副本，改完必须写回

    # ---- FAT 表（两份）----
    # FAT[0]=0xFF0 (media, LBA), FAT[1]=0xFFF (EOC)
    fat = bytearray(SPFAT * BPS)
    fat[0] = 0xF0
    fat[1] = 0xFF
    fat[2] = 0xFF
    fat[3] = 0xFF

    def set_fat12(cluster, value):
        off = cluster + cluster // 2      # cluster * 1.5
        if cluster & 1:
            fat[off] = (fat[off] & 0x0F) | ((value & 0x0F) << 4)
            fat[off + 1] = (value >> 4) & 0xFF
        else:
            fat[off] = value & 0xFF
            fat[off + 1] = (fat[off + 1] & 0xF0) | ((value >> 8) & 0x0F)

    def get_fat12(cluster):
        off = cluster + cluster // 2
        val = fat[off] | (fat[off + 1] << 8)
        return (val >> 4) if (cluster & 1) else (val & 0x0FFF)

    # ---- 根目录项 + 写入文件数据 ----
    next_cluster = 2
    root = bytearray(ROOT_SECTORS * BPS)
    entry_idx = 0

    for name11, data in entries:
        if entry_idx >= ROOT_ENTRIES:
            print("root dir full", file=sys.stderr)
            sys.exit(1)
        first = next_cluster
        clusters = []
        pos = 0
        while pos < len(data):
            clusters.append(next_cluster)
            pos += BYTES_PER_CLUSTER
            next_cluster += 1
            if next_cluster >= TOTAL_CLUSTERS:
                print("disk full", file=sys.stderr)
                sys.exit(1)
        for i, cl in enumerate(clusters):
            nxt = clusters[i + 1] if i + 1 < len(clusters) else 0xFFF
            set_fat12(cl, nxt)
            lba = DATA_LBA + (cl - 2) * SPC
            chunk = data[i * BYTES_PER_CLUSTER:(i + 1) * BYTES_PER_CLUSTER]
            img[lba * BPS:lba * BPS + len(chunk)] = chunk

        e = bytearray(32)
        e[0:11] = name11
        e[11] = 0x20                   # archive
        struct.pack_into('<H', e, 20, 0)  # first cluster high (FAT12=0)
        struct.pack_into('<H', e, 26, first)
        struct.pack_into('<I', e, 28, len(data))
        root[entry_idx * 32:(entry_idx + 1) * 32] = e
        entry_idx += 1
        print("  add %-12s size=%d cluster=%d clusters=%d" %
              (name11.decode('ascii'), len(data), first, len(clusters)))

    img[ROOT_LBA * BPS:ROOT_LBA * BPS + len(root)] = root
    for f in range(NUM_FATS):
        img[(FAT_LBA + f * SPFAT) * BPS:(FAT_LBA + f * SPFAT) * BPS + len(fat)] = fat

    # 完整性自检
    assert get_fat12(2) != 0, "FAT chain invalid"
    return bytes(img)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('output')
    ap.add_argument('--add', nargs=2, metavar=('FATNAME', 'HOSTPATH'), action='append',
                    help='添加文件，FATNAME 用 8.3 名如 USER.ELF')
    args = ap.parse_args()

    entries = [(make_8_3('HELLO.TXT'),
                b'Hello from FAT12 on nerve!\r\nThis file was read via ATA PIO.\r\n')]
    for fatname, hostpath in (args.add or []):
        with open(hostpath, 'rb') as f:
            entries.append((make_8_3(fatname), f.read()))

    print("FAT12: bps=%d spc=%d root=%d spfat=%d clusters=%d" %
          (BPS, SPC, ROOT_ENTRIES, SPFAT, TOTAL_CLUSTERS))
    print("  fat_lba=%d root_lba=%d data_lba=%d" % (FAT_LBA, ROOT_LBA, DATA_LBA))
    data = build_image(entries)
    with open(args.output, 'wb') as f:
        f.write(data)
    print("wrote %s (%d bytes)" % (args.output, len(data)))


if __name__ == '__main__':
    main()
