# 总体架构

## 数据流

```
┌──────────┐   UART (921600)   ┌─────────────┐   bin_buf    ┌──────────────┐
│  PC      │ ────────────────→ │ main.c      │ ──────────→ │ fb_r/g/b     │
│ play.py  │   binary frames   │ USART1 ISR   │  frame_ready│ [64][16]×3   │
└──────────┘                   └─────────────┘             └──────┬───────┘
                                                                  │
                                            TIM2 ISR (89 fps)     │
                                            ┌─────────────────────┘
                                            ▼
                              ┌──────────────────────────┐
                              │ prepare_shift_data(row)   │
                              │ 读 fb → 预计算 128 列 BSRR │
                              └──────────┬───────────────┘
                                         ▼
                              ┌──────────────────────────┐
                              │ shift_out_data()         │
                              │ GPIOA->BSRR (R1,G1,B1,   │
                              │             R2,G2)       │
                              │ GPIOB->BSRR (B2)         │
                              │ __NOP                    │
                              │ GPIOB->BSRR (CLK↑)       │
                              │ GPIOB->BRR  (CLK↓)       │
                              └──────────┬───────────────┘
                                         ▼
                              ┌──────────────────────────┐
                              │ HUB75 面板                │
                              │ 74HC595 × N 移位寄存器    │
                              │ → LED 点阵点亮           │
                              └──────────────────────────┘
```

## 两条独立流水线

### 流水线 1: 数据输入（低速, ~30fps）
```
UART ISR → 收二进制帧 → 设 frame_ready
main loop → 检测 frame_ready → hex_to_bin → hub75_write_fb_rgb/mono → 写 fb
```
运行于 main 上下文。写 fb 时 `NVIC_DisableIRQ(TIM2_IRQn)` 防止撕裂。

### 流水线 2: 扫描显示（高速, 89fps）
```
TIM2 ISR → 每一行: OE OFF → set_row_address → LAT → OE ON → 延时 → OE OFF
         → prepare_shift_data(下一行) → shift_out_data(下一行)
```
完全由 TIM2 硬件定时驱动，不依赖 main loop。每个 ISR 约 210µs。

## 为什么这样设计

### 为什么用寄存器而不是 HAL？
HAL 的 `HAL_GPIO_WritePin` 一次只能写一个引脚，操作 ODR 寄存器（读-改-写），128 列 × 6 数据引脚 = 768 次 RMW 操作。每次 ~200ns，共 ~150µs。太慢。

BSRR 原子写：一次写 32 位同时设置/清除最多 16 个引脚。每像素只需 3-4 次写。~37µs 完成全部 128 列。

### 为什么用 TIM2 而不是 SysTick？
SysTick 通常 1ms 一次（HAL 默认）。32 行 × 1ms = 32ms/帧 = 31fps，太慢且闪烁。

TIM2 自由运行模式（1MHz, ARR=0xFFFF），CCR1 比较中断实现精确定时。每行 350µs → 89fps。CCR1 在每个 ISR 内动态更新为 `row_start + 350`，实现自适应行周期。

### 为什么 OE 延时用 NOP 循环而不用定时器 PWM？
TIM2 的 PWM 输出需要硬件引脚映射（CH1→PA0 等），但 OE 在 PB15，TIM2 的通道输出不到这个引脚。NOP 循环简单可靠，`__attribute__((optimize("-Os")))` + 内联汇编保证精确 4cy/iter。

### 为什么选择中断优先级 USART1(6) > TIM2(8)？
921600bps 下每 10.85µs 一个字节。TIM2 ISR 执行时间 ~210µs，若 USART1 优先级低于 TIM2，期间会丢失 ~19 个字节（UART 只有 1 字节 FIFO）。USART1 ISR 极短（~0.3µs），抢断 TIM2 的影响可忽略（+6µs 总计）。
