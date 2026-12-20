/* GDT 加载桥接：gdt_flush(gdt_ptr) */
.section .text
.global gdt_flush
.type gdt_flush, @function
gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)

    mov $0x10, %ax            /* GDT_KERNEL_DATA */
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss

    ljmp $0x08, $flush_cs     /* GDT_KERNEL_CODE，远跳转刷新 CS */
flush_cs:
    ret
.size gdt_flush, . - gdt_flush
