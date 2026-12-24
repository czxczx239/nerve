# nerve

**在线演示**：<https://czxczx239.github.io/nerve/>

**An event-driven kernel. Not a Unix clone.**

nerve 是一个从零写的 32 位 x86 内核，但它刻意**不走 Unix 的路**。它不追求兼容 Linux/BSD，不复刻 `fork`/信号/文件路径，而是围绕一个不同的核心抽象构建：**一切都是事件**。

## 它和 Unix 的根本区别

Unix 的中心是"进程 + 文件"：程序被 `fork` 出来，靠信号互相打断，靠路径找东西。nerve 的中心是**事件队列**：

| | Unix | nerve |
|---|---|---|
| 并发原语 | 进程 / fork / 信号 | 事件 + run-to-completion handler |
| 硬件通知 | 中断里直接做事，或用 signal 打断进程 | 中断只 `post` 事件，事件循环统一处理 |
| 处理模型 | 可重入、可被信号打断 | 一个事件彻底跑完再处理下一个，无重入 |
| 系统调用 | `int 0x80` 同步函数调用，`eax` 返回 | 请求 `post` 成 `EVT_SYSCALL` 事件，汇入同一事件流 |
| 用户态角色 | 只调用内核服务的消费者 | 也能 `post` 事件（如 `EVT_USER_PING`），是事件生产者 |
| 寻址 | 路径 `/a/b/c` | **对象 ID + 能力句柄**（路径仅作外部兼容皮） |

这样设计的好处：没有信号打断带来的竞态，没有 ISR 里做复杂逻辑的负担，事件按顺序处理，行为可预测。

## 当前功能（v0.8.0）

- Multiboot v1 引导，GRUB / QEMU `-kernel` 直接加载
- 32 位保护模式，平坦 GDT，IDT 256 项，8259 PIC 重映射
- PIT 100Hz 定时器
- PS/2 键盘（扫描码集 1）
- VGA 文本输出 + COM1 串口输出 + 自研 `printk`
- **内存地基**（v0.2.0 新增）：
  - PMM 物理页帧分配器：bitmap 管理低 4MB（1024 页），静态预分配、零运行时分配
  - 分页：identity map 低 2MB 作内核/栈，2MB..4MB 作按需映射区
  - **缺页事件化**：`#PF` 不再 panic，而是同步做最小修复 + `post EVT_PAGEFAULT`，由事件循环统一观测
- **事件系统**（核心）：
  - 固定容量（64）环形队列，静态预分配，运行时零分配
  - `event_post()` 是 ISR-safe 的：关中断保护临界区，满则丢弃不覆盖
  - `event_subscribe()` 按类型注册 handler
  - `event_run()` 事件循环：取一个 → 跑完 → 再取下一个；空闲时 `hlt` 等中断
  - 8 类事件：`EVT_BOOT` / `EVT_TIMER_TICK` / `EVT_KEYDOWN` / `EVT_KEYUP` / `EVT_PAGEFAULT` / `EVT_SYSCALL` / `EVT_USER_PING`
  - **事件历史 trace**（v0.2.0）：16 项环形缓冲记录最近事件的 seq/类型/参数，按 `q` 键 dump——事件流可追溯
- **Ring3 用户态 + 事件化系统调用**（v0.3.0 新增）：
  - TSS（104 字节）+ `ltr` 加载，GDT 加用户代码段(0x1B)/数据段(0x23)，`int 0x80` 门 DPL=3
  - 用户程序在 `.user` 独占页以 Ring3 运行，用户页设 USER 位（页目录项 + 页表项都必须设，x86 层级权限）
  - **系统调用即事件**：用户每次 `int 0x80` 先 `post(EVT_SYSCALL)` 再执行，调用号 `PUTS/GETPID/PING/EXIT`
  - **用户是事件生产者**：`NCALL_PING` 让用户主动 `post(EVT_USER_PING)`，事件循环观测到来自 Ring3 的事件
  - 用户 `exit` 后回到内核事件循环，定时器/键盘事件继续（系统不挂）
- **订阅增强**（v0.4.0 新增，路线第 4 项）：
  - **多订阅者 + 优先级**：同一事件类型可注册多个 handler，按 priority 降序执行，相同优先级按订阅先后（稳定排序）——不再是一类型一 handler
  - **事件过滤**：订阅时可带 filter，返回 0 则该订阅者被跳过（记 `filtered`），事件本身继续分发
  - **通配符 `EVT_ALL`**：订阅者接收所有事件，用于审计/监控——"事件流本身就是可观测面"
  - **更丰富的载荷**：事件从单 `param` 扩展为 `param/arg1/arg2`，一次投递携带完整上下文（`PAGEFAULT` 带 error code、`SYSCALL` 带两个参数、`KEYDOWN` 带原始扫描码）
  - 三个不变量不变：ISR 只入队、run-to-completion、静态预分配零分配
- **命名改造**（v0.5.0 新增，路线第 5 项 —— 换掉 Unix 最深的根）：
  - **对象表**（`kernel/object.{c,h}`）：对象只有 ID（`OID_SERIAL` / `OID_COUNTER`），内核核心按 ID 寻址，**不认路径**
  - **能力句柄**（`kernel/capability.{c,h}`）：用户态持有的不是路径也不是指针，而是**不可伪造的 token**（slot + tag + rights）
    - `cap_mint` 造能力、`cap_derive` 派生（**权限只能缩小，不能放大**）、`cap_revoke` 撤销（旧句柄立即失效）、`cap_check` 校验
  - **路径兼容层**：`object_path_resolve()` 只是把 `/dev/counter` 翻成对象 ID 的**翻译层**，翻完仍须持句柄才能访问；内核核心路径完全可选
  - **权限操作也事件化**：mint/derive/revoke/invoke 每次都 post `EVT_CAP`，可被 trace 追溯、被 `EVT_ALL` 审计
  - 用户态演示完整生命周期：路径打开 → INC 两次 → 派生只读能力（INC 被拒）→ 伪造句柄（被拒）→ 撤销（复用被拒）→ 绕过路径直接按对象 ID 访问（成功）
  - 新增调用：`CAP_MINT / CAP_DERIVE / CAP_REVOKE / CAP_INVOKE / PATH_OPEN`
- **可重放内核 / 影子状态对账**（v0.6.0 新增 —— 路线转向"事件溯源"）：
  - **命题**：系统状态应当可以由事件流完全重建，即 `state = fold(events)`
  - **事件日志**（`kernel/replay.{c,h}`）：512 条静态环形日志，完整记录每个事件的 type/param/arg1/arg2/arg3，按 `r` 键可回看最近事件与最近的能力事件
  - **影子状态**：一份**纯数据**的子系统状态副本，只由事件流 fold 得出（不参与任何真实操作），与真实状态按**同一口径**算 FNV-1a 指纹
  - **五个对账维度**：能力表指纹（逐槽 live/tag/oid/rights）、有效能力数、已用物理页数、缺页次数、事件流完整性
  - **持续自检**：每 32 个事件自动对账一次，不一致立刻报警；`r` 键手动对账并打印日志
  - **实测**：26 次对账全部 MATCH，能力表指纹 `0x511caca4` 两侧完全一致；触发缺页后（pages/faults 变化）依然 MATCH
  - 顺带修正了事件系统的一个**语义问题**：`EVT_ALL` 通配订阅者现在**先于**类型专属订阅者执行（全局观察者必须看到事件的原始时刻）
- **全量重放**（v0.7.0 —— 把命题做完整）：
  - **做法**：清空**全部**可变状态（PMM + 页表 + 能力表 + 对象表）→ 按事件日志顺序重放所有**改变状态**的事件（`EVT_CAP` 与 `EVT_PAGEFAULT`）→ 与重建前的状态逐项比对
  - **重放执行的是真实操作**（`cap_mint` / `cap_derive` / `cap_revoke` / `cap_invoke` / `paging_handle_fault`），不是只重演影子状态——否则"状态可由事件重建"就成了循环论证
  - **三方一致**：重建后的真实状态 == 原快照 == 重建后的影子状态
  - **重放后系统照常运行**：状态是被**重建**出来的，不是被破坏的，重放后再对账依然 MATCH
  - 实测：重放 10 个能力事件 + 1 次缺页后，能力表指纹 `0x511caca4`、live=2、counter=2、path_resolves=1、已用页数 274、缺页次数 1 —— **全部与原实例一致**
  - 唯一还没做的是**跨重启重放**：日志只在内存里，nerve 还没有文件系统

## 事件流

```
硬件中断 (IRQ) / 异常       事件队列             事件循环 (run-to-completion)
  IRQ0 定时器  ──post──▶ [ EVT_TIMER_TICK ] ──▶ on_timer_tick() 打印 uptime
  IRQ1 键盘    ──post──▶ [ EVT_KEYDOWN    ] ──▶ on_keydown() 打印字符 / 't' 触发缺页
                         [ EVT_KEYUP      ] ──▶ on_keyup()
  #PF 缺页     ──post──▶ [ EVT_PAGEFAULT  ] ──▶ on_pagefault() 观测统计
  Ring3 int80  ──post──▶ [ EVT_SYSCALL    ] ──▶ on_syscall() 观测调用号
  Ring3 PING   ──post──▶ [ EVT_USER_PING  ] ──▶ on_user_ping() 观测用户载荷
  kmain 启动   ──post──▶ [ EVT_BOOT       ] ──▶ on_boot() 打印 banner
```

关键点：**中断上下文里从不打印、从不运行业务逻辑**，只把扫描码/计数/异常信息包成事件入队。这是 nerve 与"在 ISR 里回显"的传统内核最大的不同。

### 关于缺页：一个必须如实说明的硬件约束

x86 的缺页是 **fault** 类异常——`iret` 返回后 CPU 会**重新执行**出错的那条指令。如果只入队、不在中断返回前修好映射，就会再次 fault → 无限循环。所以 nerve 的做法是：

1. **同步做最小修复**（分配物理页 + 建映射）——这一步是硬件强制的，无法异步；
2. **同时 `post EVT_PAGEFAULT`**——缺页这件事因此汇入统一事件流，由事件循环的 handler 观测、统计、打印。

这不是"假装纯异步"，而是把 Unix 式"IDT 直接 panic 死循环"改成"最小同步修复 + 事件化通知"。按 `t` 键读一个未映射地址，可实测：读者继续（`read OK`）、无 panic、`EVT_PAGEFAULT` 被观测到。

### 关于系统调用：同样的诚实约束

`int 0x80` 是同步陷阱——CPU 在 `iret` 前就必须把返回值写回 `eax`。所以 `syscall_dispatch` 里"执行服务"这一步是同步的，异步的是"请求作为事件进入统一流被观测"这一面。这样系统调用不再是内核里的特殊通道：它和按键、定时器、缺页一样，都会留下事件、可被 trace 追溯、可被订阅者观测。用户程序还能主动 `post(EVT_USER_PING)`——这在 Unix 里没有对应物（用户不是靠 syscall 就是靠 signal，两者都不是"投递事件"）。

## 构建与运行

需要 LLVM（clang + lld，实测 `C:\Program Files\LLVM\bin`）和 QEMU。

```powershell
# 编译
powershell -ExecutionPolicy Bypass -File build.ps1

# 编译并用 QEMU 运行
powershell -ExecutionPolicy Bypass -File build.ps1 -Run

# 自动验证（抓串口 + 注入按键，检查基础事件链路）
python tools/verify_event.py

# 缺页事件链路验证（注入 't' 触发缺页，检查 PMM/分页/EVT_PAGEFAULT）
python tools/verify_pagefault.py

# 事件可观测性验证（注入 'q' dump 事件历史）
python tools/verify_trace.py

# Ring3 + 事件化系统调用验证（16 项检查，全链路）
python tools/verify_syscall.py

# 订阅增强验证（11 项：多订阅者/优先级/过滤/EVT_ALL/丰富载荷）
python tools/verify_filter.py

# 命名改造验证（11 项：对象ID/能力句柄/派生收缩/伪造拒绝/撤销失效/路径兼容皮）
python tools/verify_capability.py

# 可重放内核验证（13 项：事件日志/影子状态对账/五个维度/缺页后仍一致）
python tools/verify_replay.py

# 全量重放验证（13 项：清空 PMM+页表+能力表 -> 按日志重建 -> 与原实例逐项比对）
python tools/verify_replay_full.py

# 跨重启重放验证（5 项：两次 QEMU 运行 + 同一个 FAT12 镜像 -> 落盘 -> 重启读回重建）
python tools/verify_cross_restart.py
```

## 路线（刻意的顺序）

这个仓库按"收益/代价"排序推进，先做最稳、最能验证范式的部分：

1. **事件队列**（已完成）—— 替代信号/轮询，是 nerve 范式的地基
2. **内存地基 + 缺页事件化**（已完成）—— PMM/分页，异常汇入事件流
3. **Ring3 + 事件化系统调用**（已完成）—— 用户请求与用户事件都汇入事件总线
4. **事件过滤/订阅增强 + 更丰富载荷**（已完成）—— 多订阅者/优先级/过滤/EVT_ALL，事件带三参数
5. **命名改造：对象 ID + 能力句柄 + 路径兼容层**（已完成）—— 换掉 Unix 最深的根：路径只是外壳
6. **可重放内核：事件日志 + 影子状态对账**（已完成，v0.6.0）—— 证明 `state = fold(events)`：影子状态纯由事件流 fold，与真实状态逐维度比指纹
7. **全量重放**（v0.7.0 已完成）—— 清空全部可变状态（PMM/页表/能力表/对象表）→ 重放日志 → 重建结果与原实例逐项相同
8. **跨重启重放**（v0.8.0 已完成）—— 存储栈（ATA PIO 读写 + FAT12 读写）+ 日志序列化（`NERVE.LOG`：magic + 事件数 + 原实例指纹 + 事件数组）→ 新实例启动时读回、重放、比对指纹。**实测：365 条事件落盘，新实例重建出的能力表指纹与原实例完全一致（`0x511caca4`，live/counter/resolves 全同）。**
  - **职责分工**（关键设计）：**事件流重建持久化状态**（能力表、对象表），**内存状态由检查点承载**——新实例的内存基线本就与原实例不同，"从零重建内存"在跨重启语义下不成立
  - **ATA PIO 写的根因**：写命令后 DRQ 永不来（状态 `0x50`）。按 OSDev《ATA PIO Mode》补全三处规范要求后修好——每个 PIO 数据块传完给 400ns 让设备清 DRQ（**这是根因**：写紧跟读时 DRQ 还挂着，写命令被设备忽略）、发命令前 BSY+DRQ 必须为 0、写完发 Cache Flush（0xE7）

**明确不做**：`fork` 父子关系、actor 模型（会推翻 Shell 的作业控制语义）、capability 权限（牵一发动全身）——这些要么不兼容，要么等底座稳了再动。

> v0.5.0 已经把"能力"做进来了，但只做了**能力句柄这一层**（不可伪造 + 权限收缩 + 可撤销），没做完整 capability 系统的其余部分（按 UID 隔离的 CSpace、能力委派层级、跨进程传递）。上面的"明确不做"仍成立。

## 设计依据

事件驱动的设计参考了以下资料（2026-12-20 检索）：

- 事件驱动状态机 / ISR 只入队、单一事件循环分发（EmbeddedInterviewLab "Event-Driven State Machines"、CSDN "事件驱动架构"）
- 事件流模型 ESM：因 POSIX signal 会打断进程且携带信息少，改用结构化、按序、就绪才投递的事件（NSF 论文 *Reducing Power Consumption and Latency in Mobile Devices Using an Event Stream Model*）
- run-to-completion + 消息池预分配避免运行时分配（Oberon RTK *kernel-v4*）

引导、GDT/IDT/PIC/PIT、VGA/串口/printk 等基础设施复用自作者此前已验证的 aster-kernel 代码。TSS/用户态切换的结构也参照其已验证实现，但调用语义改成 nerve 的事件化模型；调度器（O(1)）刻意未引入——nerve 用事件循环替代进程调度。

Ring3/TSS/int 0x80 门的关键参数在写码前查证于 OSDev Wiki（Task_State_Segment：TSS 104 字节、esp0@0x04、iopb@0x64、access=0x89、gran=0x40；Interrupt_Descriptor_Table：DPL=3 中断门 type_attr=0xEE），2026-12-20 检索。

v0.4.0 订阅增强的设计维度在写码前查证（2026-12-20 检索）：优先级订阅（数值大者先、稳定排序）与事件过滤（filter 返回 true 才投递）参考 Townbell Bus、darkit/eventbus、lancet/eventbus（GitCode 博客）与 TiebEvent 的订阅模型；通配符订阅参考 Townbell Bus 的 topic pattern（`*` 接收全部）。nerve 只取这些库的**语义**，实现仍是静态预分配、无堆、无线程、run-to-completion——不引入这些库的动态分配/异步/中间件模型。

v0.5.0 命名改造的依据（2026-12-20 检索）：

- **seL4 Reference Manual §2.1**：capability 是"unforgeable token"，引用内核对象并携带 rights；可 mint 派生**原权限子集**（不能更多），可 revoke 递归撤销；CSpace 由内核管理，slot 0 保留为空——nerve 的能力表照此实现（slot 0 保留、tag 防伪造、rights 只能收缩）
- **Capsicum**（USENIX Security 2010）：rights mask 限制可调用操作，派生能力时 rights 必须是原句柄的子集——对应 `cap_derive()` 的 `rights & ~parent.rights` 检查
- **Plan 9 Programmer's Manual Vol.1 / intro(1)**：name space 是"名字 → 对象"的映射，每个进程组可独立定制；fid 是 session 侧句柄而非全局 ID——nerve 的路径层同理只是外壳，解析后立刻退化成对象 ID
- **Windows NT handle uniqueness value**：句柄复用时 uniqueness 递增，防止旧句柄被误认成新对象——对应 nerve 能力表的 `tag` 机制

v0.6.0 可重放内核的依据（2026-12-21 检索）：

- **rr**（Mozilla 确定性调试器）文档 *"How rr works"*：*"Most of an application's execution is deterministic. rr records the nondeterministic parts."*——只记录**输入**，不记录执行。nerve 的对应物是：外部时钟（tick）、键盘、系统调用**已经**都是事件，不是藏在状态里的隐式依赖，所以事件流天然就是"输入日志"
- **MIT 6.033 状态机复现**的三条确定性要求：相同的初始状态、相同顺序的输入、操作本身确定——nerve 用 `replay_init()` 取内存基线快照来满足第一条
- **Wikipedia《State machine replication》**"Auditing and Failure Detection"：副本间的状态比对通常就是**比对状态校验和**——nerve 的影子状态 vs 真实状态用同一口径的 FNV-1a 指纹
- **Wikipedia 同文"Checkpoint"**：*"store a duplicate State (called a Checkpoint), then discard any log entries which contributed to the checkpoint"*——这是下一版全量重放要走的路
- **event sourcing**（Eventuate / fallowlone 综述）：`state = events.reduce(apply, initial)`，日志是唯一真相源而非旁支；三大能力是审计、时间旅行、重放

## License

MIT
