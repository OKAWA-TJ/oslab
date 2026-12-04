# Lab5 gdb 调试系统调用完整流程 —— 确定正确的操作步骤

> 用「双重 GDB」观察从用户态触发 `ecall` 进入内核，到内核处理完系统调用后 `sret` 返回用户态的完整过程。
>
> **两个 GDB 目标不同：**
> - 终端 2 用 **riscv gdb** 连 `:1234`，调试 **ucore（内核 + 用户程序）**。
> - 终端 3 用 **x86 host gdb** `attach` 到 QEMU 进程，调试 **QEMU 自身源码**，观察 `ecall`/`sret` 的软件模拟。

---

## 0. 前置准备

### 0.1 工具与产物

| 项 | 说明 |
| --- | --- |
| 调试版 QEMU（带符号，**必须用**） | `/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64` |
| 系统 QEMU（strip 版，**不要用**） | `/usr/local/bin/qemu-system-riscv64` |
| 交叉 gdb（调 ucore） | `riscv64-unknown-elf-gdb` |
| 宿主机 gdb（调 QEMU） | `gdb`（x86 原生） |
| 内核产物 | `code/bin/kernel`、`code/bin/ucore.img`（先 `make` 生成） |
| 用户程序产物 | `code/obj/__user_exit.out`（入口地址 `0x800020`） |

### 0.2 确认 QEMU 带符号（一次性检查）

```bash
nm /opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 | grep -E "riscv_cpu_do_interrupt|helper_sret"
```

`nm` 列出二进制里的符号表，`grep` 过滤出我们要断的两个函数。应输出类似：

```
0000000000396240 T riscv_cpu_do_interrupt
0000000000395480 T helper_sret
```

> 能打印出地址，说明这个 QEMU 是带符号的调试版，`break` 才能命中。若空，说明是 strip 版，换成 `/opt/riscv/...` 这个。

### 0.3 三个终端分工

| 终端 | 角色 | 做什么 |
| --- | --- | --- |
| 1 | 启动 QEMU | 用 `-s -S` 启动并冻结，等 gdb 连接 |
| 2 | gdb#1（riscv gdb） | 调 ucore，断在 `ecall`、`sret` 指令上 |
| 3 | gdb#2（x86 gdb） | attach QEMU，断在 QEMU 的 C 函数上 |

---

## 1. 启动 QEMU 与 gdb#1

### 终端 1 —— 启动 QEMU

```bash
cd /opt/riscv/oslab/code
/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 \
  -machine virt -nographic -bios default \
  -device loader,file=bin/ucore.img,addr=0x80200000 \
  -s -S
```

逐项解释：

| 参数 | 作用 |
| --- | --- |
| `-machine virt` | 选择 RISC-V `virt` 虚拟板卡（本实验使用的机器型号） |
| `-nographic` | 无图形输出，把串口重定向到当前终端，直接看内核 `cprintf` 的输出 |
| `-bios default` | 使用 QEMU 内置的 OpenSBI 固件作为 BIOS（负责 M 态初始化后跳内核） |
| `-device loader,file=bin/ucore.img,addr=0x80200000` | 把内核镜像 `ucore.img` 加载到物理地址 `0x80200000`（OpenSBI 跳转的入口） |
| `-s` | 等价于 `-gdb tcp::1234`，在 1234 端口开 gdb 调试服务 |
| `-S` | 启动即暂停，等 gdb 连上并 `continue` 后才真正开始跑 |

执行后终端 1 卡住不动，属正常：它在等 gdb 连接。

### 终端 2 —— gdb#1（riscv gdb 连 ucore）

```bash
cd /opt/riscv/oslab/code
riscv64-unknown-elf-gdb \
  -ex 'file bin/kernel' \
  -ex 'set arch riscv:rv64' \
  -ex 'target remote localhost:1234'
```

逐项解释：

| 参数 | 作用 |
| --- | --- |
| `-ex 'file bin/kernel'` | 加载内核 ELF 的**符号表**，让 gdb 认识内核函数名、源码行 |
| `-ex 'set arch riscv:rv64'` | 指定目标架构为 64 位 RISC-V |
| `-ex 'target remote localhost:1234'` | 连接 QEMU 在 1234 端口开的 gdb stub |

连上后出现 `Remote debugging using localhost:1234` 即成功。

> 首次连接可能打印 `Ignoring packet error, continuing...` / `unrecognized item "timeout"`，这是 QEMU 4.1.1 旧 gdbstub 与新版 GDB 的协议差异，**可忽略**，不影响调试。

---

## 2. 加载用户程序符号

```gdb
(gdb) add-symbol-file obj/__user_exit.out
```

- `add-symbol-file`：往当前 gdb 会话里**额外加载一个文件的符号表**。
- 为什么需要它：gdb#1 启动时只加载了内核 `bin/kernel` 的符号，而用户程序是单独编译成 ELF（`obj/__user_exit.out`）再嵌进内核的，其符号不在内核符号表里。不加载这一步，`break main` / `break syscall` 就找不到用户程序。
- 不需要指定加载地址：`tools/user.ld` 已把用户程序静态链接到 `0x800020`，gdb 从 ELF 头自动读入口地址。

---

## 3. 定位并断在 ecall 指令上

### 3.1 反汇编，找到 ecall 的真实地址

```bash
cd /opt/riscv/oslab/code
riscv64-unknown-elf-objdump -d obj/__user_exit.out | sed -n '/<syscall>:/,/^$/p'
```

- `objdump -d`：反汇编 ELF，输出每条机器指令的地址、机器码、助记符。
- `sed -n '/<syscall>:/,/^$/p'`：只截取 `<syscall>:` 到下一个空行之间的内容（即 `syscall` 这一个函数）。

本 build 输出（关键几行）：

```asm
00000000008000d4 <syscall>:
  ...
  800100:  67a6                ld    a5,72(sp)    # 装入第 5 个参数
  800102:  00000073            ecall              # <<< 就是它
  800106:  00a13e23            sd    a0,28(sp)    # ecall 返回后继续执行
```

`ecall` 在 **`0x800102`**，机器码 `00000073`。

### 3.2 用地址下断点并命中

```gdb
(gdb) break *0x800102
(gdb) continue
(gdb) x/1i $pc
```

逐条解释：

| 命令 | 作用 |
| --- | --- |
| `break *0x800102` | 在地址 `0x800102` 下断点；`*` 表示「按绝对地址」而非函数名/行号 |
| `continue` | 让内核继续运行，直到命中该断点 |
| `x/1i $pc` | `x`=examine 查看内存，`1i`=显示 1 条指令的反汇编，`$pc`=以程序计数器为起点 |

命中后应看到：

```gdb
(gdb) x/1i $pc
=> 0x800102 <syscall+46>:  ecall

(gdb) p/x $pc
$1 = 0x800102
```

此时 `$pc` 正指着 `ecall`，**还没执行它**。ucore 冻结，等下一步。

> 为什么用地址、不用行号：`ecall` 在 `user/libs/syscall.c:26` 的内联汇编 `asm volatile("ecall")` 里，`-O2` 下行号表与指令边界对不齐，按行号下断点会顺延到 ecall **之后**的位置，看不到陷入过程。按地址最可靠。

---

## 4. gdb#2：attach 到 QEMU 进程

### 4.1 放开 ptrace 限制

```bash
sudo sysctl -w kernel.yama.ptrace_scope=0
```

- Linux 的 yama 安全模块默认 `ptrace_scope=1`，只允许进程 attach **自己的子进程**。
- gdb 与 QEMU 是同一 shell 下的兄弟进程，会被拒绝，所以先临时设为 `0`（允许 attach 任意进程）。调试完在 §8 改回 `1`。

### 4.2 终端 3 —— 拿到 QEMU 的 PID 并 attach

```bash
pgrep -f qemu-system-riscv64
```

`pgrep` 按进程名查 PID，`-f` 匹配完整命令行。记下输出的数字。

```bash
gdb -q -p <QEMU_PID>      # 换成上一步拿到的实际 PID
```

- `-q`：quiet，不打印版本信息。
- `-p <PID>`：attach（附加）到指定进程，暂停它并开始调试。

### 4.3 关掉无关的符号下载，打断点

```gdb
(gdb) set debuginfod enabled off

(gdb) break riscv_cpu_do_interrupt
(gdb) break riscv_cpu_set_mode
(gdb) continue
```

逐条解释：

| 命令 | 作用 |
| --- | --- |
| `set debuginfod enabled off` | 关闭 debuginfod 自动下载系统库调试符号，加快速度（本次调试用不到） |
| `break riscv_cpu_do_interrupt` | 断在 QEMU 处理中断/异常的入口函数；每次 `ecall` 都会走到这里 |
| `break riscv_cpu_set_mode` | 断在「切换特权级」的函数，可观察 U↔S 切换瞬间 |
| `continue` | 恢复 QEMU 运行 |

> 此时 QEMU 正在主循环 `ppoll` 里等事件，`continue` 后**不要手动 Ctrl+C**。下一步回 gdb#1 执行 `si` 触发 ecall，gdb#2 会自动命中 `riscv_cpu_do_interrupt`。

---

## 5. 触发 ecall，观察 QEMU 处理

### 回到终端 2（gdb#1），单步执行 ecall

```gdb
(gdb) si
```

- `si` = step instruction：**执行一条机器指令**后停下。执行的就是 `ecall` 这条指令。

执行 ecall 的一瞬间，**gdb#2 会自动停下**，命中 `riscv_cpu_do_interrupt`：

```
Thread 2 "qemu-system-ris" hit Breakpoint 1, riscv_cpu_do_interrupt (cs=0x...) at .../cpu_helper.c:504
```

这说明：用户态 `ecall` 指令 → QEMU 翻译后的宿主代码 → 调用了 C 函数 `riscv_cpu_do_interrupt` 来软件模拟这次异常。

### 5.1 确认异常类型

```gdb
(gdb) p/x cs->exception_index
$ = 0x8
```

- `p/x`：print，`/x` 十六进制打印。
- `cs->exception_index`：当前 CPU 的异常号。`0x8` = `RISCV_EXCP_U_ECALL`，即「用户态 ecall」，确认是我们触发的系统调用陷入。

### 5.2 读 CPU 状态：通过 `cs->env_ptr`

QEMU 里真正的 RISC-V CPU 状态存在 `CPURISCVState env` 结构体里。`cs` 是 `CPUState *`，`env` 的指针保存在 `cs->env_ptr` 字段，所以正确写法：

```gdb
(gdb) p   ((CPURISCVState *)cs->env_ptr)->priv
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->stvec
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->mstatus
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->sepc
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->scause
```

`(CPURISCVState *)cs->env_ptr` 就是把 `env_ptr` 这个 `void *` 强转成 `CPURISCVState *`，再读它里面的字段。

### 5.3 入口处的预期值

刚进 `riscv_cpu_do_interrupt`（函数体还没执行），应看到：

| 字段 | 值 | 含义 |
| --- | --- | --- |
| `exception_index` | `0x8` | 用户态 ecall |
| `priv` | `0` | 当前是 U 态（ecall 的来源） |
| `stvec` | `0xffffffffc0200e54` | 内核陷阱入口 `__alltraps`（ucore 设好的） |
| `sepc` | 上一次陷阱的值 | 本次的值要等函数后面才写入 |

### 5.4 单步看委派与状态切换

```gdb
(gdb) list cpu_helper.c:503,570     # 边看源码边跟
(gdb) n                             # next，逐行执行（同一函数内）
```

关键几步（`cpu_helper.c`）：

1. 读 `env->medeleg`（委派位），决定 U_ECALL 委派给 S 态。
2. 更新 `mstatus`：`SPIE = SIE`、`SPP = priv`、`SIE = 0`。
3. 写入 `scause = 8`、`sepc = 0x800102`、`pc = stvec`。
4. `riscv_cpu_set_mode(env, PRV_S)`：`priv` 从 0 变 1。

随时复查：

```gdb
(gdb) p ((CPURISCVState *)cs->env_ptr)->priv
$ = 1                        # 执行完 set_mode 后，已进入 S 态

(gdb) p/x ((CPURISCVState *)cs->env_ptr)->scause
$ = 0x8                      # scause 已写入本次 ecall 的异常号

(gdb) p/x ((CPURISCVState *)cs->env_ptr)->sepc
$ = 0x800102                 # 保存了触发 ecall 的 PC
```

> `sepc` 保存的是**触发 ecall 的那条指令地址** `0x800102`。返回用户态时，ucore 会先把 `sepc` 加 4 变成 `0x800106`，再 `sret`，这样才不会反复执行 ecall。

### 5.5 收尾

```gdb
(gdb) delete breakpoints
(gdb) continue
```

- `delete breakpoints`：删掉 gdb#2 里的断点，避免后续无关中断反复停下。
- `continue`：恢复 QEMU 运行。

---

## 6. 回到 ucore，走到 sret 前

回到**终端 2（gdb#1）**。此时 `si` 已让 ecall 陷入内核，停在 `__alltraps`。先让内核处理完系统调用，再停到返回用户态前的 `sret`。

```gdb
(gdb) break __trapret
(gdb) continue
```

- `break __trapret`：断在内核陷阱返回路径 `__trapret`（`trapentry.S` 里的 `RESTORE_ALL + sret`）。
- `continue`：让内核完成系统调用处理，走到返回用户态之前停下。

停在 `__trapret` 后，单步到 `sret`：

```gdb
(gdb) x/6i $pc
(gdb) si                     # 反复单步，直到 $pc 指向 sret
(gdb) x/1i $pc
=> 0xffffffffc0200f1e <__trapret+..>:  sret
```

- `x/6i $pc`：从当前 pc 起显示 6 条指令，看清 `RESTORE_ALL` 的恢复顺序。
- 反复 `si` 直到 pc 指向 `sret`，先别执行它。

---

## 7. gdb#2：观察 sret 处理

回到**终端 3（gdb#2）**：

```gdb
(gdb) break helper_sret
(gdb) break riscv_cpu_set_mode
(gdb) continue
```

- `break helper_sret`：断在 QEMU 模拟 `sret` 指令的 C 函数上。

回到**终端 2（gdb#1）**，执行 sret：

```gdb
(gdb) si
```

gdb#2 停在 `helper_sret`。

### 7.1 读状态：通过 `$rdi` / `$rbp`

`helper_sret` 是 `-O2` 编译，局部变量 `env` 可能被优化掉，但参数约定仍在。它的签名：

```c
target_ulong helper_sret(CPURISCVState *env, target_ulong cpu_pc_deb)
```

x86-64 调用约定下，第一个参数放在寄存器 `$rdi`；同时 QEMU 的 TCG 把 CPU 状态指针固定在 `$rbp`（TCG AREG0）。所以两种写法都行：

```gdb
(gdb) p ((CPURISCVState *)$rdi)->priv      # 参数 1：env
(gdb) p ((CPURISCVState *)$rbp)->priv      # TCG 固定 AREG0
```

`$rdi`、`$rbp` 是 x86-64 的寄存器名，gdb 里加 `$` 表示「寄存器的值」，再强转成结构体指针读字段。

### 7.2 观察 sret 的三个关键状态

```gdb
(gdb) p ((CPURISCVState *)$rbp)->priv
$ = 1                    # 执行 sret 前还在 S 态

(gdb) p/x ((CPURISCVState *)$rbp)->sepc
$ = 0x800106             # sret 返回地址 = ecall 下一条指令

(gdb) p/x ((CPURISCVState *)$rbp)->mstatus
$ = 0x...                # 关注 SPP(bit8) / SPIE(bit5) / SIE(bit1)

(gdb) p (((CPURISCVState *)$rbp)->mstatus >> 8) & 1
$ = 0                    # SPP=0 → 将返回 U 态
```

- `sepc = 0x800106`：注意是 ecall(`0x800102`) + 4，ucore 在 `trap.c:236` 已经 `tf->epc += 4` 跳过了 ecall 本身。
- `(mstatus >> 8) & 1`：把 `mstatus` 右移 8 位取第 8 位（`SPP`），`0` 表示返回 U 态。

### 7.3 看 `riscv_cpu_set_mode` 的目标特权级

`sret` 内部会调用 `riscv_cpu_set_mode(env, prev_priv)` 切换回 U 态。它是普通 C 调用，第二个参数（目标特权级）在 `$rsi`：

```gdb
(gdb) continue          # 命中 riscv_cpu_set_mode 断点后
(gdb) p $rsi
$ = 0                   # 目标是 U 态（PRV_U = 0）
```

对照：ecall 路径里同一个断点会看到 `$rsi = 1`（PRV_S = 1，进入 S 态）。

### 7.4 走完并收尾

`helper_sret` 的流程：`retpc = env->sepc` → 从 `SPP` 取 `prev_priv` → `SIE = SPIE`、`SPP = PRV_U`、`SPIE = 0` → `set_mode(env, prev_priv)` 回到 U → 返回 `retpc`，CPU 跳回用户态 `0x800106` 继续执行。

```gdb
(gdb) delete breakpoints
(gdb) continue
```

回到 gdb#1 也 `continue`，用户程序继续运行。

---

## 8. 调试结束后恢复系统设置

```bash
sudo sysctl -w kernel.yama.ptrace_scope=1
```

把 §4.1 放开的 ptrace 限制改回默认值 `1`，恢复系统安全状态。

---

## 附：QEMU 源码关键流程（讲解素材）

### ecall 的处理 —— `riscv_cpu_do_interrupt`（`cpu_helper.c:503`）

1. 翻译阶段：`trans_ecall`（`trans_privileged.inc.c:21`）生成 `RISCV_EXCP_U_ECALL` 异常（翻译期一律先标 U_ECALL）。
2. 执行阶段：进入 `riscv_cpu_do_interrupt`，`cause == U_ECALL` 时按当前 `priv` 查 `ecall_cause_map` 得到真实 cause（本实验 U 态仍是 8）。
3. 查 `medeleg` 决定委派到 S 态：
   - `SPIE = SIE`、`SPP = priv(即 U)`、`SIE = 0`
   - `scause = 8`、`sepc = pc(0x800102)`、`pc = stvec`
   - `riscv_cpu_set_mode(env, PRV_S)` → `priv` 0 → 1

### sret 的处理 —— `helper_sret`（`op_helper.c:74`）

1. 检查 `priv >= PRV_S`（sret 需至少 S 态）。
2. `retpc = env->sepc`（返回地址）。
3. `prev_priv = SPP`（决定回到哪个态）。
4. `SIE = SPIE`、`SPIE = 0`、`SPP = PRV_U`。
5. `riscv_cpu_set_mode(env, prev_priv)` → `priv` 1 → 0。
6. 返回 `retpc`，CPU 跳回用户态 `0x800106`。

### TCG 翻译的本质

`trans_ecall`/`trans_sret` 的 `trans` = **translate**。QEMU 的 TCG（Tiny Code Generator）不是逐条解释 guest 指令，而是把 RISC-V 指令**翻译成宿主机 x86-64 指令**，缓存到 Translation Block（TB）里跑。

- `trans_ecall` 只在**首次翻译**该指令时跑一次，生成「调用 `riscv_cpu_do_interrupt`」的宿主代码。
- 因此 gdb#2 断不到 `trans_ecall`（内联 + 只跑一次），却能在每次 ecall 执行时稳定断到 `riscv_cpu_do_interrupt`。
- `trans_sret` 里 `exit_tb(ctx)` 的作用：sret 改了 PC 和特权级，不能和后续指令连进同一个 TB，必须结束当前翻译块。
