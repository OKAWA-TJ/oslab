# Lab5 GDB 调试系统调用 —— 讲解稿

> 用途：向助教现场讲解「用户态 ecall 进入内核 → 内核处理 → sret 返回用户态」的完整过程。
> 用法：每步按「操作 → 说明 → 现象」念，说明部分就是可以直接说出口的话。
> 预计时长：8～10 分钟。

---

## 开场（约 40 秒）

> 老师好，我这次演示的是 lab5 的系统调用流程，用两个 GDB 同时观察：
>
> 一个是**终端 2 的 riscv gdb**，断在 `:1234`，调试的是我们写的 ucore 内核和用户程序；
> 另一个是**终端 3 的 x86 gdb**，直接 attach 到 QEMU 进程上，调试 QEMU 自己的源码。
>
> 为什么要两个？因为 `ecall` 和 `sret` 这两条特权指令，在真实硬件上是 CPU 完成的，但在 QEMU 里是 QEMU 用 C 函数模拟的。用第一个 GDB 我们能看见「指令停在哪」，用第二个 GDB 才能看见「这条指令背后 QEMU 做了什么」。
>
> 另外终端 1 里 QEMU 已经用 `-s -S` 启动并冻结在等调试器，这是为了让我们能从头控制。

---

## 第 1 步：启动 QEMU（终端 1）

**操作**

```bash
/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 \
  -machine virt -nographic -bios default \
  -device loader,file=bin/ucore.img,addr=0x80200000 -s -S
```

**说明**

> 这一步是用带符号的 QEMU 启动 ucore。关键是两个参数：`-s` 在 1234 端口开调试服务，`-S` 表示一启动就暂停，等调试器连上来才继续。所以我们要用调试版 QEMU，系统里那个 strip 过的版本断点加不上。

**现象**

> 敲完回车，终端 1 不动了，光标卡住。这是正常的——它在等 GDB 连接。

---

## 第 2 步：连接 gdb#1（终端 2）

**操作**

```bash
riscv64-unknown-elf-gdb -ex 'file bin/kernel' \
  -ex 'set arch riscv:rv64' -ex 'target remote localhost:1234'
```

**说明**

> 这一步加载内核符号表并连上 QEMU。`file bin/kernel` 让 GDB 认识内核函数名，`target remote` 就是连上刚才那个卡住的 QEMU。

**现象**

> 出现 `Remote debugging using localhost:1234`。如果第一次连接打印两行 `Ignoring packet error`，那是 QEMU 4.1.1 老 gdbstub 的协议提示，直接忽略。

---

## 第 3 步：加载用户程序符号

**操作**

```gdb
(gdb) add-symbol-file obj/__user_exit.out
```

**说明**

> 刚才只加载了内核符号，但我们要断的是**用户程序**的 `ecall`。用户程序是单独编译成 ELF 再嵌进内核的，所以要把它的符号表额外加进来，否则 `break main` 这种会找不到。

**现象**

> 提示 `add symbol table from file ...`，输入 `y` 回车，显示读取成功。

---

## 第 4 步：找到 ecall 的地址（在终端 1 或另开终端）

**操作**

```bash
riscv64-unknown-elf-objdump -d obj/__user_exit.out | sed -n '/<syscall>:/,/^$/p'
```

**说明**

> 用户程序加载在 `0x800000` 附近，`ecall` 在内联汇编里，`-O2` 优化后行号和指令对不齐，所以不用行号断点，直接反汇编看地址。看 `syscall` 这个函数，最后一条是 `0x800102: ecall`。

**现象**

> 输出里能看到 `800102: 00000073 ecall`，这就是我们后面要断的地址。

---

## 第 5 步：断在 ecall 上

**操作**

```gdb
(gdb) break *0x800102
(gdb) continue
(gdb) x/1i $pc
```

**说明**

> 按绝对地址下断点，然后让系统跑起来。系统启动、初始化、fork 出用户进程，第一次调用系统调用时就会命中。`x/1i $pc` 看一下当前指令是什么。

**现象**

> 停在 `0x800102 <syscall+46>: ecall`。注意这时 `ecall` **还没执行**，只是停在这条指令前面。QEMU 那边显示 `Continuing`，整个系统冻结。

---

## 第 6 步：gdb#2 附加到 QEMU（终端 3，先开好）

**操作**

```bash
sudo sysctl -w kernel.yama.ptrace_scope=0
pgrep -f qemu-system-riscv64     # 拿到 PID
gdb -q -p <PID>
```

**说明**

> 这一步是第二个 GDB，不去连 1234，而是直接 attach 到 QEMU 进程本身。Ubuntu 默认只允许 attach 自己的子进程，所以先放开 ptrace 限制。连上后先 `set debuginfod enabled off` 关掉无关下载，然后下两个断点：`break riscv_cpu_do_interrupt` 和 `break riscv_cpu_set_mode`，再 `continue`。

**现象**

> attach 成功，断点显示在 QEMU 的 `cpu_helper.c` 里。`continue` 后 QEMU 继续跑，但不会有输出——因为它正在主循环里等事件，这时**不要按 Ctrl+C**，要回 gdb#1 去单步触发。

---

## 第 7 步：单步执行 ecall —— 关键时刻

**操作**

```gdb
# 终端 2
(gdb) si
```

**说明**

> 这是整个演示最关键的一下。`si` 是单步执行一条指令，执行的就是 `ecall`。真实硬件上这一条指令会触发异常、跳进内核；在 QEMU 里，它就调用了 `riscv_cpu_do_interrupt`。所以一按下去，**终端 3 会自动停下**。

**现象**

> 终端 3 显示 `hit Breakpoint 1, riscv_cpu_do_interrupt (cs=...) at cpu_helper.c:504`。终端 2 则停在 `__alltraps` 入口。

---

## 第 8 步：在 gdb#2 里看异常类型和 CPU 状态（终端 3）

**操作**

```gdb
(gdb) p/x cs->exception_index
(gdb) p ((CPURISCVState *)cs->env_ptr)->priv
(gdb) p/x ((CPURISCVState *)cs->env_ptr)->stvec
```

**说明**

> 先确认异常号：`0x8` 就是用户态 ecall。再看特权级 `priv` 是 0，说明确实是从 U 态进来的。`stvec` 是内核陷阱入口地址，应该是 ucore 设的 `__alltraps`。
>
> 这里有个细节值得讲：为什么不直接 `p cs->priv`？因为 `cs` 是 `CPUState` 结构指针，真正的 CPU 状态在 `CPURISCVState env` 里，要通过 `cs->env_ptr` 转过去。也不是直接 `p env->priv`，因为 QEMU 是 `-O2` 编译，局部变量 `env` 被优化掉了，只能从结构体指针读内存里的值。

**现象**

> `exception_index = 0x8`，`priv = 0`，`stvec = 0xffffffffc0200e54`。这几个值对上了，说明我们断在了正确的位置。

---

## 第 9 步：单步跟一下状态切换（终端 3）

**操作**

```gdb
(gdb) list cpu_helper.c:503,570
(gdb) n          # 或 c 到下一个断点
```

**说明**

> 这里能看到 QEMU 处理 ecall 的核心动作：读委派寄存器 `medeleg`，决定这个异常交给 S 态处理；然后保存 `SPIE`、`SPP`，写 `scause = 8`、`sepc = 0x800102`，把 `pc` 设成 `stvec`，最后调 `riscv_cpu_set_mode(env, PRV_S)` 把特权级从 0 切到 1。

**现象**

> 断点 2 命中 `riscv_cpu_set_mode`，此时 `p $rsi` 是 1，即目标特权级是 S。再查 `priv` 已经变成 1，`scause = 0x8`，`sepc = 0x800102`。

> 顺便补一句：`sepc` 存的是**触发 ecall 的那条指令地址** `0x800102`。内核之后会把它加 4，变成下一条指令，否则返回后会重复执行 ecall。这一点在内核代码里 `trap.c` 的 `tf->epc += 4` 就能对应上。

---

## 第 10 步：收尾 gdb#2，回到内核（终端 3 → 终端 2）

**操作**

```gdb
# 终端 3
(gdb) delete breakpoints
(gdb) continue

# 终端 2
(gdb) break __trapret
(gdb) continue
```

**说明**

> 第一个 GDB 这边的观察结束，删掉断点让 QEMU 正常跑。回到终端 2，现在让 ucore 把系统调用处理完。`__trapret` 是内核的陷阱返回路径，里面是 `RESTORE_ALL` 加 `sret`，我们希望停在这，看它怎么返回用户态。

**现象**

> 终端 2 停在 `__trapret`，`trapentry.S` 第 145 行 `RESTORE_ALL`。

---

## 第 11 步：单步到 sret 前（终端 2）

**操作**

```gdb
(gdb) x/6i $pc
(gdb) si        # 反复几次，直到 $pc 指向 sret
(gdb) x/1i $pc
```

**说明**

> `RESTORE_ALL` 是把刚才保存的寄存器逐条恢复。可以边看边讲：先恢复 `sstatus` 和 `sepc`，再恢复通用寄存器，最后恢复 `sp`——顺序不能乱，因为前面所有 `ld` 都以 `sp` 为基址。单步到 `sret` 指令前停住，先别执行它。

**现象**

> `$pc` 指向 `0xffffffffc0200f1e <__trapret+0x5a>: sret`。这里提醒一句：`sret` 是**内核**里的指令，不在用户程序里，所以之前 `objdump` 用户程序是找不到它的，要用 `objdump -d bin/kernel | grep sret`。

---

## 第 12 步：gdb#2 观察 sret（终端 3 → 终端 2）

**操作**

```gdb
# 终端 3
(gdb) break helper_sret
(gdb) break riscv_cpu_set_mode
(gdb) continue

# 终端 2
(gdb) si
```

**说明**

> 和 ecall 一样，第二个 GDB 断在 QEMU 模拟 sret 的函数 `helper_sret` 上。然后回终端 2 执行 `sret`，终端 3 自动命中。

**现象**

> 终端 3 停在 `helper_sret`。

---

## 第 13 步：读 sret 前的状态并见证返回 U 态（终端 3）

**操作**

```gdb
(gdb) p ((CPURISCVState *)$rbp)->priv
(gdb) p/x ((CPURISCVState *)$rbp)->sepc
(gdb) p (((CPURISCVState *)$rbp)->mstatus >> 8) & 1
(gdb) continue          # 命中 riscv_cpu_set_mode 后
(gdb) p $rsi
```

**说明**

> 这里不能直接 `p env`，原因和前面一样是优化掉了，但 `helper_sret` 的第一个参数在 `$rdi`，而且 TCG 把 CPU 状态固定放在 `$rbp`，所以两种写法都可以，我们演示用 `$rbp`。
>
> 前面三项分别看：当前还在 S 态（`priv = 1`）；返回地址是 `0x800106`，正好是 ecall 的下一条；`mstatus` 的 SPP 位是 0，说明要返回的是 U 态。最后 `riscv_cpu_set_mode` 的第二个参数 `$rsi` 是 0，也就是 PRV_U——对照刚才 ecall 时是 1，一个进 S、一个回 U，正好对称。

**现象**

> `priv = 1`，`sepc = 0x800106`，SPP 位 = 0，`$rsi = 0`。执行完 `helper_sret` 后，CPU 跳回 `0x800106`，特权级回到 0，用户程序继续执行。

---

## 第 14 步：收尾

**操作**

```gdb
# 终端 3
(gdb) delete breakpoints
(gdb) continue
# 终端 2
(gdb) continue
# 回收环境
sudo sysctl -w kernel.yama.ptrace_scope=1
```

**说明**

> 删掉断点，两个 GDB 都 `continue`，用户程序正常跑完，终端 1 能看到 `exit pass.` 之类的输出。最后把 ptrace 限制改回默认值。

**现象**

> 终端 1 里 ucore 继续输出，直到测试程序结束。

---

## 总结（约 40 秒，收尾说）

> 整个流程可以用一句话概括：
>
> **用户程序执行 `ecall`（`0x800102`）→ QEMU 的 `riscv_cpu_do_interrupt` 保存现场、`priv` 从 0 变 1、跳到 `stvec` → ucore 在 `__alltraps` 里保存 trapframe、调 C 函数处理 → 处理完 `__trapret` 恢复现场 → `sret` 让 QEMU 的 `helper_sret` 把 `priv` 从 1 改回 0、跳到 `0x800106` → 用户程序接着跑。**
>
> 两个 GDB 的分工就是：**gdb#1 看 ucore 侧的指令流，gdb#2 看 QEMU 模拟的硬件行为**。特权级来回切换的那两个瞬间——`ecall` 时 `priv` 0→1、`sret` 时 1→0——就是 lab5「用户态与内核态隔离」最直接的证据。
