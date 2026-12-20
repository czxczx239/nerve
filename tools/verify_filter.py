"""nerve v0.4.0 订阅增强验证：多订阅者 / 优先级 / 过滤 / EVT_ALL / 丰富载荷。

QEMU TCP monitor 精确控制：启动 -> 注入按键 -> 抓串口 -> 检查的事件链 -> 退出。
验证目标：
  1. 同一 EVT_KEYDOWN 的两个订阅者都被调用（普通 + 高优先级）
  2. 高优先级订阅者(20)在普通订阅者(0)之前执行
  3. 数字键 filter 放行数字、拒绝字母（filtered 计数随按键增长）
  4. EVT_ALL 通配符订阅者审计到所有事件类型（BOOT/TICK/SYSCALL/PING/KEYDOWN）
  5. 事件载荷扩展：PAGEFAULT.err / SYSCALL.arg1 / KEYDOWN.raw_sc 都在
  6. 全程无 PANIC
"""
import subprocess
import socket
import time
import threading
import sys
import re

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44707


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
    time.sleep(3.5)   # 用户程序跑完 + 事件循环处理 + 若干 tick

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        # 'n'=非数字键（应被 filter 拒绝），'5'=数字键（应放行），
        # 't'=触发缺页（验证 PAGEFAULT.err 载荷），'f'=dump 订阅/过滤统计
        for k in ["n", "5", "t", "f"]:
            sock.sendall(f"sendkey {k}\n".encode())
            time.sleep(0.5)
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

    # 高优先级(20)行 是否出现在普通(0)行之前（针对数字键 '5'）
    # 找第一次出现 [sub prio=20] 与紧随其后的 EVT_KEYDOWN 的位置
    prio_pos = text.find("[sub prio=20]")
    base_pos = text.find("[event] EVT_KEYDOWN", prio_pos if prio_pos >= 0 else 0)
    order_ok = prio_pos >= 0 and base_pos > prio_pos

    # filtered 计数 > 0（'n' 等非数字键被数字 filter 拒绝）
    m = re.search(r"filtered=(\d+)", text)
    filtered_n = int(m.group(1)) if m else -1

    # EVT_ALL 审计行：各类别计数
    audit_line = re.search(r"EVT_ALL audit: total=(\d+).*?BOOT=(\d+).*?TICK=(\d+).*?KEYDN=(\d+).*?SC=(\d+).*?PING=(\d+)", text)
    audit_total = int(audit_line.group(1)) if audit_line else -1
    audit_sc = int(audit_line.group(5)) if audit_line else -1
    audit_ping = int(audit_line.group(6)) if audit_line else -1

    checks = {
        "multi-subscriber (prio=20 fired)": "[sub prio=20]" in text,
        "priority order (20 before 0)": order_ok,
        "filter rejected non-digit": filtered_n > 0,
        "filter accepted digit": "digit '5' accepted" in text or "[sub prio=20] digit" in text,
        "EVT_ALL audit active": "EVT_ALL audit: total=" in text and audit_total > 0,
        "audit saw SYSCALL (Ring3)": audit_sc >= 5,
        "audit saw USER_PING (Ring3)": audit_ping >= 1,
        "rich payload PAGEFAULT.err": "EVT_PAGEFAULT addr=" in text and "err=" in text,
        "rich payload SYSCALL.arg1": "EVT_SYSCALL call=" in text and "arg1=" in text,
        "rich payload KEYDOWN.raw_sc": "raw_sc=" in text,
        "no panic": "NERVE PANIC" not in text,
    }
    print("=== checks ===")
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    passed = sum(1 for v in checks.values() if v)
    print(f"=== {passed}/{len(checks)} PASS ===")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
