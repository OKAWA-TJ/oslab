#include <stdio.h>
#include <ulib.h>

int
main(void) {
    int one = 1, zero = 0, value;

    // C 标准规定除数为 0 是未定义行为(UB)，GCC 在 -O2 下会利用这一点把
    // 1/zero 优化成若干比较指令，根本不产生除法指令，因此运行时看不到
    // RISC-V 硬件"除零返回 -1"的语义（即使把 zero 声明为 volatile 也一样，
    // 编译器仍然可以假设除数非 0）。
    // 这里改用内联汇编强制执行一条真正的除法指令 divw：
    // 按 RISC-V 规范，任何数除以 0 都返回全 1(即 -1)，不触发异常。
    asm volatile("divw %0, %1, %2"
                 : "=r"(value)
                 : "r"(one), "r"(zero));

    cprintf("value is %d.\n", value);
    panic("FAIL: T.T\n");
}
