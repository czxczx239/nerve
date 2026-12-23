"""nerve v0.7.0 能力子系统全量重放验证。

命题：清空真实状态后，只靠事件日志就能把系统重建出来，重建结果与原状态
逐项相同。

QEMU TCP monitor 精确控制：启动 -> 注入 'p'(全量重放) -> 'r'(重放后再对账)
-> 抓串口 -> 退出。

验证目标：
  1. 重放被执行，且重放了日志里的全部能力事件
  2. 重放前后的能力表指纹完全一致（逐槽 live/tag/oid/rights）
  3. 重放前后的有效能力数、counter 值、path_resolves 计数一致
  4. 重放后的【影子指纹】== 重放后的【真实指纹】
  5. 结果为 REPLAY OK
  6. 重放之后系统仍然正常：再对账一次依然 MATCH（状态被重建，不是被破坏）
  7. 全程无 PANIC
"""
import subprocess
import socket
import time
import threading
import sys
import re

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44842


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
    time.sleep(3.5)   # 用户程序跑完能力生命周期 + 事件进入日志

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        sock.sendall(b"sendkey t\n")   # 触发一次缺页：让日志里包含 EVT_PAGEFAULT
        time.sleep(1.0)
        sock.sendall(b"sendkey p\n")   # 全量重放
        time.sleep(1.5)
        sock.sendall(b"sendkey r\n")   # 重放之后再对账一次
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

    m = re.search(r"before : digest=0x([0-9a-f]+) live=(\d+) counter=(\d+) resolves=(\d+) pages=(\d+) faults=(\d+) \(cap=(\d+) pf=(\d+)\)", text)
    before = m.groups() if m else None

    m = re.search(r"after  : digest=0x([0-9a-f]+) live=(\d+) counter=(\d+) resolves=(\d+) pages=(\d+) faults=(\d+)", text)
    after = m.groups() if m else None

    m = re.search(r"shadow : digest=0x([0-9a-f]+) live=(\d+) pages=(\d+) faults=(\d+)", text)
    shadow = m.groups() if m else None

    m = re.search(r"replayed (\d+) capability \+ (\d+) pagefault events", text)
    replayed = int(m.group(1)) if m else -1
    replayed_pf = int(m.group(2)) if m else -1

    result_ok = "REPLAY OK - state rebuilt from the event log" in text

    # reconciliation rows after the replay (the 'r' key) must still be MATCH
    checks_rows = re.findall(r"\[replay\] (MATCH|MISMATCH)\s+cap:0x([0-9a-f]+)/0x([0-9a-f]+)", text)
    last = checks_rows[-1] if checks_rows else None

    checks = {
        "full replay executed": before is not None and after is not None,
        "capability events replayed": replayed >= 6,
        "cap table digest identical": bool(before) and bool(after) and before[0] == after[0],
        "live capability count identical": bool(before) and bool(after) and before[1] == after[1],
        "counter value identical": bool(before) and bool(after) and before[2] == after[2],
        "path resolves identical": bool(before) and bool(after) and before[3] == after[3],
        "physical pages identical": bool(before) and bool(after) and before[4] == after[4],
        "page fault count identical": bool(before) and bool(after) and before[5] == after[5],
        "page faults replayed": replayed_pf >= 1,
        "shadow matches rebuilt state": bool(shadow) and bool(after) and shadow[0] == after[0]
                                          and shadow[2] == after[4] and shadow[3] == after[5],
        "result is REPLAY OK": result_ok,
        "system still consistent after replay": bool(last) and last[0] == "MATCH",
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
