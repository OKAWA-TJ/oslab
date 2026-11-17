# Lab2 gdb 调试页表查询过程 —— 完整操作步骤

> 用「双重 GDB」观察 QEMU 如何把虚拟地址翻译成物理地址（Sv39 页表走查）。
> 两个 GDB 目标不同：终端 2 用 **x86 host gdb** `attach` 到 QEMU 进程调试 QEMU 源码；终端 3 用 **riscv gdb** 连 `:1234` 调试 ucore 内核。

---

## 0. 前置准备

### 0.1 工具与产物

| 项 | 说明 |
| --- | --- |
| 调试版 QEMU（带符号） | `/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64` |
| 系统 QEMU（strip 版，**不要用**） | `/usr/local/bin/qemu-system-riscv64` |
| 宿主机 gdb | `gdb`（x86，`sudo apt install gdb` 若缺） |
| 交叉 gdb | `riscv64-unknown-elf-gdb` |
| 内核产物 | `code/bin/kernel`、`code/bin/ucore.img`（先 `make` 生成） |

### 0.2 一次性检查：确认 QEMU 带符号

```bash
nm /opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 | grep get_physical_address
# 应输出：0000000000395740 t get_physical_address
```

> ⚠️ 若看不到符号，说明用的是 strip 版，`list` 和 `break` 都会失败。必须用 `/opt/riscv/...` 这个调试版。

---

## 1. 终端 1：启动调试版 QEMU

```bash
cd /opt/riscv/oslab/code
/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64 \
  -machine virt -nographic -bios default \
  -device loader,file=bin/ucore.img,addr=0x80200000 -s -S &
```

> 若想走 make 流程，用 `make debug QEMU=/opt/riscv/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64`。
> 但直接跑上面这条（不经 make）更省心——后面 `pgrep` 不会误匹配到 make 包装进程。

- `-s`：在 1234 端口开 gdb stub（供终端 3 连接）
- `-S`：启动后冻结 CPU，停在复位向量 `0x1000`

---

## 2. 找到 QEMU 进程 PID

```bash
pgrep -f '^/opt/riscv/qemu-4.1.1'
```

- 只返回一个数字就是 QEMU 的 PID。
- ⚠️ 不要用 `pgrep -f qemu-system-riscv64`：如果经 `make debug QEMU=...` 启动，`make` 进程的命令行里也含这个字符串，会返回**两个** PID（一个是 make，一个是 QEMU）。
- 若不确定，用 `ps aux | grep qemu-system | grep -v grep` 看完整命令行，选**以 QEMU 路径开头**的那一行，别选 `make`。

---

## 3. 终端 2：host gdb 附加到 QEMU

```bash
sudo gdb          # attach 需要 root（ptrace_scope=1）
```

进入 gdb 后依次执行：

```gdb
(gdb) attach <PID>        # 换成第 2 步查到的 QEMU PID
(gdb) handle SIGPIPE nostop noprint
(gdb) list target/riscv/cpu_helper.c:155,180
(gdb) break get_physical_address if addr == 0xffffffffc02000d6
(gdb) continue
```

**预期（关键判据）**：

- `list` 能列出 `get_physical_address` 的源码（说明符号+源码路径都对了）。
- `break` 显示带文件行号：`Breakpoint 1 at 0x...: file /opt/riscv/qemu-4.1.1/target/riscv/cpu_helper.c, line 158.`（**不是** `pending`）。

**每条命令的作用**：

| 命令 | 作用 |
| --- | --- |
| `attach <PID>` | 把 gdb 挂到正在运行的 QEMU 进程 |
| `handle SIGPIPE nostop noprint` | 忽略 SIGPIPE 信号，否则 QEMU 多线程管道通信会打断 `continue` |
| `list ...:155,180` | 验证能否列出源码 |
| `break ... if addr == 0xffffffffc02000d6` | **条件断点**：只在被翻译地址等于 `kern_init` 时停 |
| `continue` | 放行 QEMU，等断点命中 |

---

## 4. 终端 3：riscv gdb 调试 ucore

```bash
cd /opt/riscv/oslab/code
make gdb
```

（等价于 `riscv64-unknown-elf-gdb -ex 'file bin/kernel' -ex 'set arch riscv:rv64' -ex 'target remote localhost:1234'`）

```gdb
(gdb) break kern_init
(gdb) continue
```

预期终端 3 最终停在：

```
Breakpoint 1, kern_init () at kern/init/init.c:30
30      memset(edata, 0, end - edata);
```

---

## 5. 回到终端 2：观察页表走查

终端 3 执行 `break kern_init` + `continue` 后，终端 2 会停在 `get_physical_address` **共 3 次**，要区分（第 2 次才是真正要看的 Sv39 走查）：

| 停住的时机 | 触发原因 | `satp` | `access_type` | 处理 |
| --- | --- | --- | --- | --- |
| 第 1 次 | riscv gdb **插入断点**，翻译断点地址 | `0x0`（MODE=0） | 0 | `continue` 跳过 |
| 第 2 次 | 内核真正**取指** `kern_init` | Sv39（MODE=8） | 2（取指） | ✅ 停下来观察 |
| 第 3 次 | riscv gdb **删除断点**（退出时） | Sv39 | 0 | `continue` 跳过 |

**快速判别**：停住后先 `p/x env->satp` 和 `p/x access_type`。

- `satp` 低 60 位为 0 → 第 1 次（断点插入），`continue`。
- `satp` 高 4 位 = 8 且 `access_type == 2` → 第 2 次（真正走查），观察。
- `access_type == 0` 且 `satp` = Sv39 → 第 3 次（断点删除），`continue`。

**第 2 次停住时，依次执行**：

```gdb
(gdb) bt                 # 调用栈：应有 riscv_cpu_tlb_fill ← tlb_fill ← get_page_addr_code
(gdb) p/x addr           # 被翻译的虚拟地址 = 0xffffffffc02000d6
(gdb) p/x env->satp      # 页表基址寄存器 = 0x8000000000080205（MODE=8 Sv39）
(gdb) list 155,340       # 看 get_physical_address 全貌（含走查循环）
(gdb) next               # 单步往下，观察走查循环
(gdb) p/x pa             # 翻译出的物理地址 = 0x80200000
(gdb) p/x prot           # 权限 = 0x7（R|W|X）
```

`bt` 抓到的调用栈（9 帧，写报告用）：

```
#0  get_physical_address      target/riscv/cpu_helper.c:158
#1  riscv_cpu_tlb_fill        target/riscv/cpu_helper.c:451
#2  tlb_fill                  accel/tcg/cputlb.c:878
#3  get_page_addr_code        include/exec/cpu-all.h:404
#4  tb_htable_lookup          accel/tcg/cpu-exec.c:339
#5  tb_lookup__cpu_state      include/exec/tb-lookup.h:43
#6  helper_lookup_tb_ptr      accel/tcg/tcg-runtime.c:154
#7  code_gen_buffer           (TCG 动态生成的 host 代码)
#8  cpu_tb_exec               accel/tcg/cpu-exec.c:173
#9  cpu_loop_exec_tb          accel/tcg/cpu-exec.c:621
```

---

## 6. 结果解读（地址翻译全过程）

| 量 | 值 | 含义 |
| --- | --- | --- |
| `addr` | `0xffffffffc02000d6` | 被翻译的虚拟地址 = `kern_init` |
| `satp` | `0x8000000000080205` | 高 4 位 `MODE=8`=Sv39；低 44 位根页表 `PPN=0x80205` |
| 根页表基址 | `0x80205 << 12 = 0x80205000` | 页表物理基址 |
| `VPN[2]` | `(addr>>30)&0x1ff = 0x1ff` | 第一级索引 = 511 |
| PTE 物理地址 | `0x80205000 + 511×8 = 0x80205ff8` | 去读这个 8 字节页表项 |
| `pa` | `0x80200000` | 翻译出的物理地址（页对齐） |
| `prot` | `0x7` | `PAGE_READ|WRITE|EXEC` |
| 最终物理地址 | `0x80200000 + 0xd6 = 0x802000d6` | = `PADDR(kern_init)` |

**为什么只走了一级**：lab2 的启动页表 `boot_page_table_sv39` 只填了一个 1GiB 大页（`entry.S` 里 `.quad (0x80000<<10)|0xcf`），在第一级 `VPN[2]=511` 处就是叶节点，所以 `levels=3` 的循环只迭代一次就命中返回。

**走查循环每次迭代只做两件事**（取索引 + 取页表项）：

```c
idx = (addr >> (PGSHIFT + ptshift)) & ((1 << ptidxbits) - 1);  // ① 取 VPN[i]（9 位）
pte_addr = base + idx * ptesize;                               // ② 算 PTE 物理地址
pte = ldq_phys(cs->as, pte_addr);                              // ③ 从物理内存读 8 字节 PTE
ppn = pte >> PTE_PPN_SHIFT;                                    // ④ 取 PTE 的 PPN 字段
```

- 内部节点（`V=1` 且 `R/W/X` 全 0）→ `base = ppn<<12`，进下一级
- 叶节点（`R/W/X` 至少一个为 1）→ 用 `ppn` 拼物理地址，走查结束

---

## 7. 终端 3 侧收尾

终端 2 第 2 次命中并放行后，终端 3 停在 `kern_init`，可验证：

```gdb
(gdb) p/x $pc        # = 0xffffffffc02000d6
(gdb) p/x $satp      # = 0x8000000000080205
(gdb) x/3i $pc       # 看 kern_init 前三条指令
```

结束调试：终端 3 `quit` → 终端 2 会再停一次（第 3 次，断点删除），`continue` 放行，然后终端 2 `quit`。

---

## 8. 常见坑汇总

| 坑 | 现象 | 解决 |
| --- | --- | --- |
| 用 strip 版 QEMU | `list` 报 No source file、`break` 报 not defined → pending | 用 `/opt/riscv/qemu-4.1.1/.../qemu-system-riscv64` |
| `pgrep -f qemu-system-riscv64` 返回两个 PID | attach 到了 make 进程（`Reading symbols from /usr/bin/make`） | 用 `pgrep -f '^/opt/riscv/qemu-4.1.1'`，或直接跑 QEMU 不经 make |
| `continue` 被打断卡死 | gdb 收到 SIGPIPE 停下 | `handle SIGPIPE nostop noprint` |
| `p idx`/`p levels` 报 `<optimized out>` | QEMU 是 `-O2 -g`，局部变量被优化 | 用参数 `addr`、`env->satp` 现场按公式重算 |
| riscv gdb 卡住不动 | 缺 `file bin/kernel`，断点变 pending | 先 `file bin/kernel` + `set arch riscv:rv64` |
