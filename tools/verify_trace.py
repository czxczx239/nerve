"""nerve 事件可观测性验证：注入 'q' dump 最近事件历史。

验证目标：
  1. 事件历史 trace 记录基础事件（BOOT/TIMER/KEYDOWN）
  2. 按 'q' 触发 dump，打印最近 N 条事件
  3. trace 里能看到 EVT_KEYDOWN（刚按的 q 自己）
  4. 事件类型名正确（event_name）
"""
import subprocess
import socket
import time
import threading
import sys
import re

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44703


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
        sock.sendall(b"sendkey q\n")   # 触发 trace dump
        time.sleep(1.2)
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

    seqs = [int(m) for m in re.findall(r"#(\d+) (?:TIMER_TICK|KEYDOWN|BOOT|PAGEFAULT)", text)]
    monotonic = len(seqs) >= 2 and all(seqs[i + 1] == seqs[i] + 1 for i in range(len(seqs) - 1))

    checks = {
        "trace dump triggered": "[trace] last" in text,
        "trace ring full 16": "last 16 events" in text,
        "trace has TIMER_TICK": "TIMER_TICK" in text,
        "trace has KEYDOWN (the q)": "KEYDOWN" in text,
        "seq monotonic": monotonic,
        "event names resolved": "UNKNOWN" not in text,
    }
    print("=== checks ===")
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
