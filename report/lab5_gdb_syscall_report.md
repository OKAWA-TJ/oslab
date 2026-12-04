# Lab5 系统调用双重 GDB 调试分析报告

> 目标：用「双重 GDB」观察一个用户进程从 **U 态执行 `ecall` 陷入内核**，到内核处理完系统调用后 **`sret` 返回 U 态** 的完整过程，并理解 QEMU 是如何用软件模拟这两条特权指令的。
>
> 本报告对应一次完整调试会话的三个终端输出，逐条指令讲解。

---

## 0. 三个终端的分工（先记住这张图）

| 终端 | 角色 | 调试对象 | 关键命令 |
| --- | --- | --- | --- |
| 终端 1 | 启动 QEMU | 无（裸跑） | 带符号 QEMU + `-s -S` |
| 终端 2 | **gdb#1（riscv gdb）** | ucore 内核 + 用户程序（guest，RISC-V 指令） | `target remote :1234` |
| 终端 3 | **gdb#2（x86 gdb）** | QEMU 自己的进程（host，x86 指令 + C 源码） | `gdb -p <QEMU_PID>` |

核心思想：**guest 的「特权指令」在真实硬件上由 CPU 执行，但在 QEMU 里其实是被翻译成宿主机 C 函数调用来模拟的**。所以：
- gdb#1 看的是「RISC-V 视角」——用户程序跑到哪条指令了；
- gdb#2 看的是「QEMU 视角」——QEMU 内部哪个 C 函数被调用来处理这条指令。

---

## 1. 阶段一：QEMU 启动（终端 1）

```
OpenSBI v0.4 ...
Platform HART Features : RV64ACDFIMSU     ← S=Supervisor 扩展，U=User 扩展
Physical Memory from DTB:
  Base: 0x0000000080000000
  Size: 0x0000000008000000 (128 MB)
...
check_vmm() succeeded.
++ setup timer interrupts
kernel_execve: pid = 2, name = "exit".   ← 内核已把 exit 用户程序装载，准备进 U 态
```

要点：
- `RV64ACDFIMSU` 说明 CPU 支持 U/S/M 三级特权，这是本实验隔离的硬件前提。
- `kernel_execve: pid = 2, name = "exit"` 表示 `user_main` 线程正在执行 `KERNEL_EXECVE(exit)`，即将通过 `load_icode` 装载 `exit` 程序并进入用户态。
- `-s -S` 让 QEMU 在第一条指令前冻结，等 gdb#1 连接。

---

## 2. 阶段二：停在用户态 `ecall` 前（终端 2，gdb#1）

### 2.1 连接与加载用户符号

```gdb
(gdb) add-symbol-file obj/__user_exit.out   # 加载 exit 用户程序的符号表
(gdb) break *0x800102                        # 用地址断点，直接断在 ecall 指令上
Breakpoint 1 at 0x800102: file user/libs/syscall.c, line 19.
(gdb) continue
```

- 为什么要 `add-symbol-file`：内核镜像只链接了内核符号，用户程序的 ELF 是「链接进内核镜像」的独立二进制，gdb 默认不认识，必须手动加载 `obj/__user_exit.out`。
- 为什么用 `break *0x800102` 而不是行号：`ecall` 在内联汇编里，`-O2` 下行号错乱，用地址最精确。

### 2.2 断点命中：停在 ecall 指令上

```
Breakpoint 1, 0x0000000000800102 in syscall (num=num@entry=30) at user/libs/syscall.c:19

(gdb) x/1i $pc
=> 0x800102 <syscall+46>:  ecall

(gdb) p/x $pc
$1 = 0x800102
```

解读：
- `num@entry=30`：这次系统调用号是 **30**，即 `SYS_putc`（用户程序启动后第一条 `cprintf` 里 `I am the parent.` 的 `I` 字符，底层调 `sys_putc` 输出一个字符）。
- `syscall+46`：`ecall` 是 `syscall()` 函数内偏移 46 字节处。
- **`ecall` = Environment Call（环境调用）**：RISC-V 唯一的「从低特权级请求高特权级服务」的指令。用户态执行它，CPU 就会陷入 S 态。

此时 `$pc` 指着 `ecall`，但**尚未执行**。这就是我们要的「陷入之前」的精确位置。

---

## 3. 阶段三：单步执行 ecall，进入内核（终端 2）

### 3.1 `si` 单步，从 U 态跳到内核入口

```gdb
(gdb) si
0xffffffffc0200e58 in __alltraps () at kern/trap/trapentry.S:134
134         SAVE_ALL
```

**一步从 `0x800102`（用户地址）跳到 `0xffffffffc0200e58`（内核地址）**。这是整场调试最关键的一跳：`ecall` 指令让 CPU 完成了特权级切换（U→S），并把 PC 改成内核陷阱入口 `__alltraps`。

地址 `0xffffffffc0200e58` 对应反汇编：

```asm
ffffffffc0200e54 <__alltraps>:
  0e54:  csrrw  sp, sscratch, sp     # 交换 sp 与 sscratch
  0e58:  bnez   sp, 0e60             # 若 sp != 0（来自用户态）跳 0e60
  0e5c:  csrr   sp, sscratch         # 若 sp == 0（来自内核态）取回内核 sp
  0e60:  addi   sp, sp, -288         # sp -= 288（分配 36×8 的 trapframe）
  ...
```

（gdb 停的位置是 `__alltraps+4`，即 `bnez` 那条，因为 `csrrw` 已经执行过了。）

### 3.2 `SAVE_ALL` 在做什么

`SAVE_ALL` 是 `__alltraps` 里保存现场的一段宏，配合栈切换：

| 指令 | 全称 | 作用 |
| --- | --- | --- |
| `csrrw sp, sscratch, sp` | Control and Status Register Read and Write | **原子交换** `sp` 和 `sscratch`。U 态时 `sscratch` 存的是内核栈顶，所以交换后 `sp`=内核栈顶，`sscratch`=用户 sp。这是「用户栈→内核栈」切换的关键一步 |
| `bnez sp, ...` | Branch if Not Equal to Zero | 若 `sp != 0` 说明来自用户态，跳到保存现场处 |
| `csrr sp, sscratch` | Control and Status Register Read | 若 `sp == 0` 说明来自内核态（嵌套陷阱），从 `sscratch` 取回内核 sp |
| `addi sp, sp, -288` | Add Immediate | 内核栈向下扩张 288 字节 = `36 × 8`，即 36 个寄存器（31 个通用寄存器 + 陷阱前的 sp + 4 个 CSR）的 trapframe |

---

## 4. 阶段四：观察 QEMU 如何模拟 ecall（终端 3，gdb#2）

这是「双重 GDB」的精髓：在 gdb#1 里 `si` 执行 `ecall` 的瞬间，QEMU 内部会调用 C 函数 `riscv_cpu_do_interrupt` 来处理，gdb#2 就停在那里。

### 4.1 断在 QEMU 的 ecall 处理函数

```gdb
(gdb) break riscv_cpu_do_interrupt
(gdb) break riscv_cpu_set_mode
(gdb) continue
...
Thread 2 "qemu-system-ris" hit Breakpoint 1,
    riscv_cpu_do_interrupt (cs=0x...) at cpu_helper.c:504
504     {
```

### 4.2 确认异常类型：`cs->exception_index = 0x8`

```gdb
(gdb) p/x cs->exception_index
$1 = 0x8
```

`0x8` = `RISCV_EXCP_U_ECALL`（U 态 ecall）。这证明：QEMU 确实识别出「用户态发起了环境调用」，进入了异常处理。

### 4.3 读 CPU 状态（从 `cs->env_ptr` 走，不能直接强转 `cs`）

```gdb
(gdb) p ((CPURISCVState *)cs->env_ptr)->priv
$3 = 0                                     # U 态（PRV_U = 0）
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->stvec
$4 = 0xffffffffc0200e54                    # 陷阱入口 = __alltraps 首地址
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->mstatus
$5 = 0x8000000000046002
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->sepc
$6 = 0x800020                              # 上一次陷阱的 sepc（用户程序入口）
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->scause
$7 = 0x0                                   # 上一次陷阱的 scause（此时还没写本次）
```

逐项解读：
- `priv = 0`：当前特权级 U，正确（ecall 来自用户态）。
- `stvec = 0xffffffffc0200e54`：正是 `__alltraps` 的地址，和终端 2 里 `si` 跳到的地址**完全一致**——这打通了两个 gdb 的观察视角：QEMU 里存的「陷阱入口」就是 ucore 里看到的 `__alltraps`。
- `mstatus = 0x8000000000046002`：拆开位域看：
  - bit63 `SD=1`：浮点/向量寄存器「脏」（FS 非 Off）。
  - bit18 `SUM=1`：允许 S 态访问 U 态页（ucore 在 `idt_init` 里开的 `SSTATUS_SUM`）。
  - bit13-14 `FS=3`：浮点状态 Dirty。
  - bit1 `SIE=1`：S 态中断使能。
- `sepc`/`scause` 此刻是**上一次陷阱**残留，本次的要在函数后面几行才写，所以是 `0x800020`/`0`，正常。

### 4.4 看 ecall 的委派逻辑（QEMU 源码 `cpu_helper.c:503-566`）

`riscv_cpu_do_interrupt` 的核心流程：

1. `cause = cs->exception_index & RISCV_EXCP_INT_MASK` = 8（U_ECALL）
2. `deleg = env->medeleg`：读「异常委派」寄存器，决定这个异常交给 S 态还是 M 态处理
3. 第 543-546 行：`cause == RISCV_EXCP_U_ECALL` 时，按 `env->priv`（=U）查 `ecall_cause_map`，确认仍是 U_ECALL
4. 第 552 行：`env->priv <= PRV_S && (deleg >> cause) & 1` —— 本实验 U_ECALL 被委派给 S 态，走 S 分支：
   - `SPIE = SIE`（保存旧中断使能）
   - `SPP = priv`（=U，保存旧特权级）
   - `SIE = 0`（关中断）
   - `scause = 8`、`sepc = pc`（保存触发地址）
   - `pc = stvec`（跳到 `__alltraps`）
   - `riscv_cpu_set_mode(env, PRV_S)`（**切到 S 态**）

### 4.5 命中断点 2：特权级切换

```gdb
(gdb) c
Thread 2 "qemu-system-ris" hit Breakpoint 2.4, ... riscv_cpu_set_mode
    (env=<optimized out>, newpriv=<optimized out>) at cpu_helper.c:134
134         env->priv = newpriv;
```

`riscv_cpu_set_mode` 就是「切换特权级」的函数，唯一作用就是 `env->priv = newpriv;`。执行完这一句，QEMU 里的 CPU 就从 U 态变成 S 态了——**这正是真实硬件上 `ecall` 完成的那一步「特权级提升」**。

---

## 5. 阶段五：内核处理 syscall，走到 sret 前（终端 2）

回到 gdb#1，让 ucore 处理完系统调用，停在返回用户态的 `sret`：

```gdb
(gdb) break __trapret                 # __trapret = RESTORE_ALL + sret
(gdb) continue
Breakpoint 2, __trapret () at kern/trap/trapentry.S:145
145         RESTORE_ALL
```

### 5.1 `RESTORE_ALL` 逐条解析

`RESTORE_ALL` 是 `SAVE_ALL` 的逆过程，把内核栈上的 trapframe 恢复回寄存器。首段反汇编：

```asm
0ec4:  ld    s1, 256(sp)    # Load Doubleword：s1 = 保存的 sstatus
0ec6:  andi  s2, s1, 256    # AND Immediate：取 s1 的 bit8 = SPP 位
0eca:  bnez  s2, 0ed6       # 若 SPP!=0（返回 S 态）跳过下面两句
0ece:  addi  s2, sp, 288    # s2 = 释放 trapframe 后的内核栈顶
0ed2:  csrw  sscratch, s2   # 写回 sscratch，供下次 U 态陷入时换栈
0ed6:  csrw  sstatus, s1    # 恢复 sstatus
```

逐条讲解（这是给助教讲的重点）：

| 指令 | 全称 | 作用 |
| --- | --- | --- |
| `ld s1, 256(sp)` | Load Doubleword | 从 trapframe 偏移 256（=32×8）处加载保存的 `sstatus` 到 `s1` |
| `andi s2, s1, 256` | AND Immediate | 用 256(=bit8) 做掩码，只保留 `sstatus.SPP` 位到 `s2`。**SPP = Supervisor Previous Privilege**，记录「sret 要返回哪个特权级」 |
| `bnez s2, ...` | Branch if Not Equal to Zero | 若 SPP=1（返回 S 态），跳过设置 sscratch（因为 S 态陷入时 sscratch 恒为 0） |
| `addi s2, sp, 288` | Add Immediate | 算出释放 trapframe 后的内核栈顶（+288 字节） |
| `csrw sscratch, s2` | Control and Status Register Write | 若 SPP=0（返回 U 态），把内核栈顶写回 `sscratch`，下次从 U 态陷入时 `csrrw sp,sscratch,sp` 才能换到内核栈 |
| `csrw sstatus, s1` | CSR Write | 恢复 `sstatus`（含 SIE/SPP/SPIE/SUM 等） |

**这一段是「双向返回」的核心**：通过判断 SPP 位，决定 `sscratch` 是保持 0（回内核态）还是写入内核栈顶（回用户态）。

### 5.2 后续大量 `ld` 恢复通用寄存器

```
0ee0:  ld  ra, 8(sp)      # ra = Return Address（返回地址）
0ee2:  ld  gp, 24(sp)     # gp = Global Pointer（全局指针）
0ee4:  ld  tp, 32(sp)     # tp = Thread Pointer（线程指针）
0ee6:  ld  t0, 40(sp)     # t0-t2：临时寄存器
...（依次恢复 x3~x31 共 30 个寄存器）
0f1c:  ld  sp, 16(sp)     # 最后恢复 sp（因为前面所有 ld 都以 sp 为基址）
0f1e:  sret               # Supervisor Trap Return：返回用户态
```

- 这些 `ld`（Load Doubleword）把 `SAVE_ALL` 存进 trapframe 的寄存器一个个读回来。
- **为什么 `sp` 最后才恢复**：前面所有 `ld X, N(sp)` 都依赖 `sp` 作基址指针，所以 `sp` 必须留在最后一个 `ld`。

### 5.3 直接跳到 sret 前

因为恢复寄存器太多，用临时断点一步到位：

```gdb
(gdb) tbreak *0xffffffffc0200f1e    # Temporary Breakpoint：sret 指令地址
(gdb) continue
Temporary breakpoint 3, __trapret () at kern/trap/trapentry.S:147
147         sret
```

`sret` = **Supervisor Trap Return（监管者陷阱返回）**：`ecall` 的逆操作，让 CPU 从 S 态回到 sepc 指定的地址、SPP 指定的特权级。

---

## 6. 阶段六：观察 QEMU 如何模拟 sret（终端 3）

回到 gdb#2：

```gdb
(gdb) break helper_sret
Breakpoint 3 at .../op_helper.c:75
(gdb) break riscv_cpu_set_mode
(gdb) continue
...
Thread 2 "qemu-system-ris" hit Breakpoint 3,
    helper_sret (env=0x..., cpu_pc_deb=...) at op_helper.c:75
75      {
```

`helper_sret` 是 QEMU 里「执行 sret 指令」的 C 函数（对应源码 `op_helper.c:74-102`）。

### 6.1 读 sret 前的状态

```gdb
(gdb) p ((CPURISCVState *)$rbp)->priv
$8 = 1                                     # S 态（PRV_S = 1）
(gdb) p/x ((CPURISCVState *)$rbp)->sepc
$11 = 0x800106                             # sret 要返回的地址
(gdb) p/x ((CPURISCVState *)$rbp)->mstatus
$12 = 0x8000000000046020
(gdb) p (((CPURISCVState *)$rbp)->mstatus >> 8) & 1
$13 = 0                                    # SPP = 0，将返回 U 态
```

- `$rbp` 是 x86 的基址寄存器，QEMU 的 TCG 把「guest 的 env 指针」固定在 `$rbp`（TCG_AREG0），所以 `((CPURISCVState *)$rbp)` 就是 guest CPU 状态。
- `priv = 1`：执行 sret 前是 S 态，正确。
- `sepc = 0x800106`：这正是 **`ecall` 的下一条指令**（`ecall` 在 `0x800102`，+4 就是 `0x800106` 的 `sd a0,28(sp)`）。说明 sret 会把 PC 恢复到用户态继续执行系统调用之后的那条指令。
- `mstatus = 0x8000000000046020`：和 ecall 前相比，bit5 `SPIE=1`（说明即将恢复中断）、bit1 `SIE=0`（当前关中断），这正是「等待 sret 恢复」的状态。
- `SPP=0`（`(mstatus>>8)&1`）：sret 将返回 **U 态**。

### 6.2 sret 的三步操作（QEMU 源码 `op_helper.c:80-101`）

对照源码：

```c
target_ulong retpc = env->sepc;       // 1. 取返回地址
target_ulong prev_priv = get_field(mstatus, MSTATUS_SPP);  // 2. 取旧特权级
mstatus = set_field(mstatus, SIE, SPIE);   // 3. SIE = SPIE（恢复中断）
mstatus = set_field(mstatus, SPIE, 0);
mstatus = set_field(mstatus, SPP, PRV_U);  // SPP 复位为 U
riscv_cpu_set_mode(env, prev_priv);        // 4. 切回旧特权级（U）
return retpc;                              // 5. PC = retpc
```

### 6.3 命中断点：特权级切回 U 态

```gdb
(gdb) continue
Thread 2 "qemu-system-ris" hit Breakpoint 4.1,
    riscv_cpu_set_mode (env=..., newpriv=0) at cpu_helper.c:126
126     {

(gdb) p $rsi
$14 = 0                                     # newpriv = 0 = PRV_U
```

`riscv_cpu_set_mode` 的参数 `newpriv = 0`（U 态），执行 `env->priv = newpriv` 后，QEMU 里的 CPU 就从 S 态回到 U 态了。

**这与 ecall 阶段形成完美对照**：
- ecall 时 `riscv_cpu_set_mode(env, PRV_S)`，`priv` 从 0→1（U→S）；
- sret 时 `riscv_cpu_set_mode(env, PRV_U)`，`priv` 从 1→0（S→U）。

---

## 7. 关键数据串起来（给助教讲的一句话版）

1. **陷入**：用户态 `0x800102` 执行 `ecall` → QEMU `riscv_cpu_do_interrupt` 识别 `exception_index=8`（U_ECALL）→ 保存 `sepc=0x800102`、写 `scause=8`、`pc=stvec`、`priv: 0→1`（`riscv_cpu_set_mode`）→ 跳到内核 `__alltraps`（`0xffffffffc0200e54`）。

2. **处理**：ucore 的 `SAVE_ALL` 保存现场 → `trap()` 分发 → `syscall()` 按 a0=30 调 `sys_putc` → `RESTORE_ALL` 恢复现场。

3. **返回**：内核 `0xffffffffc0200f1e` 执行 `sret` → QEMU `helper_sret` 读 `sepc=0x800106`、`SPP=0` → `SIE=SPIE`、`SPP=U`、`priv: 1→0`（`riscv_cpu_set_mode`）→ PC 回到用户态 `0x800106` 继续跑。

4. **两条特权指令的本质**：`ecall` 和 `sret` 在真实硬件上是 CPU 原子完成「改 PC + 改特权级 + 改 mstatus」，而 QEMU 用 `riscv_cpu_do_interrupt` / `helper_sret` + `riscv_cpu_set_mode` 三个 C 函数软件模拟了这个过程。

---

## 8. 附：本次会话中用到的关键 gdb 命令全称

| gdb 命令 | 全称/含义 |
| --- | --- |
| `add-symbol-file <file>` | 加载额外二进制文件的符号表 |
| `break *<addr>` | 在指定地址设断点 |
| `tbreak *<addr>` | 临时断点，命中一次后自动删除 |
| `continue` / `c` | 继续运行直到下一个断点 |
| `si` | Step Instruction：单步执行**一条机器指令**（可进入函数） |
| `x/1i $pc` | Examine：以**指令**格式显示 `$pc` 处 1 条内容 |
| `x/6i $pc` | 显示 `$pc` 起 6 条指令 |
| `p/x <expr>` | Print：以十六进制打印表达式 |
| `$pc` | 程序计数器（Program Counter） |
| `$rdi`/`$rsi`/`$rbp` | x86-64 寄存器：第1参数/第2参数/基址寄存器 |
| `bt` | Backtrace：打印调用栈 |
| `delete breakpoints` | 删除所有断点 |
| `set debuginfod enabled off` | 关闭 debuginfod 自动下载符号 |

---

## 9. 实验结论

1. 通过 gdb#1（guest 视角）看到了 `ecall` 一步从用户地址 `0x800102` 跳到内核 `__alltraps`，以及 `sret` 从内核返回用户地址 `0x800106` 的完整路径。
2. 通过 gdb#2（host 视角）看到 QEMU 用 `riscv_cpu_do_interrupt` 模拟 `ecall`（委派、保存 sepc/scause、切 S 态），用 `helper_sret` 模拟 `sret`（恢复 sepc/SPP、切 U 态）。
3. 两条指令的核心是**特权级切换**（`riscv_cpu_set_mode`），`priv` 在 ecall 时 0→1、sret 时 1→0，形成闭环。
4. 这印证了 TCG 翻译机制：guest 的「硬件指令」被翻译成宿主机 C 函数调用，双重 GDB 观测的正是这两个层面的交汇点。
