"""nerve 缺页事件链路验证脚本

QEMU TCP monitor 精确控制：启动 -> 注入 't' 键触发缺页 -> 抓串口 -> 检查事件链 -> 退出。
验证目标（nerve v0.2.0 核心范式）：
  1. PMM + 分页初始化成功
  2. 读未映射地址 0x00200000 触发 #PF，但【不 panic】
  3. #PF 同步修复映射读者继续（read OK）
  4. EVT_PAGEFAULT 事件入队，事件循环 handler 观测打印
"""
import subprocess
import socket
import time
import threading
import sys

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44702


def main():
    log = []
    proc = subprocess.Popen(
        [QEMU, "-kernel", ELF, "-m", "128", "-serial", "stdio",
         "-no-reboot", "-display", "none",
         "-monitor", f"tcp:127.0.0.1:{PORT},server=on,wait=off"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", bufsize=1,
    )

    def reader():
        while True:
            line = proc.stdout.readline()
            if not line:
                break
            log.append(line)

    threading.Thread(target=reader, daemon=True).start()
    time.sleep(2.0)

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        sock.sendall(b"sendkey t\n")   # 触发缺页演示
        time.sleep(1.5)
    except Exception as exc:
        print(f"[warn] monitor/key injection: {exc}")
    finally:
        if sock:
            try:
                sock.sendall(b"quit\n")
            except OSError:
                pass
            sock.close()

    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()

    text = "".join(log)
    print(text)

    checks = {
        "PMM ready": "PMM ready" in text,
        "paging ready": "Paging: identity" in text,
        "pagefault triggered": "reading unmapped" in text,
        "read OK (no panic)": "read OK value=" in text,
        "no panic": "NERVE PANIC" not in text,
        "EVT_PAGEFAULT observed": "EVT_PAGEFAULT addr=" in text,
        "demand-mapped count": "demand-mapped=1" in text,
    }
    print("=== checks ===")
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
