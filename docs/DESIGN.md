# nerve 设计说明

## 为什么不是 Unix

Unix 赢了 50 年，靠的是"万物皆字节流、可组合"。但它有几个根深蒂固的取舍：

- 信号（signal）会**打断**正在运行的进程，且只能携带一个整数，语义混乱
- 中断服务程序里常常直接做事，导致 ISR 复杂、可重入 bug 难查
- 进程 `fork` 的父子关系把 Shell 的作业控制、管道、exit 状态回收全绑在一起
- 权限靠 uid/gid + 权限位，缺乏内在的能力（capability）保证

nerve 的选择是：**换掉最深的那一层——把"进程 + 信号"换成"事件 + 订阅"**。

## 事件模型

### 三个不变量

1. **ISR 只入队，不处理。** 中断处理函数唯一职责是把硬件状态包成事件 `post` 进队列，然后发 EOI。不打印、不分配、不做业务。
2. **run-to-completion。** 事件循环取出一个事件，跑完它的 handler，才取下一个。一个事件处理期间不会被另一个事件打断——天然消除重入竞态。
3. **静态预分配。** 事件队列固定 64 项，编译期分配。运行时零 malloc，队列满就丢弃（记 `dropped` 计数），绝不覆盖未处理事件。

### 为什么这样能替代信号

signal 的本质问题是"异步打断"。nerve 把异步通知变成"排队"：

- 事件不会打断当前 handler，而是排到队尾，按顺序处理 → 无竞态
- 事件用结构体携带参数（`type` + `param`），比 signal 的一个整数信息量大
- 只有在事件循环取到事件时才处理，等价于 ESM 论文里的 `EV_WAIT` 状态——"只在应用就绪时投递"

### 代价

- 事件处理是串行的，单个 handler 里不能做耗时操作（否则阻塞后续事件）——这正是 run-to-completion 的纪律要求
- 队列有上限，突发大量事件会丢（当前实现选择丢弃而非阻塞生产者，保证 ISR 不阻塞）

## 内存地基与缺页事件化（v0.2.0）

v0.2.0 补上第二层的第一块地基，并让异常也服从事件范式：

- **PMM**：bitmap 管理低 4MB 物理内存（1024 页），内核/栈区标记占用，其余可分配。静态 128 字节 bitmap，运行时零分配——与事件队列同一纪律。
- **分页**：页目录 + 单页表。低 2MB identity map 作内核与栈；页表后 512 项（2MB..4MB）留作按需映射区。
- **缺页事件化**：`#PF` 不再直接 panic。它读 CR2 → 同步分配物理页并建映射 → `post EVT_PAGEFAULT` → `iret` 重执行 fault 指令。事件循环里的 `on_pagefault()` 观测地址、统计按需映射次数、打印。

### 为什么缺页不是"纯异步"

x86 缺页是 fault：`iret` 后 CPU **重新执行**出错指令。若不在中断返回前修好映射，就会无限 fault。因此"建映射"必须同步（硬件强制），异步的是"缺页的观测/统计/日志"。这是诚实的边界，不是把 async 当口号。相比之下 Unix 教学内核通常 `#PF` 直接 panic；nerve 把它变成"最小修复 + 事件通知"，系统得以继续运行。

## 事件可观测性（v0.2.0）

事件系统叠加了一层 trace：每次 `event_post` 成功，除入队外还往 16 项环形缓冲写一条 `{seq, type, param}`，seq 单调递增。按 `q` 键 dump 最近事件历史。

这不是可有可无的调试功能，而是范式的一部分：**当一切刺激都变成事件，事件流本身就成为系统的可观测面**。Unix 要看"发生了什么"得翻日志、装探针；nerve 的事件队列天然记录了一切——谁在什么时候发了什么事件，按顺序、带参数。这为后续的事件过滤/订阅增强打了基础。

## Ring3 用户态与事件化系统调用（v0.3.0）

v0.3.0 把用户态也接进事件总线——但 syscall 的语义和 Unix 根本不同。

### 系统调用即事件

Unix 的 `int 0x80` 是一次同步函数调用：`eax` 传调用号，内核 `switch` 直接执行，结果写回 `eax`。它是一条"特殊通道"，不进任何统一抽象。

nerve 的 `syscall_dispatch` 做两件事：

1. `post(EVT_SYSCALL, call)` —— 把请求作为事件投进统一事件流，被 trace 记录、被 `on_syscall()` 观测；
2. 同步执行服务，把结果写回 `regs->eax`。

于是系统调用和按键、定时器、缺页走的是**同一条总线、同一套订阅机制、同一个 trace**。没有"系统调用是特权通道"这回事——它只是另一种事件。当前调用号：`PUTS / GETPID / PING / EXIT`。

### 用户是事件生产者

`NCALL_PING` 让用户态主动 `post(EVT_USER_PING, payload)`。这在 Unix 里没有直接对应物：用户程序要么调 syscall（请求服务），要么被 signal 打断（被动），没有"向系统投递一个事件"这个动作。nerve 里用户和内核是对称的事件参与者。

### 硬件约束（诚实边界）

`int 0x80` 是同步陷阱，CPU 要求 `iret` 前结果就在 `eax` 里，所以"执行服务"必须同步。异步的是"请求进入事件流被观测"这一面——和缺页一样，nerve 从不把硬件强制的同步步骤包装成 async。

### 一个真实的 bug：页目录项的 USER 位

实现时踩到并修复了一个有代表性的错误：用户代码页的页表项已设 USER 位（`0x105007`），Ring3 取指仍报 `#PF ERR=0x5`。根因是 x86 的分层权限——**用户态访问要求页目录项和页表项的 U/S 位同时为 1**。页目录项 `page_dir[0]` 原先只有 `PRESENT|RW`，缺 USER，在目录层就把 Ring3 访问拒了。补上后链路全通。这类细节只有实测 + 逐层定位才能发现。

## 订阅增强（v0.4.0）

路线第 4 项：把"一类型一 handler"升级为真正的订阅模型，并让一次事件携带完整上下文。**三个不变量不变**——ISR 只入队、run-to-completion、静态预分配零分配。

### 多订阅者 + 优先级

每个事件类型有 `EVENT_MAX_SUBS=4` 个静态订阅槽。同一类型可注册多个 handler，按 `priority` 降序执行；相同优先级保持订阅先后（**稳定排序**）。分发时遍历本类型订阅表，再遍历 `EVT_ALL` 表，全部跑完才取下一个事件——run-to-completion 语义不动。

### 事件过滤 filter

订阅时可带 `filter(const event_t *e)`，返回 0 则该订阅者被跳过（记 `filtered`），**事件本身继续分发给其他订阅者**。这与"在 ISR 里判断"不同：过滤是订阅者侧的选择，不改变事件的传播。演示中 `filter_digit_key` 只放行数字键，非数字键被拒（串口可见 `filtered` 计数增长）。

### 通配符 EVT_ALL

`EVT_ALL` 订阅者接收所有事件。这是对"事件流即可观测面"的落地——审计 handler 按类型累加计数，按 `f` dump 出 `BOOT/TICK/KEYDOWN/SYSCALL/PING` 各收了多少。Unix 要统计"系统发生了什么"得翻日志或装探针；nerve 的事件总线天然可挂一个旁观订阅者。

### 更丰富的载荷

事件从单 `param` 扩展为 `param/arg1/arg2`（仍是固定大小、静态预分配）：

| 事件 | param | arg1 | arg2 |
|---|---|---|---|
| `EVT_KEYDOWN/UP` | 归一化扫描码 | 原始扫描码（含 break 位） | 0 |
| `EVT_PAGEFAULT` | CR2 线性地址 | #PF error code | 0 |
| `EVT_SYSCALL` | 调用号 | ebx | ecx |
| `EVT_USER_PING` | 载荷 | 来源调用号 | 0 |

实测：`err=0x0` 对应"首次缺页（P=0）"，`SYSCALL arg1=0xc0ffee` 对应 PING 载荷——订阅者不再需要二次查询就能拿到完整上下文。

### 为什么不引入动态订阅/异步/中间件

查证过的 eventbus 库（Townbell Bus / darkit/eventbus 等）支持动态订阅、异步派发、中间件、超时控制。nerve **只取语义（优先级/过滤/通配），不取实现机制**：动态分配会破坏零分配不变量，异步派发会破坏 run-to-completion，这些正是 nerve 区别于通用事件总线的设计取舍。

路线第 5 项，也是整个路线里最"换骨"的一步——换掉 Unix 最深的根：**路径寻址**。


## 命名改造：对象 ID + 能力句柄（v0.5.0）

### 三层分工

```
用户态                内核核心                   兼容层（可选）
─────────────────────────────────────────────────────────────────
能力句柄 handle  →   对象表（按 object_id 寻址）  ← 路径 "/dev/counter"
                     能力表（slot + tag + rights）      object_path_resolve()
```

- **对象只有 ID**：`object_by_id(id)` 是内核唯一的寻址入口。`object_t` 里虽然存了 `compat_path`，但那是给翻译层用的字段，核心不依赖。
- **能力句柄是不可伪造的 token**：`handle = (tag << 16) | slot`，slot 0 保留为空（seL4 CSpace 同款）。用户猜不出 tag，`cap_check()` 校验 tag 不匹配就拒绝。
- **路径只是翻译层**：`object_path_resolve("/dev/counter")` 返回对象 ID，**翻完仍必须持句柄才能访问**。路径可整个删掉而内核照常工作——用户态演示里最后一步就是绕过路径直接 `CAP_MINT(OID_SERIAL)`，照样输出成功。

### 权限只能缩小，不能放大

`cap_derive(parent, rights)` 要求 `rights ⊆ parent.rights`（Capsicum USENIX Security 2010 同款不变量），否则拒绝。`cap_mint` 造出的句柄带 `CAP_GRANT` 才能派生。撤销用 `cap_revoke()`：tag 作废，**旧句柄永久失效**，即使槽位后来被复用也对不上（Windows NT handle uniqueness value 同款机制）。

### 权限操作也事件化

`mint / derive / revoke / invoke` 每次都 `post(EVT_CAP)`，因此**授权决策本身也是事件流的一部分**：可被 trace 追溯、可被 `EVT_ALL` 审计订阅者统计。这延续了 nerve 的一贯做法——没有"特殊通道"。

### 实测结果

用户态完整跑通生命周期：`PATH_OPEN` 拿到句柄 → `INC` 两次（counter=2）→ 派生只读能力再 `INC`（**拒绝**）→ 伪造句柄 `0xdead0001`（**拒绝**）→ `REVOKE` 后再读（**拒绝**）→ 按对象 ID 直接 mint 串口能力（**成功输出 0x18 字节**）。`denied` 计数 3 次，全部拒绝均被 `cap_denied_count()` 记账。

### 这一层还没做的

只做了能力句柄这一层。没有：按 UID 隔离的 CSpace（当前全局一张能力表）、能力跨进程传递、能力委派层级、对象销毁时的能力级联撤销。

## 可重放内核：事件日志 + 影子状态对账（v0.6.0）

### 命题

Unix 的状态是"散落在各个子系统的变量"；nerve 想主张的是另一件事：

> **系统状态应当可以由事件流完全重建，即 `state = fold(events)`。**

这不是修辞，是可以证伪的断言。v0.6.0 用**影子状态对账**来逼近它：

- **事件日志**（`kernel/replay.c`，512 条静态环形）：完整记录每个事件的 type/param/arg1/arg2/arg3
- **影子状态**：一份**纯数据**的子系统状态副本，只由事件流 fold 得出，不参与任何真实操作
- **对账**：影子与真实按**同一口径**算 FNV-1a 指纹，逐维度比对

五个对账维度：

| 维度 | 影子侧（由事件 fold） | 真实侧（内核实际状态） |
|---|---|---|
| 能力表指纹 | 逐槽 (live, tag, object_id, rights) | `cap_state_digest()` 同口径 |
| 有效能力数 | 成功分配 − 撤销 | `cap_live_count()` |
| 已用物理页数 | 基线 + 缺页次数 | `pmm_total_pages() - pmm_free_pages()` |
| 缺页次数 | `EVT_PAGEFAULT` 计数 | `paging_demand_faults()` |
| 事件流完整性 | seen + dropped + pending == posted | 队列自身计数 |

实测：QEMU 里 26 次对账全部 MATCH，能力表指纹 `0x511caca4` 两侧完全一致；触发一次缺页（pages/faults 变化）后依然 MATCH。

### 为什么这条路线值得做

查证（2026-12-21）给出的三个依据：

- **rr**（Mozilla 确定性调试器）：*"Most of an application's execution is deterministic. rr records the nondeterministic parts."*——只记输入不记执行。nerve 的外部输入（tick、按键、系统调用）**本来就已是事件**，所以事件流天然就是输入日志，这是 nerve 相对 Unix 的结构性优势
- **MIT 6.033 状态机复现**的三条确定性要求：相同初始状态、相同顺序的输入、操作确定——`replay_init()` 取内存基线快照满足第一条
- **Wikipedia《State machine replication》**：审计靠**比对状态校验和**；其 "Checkpoint" 段落描述了下一版的路——存一份状态副本，然后丢弃之前的日志条目

### 对账系统抓出来的三个 bug（这一版最值钱的产出）

这套机制不是摆设，它第一天上岗就抓出了三个真实问题，**其中两个是我自己写对账口径时犯的错**：

1. **影子槽位错位**：真实表 `caps[0]` 是保留空槽、能力在 `caps[1..7]`，而影子侧把句柄里的 slot 减 1 再索引 → 指纹永远对不上。修正为同口径索引（不减 1）。这是**能力表重建的第一道门槛**：影子必须能推出"哪个槽位、什么 tag、指向哪个对象、什么权限"。

2. **事件流不变量漏了"在途"**：我最初写的是 `seen + dropped == posted`，但 `posted` 计的是**已入队**事件，而对账时队列里常常还排着一个事件等待分发 → 每次手动对账都假失配。正确不变量是 `seen + dropped + pending == posted`。

3. **三个计数必须原子读**：`posted`/`dropped`/`pending` 若分两次关中断区间读取，读取之间挤进新事件就会假失配。修法是加 `event_stream_stats()` 一次性取。

而这三个 bug 逼出了**第四个、也是最有价值的一个修正**——事件系统本身的语义问题：

> **修正前**：`dispatch_event` 先跑类型专属订阅者，再跑 `EVT_ALL` 通配订阅者。
> **问题**：通配订阅者的语义是"全局观察者/审计者"，它必须看到事件的**原始时刻**；排在后面意味着它看到的是**滞后一条**的事件流。实测表现就是：在类型专属 handler（`on_keydown`）里做对账时，通配订阅者还没看到当前事件。
> **修正**：`EVT_ALL` 通配订阅者**先于**类型专属订阅者执行。

也就是说，这套对账机制不只验证了内核状态，还反过来纠正了事件系统的分发语义。

### 这一层还没做的

- **全量重放**：v0.7.0 已完成（能力子系统范围）—— 清空状态 → 重放日志 → 重建系统 → 与本实例逐项比对。跨重启版本待文件系统
- **日志持久化**：日志只在内存里，重放需要能把它存到盘上（nerve 还没有文件系统）
- **非确定性源治理**：rr 会把时钟、随机数、`rdtsc` 等非确定性输入捕获并重放；nerve 目前这些都还只是"事件"，但一旦引入真正的外部输入（磁盘、网络），就需要 rr 那样的捕获机制
- **对账维度不全**：`cap_denied_count()` 这类"混合量"（失败原因不唯一可由事件推出）刻意未纳入指纹，代码里注明了原因




## 能力子系统全量重放（v0.7.0）

### 为什么不是"再 fold 一次"

v0.6.0 已经证明"影子状态 == 真实状态"。但如果只是把同一批事件再 fold 一遍，那等于自己跟自己比——**同一批输入 fold 两次当然相等，这是循环论证，不构成证据**。

v0.7.0 换成真正的做法：

1. **清空真实状态**：能力表 `cap_init()`、对象表 `object_init()`（counter 归零、path_resolves 归零）
2. **按事件日志重放**：遍历日志里的每条 `EVT_CAP`，**真的调用内核 API**（`cap_mint` / `cap_derive` / `cap_revoke` / `cap_invoke`）
3. **三方比对**：
   - 重建后的**真实**指纹 == 重放前的**快照**
   - 重建后的**影子**指纹 == 重建后的**真实**指纹

第 3 条里"影子"这一项容易被忽略：它验证的是"重放过程中影子同步重新 fold 后，
没有因为真实状态被清空而错位"——所以重放时必须同步重建影子。

### 范围：全部可变状态，但不含跨重启

本版**重置全部可变状态**并重放所有改变状态的事件：

- 重置：PMM（`pmm_reset`）、页表与 CR3（`paging_reset`）、能力表（`cap_init`）、对象表（`object_init`）、影子状态
- 重放：`EVT_CAP`（能力操作）与 `EVT_PAGEFAULT`（缺页），**按日志 seq 顺序**交错处理
- 不重放：`EVT_SYSCALL` / `EVT_TIMER_TICK` / `EVT_KEYDOWN` / `EVT_USER_PING`（不改状态）
- **不做跨重启持久化**：nerve 还没有文件系统，日志只在内存里

两个必须说清的技术点：

1. **重放缺页时不能再投递事件。** `paging_handle_fault` 原本会 `post EVT_PAGEFAULT`——若重放时继续投递，就会往正在被重放的输入流里塞新事件。因此加了 `paging_handle_fault_ex(vaddr, err, post_event)`，重放时 `post_event=0`。
2. **PMM 初始化是确定性的。** 同样的 multiboot 信息 → 同样的 bitmap → 重置后的已用页数必然等于原实例基线，否则 pages 维度对不上。

被重放时 `CAP_INVOKE` 的 `COP_WRITE` 会因为用户栈指针在重放语境下无效而被边界检查拒绝——它不影响能力表状态，因此不计入对比（`denied` 计数同样不参与对比，理由同 v0.6.0：失败原因不唯一可由事件推出）。

### 实测

- 重放 10 个能力事件 + 1 次缺页后：能力表指纹 `0x511caca4`、live=2、counter=2、path_resolves=1、已用页数 274、缺页次数 1 —— **与重放前完全一致**
- 重放后系统照常运行：状态是被**重建**出来的，不是被破坏的；再对账一次仍 MATCH
- 全套八脚本 82 项检查全部通过

## 当前边界

nerve 现在是一个**能跑通事件范式 + 内存地基 + 单用户态任务的内核骨架**，不是完整操作系统。还没有：

- 堆分配（kmalloc）—— 目前只有页级 PMM，事件队列仍是静态分配
- 多任务 / 调度 —— 只有一个用户态任务，exit 后回事件循环；没有 fork，也没有进程调度器（刻意用事件循环替代）
- 完整 capability 系统 —— v0.5.0 做了能力句柄（不可伪造/权限收缩/可撤销），但没有按 UID 隔离的 CSpace、能力跨进程传递、委派层级
- 网络 / 图形 —— 不在当前范围
- 跨重启重放 —— v0.6.0 只做到"持续验证 fold 关系成立"（影子状态对账）；v0.7.0 已做到"清空全部可变状态 -> 按日志重建 -> 与原实例逐项一致"。**跨重启版本仍未做**（需要文件系统把日志落盘）

v0.4.0 已补上订阅增强，但仍是骨架：每类型订阅上限 4、通配符审计只计数不落盘。这些都刻意保持固定容量，不引入堆。

v0.6.0 补上了事件日志与影子状态对账，但**还不是"可重放"**：目前验证的是"状态确实等于事件流的 fold"，尚未实现"清空状态后用日志把系统重建出来"。后者才是 rr 意义上的重放，需要日志可持久化 + 状态可重置，这两项是下一版的事。

## 文件结构

```
boot/boot.S        Multiboot v1 入口
arch/              GDT / IDT / PIC / PIT / ISR / TSS / user.S（用户态切换桥）
drivers/           VGA / 串口 / 键盘（键盘 ISR 只 post 事件）
kernel/event.*     ★ 事件队列核心（v0.6.0：载荷 param/arg1/arg2/arg3，EVT_ALL 先于类型订阅者执行）
kernel/pmm.c       ★ 物理页帧分配器（bitmap）
kernel/paging.c    ★ 页目录/页表 + 缺页同步修复 + 用户页 USER 位
kernel/userland.*  ★ Ring3 用户程序 + 事件化系统调用 + 能力系统调用
kernel/object.*    ★ 对象表（按 object_id 寻址，路径只是兼容皮）
kernel/capability.* ★ 能力表（slot + tag + rights；mint/derive/revoke/check + 状态指纹）
kernel/replay.*    ★ 事件日志 + 影子状态对账（v0.6.0：state = fold(events)）
kernel/kernel.c    kmain：初始化 + 注册 handler + 事件循环
kernel/printk.c    自研格式化输出
kernel/exception.c CPU 异常；#PF 走事件化路径
include/           类型 / 端口 I/O / 头文件 / hash.h（FNV-1a 状态指纹）
tools/verify_event.py      基础事件链路验证
tools/verify_pagefault.py  缺页事件链路验证
tools/verify_trace.py      事件 trace 验证
tools/verify_syscall.py    Ring3 + 事件化系统调用验证
tools/verify_filter.py     订阅增强验证（多订阅者/优先级/过滤/EVT_ALL/丰富载荷）
tools/verify_capability.py 命名改造验证（对象ID/能力句柄/派生收缩/伪造拒绝/撤销失效）
tools/verify_replay.py     可重放内核验证（事件日志/影子状态对账/五维度/缺页后仍一致）
```
