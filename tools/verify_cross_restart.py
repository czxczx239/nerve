"""nerve v0.8.0 跨重启重放验证：两次 QEMU 运行，同一个 FAT12 磁盘镜像。

第一次运行：用户程序跑完 -> 's' 把事件日志写进 FAT12 的 NERVE.LOG
第二次运行：全新实例 -> 启动时自动读回 NERVE.LOG -> 重放 -> 与落盘的指纹比对
"""
import subprocess
import socket
import time
import threading
import sys
import re
import os

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
DISK = r"D:\Projects\nerve\build\disk.img"
PORT = 44861


def run_qemu(port, keys=(), wait=4.0, after=1.2):
    log = []
    proc = subprocess.Popen(
        [QEMU, "-kernel", ELF, "-m", "128", "-serial", "stdio", "-no-reboot",
         "-display", "none",
         "-hda", DISK,
         "-monitor", f"tcp:127.0.0.1:{port},server=on,wait=off"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", bufsize=1)

    def reader():
        # 按块读而不是按行读：内核可能输出不带换行的片段（例如重放时
        # 写串口的原始字节），逐行读会在半行上卡住，导致后续输出丢失。
        while True:
            chunk = proc.stdout.read(4096)
            if not chunk:
                break
            log.append(chunk)

    reader_thread = threading.Thread(target=reader, daemon=True)
    reader_thread.start()
    time.sleep(wait)
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=2)
        s.settimeout(0.3)
        for k in keys:
            s.sendall(f"sendkey {k}\n".encode())
            time.sleep(0.6)
        time.sleep(after)
        s.sendall(b"quit\n")
        s.close()
    except Exception as exc:
        print(f"[warn] monitor: {exc}")
    try:
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        proc.kill()
    # 等 reader 线程把管道里的剩余字节取干净再读 log——
    # 否则 quit 之后立刻读会丢掉尾部输出（内核其实早就跑完了）。
    reader_thread.join(timeout=3)
    time.sleep(0.3)
    return "".join(log)


def main():
    if not os.path.exists(DISK):
        print("[FAIL] missing disk image:", DISK)
        return 1

    print("=== run #1: save the event log to FAT12 ===")
    t1 = run_qemu(PORT, keys=["s"], wait=4.0, after=1.5)
    for l in t1.splitlines():
        if "[disk]" in l or "FAT12" in l or "ATA" in l:
            print("  " + l)

    print("\n=== run #2: fresh instance, replay from disk ===")
    t2 = run_qemu(PORT + 1, keys=[], wait=16.0, after=4.0)
    for l in t2.splitlines():
        if "[disk]" in l or "[replay]" in l or "FAT12" in l:
            print("  " + l)

    saved = "[disk] saved" in t1
    loaded = "[disk] loaded" in t2
    replay_ok = "REPLAY OK" in t2
    across = "replay across restart" in t2
    no_panic = "NERVE PANIC" not in t2

    checks = {
        "run1 saved log to FAT12": saved,
        "run2 loaded log from disk": loaded,
        "run2 performed cross-restart replay": across,
        "rebuilt state matches original": replay_ok,
        "no panic": no_panic,
    }
    print("\n=== checks ===")
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    passed = sum(1 for v in checks.values() if v)
    print(f"=== {passed}/{len(checks)} PASS ===")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
