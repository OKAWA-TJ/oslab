# Lab5 gdb 调试系统调用完整流程 —— 完整操作步骤

> 用「双重 GDB」观察从用户态触发 `ecall` 进入内核，到内核处理完系统调用后 `sret` 返回用户态的完整过程。
> 两个 GDB 目标不同：终端 2 用 **riscv gdb** 连 `:1234` 调试 ucore（内核 + 用户程序）；终端 3 用 **x86 host gdb** `attach` 到 QEMU 进程调试 QEMU 源码（观察 `ecall`/`sret` 的软件模拟）。

---

## 0. 前置准备

### 0.1 工具与产物

| 项 | 说明 |
| --- | --- |
| 调试版 QEMU（带符号，**必须用**） | `/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64` |
| 系统 QEMU（strip 版，**不要用**） | `/usr/local/bin/qemu-system-riscv64` |
| 交叉 gdb（调 ucore） | `riscv64-unknown-elf-gdb` |
| 宿主机 gdb（调 QEMU） | `gdb`（x86，`sudo apt install gdb` 若缺） |
| 内核产物 | `code/bin/kernel`、`code/bin/ucore.img`（先 `make` 生成） |
| 用户程序产物 | `code/obj/__user_exit.out`（入口地址 `0x800020`） |

### 0.2 一次性检查：确认 QEMU 带符号

```bash
nm /opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 | grep -E "riscv_cpu_do_interrupt|helper_sret"
# 应输出类似：
#   0000000000396240 T riscv_cpu_do_interrupt
#   0000000000395480 T helper_sret
```

> ⚠️ 若看不到符号，说明用的是 strip 版，`break` 会失败。必须用 `/opt/riscv/...` 这个调试版。

> 📌 注意：`trans_ecall` / `trans_sret` 是编译期被内联的 `static` 翻译函数（`nm` 里只有 `trans_sret.isra.0`），**断不到**。ecall/sret 执行期真正可断的符号是 `riscv_cpu_do_interrupt` 和 `helper_sret`。

### 0.3 三个终端分工

| 终端 | 角色 | 命令 |
| --- | --- | --- |
| 1 | 启动 QEMU（`-s -S` 冻结等 gdb） | 见 §1 |
| 2 | gdb#1：riscv gdb 调 ucore | 见 §1 |
| 3 | gdb#2：x86 gdb 调 QEMU | 见 §4 |

### 0.4 快速重做清单（TL;DR）

按顺序打勾即可：

1. [ ] `make` 生成 `bin/ucore.img`、`obj/__user_exit.out`
2. [ ] 终端 1：用**带符号** QEMU + `-s -S` 启动
3. [ ] 终端 2：riscv gdb 连 `:1234`
4. [ ] `add-symbol-file obj/__user_exit.out`
5. [ ] `objdump` 找到本 build 的 ecall 地址，`break *0x800102`（**不要用行号**）
6. [ ] `continue` 断在 ecall 指令上，`x/1i $pc` 确认
7. [ ] 终端 3：`sudo sysctl -w kernel.yama.ptrace_scope=0`，`gdb -p <QEMU_PID>`
8. [ ] gdb#2：`break riscv_cpu_do_interrupt`，`continue`
9. [ ] gdb#1：`si` 执行 ecall → gdb#2 命中；用 `cs->env_ptr` 看状态
10. [ ] gdb#2：观察完 `delete breakpoints; continue`
11. [ ] gdb#1：`break __trapret; continue`，单步到 `sret`
12. [ ] gdb#2：`break helper_sret`；gdb#1 `si`；用 `$rbp`/`$rdi` 看 `sepc`/`priv`/`mstatus`

---

## 1. 启动 QEMU 与 gdb#1

### 终端 1 —— 启动 QEMU（用带符号二进制，替换 `make debug`）

```bash
cd /opt/riscv/oslab/code
/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 \
  -machine virt -nographic -bios default \
  -device loader,file=bin/ucore.img,addr=0x80200000 \
  -s -S
```

- `-s` = `-gdb tcp::1234`；`-S` = 启动即冻结，等 gdb 连接。
- 此时终端 1 卡住不动，属正常现象。

### 终端 2 —— gdb#1（riscv gdb 连 ucore）

```bash
cd /opt/riscv/oslab/code
riscv64-unknown-elf-gdb \
  -ex 'file bin/kernel' \
  -ex 'set arch riscv:rv64' \
  -ex 'target remote localhost:1234'
```

连上后会看到 `Remote debugging using localhost:1234`。

> ⚠️ **QEMU 的 gdb stub 同一时刻只接受一个客户端。**
> 若报 `could not connect: Connection timed out.`，说明 `:1234` 已被另一个 gdb 占用。
> 注意：`Ctrl+Z` 只是挂起 gdb 进程，**不会断开 TCP 连接**，旧 gdb 依然占着端口。
> 处理：`pgrep -f 'riscv64-unknown-elf-gdb'` 找到旧 gdb，`kill <PID>` 后再重连；或回到旧终端 `fg` 继续用，不要另开新 gdb。

> 📌 第一次连上时出现下面两行是 QEMU 4.1.1 旧 gdbstub 与新版 GDB 的协议差异，**可忽略**：
> ```
> Ignoring packet error, continuing...
> warning: unrecognized item "timeout" in "qSupported" response
> ```

---

## 2. 加载用户程序符号

```gdb
(gdb) add-symbol-file obj/__user_exit.out
add symbol table from file "obj/__user_exit.out"
(y or n) y
Reading symbols from obj/__user_exit.out...
```

不需要指定地址：`tools/user.ld` 已把用户程序静态链接到 `0x800020`，GDB 会从 ELF 头自动读取入口地址。

> 📌 直接 `break user/libs/syscall.c` 会提示 "No source file named ..."，因为默认只加载了内核符号，用户符号必须手动 `add-symbol-file`。

> 📌 内核里也有一个同名函数 `syscall()`（`kern/syscall/syscall.c`）。如果直接 `break syscall`，gdb 很可能绑到**内核**那个（之前实测落在 `kern/syscall/syscall.c:83`），不是用户库里的。所以后面请**用地址打断点**。

---

## 3. 定位 ecall 指令（用地址，不要用行号）

### 3.1 先反汇编，找到 ecall 的真实地址

```bash
cd /opt/riscv/oslab/code
riscv64-unknown-elf-objdump -d obj/__user_exit.out | sed -n '/<syscall>:/,/^$/p'
```

本 build 的输出（地址每次重新编译可能变化，**以你实际输出为准**）：

```asm
00000000008000d4 <syscall>:
  8000d4:  7175                addi  sp,sp,-144
  ...
  8000f6:  6522                ld    a0,8(sp)      # 装载系统调用号
  8000f8:  75a2                ld    a1,40(sp)
  8000fa:  7642                ld    a2,48(sp)
  8000fc:  76e2                ld    a3,56(sp)
  8000fe:  6706                ld    a4,64(sp)
  800100:  67a6                ld    a5,72(sp)
  800102:  00000073            ecall                # <<< 就是它
  800106:  00a13e23            sd    a0,28(sp)
  80010a:  4572                lw    a0,28(sp)
  80010c:  6149                addi  sp,sp,144
  80010e:  8082                ret
```

> ❌ **旧文档的错误 1**：写 `break user/libs/syscall.c:26`，并说会停在 ecall 之前。
> 实际输出是：
> ```
> (gdb) break user/libs/syscall.c:26
> Breakpoint 1 at 0x80010a: file user/libs/syscall.c, line 31.
> ```
> gdb 把断点绑到了 **31 行 `return ret;`（`0x80010a`）**，那是 **ecall 已经执行完并返回之后**的位置，完全看不到 ecall 陷入过程。
> 原因：`ecall` 位于内联汇编 `asm volatile` 里，`-O2` 下行号表与指令边界对不齐，第 26 行没有可断的指令，gdb 顺延到下一个有行号的位置。

> ❌ **旧文档的错误 2**：示例里写 `0x800104 <syscall+44>: ecall`。
> 实际 ecall 在 **`0x800102`（`syscall+46`）**。地址写错会导致 `x/1i` 看到的是 `sd` 而不是 `ecall`。

### 3.2 用地址下断点

```gdb
(gdb) break *0x800102
Breakpoint 1 at 0x800102

(gdb) continue
```

内核启动、进入用户态、第一次调用 `syscall()` 时会精确停在 ecall 指令上：

```gdb
(gdb) x/1i $pc
=> 0x800102 <syscall+46>:  ecall

(gdb) p/x $pc
$1 = 0x800102
```

确认 `$pc` 指着 `ecall`，**先别执行它**。此时 ucore 冻住，终端 1 的 QEMU 显示 `Continuing`。

> 📌 如果想让 `break *地址` 自动取地址，也可以先 `disassemble /r syscall` 在 gdb 里看，但注意 `syscall` 符号有内核/用户两个，`disassemble` 可能解析到内核那个，所以直接用 objdump 的输出最稳。

---

## 4. gdb#2：attach 到 QEMU 进程

### 4.1 让内核允许 ptrace attach

Ubuntu 默认 `/proc/sys/kernel/yama/ptrace_scope = 1`，只允许 attach **自己的子进程**。QEMU 与 gdb 是同一 shell 下的兄弟进程，会被内核拒绝：

```
Could not attach to process. ...
ptrace: Operation not permitted.
```

先临时放开（改回见 4.4）：

```bash
sudo sysctl -w kernel.yama.ptrace_scope=0
# 输出：kernel.yama.ptrace_scope = 0
```

### 4.2 终端 3 —— 拿到 QEMU PID

```bash
pgrep -f qemu-system-riscv64
# 记下数字，例如 17931
```

### 4.3 attach 并打断点

```bash
gdb -q -p 17931        # 换成你实际的 PID，不要照抄示例
```

attach 后 gdb 会加载一堆系统库的调试信息（甚至从 debuginfod 下载），**与本次调试无关**，可以关掉加速：

```gdb
(gdb) set debuginfod enabled off
```

打断点：

```gdb
(gdb) break riscv_cpu_do_interrupt
Breakpoint 1 at 0x...: file /opt/riscv/qemu-4.1.1/target/riscv/cpu_helper.c, line 504.

(gdb) break riscv_cpu_set_mode
Breakpoint 2 at 0x...: riscv_cpu_set_mode. (4 locations)   # 多位置正常

(gdb) continue
```

> 📌 **陷阱**：此时 QEMU 正在主循环里 `ppoll` 等事件，`continue` 后如果你手动按 `Ctrl+C`，会停在 `qemu_poll_ns`/`main_loop` 里（`bt` 能看到 `main`）。这**不是**你的断点命中，`p cause` / `p env->priv` 会报 `No symbol`。
> 正确做法：gdb#2 `continue` 后**不要按 Ctrl+C**，回到 gdb#1 执行 `si` 触发 ecall，gdb#2 才会自动命中 `riscv_cpu_do_interrupt`。

### 4.4 调试结束后恢复安全设置（可选）

```bash
sudo sysctl -w kernel.yama.ptrace_scope=1
```

---

## 5. 触发 ecall，观察 QEMU 处理

回到**终端 2（gdb#1）**，单步执行 ecall：

```gdb
(gdb) si
```

这一瞬间 **gdb#2 会自动停下**，停在 `riscv_cpu_do_interrupt`：

```
Thread 2 "qemu-system-ris" hit Breakpoint 1, riscv_cpu_do_interrupt (cs=0x...) at .../cpu_helper.c:504
504     {
```

### 5.1 先确认异常类型

```gdb
(gdb) p/x cs->exception_index
$ = 0x8
```

`0x8` = `RISCV_EXCP_U_ECALL`（`target/riscv/cpu_bits.h:491`），说明确实是用户态 ecall 触发了异常处理。

### 5.2 为什么 `p cause` / `p env->priv` 会失败

```
(gdb) p cause
$ = <optimized out>
(gdb) p env->priv
value has been optimized out
```

原因：这个 QEMU 是 **`-O2` 编译**的（带符号 ≠ 带完整调试信息），`cause`、`env` 等局部变量被优化掉。这和断点是否命中无关，`bt` 和 `cs` 参数都是正常的。

### 5.3 正确读 CPU 状态：从 `cs->env_ptr` 走

**绝对不要**写 `((CPURISCVState *)cs)` —— `cs` 是 `CPUState *`，`env` 并不在它的地址上。QEMU 4.1 的结构关系（`target/riscv/cpu.h:206-211`）：

```c
typedef struct RISCVCPU {
    CPUState parent_obj;      // cs 指向这里（偏移 0）
    CPUNegativeOffsetState neg;
    CPURISCVState env;        // 真正的 CPU 状态
    ...
} RISCVCPU;
```

`CPUState` 里有 `void *env_ptr`（`include/qom/cpu.h:393`），由 `include/exec/cpu-all.h:381` 设置：`cpu->parent_obj.env_ptr = &cpu->env;`。

所以正确写法：

```gdb
(gdb) p ((CPURISCVState *)cs->env_ptr)->priv
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->stvec
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->mstatus
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->sepc
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->scause
```

或利用 `parent_obj` 在偏移 0：

```gdb
(gdb) p ((RISCVCPU *)cs)->env.priv
```

> ❌ **我之前的错误指导 3**：让你用 `((CPURISCVState *)cs)->priv`。
> 实测全为 0：`priv=0`、`sepc=0`、`scause=0`、`stvec=0`。
> `priv=0` 恰好与 U 态一致，所以很有迷惑性；但 `stvec` 本该是 ucore 设置的 `__alltraps` 地址，不可能是 0。
> 这是指针类型强转错误，读到的是 `CPUState` 里无关字段。

### 5.4 入口处的预期值

`riscv_cpu_do_interrupt` 刚进函数（`cpu_helper.c:504` 的 `{`），函数体还没执行：

| 字段 | 预期 | 说明 |
| --- | --- | --- |
| `cs->exception_index` | `0x8` | U_ECALL |
| `env->priv` | `0` | U 态（ecall 的来源） |
| `env->stvec` | `0xffffffffc02000xx` | ucore 在 `idt_init` 里设的 `__alltraps` |
| `env->sepc` | 上次陷阱的值（可能是 0） | 本函数 561-564 行才会写入本次值 |
| `env->scause` | 上次陷阱的值（可能是 0） | 同上 |

> `sepc`/`scause` 在入口处即使为 0 也正常：它们是**上一次**陷阱留下的，本次的值在本函数后面才写。真正证明进入 ecall 处理的是 `exception_index == 8`。

### 5.5 单步观察委派过程

```gdb
(gdb) list cpu_helper.c:503,570     # 边看源码边跟
(gdb) n                             # 逐行；若被优化跳行，改用 si + x/4i $pc
```

重点行（`cpu_helper.c`）：

- **515** `deleg = env->medeleg`：读委派位
- **543-546** `cause == U_ECALL` 时按 `priv` 查 `ecall_cause_map`（本实验 `priv=0` → 仍为 8）
- **556-559** `SPIE/SPP/SIE` 更新（观察 `mstatus`）
- **561-564** `scause`/`sepc` 被写入，`pc = stvec`
- **566** `riscv_cpu_set_mode(env, PRV_S)`：`priv` 从 0 变成 1

随时复查：

```gdb
(gdb) p ((CPURISCVState *)cs->env_ptr)->priv
$ = 1        # 执行过 566 行之后

(gdb) p/x ((CPURISCVState *)cs->env_ptr)->scause
$ = 0x8      # 561 行之后

(gdb) p/x ((CPURISCVState *)cs->env_ptr)->sepc
$ = 0x800102 # 正是 ecall 的地址（sepc 保存触发陷阱的 PC）
```

> 也可以偷懒：`watch ((CPURISCVState *)cs->env_ptr)->priv`，让 gdb 在 U→S 切换时自动停下。

### 5.6 收尾

```gdb
(gdb) delete breakpoints
(gdb) continue
```

---

## 6. 回到 ucore，走到 sret 前

回到**终端 2（gdb#1）**，此时 `si` 已让 ecall 陷入内核，停在 `__alltraps`。先让内核处理完系统调用，再停到返回用户态前的 `sret`。

```gdb
(gdb) break __trapret      # trapentry.S:144，RESTORE_ALL + sret
(gdb) continue
```

> 📌 第一次命中 `__trapret` 也可能是时钟中断的返回（时钟中断也走同一条返回路径），对观察 sret 语义没有影响；想看本次系统调用的返回，可以多 `continue` 几次，或确认当前 `sp` 对应的是当前进程的 trapframe。

停在 `__trapret` 后，单步到 `sret` 之前：

```gdb
(gdb) x/6i $pc
(gdb) si                  # 反复单步，直到 $pc 指向 sret
(gdb) x/1i $pc
=> 0xffffffffc02... <__trapret+..>:  sret
```

---

## 7. gdb#2：观察 sret 处理

回到**终端 3（gdb#2）**：

```gdb
(gdb) break helper_sret
(gdb) break riscv_cpu_set_mode
(gdb) continue
```

回到**终端 2（gdb#1）**，执行 sret：

```gdb
(gdb) si
```

gdb#2 停在 `helper_sret`。

### 7.1 为什么这里也不能直接 `p env`

`helper_sret` 同样是 `-O2` 编译，`p env` 可能显示 optimized out。它的签名是：

```c
target_ulong helper_sret(CPURISCVState *env, target_ulong cpu_pc_deb)
```

x86-64 下第一个参数在 `$rdi`；同时 TCG 把 AREG0 固定为 `$rbp`（`tcg/i386/tcg-target.h:88`，`TCG_AREG0 = TCG_REG_EBP`），反汇编可见序言 `mov %rdi,%rbp`。所以两种写法都行：

```gdb
(gdb) p ((CPURISCVState *)$rdi)->priv      # 参数 1：env
(gdb) p ((CPURISCVState *)$rbp)->priv      # TCG AREG0
```

### 7.2 观察 sret 的三个关键状态

```gdb
(gdb) p ((CPURISCVState *)$rbp)->priv
$ = 1                    # 执行 sret 前是 S 态

(gdb) p/x ((CPURISCVState *)$rbp)->sepc
$ = 0x80010a             # sret 返回地址（ecall 下一条指令）

(gdb) p/x ((CPURISCVState *)$rbp)->mstatus
$ = 0x...                # 关注 SPP(bit8)/SPIE(bit5)/SIE(bit1)

(gdb) p (((CPURISCVState *)$rbp)->mstatus >> 8) & 1
$ = 0                    # SPP=0，说明将返回 U 态
```

> `retpc`、`prev_priv` 等局部变量大概率 `<optimized out>`，不要依赖它们，直接读 `env` 里的字段。

### 7.3 看 `riscv_cpu_set_mode` 的目标特权级

`riscv_cpu_set_mode(CPURISCVState *env, target_ulong priv)` 是普通 C 调用，参数在 `$rdi`、`$rsi`：

```gdb
(gdb) break riscv_cpu_set_mode
(gdb) continue
# 命中后：
(gdb) p $rsi
$ = 0                    # sret 路径目标是 U 态（PRV_U=0）
```

（ecall 路径同样的断点会看到 `$rsi = 1`，即 PRV_S=1，可以作为对照。）

### 7.4 跟踪与收尾

继续单步/`finish` 走完 `helper_sret`：`retpc = env->sepc` → 从 `SPP` 取 `prev_priv` → `SPIE` 回填 `SIE`、`SPP = PRV_U`、`SPIE = 0` → `riscv_cpu_set_mode(env, prev_priv)` → 返回 `retpc`（`op_helper.c:80-101`）。

```gdb
(gdb) delete breakpoints
(gdb) continue
```

回到 gdb#1 也 `continue`，用户程序继续运行。

---

## 8. QEMU 源码关键流程（报告素材）

### 8.1 ecall 的处理（`riscv_cpu_do_interrupt`，`cpu_helper.c:503`）

1. `trans_ecall`（`trans_privileged.inc.c:21`）在**翻译阶段**生成 `generate_exception(ctx, RISCV_EXCP_U_ECALL)`。注意注释：`always generates U-level ECALL, fixed in do_interrupt handler` —— 翻译期一律先标 U_ECALL。
2. 执行期进入 `riscv_cpu_do_interrupt`，`cause == RISCV_EXCP_U_ECALL` 时按 `env->priv` 查 `ecall_cause_map` 翻译成真实 U/S/H/M_ECALL（`cpu_helper.c:543-546`）。
3. 查 `medeleg` 决定委派到 S 还是 M（`cpu_helper.c:515,552`）。本实验 U_ECALL 委派给 S：
   - `SPIE = SIE`、`SPP = priv(即 U)`、`SIE = 0`（`cpu_helper.c:556-559`）
   - `scause = cause`、`sepc = pc`、`pc = stvec`（`cpu_helper.c:561-564`）
   - `riscv_cpu_set_mode(env, PRV_S)`（`cpu_helper.c:566`）

### 8.2 sret 的处理（`helper_sret`，`op_helper.c:74`）

1. 检查 `priv >= PRV_S`，否则非法指令（`op_helper.c:76-78`）
2. `retpc = env->sepc`（`op_helper.c:80`）
3. `prev_priv = SPP`（`op_helper.c:91`）
4. `SIE = SPIE`、`SPIE = 0`、`SPP = PRV_U`（`op_helper.c:92-97`）
5. `riscv_cpu_set_mode(env, prev_priv)` 回到 U（`op_helper.c:98`）
6. 返回 `retpc`，CPU 跳回用户态继续执行（`op_helper.c:101`）

---

## 9. TCG 翻译（`trans_*` 的本质）

`trans_ecall`/`trans_sret` 的 `trans` = **translate**。QEMU 的 TCG（Tiny Code Generator）不是逐条解释指令，而是把 guest 指令（RISC-V）**翻译成宿主机指令（x86-64）**，缓存到 Translation Block（TB）里跑。

因此：

- `trans_ecall` 发生在**翻译阶段**（首次碰到这条指令时），生成的宿主机代码在**执行阶段**调 `riscv_cpu_do_interrupt`。
- 这就是为什么 gdb#2 断不到 `trans_ecall`（只在首次翻译时跑一次），却能稳定断到 `riscv_cpu_do_interrupt`（每次 ecall 都执行）。
- `trans_sret` 里 `exit_tb(ctx)` 的作用：sret 改 PC 和特权级，不能与后续指令链进同一 TB，必须结束当前块（`trans_privileged.inc.c:50`）。

### 与 lab2 地址翻译的联系

lab2 观测的是 `get_physical_address`（同在 `cpu_helper.c`），是 **MMU 页表翻译**；lab5 观测的是 ecall/sret 的**特权级切换**。两者本质相同：guest 的「硬件行为」其实是 QEMU 用宿主机 C 函数软件模拟的，双重 GDB 观测的正是这些 C 函数被调用的瞬间。

---

## 10. 本次调试踩坑全记录（重做时对照）

### A. 文档/指导本身的错误（之前给的步骤有误）

| # | 现象 | 原因 | 正确做法 |
| --- | --- | --- | --- |
| A1 | `break user/libs/syscall.c:26` 却显示 `line 31`，断在 `0x80010a`，且命中时 `num@entry=30` 已是系统调用完成后 | `-O2` 下内联汇编行号与指令边界错位，第 26 行无可断指令，gdb 顺延到 `return ret;` | **用地址打断点**：objdump 找到 ecall 后 `break *0x800102` |
| A2 | 按文档示例 `x/1i $pc` 看到 `0x800104` 却不是 ecall | 文档把地址写成了 `0x800104`（实际是 `0x800102`，偏移 +46 而非 +44） | 每次重新 `objdump -d obj/__user_exit.out`，以实际输出为准 |
| A3 | `p ((CPURISCVState *)cs)->priv` 等全为 0 | `cs` 是 `CPUState*`，`CPURISCVState` 不在该地址；`env` 在 `RISCVCPU.env`，指针由 `cs->env_ptr` 指向（`cpu-all.h:381`） | `p ((CPURISCVState *)cs->env_ptr)->priv` 或 `p ((RISCVCPU *)cs)->env.priv` |
| A4 | `p cause` / `p env->priv` 报 optimized out | QEMU 以 `-O2` 编译，局部变量被优化掉，与断点无关 | 改读 `env` 结构体字段（内存中的值不受优化影响） |
| A5 | 文档示例 PID 写死 15630 | PID 每次启动都变 | 用 `pgrep -f qemu-system-riscv64` 取实际值 |

### B. 操作/环境错误

| # | 现象 | 原因 | 正确做法 |
| --- | --- | --- | --- |
| B1 | 第二个 gdb 连 `:1234` 报 `could not connect: Connection timed out.` | QEMU gdb stub 单客户端；第一个 gdb 用 `Ctrl+Z` 挂起后 TCP 连接仍在，占用端口 | `kill` 掉旧的 gdb 进程，或 `fg` 回去继续用，不要开第二个 |
| B2 | `gdb -p <QEMU_PID>` 报 `ptrace: Operation not permitted.` | yama `ptrace_scope=1` 只允许 attach 自己的子进程，gdb 与 QEMU 是兄弟进程 | `sudo sysctl -w kernel.yama.ptrace_scope=0`，调试完改回 1 |
| B3 | attach 后 gdb 从 debuginfod 大量下载系统库符号，很慢 | 新版 gdb 默认开 debuginfod | `set debuginfod enabled off` |
| B4 | gdb#2 `continue` 后手动 `Ctrl+C`，停在 `__syscall_cancel_arch`/`qemu_poll_ns`，`p cause` 报 No symbol | 那是 QEMU 主循环 `ppoll`，不是断点命中 | 不要 Ctrl+C；`continue` 后回到 gdb#1 `si` 触发 ecall，gdb#2 会自动命中 |
| B5 | `break riscv_cpu_set_mode` 显示 `(4 locations)` | 该函数有多个内联/调用位置 | 正常，不影响 |

### C. GDB 使用注意

| # | 现象 | 原因 | 正确做法 |
| --- | --- | --- | --- |
| C1 | `break user/libs/syscall.c` 提示 pending / No source file | 未加载用户程序符号 | 先 `add-symbol-file obj/__user_exit.out` |
| C2 | `break syscall` 落在内核的 `kern/syscall/syscall.c` | 内核与用户库有同名符号 | 用户程序用地址断点 `break *0x800102` |
| C3 | `break trans_ecall` / `break trans_sret` 无效 | 翻译函数被编译期内联（`nm` 只有 `trans_sret.isra.0`） | 断执行期符号 `riscv_cpu_do_interrupt` / `helper_sret` |
| C4 | gdb#2 `bt` 全是 `??`、断点加不上 | 用了 stripped 的 `/usr/local/bin/qemu-system-riscv64` | 改用 `/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64`，或 attach 后 `symbol-file` 指向它 |
| C5 | gdb#1 首次连接出现 `Ignoring packet error` / `unrecognized item "timeout"` | QEMU 4.1.1 旧 gdbstub 与新 GDB 协议差异 | 忽略，不影响调试 |
