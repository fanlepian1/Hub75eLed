# 总体架构

## 数据流

```
┌──────────┐   UART (921600)   ┌──────────────┐   dma_buf   ┌──────────────┐
│  PC      │ ────────────────→ │ DMA Channel5 │ ─────────→ │ fb_r/g/b     │
│ play.py  │   binary frames   │ 自动搬运      │ frame_ready│ [64][16]×3   │
└──────────┘                   │ DMA ISR×2/帧  │            └──────┬───────┘
                               └──────────────┘                   │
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

### 流水线 1: 数据输入（DMA 自动搬运, ~30fps）
```
DMA Channel5 → 阶段0: 自动收 6B 包头 → DMA ISR: 提取长度
             → 阶段1: 自动收 NB 数据  → DMA ISR: frame_ready=1
main loop    → 检测 frame_ready → hub75_write_fb_rgb/mono → 写 fb
```
每帧只进 **2 次** DMA ISR（各 ~0.5µs），其余时间 CPU 零参与。
写 fb 时 `NVIC_DisableIRQ(TIM2_IRQn)` 防止撕裂。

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

### 为什么用 DMA 而不是中断？
中断方式: 每字节触发一次 ISR，1030 次/帧 (mono) 或 3078 次/帧 (RGB)。
DMA 方式: 硬件自动搬运所有字节，每帧仅 2 次 ISR（两阶段各一次）。
DMA 不占用 CPU 周期，不和 TIM2 竞争，TIM2 ISR 定时完全不受影响。
