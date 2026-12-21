"""nerve v0.6.0 可重放内核验证：事件日志 + 影子状态对账。

命题：系统状态应当可以由事件流完全重建（state = fold(events)）。
做法：影子状态纯由事件流 fold 出来，与真实内核状态按同一口径算 FNV-1a
指纹并逐维度比对。

QEMU TCP monitor 精确控制：启动 -> 注入 't'(缺页) -> 'r'(手动对账+日志)
-> 抓串口 -> 退出。
验证目标：
  1. 重放模块就绪（事件日志 512 项 + 影子状态）
  2. 自动对账全部 MATCH（系统运行中持续自检）
  3. 手动对账 MATCH，mismatches 计数为 0
  4. 能力表指纹：影子 == 真实（逐槽 live/tag/oid/rights）
  5. 有效能力数、已用物理页数、缺页次数：影子 == 真实
  6. 事件流完整性：已分发 + 丢弃 == 入队总数（没有事件在途中丢失）
  7. 事件日志里能看到能力事件（带 arg3 权限位）
  8. 触发一次缺页后仍然对账通过（内存状态也可由事件流重建）
  9. 全程无 PANIC
"""
import subprocess
import socket
import time
import threading
import sys
import re

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44711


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
    time.sleep(3.5)   # 用户程序跑完能力生命周期 + 事件循环处理 + 若干 tick

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        sock.sendall(b"sendkey t\n")   # 触发一次缺页（验证内存维度也对得上）
        time.sleep(0.8)
        sock.sendall(b"sendkey r\n")   # 手动对账 + dump 事件日志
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

    # 对账行形如：
    # [replay] MATCH     cap:0x511caca4/0x511caca4 live:2/2 pages:272/272 faults:0/0 events:32+0+0=32
    rows = re.findall(
        r"\[replay\] (MATCH|MISMATCH)\s+cap:(0x[0-9a-f]+)/(0x[0-9a-f]+) "
        r"live:(\d+)/(\d+) pages:(\d+)/(\d+) faults:(\d+)/(\d+) "
        r"events:(\d+)\+(\d+)\+(\d+)=(\d+)",
        text)

    def bad_rows():
        return [r for r in rows if r[0] != "MATCH"]

    def any_row():
        return rows[-1] if rows else None

    last = any_row()
    last_cap_equal = bool(last) and last[1] == last[2]
    last_live_equal = bool(last) and last[3] == last[4]
    last_pages_equal = bool(last) and last[5] == last[6]
    last_faults_equal = bool(last) and last[7] == last[8]
    last_stream_ok = bool(last) and (int(last[9]) + int(last[10]) + int(last[11]) == int(last[12]))

    # 缺页之后必须还有一次对账，且 faults 维度两侧相等
    pf_rows = [r for r in rows if int(r[7]) > 0]
    faults_after_pf_ok = bool(pf_rows) and all(r[7] == r[8] for r in pf_rows)

    m = re.search(r"checks=(\d+) mismatches=(\d+)", text)
    checks = int(m.group(1)) if m else -1
    mism = int(m.group(2)) if m else -1

    # 事件日志里应能看到能力事件（带 arg3 = 权限位）
    log_cap_lines = re.findall(r"\s+#\d+ CAP param=\w+ arg1=\w+ arg2=\w+ arg3=\w+", text)

    checks_map = {
        "replay module ready": "Replay log (512) + shadow state ready" in text,
        "auto reconciliation ran": len(rows) >= 1,
        "all reconciliations MATCH": len(rows) >= 1 and not bad_rows(),
        "manual reconciliation ran": "manual reconciliation" in text,
        "no mismatches counted": mism == 0,
        "cap table digest equal": last_cap_equal,
        "live capability count equal": last_live_equal,
        "physical pages equal": last_pages_equal,
        "page fault count equal": last_faults_equal,
        "event stream intact": last_stream_ok,
        "event log holds CAP records": len(log_cap_lines) >= 1,
        "reconciles after page fault": faults_after_pf_ok,
        "no panic": "NERVE PANIC" not in text,
    }
    print("=== checks ===")
    for name, ok in checks_map.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    passed = sum(1 for v in checks_map.values() if v)
    print(f"=== {passed}/{len(checks_map)} PASS ===")
    if rows:
        print(f"=== reconciliation rows: {len(rows)}, mismatching: {len(bad_rows())} ===")
    return 0 if all(checks_map.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
