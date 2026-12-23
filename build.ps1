# nerve - 基于 LLVM (clang + lld) 的 freestanding i386 构建脚本
# 用法: powershell -ExecutionPolicy Bypass -File build.ps1 [-Run]
param([switch]$Run)

$ErrorActionPreference = "Stop"
$Root  = $PSScriptRoot
$LLVM  = "C:\Program Files\LLVM\bin"
$CLANG = "$LLVM\clang.exe"
$LLD   = "$LLVM\ld.lld.exe"
$READOBJ = "$LLVM\llvm-readobj.exe"
$QEMU  = "C:\Program Files\QEMU\qemu-system-i386.exe"
$Out   = Join-Path $Root "build"
New-Item -ItemType Directory -Force -Path $Out | Out-Null

$CFLAGS = @(
  "-target","i686-elf", "-m32", "-ffreestanding", "-fno-builtin",
  "-fno-stack-protector", "-fno-pic", "-fno-pie", "-mno-sse", "-mno-mmx",
  "-Wall", "-Wextra", "-O2",
  "-I$Root\include","-I$Root\drivers","-I$Root\kernel","-I$Root\arch","-I$Root\fs"
)

$Sources = @(
  "boot\boot.S","arch\gdt.S","arch\isr.S","arch\user.S",
  "arch\gdt.c","arch\idt.c","arch\pic.c","arch\pit.c","arch\tss.c",
  "drivers\vga.c","drivers\serial.c","drivers\keyboard.c","drivers\ata.c",
  "kernel\printk.c","kernel\exception.c","kernel\event.c",
  "kernel\pmm.c","kernel\paging.c","kernel\object.c","kernel\capability.c",
  "fs\fat12.c","kernel\replay.c","kernel\userland.c","kernel\kernel.c"
)

$Objects = @()
foreach ($src in $Sources) {
  $obj = Join-Path $Out (($src -replace '[\\/]','_' -replace '\.(c|S)$','') + "_" + ($src -replace '.*\.','') + ".o")
  Write-Host "  CC  $src"
  & $CLANG @CFLAGS -c (Join-Path $Root $src) -o $obj
  if ($LASTEXITCODE -ne 0) { throw "编译失败: $src" }
  $Objects += $obj
}

Write-Host "  LD  nerve.elf"
$ElfPath = Join-Path $Out "nerve.elf"
$LDFlags = @(
  "-target","i686-elf","-m32","-ffreestanding","-nostdlib","-fuse-ld=lld",
  "-Wl,-T,$Root\linker.ld", "-Wl,-z,max-page-size=0x1000",
  "-o", $ElfPath
)
& $CLANG @LDFlags @Objects
if ($LASTEXITCODE -ne 0) { throw "链接失败" }

Write-Host "  产物: $ElfPath"
Write-Host "=== Multiboot 头校验 ==="
& $READOBJ --sections $ElfPath | Select-String -Pattern "multiboot" | ForEach-Object { Write-Host $_.Line }

if ($Run) {
  Write-Host "=== QEMU 启动 ==="
  & $QEMU -kernel $ElfPath -serial stdio -no-reboot
}
