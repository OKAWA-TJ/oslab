# Lab3 实现代码详解

> 本文档逐行讲解 lab3 中**我们亲手补全的两处代码**：
>
> 1. `kern/trap/trapentry.S` —— `RESTORE_ALL` 宏与 `__alltraps` 入口（功能模块一：Trap 上下文恢复与 Trap 入口）。
> 2. `kern/trap/trap.c` —— `instruction_length` 辅助函数与 `interrupt_handler` / `exception_handler`（功能模块二：中断与异常处理）。
>
> 其余代码（`SAVE_ALL`、`trap_dispatch`、`trap`、`idt_init`、`clock.c`、`intr.c` 等）为框架提供，仅在需要对照时提及。

---

## 0. 总览：两处代码在整条 Trap 链路中的位置

lab3 的核心是让内核学会「**被打断 → 保存现场 → 用 C 处理 → 恢复现场 → 接着跑**」。这条闭环由三段组成，我们的代码覆盖了后两段：

```
时钟到期 / ebreak
  → 硬件陷入（sepc←pc，scause←原因，stvec→__alltraps）
  → __alltraps → SAVE_ALL（框架提供：压栈构造 trapframe）
  → move a0,sp; jal trap（我们实现：进入 C）
      → trap() → trap_dispatch()（框架提供：按最高位分发）
          ├─ 中断 → interrupt_handler（我们实现）
          └─ 异常 → exception_handler（我们实现）
  → 返回 __trapret → RESTORE_ALL（我们实现：出栈恢复）
  → sret 返回原执行流
```

两个文件的分工：

| 文件 | 功能 | 关键点 |
|---|---|---|
| `trapentry.S` | 现场保存/恢复 + 入口衔接 | `sp` 必须最后恢复；`a0=sp` 传 trapframe |
| `trap.c` | 中断/异常分类处理 | 掩掉 bit63；时钟续命；按指令长度修 `epc` |

---

## 一、功能模块一：`kern/trap/trapentry.S`

### 1.1 背景：先看框架给的 `SAVE_ALL`，它决定了我们要怎么恢复

`RESTORE_ALL` 是 `SAVE_ALL` 的严格逆操作，所以必须先看懂 `SAVE_ALL` 把现场**存成了什么布局**：

```asm
.macro SAVE_ALL
    csrw sscratch, sp          # ① 旧 sp 先暂存到 sscratch（因为马上要改 sp）

    addi sp, sp, -36 * REGBYTES # ② sp 下移 36 槽，在栈上开一块 trapframe

    # ③ 依次保存 32 个通用寄存器 x0~x31 到偏移 0~31（x2 先跳过）
    STORE x0, 0*REGBYTES(sp)
    STORE x1, 1*REGBYTES(sp)
    ...                         # x3~x31
    STORE x31, 31*REGBYTES(sp)

    # ④ 捞回旧 sp，并读出 4 个 CSR
    csrrw s0, sscratch, x0      #   s0 = 旧 sp，同时 sscratch 清零
    csrr s1, sstatus            #   s1 = sstatus
    csrr s2, sepc               #   s2 = sepc
    csrr s3, stval              #   s3 = stval
    csrr s4, scause             #   s4 = scause

    # ⑤ 把旧 sp 与 4 个 CSR 存到 trapframe 的对应槽位
    STORE s0, 2*REGBYTES(sp)    #   偏移 2  = 旧 sp
    STORE s1, 32*REGBYTES(sp)   #   偏移 32 = status
    STORE s2, 33*REGBYTES(sp)   #   偏移 33 = epc
    STORE s3, 34*REGBYTES(sp)   #   偏移 34 = badvaddr
    STORE s4, 35*REGBYTES(sp)   #   偏移 35 = cause
.endm
```

存完后的内存布局，与 [trap.h](../../code/kern/trap/trap.h) 里的 `struct trapframe` 一一对应：

```
偏移(×8字节)  0..31           32       33      34         35
          ┌─────────────┬────────┬───────┬─────────┬─────────┐
内容      │ x0~x31(GPR) │ status │ epc   │ badvaddr│ cause   │
          └─────────────┴────────┴───────┴─────────┴─────────┘
对应 struct pushregs    status   epc    badvaddr   cause
```

> 记住两个关键点：
> 1. **`x2(sp)` 的保存路径特殊**：它先经 `sscratch` 中转（①→④），最后才存到偏移 2。因此恢复时也不能和别的寄存器一视同仁。
> 2. **`sscratch` 在 ④ 里被清零了**，且之后一直是 0（本实验始终在 S 态）。所以恢复时**不用**恢复 `sscratch`。

---

### 1.2 `RESTORE_ALL` 详解

```asm
.macro RESTORE_ALL

    # 与 SAVE_ALL 严格对应：从栈上的 trapframe 恢复处理器状态。
    # 顺序上必须先恢复 sstatus / sepc 两个 CSR，再恢复通用寄存器，
    # 最后才能恢复 sp(x2)，因为此前的所有 LOAD 都以 sp 作为基址。

    # 先取出保存的 sstatus 与 sepc，借用 s1/s2 作临时寄存器
    LOAD s1, 32*REGBYTES(sp)       # s1 = 陷入前保存的 sstatus
    LOAD s2, 33*REGBYTES(sp)       # s2 = 陷入前保存的 sepc

    csrw sstatus, s1               # 恢复 sstatus（SIE/SPP/SPIE 等）
    csrw sepc, s2                  # 恢复 sepc，sret 将跳回该地址继续执行

    # 恢复除 x2(sp) 之外的全部通用寄存器
    LOAD x1, 1*REGBYTES(sp)        # ra
    LOAD x3, 3*REGBYTES(sp)        # gp
    LOAD x4, 4*REGBYTES(sp)        # tp
    LOAD x5, 5*REGBYTES(sp)        # t0
    LOAD x6, 6*REGBYTES(sp)        # t1
    LOAD x7, 7*REGBYTES(sp)        # t2
    LOAD x8, 8*REGBYTES(sp)        # s0
    LOAD x9, 9*REGBYTES(sp)        # s1
    LOAD x10, 10*REGBYTES(sp)      # a0
    LOAD x11, 11*REGBYTES(sp)      # a1
    LOAD x12, 12*REGBYTES(sp)      # a2
    LOAD x13, 13*REGBYTES(sp)      # a3
    LOAD x14, 14*REGBYTES(sp)      # a4
    LOAD x15, 15*REGBYTES(sp)      # a5
    LOAD x16, 16*REGBYTES(sp)      # a6
    LOAD x17, 17*REGBYTES(sp)      # a7
    LOAD x18, 18*REGBYTES(sp)      # s2
    LOAD x19, 19*REGBYTES(sp)      # s3
    LOAD x20, 20*REGBYTES(sp)      # s4
    LOAD x21, 21*REGBYTES(sp)      # s5
    LOAD x22, 22*REGBYTES(sp)      # s6
    LOAD x23, 23*REGBYTES(sp)      # s7
    LOAD x24, 24*REGBYTES(sp)      # s8
    LOAD x25, 25*REGBYTES(sp)      # s9
    LOAD x26, 26*REGBYTES(sp)      # s10
    LOAD x27, 27*REGBYTES(sp)      # s11
    LOAD x28, 28*REGBYTES(sp)      # t3
    LOAD x29, 29*REGBYTES(sp)      # t4
    LOAD x30, 30*REGBYTES(sp)      # t5
    LOAD x31, 31*REGBYTES(sp)      # t6

    # 最后恢复 sp(x2)。执行完这条后 sp 已不再指向 trapframe，
    # 不能再通过 sp 访问栈上保存的任何内容。
    LOAD x2, 2*REGBYTES(sp)        # sp
.endm
```

#### 拆成三段理解，顺序不可乱

**第一段：先恢复两个 CSR（`sstatus`、`sepc`）**

```asm
LOAD s1, 32*REGBYTES(sp)    # s1 = sstatus
LOAD s2, 33*REGBYTES(sp)    # s2 = sepc
csrw sstatus, s1
csrw sepc, s2
```

- 偏移 32、33 就是 trapframe 里的 `status`、`epc`。
- 为什么要**最先**？因为后面要借用 `s1`（x9）、`s2`（x18）当临时寄存器去加载别的值；先把它们写进 CSR 之后，这两个寄存器就「用完即弃」、可以随便覆盖了。
- `sepc` 是「陷入时的 PC」，`sret` 最后就是跳回这个地址，所以必须先写回。

**第二段：恢复除 `sp` 外的所有通用寄存器**

```asm
LOAD x1, 1*REGBYTES(sp)    # ra
LOAD x3, 3*REGBYTES(sp)    # gp
...                        # 逐个 x4~x31
LOAD x31, 31*REGBYTES(sp)  # t6
```

- 偏移 0~31 对应 `struct pushregs`（`zero/ra/sp/gp/.../t6`），即 `x0`~`x31`。
- 故意跳过两个：`x0`（zero，硬连线恒 0，无需恢复）和 `x2`（sp，留到最后）。
- 这一段把 `s1`、`s2` 也 `LOAD` 回来了（x9、x18），正好覆盖掉第一段里当临时值的用法——但此时 `sstatus`/`sepc` 已经安全写回 CSR，覆盖无影响。

**第三段：最后才恢复 `sp`**

```asm
LOAD x2, 2*REGBYTES(sp)    # sp
```

- 为什么 `sp` 必须**最后**？因为前面所有 `LOAD` 都在用 `sp` 当基址去访问 trapframe。一旦先改了 `sp`，就再也找不到 trapframe 了。
- 这条之后 `sp` 恢复成「陷入前」的值，trapframe 这块栈空间也就自然「归还」了。

#### 一个易忽略点：不恢复 `sscratch`

本实验所有 Trap 都是 S 态自陷，`sscratch` 的约定值就是 0（`SAVE_ALL` 里 `csrrw` 已经把它清零）。所以 `RESTORE_ALL` 不需要、也不应该去动它。将来做用户态（U 态陷入 S 态）时，`sscratch` 才需要参与「用户栈/内核栈切换」。

---

### 1.3 `__alltraps` 详解

```asm
    .globl __alltraps
    .align(2)
__alltraps:
    SAVE_ALL

    # 按照 RISC-V 调用约定，把 trapframe 的地址作为 trap() 的参数传入。
    # SAVE_ALL 结束后 sp 恰好指向栈上的 trapframe，因此：
    #   move a0, sp  -> a0 = &trapframe（第一个参数）
    #   jal  trap    -> 调用 trap(struct trapframe *tf)
    # trap() 是普通 C 函数，遵守调用约定，返回后 sp 仍指向 trapframe，
    # 因此随后落入 __trapret 时 RESTORE_ALL 仍能通过 sp 找到上下文。
    move  a0, sp
    jal   trap

    .globl __trapret
__trapret:
    RESTORE_ALL
    # return from supervisor call
    sret
```

#### 逐行解释

1. **`move a0, sp`**：按 RISC-V 调用约定，C 函数的第一个参数放 `a0`。`SAVE_ALL` 结束后 `sp` 恰好指向 trapframe，于是 `a0` 拿到 trapframe 指针。
2. **`jal trap`**：跳转到 C 函数 `trap(struct trapframe *tf)`。`jal` 会把返回地址写入 `ra`，但这无所谓——原来的 `ra` 已经躺在 trapframe 里（偏移 1），后面 `RESTORE_ALL` 会恢复它。
3. **`trap()` 返回后**：C 调用约定保证 callee 不改变 `sp`（`trap` 内部自己的临时栈帧用完会还原），所以 `sp` 仍指向 trapframe，直接落进 `__trapret`。
4. **`__trapret`**：`RESTORE_ALL` 出栈恢复现场，`sret` 完成特权返回（`pc←sepc`、`SIE←SPIE`）。

> 一句话：`__alltraps` 的本质就是「**把 `sp` 指向的 trapframe 当作参数，调用一次 C 函数**」，别的什么都不用做。

---

## 二、功能模块二：`kern/trap/trap.c`

### 2.1 头文件与常量（新增）

```c
#include <sbi.h>          // 新增：为了调用 sbi_shutdown()
...
#define TICK_NUM 100      // 框架原有：每 100 次打印一行
#define SHUTDOWN_AFTER 10 // 新增：打印满 10 行 "100 ticks" 后关机
```

- 骨架里只有 `TICK_NUM`，指导书提到的 `SHUTDOWN_AFTER` 需要自己补定义。
- `sbi_shutdown()` 声明在 [sbi.h](../../code/libs/sbi.h)，实现走 `ecall` 请求 M 态关机（`SBI_SHUTDOWN=8`）。

---

### 2.2 `instruction_length` 辅助函数

```c
// 根据 RISC-V 指令编码判断指令长度（字节数）：
//   最低 2 位 == 0b11  -> 32 位指令（4 字节）
//   否则              -> 16 位压缩指令（2 字节）
// 异常处理返回前必须跳过触发异常的那条指令，而非法指令/断点既可能是
// 4 字节指令也可能是 2 字节压缩指令（如 c.ebreak），因此不能一律 +4，
// 需要读取指令内容按编码动态判断。
static inline uintptr_t instruction_length(uintptr_t epc) {
    uint16_t instr = *(volatile uint16_t *)epc;
    return (instr & 0x3) == 0x3 ? 4 : 2;
}
```

#### 为什么需要它

异常（非法指令、断点）处理完后，必须**跳过触发异常的那条指令**，否则 `sret` 回到 `sepc` 还会再执行同一条出错指令，形成「异常 → 返回 → 又异常」的**死循环**。

但「跳过几条字节」不是常数：RISC-V 有 **2 字节压缩指令**（如 `c.ebreak`，编码 `0x9002`）和 **4 字节指令**（如 `ebreak`，编码 `0x00100073`）。所以必须动态判断。

#### 判断规则（RISC-V 官方规定的长度编码）

读 `epc` 处的前 16 位，看**最低 2 位**：

- `instr[1:0] == 0b11` → 32 位指令（4 字节）；
- 否则 → 16 位压缩指令（2 字节）。

> 完整规则还涵盖 48/64 位指令（最低 2 位为 `11` 且 `[4:2]` 为 `111`），但本实验只会遇到 2/4 字节指令，上述简化判断已足够。

---

### 2.3 `interrupt_handler` 详解

```c
void interrupt_handler(struct trapframe *tf) {
    // scause 的 bit63 是「中断/异常」标志位，低 63 位才是中断编号；
    // 用算术移位（左移丢掉 bit63，再右移）得到纯净的中断编号 cause。
    intptr_t cause = (tf->cause << 1) >> 1;

    switch (cause) {
        case IRQ_U_SOFT:  // 0 用户态软件中断
            cprintf("User software interrupt\n");
            break;
        case IRQ_S_SOFT:  // 1 S 态软件中断
            cprintf("Supervisor software interrupt\n");
            break;
        /* ... 其余软件/定时器/外部中断的区分提示 ... */
        case IRQ_S_TIMER: // 5 S 态定时器中断（时钟中断）
            // 1) 立即设置下一次时钟事件，否则时钟中断只会触发一次
            clock_set_next_event();
            // 2) 累加时钟中断计数
            ticks++;
            // 3) 每 TICK_NUM(100) 次（约 1 秒）输出一行统计信息
            if (ticks % TICK_NUM == 0) {
                print_ticks();
                // 4) 累计输出达到 SHUTDOWN_AFTER 次后关机
                if (ticks / TICK_NUM >= SHUTDOWN_AFTER) {
                    sbi_shutdown();
                }
            }
            break;
        default:
            // 无法识别的中断：打印提示并 dump 完整 trapframe 辅助调试
            cprintf("Unknown interrupt: cause %ld\n", cause);
            print_trapframe(tf);
            break;
    }
}
```

#### 关键点 1：为什么先做 `(tf->cause << 1) >> 1`

`scause` 的 bit63 是「中断(1)/异常(0)」标志，低 63 位才是真正编号。例如时钟中断的 `scause = 0x8000...0005`。

「左移再算术右移」这个技巧把 bit63 丢掉、得到纯净编号：

```
0x8000...0005  << 1  →  0x0000...000a   （最高位被移出去了）
0x0000...000a  >> 1  →  0x0000...0005   （算术右移，符号位补 0）
```

不这么做、直接拿 `tf->cause` 和 `IRQ_S_TIMER` 比，会因带最高位而失配。这是最容易踩的坑之一。

#### 关键点 2：时钟中断分支的四步缺一不可

```c
clock_set_next_event();   // ① 续命
ticks++;                  // ② 计数
if (ticks % TICK_NUM == 0) {      // ③ 每 100 次打印
    print_ticks();
    if (ticks / TICK_NUM >= SHUTDOWN_AFTER) sbi_shutdown();  // ④ 满 10 行关机
}
```

1. **`clock_set_next_event()` 必须放最前**：OpenSBI 的 `sbi_set_timer` 一次只设一个事件，处理函数里不续设，时钟就只响一次、`ticks` 永远停在 1。这就是指导书「一次只能设置一个时钟中断事件，采用『每次中断设下一次』」的落地。
2. **`ticks++`**：每收到一次时钟中断累加一次（`ticks` 是 `volatile size_t`，见 [clock.h](../../code/kern/driver/clock.h)）。
3. **每 `TICK_NUM`(100) 次打印**：`ticks % TICK_NUM == 0` 即每 100 次（约 1 秒）输出一行 `100 ticks`。
4. **累计输出满 `SHUTDOWN_AFTER` 次关机**：`ticks / TICK_NUM` 就是「已经打印了几行」，达到阈值就 `sbi_shutdown()`。

#### 关键点 3：`default` 分支

```c
cprintf("Unknown interrupt: cause %ld\n", cause);
print_trapframe(tf);
```

先打印一行提示，再 dump 整个 trapframe（[trap.c](../../code/kern/trap/trap.c) 里的 `print_trapframe` 会打印全部 32 个寄存器 + `status/epc/badvaddr/cause`）辅助调试。评分脚本正是靠 `Unknown interrupt: cause 15` 这串文本判断未知中断分支是否正确。

> 其余 `IRQ_U_SOFT`/`IRQ_H_*`/`IRQ_M_*`/`*_EXT` 等分支只是「基本类型区分 + 提示输出」，满足指导书「其他类型的中断只需要完成基本的类型区分和相应提示输出」的要求。

---

### 2.4 `exception_handler` 详解

```c
void exception_handler(struct trapframe *tf) {
    switch (tf->cause) {
        case CAUSE_ILLEGAL_INSTRUCTION:  // 0x2 非法指令
            cprintf("Illegal instruction at 0x%lx\n", tf->epc);
            tf->epc += instruction_length(tf->epc);  // 跳过这条非法指令
            break;
        case CAUSE_BREAKPOINT:  // 0x3 断点（ebreak）
            cprintf("Breakpoint at 0x%lx\n", tf->epc);
            tf->epc += instruction_length(tf->epc);  // 跳过 ebreak
            break;
        default:
            // 本实验不要求其它异常的恢复逻辑，dump trapframe 兜底
            print_trapframe(tf);
            break;
    }
}
```

#### 关键点：异常时 `tf->cause` 直接就是编号

异常的最高位是 0（`trap_dispatch` 正是靠 `(intptr_t)tf->cause < 0` 才把它分到异常分支），所以这里**不需要**像 `interrupt_handler` 那样再掩 bit63，直接 `switch (tf->cause)` 即可。

#### 关键点：`tf->epc += instruction_length(tf->epc)` 是防死循环的核心

- 非法指令（`CAUSE_ILLEGAL_INSTRUCTION`=2）：打印 `Illegal instruction at 0x...`，然后跳过这条非法指令。
- 断点（`CAUSE_BREAKPOINT`=3）：打印 `Breakpoint at 0x...`，然后跳过 `ebreak`。
- **偏移量用 `instruction_length` 动态算，而不是写死 `+4`**：因为 `ebreak` 常被汇编成 2 字节的 `c.ebreak`，写死 `+4` 会跳到下一条指令中间，破坏执行流。
- `default`：其它异常（如测试里直接传 `cause=20`）用 `print_trapframe` 兜底输出，评分脚本靠它打印的 `cause 0x00000014` 判断。

---

## 三、总结：三处设计对应的三个坑

| 代码位置 | 关键设计 | 对应坑 |
|---|---|---|
| `RESTORE_ALL` | `sp` 最后恢复 | 先恢复 `sp` 就找不到 trapframe 了（现场错乱） |
| `interrupt_handler` | 时钟分支先 `clock_set_next_event()` | 不续命时钟只响一次 |
| `exception_handler` | `tf->epc += instruction_length(...)` | 不修 `epc` 或一律 `+4` → 异常死循环 / 跳错 |
| `interrupt_handler` | `(tf->cause << 1) >> 1` 掩 bit63 | 带最高位直接比较会失配 |

把这四件事记住，lab3 的中断处理闭环就基本掌握了。
