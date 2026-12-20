"""nerve Ring3 用户态 + 事件化系统调用验证（nerve v0.3.0 核心）

QEMU TCP monitor 精确控制：启动 -> 抓串口 -> 检查 Ring3 事件链 -> 退出。
验证目标：
  1. TSS + int 0x80 门(DPL=3) + 用户页权限初始化成功
  2. iret 成功进入 Ring3（CS=0x1B），用户程序真实执行
  3. 用户通过 int 0x80 发出的每一次请求都成为 EVT_SYSCALL 事件
  4. 用户主动 post 的 EVT_USER_PING 被事件循环观测（用户是事件生产者）
  5. 用户 exit 后回到内核事件循环，定时器事件继续（系统未挂）
  6. 全程无 PANIC
"""
import subprocess
import socket
import time
import threading
import sys

QEMU = r"C:\Program Files\QEMU\qemu-system-i386.exe"
ELF = r"D:\Projects\nerve\build\nerve.elf"
PORT = 44705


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
    time.sleep(4.0)   # 留足时间让用户程序跑完 + 事件循环处理 + 若干 tick

    sock = None
    try:
        sock = socket.create_connection(("127.0.0.1", PORT), timeout=2)
        sock.sendall(b"quit\n")
    except Exception as exc:
        print(f"[warn] monitor: {exc}")
    finally:
        if sock:
            sock.close()

    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()

    text = "".join(log)
    print(text)

    def count(needle):
        return text.count(needle)

    checks = {
        "TSS loaded": "TSS loaded" in text,
        "int 0x80 gate DPL=3": "int 0x80 gate installed (DPL=3)" in text,
        "user pages marked": "User pages marked" in text,
        "entered Ring3": "Entering Ring 3 user mode" in text,
        "user msg 1 (Ring3 hello)": "U:Ring3 hello via event" in text,
        "user msg 2 (posted PING)": "U:posted PING event" in text,
        "user exit observed": "user exit(code=" in text,
        "SYSCALL became events": count("EVT_SYSCALL call=") >= 5,
        "PUTS is event": "EVT_SYSCALL call=1 (PUTS)" in text,
        "GETPID is event": "EVT_SYSCALL call=2 (GETPID)" in text,
        "PING is event": "EVT_SYSCALL call=3 (PING)" in text,
        "EXIT is event": "EVT_SYSCALL call=4 (EXIT)" in text,
        "user is event producer": "EVT_USER_PING payload=0xc0ffee" in text,
        "back to event loop": "EVT_TIMER_TICK" in text and "uptime=" in text,
        "boot event processed": "nerve v0." in text,   # 版本号升级不破坏此断言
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
