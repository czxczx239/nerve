"""nerve 事件驱动内核验证脚本

用 QEMU TCP monitor 精确控制：启动 -> 抓串口 -> 注入按键 -> 检查事件日志 -> 退出。
验证目标：
  1. 启动事件 EVT_BOOT 打印 banner
  2. 定时器事件 EVT_TIMER_TICK 每秒打印 uptime
  3. 键盘事件 EVT_KEYDOWN 把按键转成事件，由事件循环打印
"""
import subprocess
import socket
import time
import threading
import sys

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44701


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
    time.sleep(2.5)  # 等启动 + 至少 2 次定时器事件

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        # 注入几个按键：n e r v e（这些字母映射在 QEMU sendkey 里可靠）
        for k in ["n", "e", "r", "v", "e"]:
            sock.sendall(f"sendkey {k}\n".encode())
            time.sleep(0.4)
        time.sleep(1.0)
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
        "boot event": "nerve v0." in text,   # 版本号升级不破坏此断言
        "event-loop entry": ("Entering event loop" in text or
                             "Entering Ring 3 user program" in text),
        "timer event": "EVT_TIMER_TICK" in text and "uptime=" in text,
        "keyboard event": "EVT_KEYDOWN" in text,
        "keydown delivered": "char=" in text,
    }
    print("=== checks ===")
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
