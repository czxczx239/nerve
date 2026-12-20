/* nerve - Multiboot v1 引导入口
 * magic=0x1BADB002, flags=0x0, checksum=-(magic+flags)，依据 GNU Multiboot 规范 */
.set MULTIBOOT_MAGIC, 0x1BADB002
.set MULTIBOOT_FLAGS, 0x0
.set MULTIBOOT_CHECKSUM, -(MULTIBOOT_MAGIC + MULTIBOOT_FLAGS)

.section .multiboot
.align 4
.long MULTIBOOT_MAGIC
.long MULTIBOOT_FLAGS
.long MULTIBOOT_CHECKSUM

/* 引导栈顶由链接脚本 _stack_top 提供（16KB .bss） */
.section .text
.global _start
.type _start, @function
_start:
    /* GRUB 进入时：EAX=0x2BADB002, EBX=multiboot_info 物理地址 */
    mov $_stack_top, %esp
    and $-16, %esp
    push %ebx
    push %eax
    call kmain

    cli
1:
    hlt
    jmp 1b
.size _start, . - _start
