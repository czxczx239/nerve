/* nerve - 32 位 Multiboot 内核链接脚本
 * .multiboot 头必须在输出文件前 8KB，且在 .text 开头 */
ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

SECTIONS
{
    . = 1M;

    .text : ALIGN(4K)
    {
        KEEP(*(.multiboot))
        *(.text .text.*)
    }

    .rodata : ALIGN(4K)
    {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4K)
    {
        *(.data .data.*)
    }

    /* 用户态程序独占一个 4KB 页，便于分页单独设为 User 权限（Ring3 取指） */
    .user : ALIGN(4K)
    {
        _user_start = .;
        *(.user .user.*)
        _user_end = .;
    }

    .bss : ALIGN(4K)
    {
        *(COMMON)
        *(.bss .bss.*)
        _kernel_end = .;
        . += 16384;                 /* 16KB 栈空间 */
        _stack_top = .;
    }

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
    }
}
