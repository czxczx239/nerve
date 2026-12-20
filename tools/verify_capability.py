"""nerve v0.5.0 命名改造验证：对象ID + 能力句柄 + 路径兼容皮。

QEMU TCP monitor 精确控制：启动 -> 注入 'k' dump 能力状态 -> 抓串口 -> 退出。
验证目标：
  1. 对象表 + 能力表初始化成功（Objects by ID / capabilities by handle）
  2. 兼容皮 PATH_OPEN 把路径翻成对象ID并造出句柄（PATH_OPEN 事件）
  3. 句柄 INC 两次成功（counter value=2）
  4. 派生只读能力后尝试 INC 被拒（cap_denied 增长）
  5. 伪造 handle 被拒、撤销后复用被拒
  6. 绕过路径直接 CAP_MINT(OID_SERIAL) 成功输出（路径非必需）
  7. EVT_CAP 事件全部汇入事件流（MINT/DERIVE/REVOKE/INVOKE/PATH_OPEN）
  8. 全程无 PANIC
"""
import subprocess
import socket
import time
import threading
import sys
import re

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44709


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
    time.sleep(3.5)   # 用户程序跑完 + 事件循环处理 EVT_CAP + 若干 tick

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.settimeout(0.3)
        # 注意：QEMU i386 的 sendkey 对部分字母存在映射错位（实测 'c' 会被
        # 送成 sc=46/'x'，'m' 反而送成 'c'）。内核的热键因此选 'k'
        # （实测 k->sc=37/'k' 可靠），不要改成 'c'。
        sock.sendall(b"sendkey k\n")   # dump 能力系统状态
        time.sleep(0.6)
        sock.sendall(b"sendkey f\n")   # dump 事件统计（含 EVT_ALL 审计行）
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

    m = re.search(r"counter value=(\d+)\s+live=(\d+)\s+denied=(\d+)\s+path_resolves=(\d+)", text)
    counter_val = int(m.group(1)) if m else -1
    denied = int(m.group(3)) if m else -1
    path_res = int(m.group(4)) if m else -1

    def count(needle):
        return text.count(needle)

    checks = {
        "objects+capabilities ready": "Objects (by ID) + capabilities (by handle) ready" in text,
        "PATH_OPEN compat skin used": "[cap] PATH_OPEN" in text and path_res >= 1,
        "CAP_MINT via OID worked": "[cap] MINT" in text and count("[cap] MINT") >= 1,
        "CAP_INVOKE events emitted": count("[cap] INVOKE") >= 1,
        "CAP_DERIVE event emitted": "[cap] DERIVE" in text,
        "CAP_REVOKE event emitted": "[cap] REVOKE" in text,
        "counter incremented twice": counter_val == 2,
        "unauthorized attempts denied": denied >= 3,
        "direct OID access (no path)": "U:cap via OID (no path)" in text,
        "EVT_ALL audited CAP": "EVT_ALL audit:" in text and "CAP=" in text,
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
