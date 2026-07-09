# 移位寄存器操作

## 帧缓冲格式

```
fb_r[64][16]  fb_g[64][16]  fb_b[64][16]   ← 每个 1024 字节
 1=亮 0=灭    行优先存储    每字节 8 像素 MSB=最左
```

### 像素 → 位映射

```
字节 0 (列 0-7):   [b7][b6][b5][b4][b3][b2][b1][b0]
                    x=0  x=1  x=2  x=3  x=4  x=5  x=6  x=7

字节 1 (列 8-15):  [b7] ... [b0]
                    x=8        x=15
...
字节 15 (列 120-127)
```

`hub75_set_pixel(x, y, r, g, b)`:
```c
bi = x >> 3;              // 字节索引 (0-15)
bm = 1 << (7 - (x & 7));  // 位掩码, x=0 → 0x80 (MSB), x=7 → 0x01 (LSB)
```

## prepare_shift_data(row) 逐行解析

```c
static void prepare_shift_data(uint8_t row) {
    uint8_t ru = row, rl = row + 32;     // [1] 上下半屏行号

    for (int x = 0; x < 128; x++) {       // [2] 逐列
        uint8_t bi = x >> 3;             // [3] fb 字节索引
        uint8_t bm = 1 << (7 - (x & 7)); // [3] fb 位掩码

        uint32_t pa = PA_DATA_CLR_MASK;  // [4] 默认全灭

        if (fb_r[ru][bi] & bm) pa |= GPIO_BSRR_BS3;  // R1 = PA3
        if (fb_g[ru][bi] & bm) pa |= GPIO_BSRR_BS4;  // G1 = PA4
        if (fb_b[ru][bi] & bm) pa |= GPIO_BSRR_BS5;  // B1 = PA5
        if (fb_r[rl][bi] & bm) pa |= GPIO_BSRR_BS6;  // R2 = PA6
        if (fb_g[rl][bi] & bm) pa |= GPIO_BSRR_BS7;  // G2 = PA7

        porta_bsrr[x] = pa;              // [5] 存 PORTA 数据

        if (fb_b[rl][bi] & bm)           // [6] B2 数据
            portb_bsrr[x] = PB_B2_BS;    //   ON:  仅置位
        else
            portb_bsrr[x] = ((uint32_t)PB_B2_BS) << 16;  // OFF: 仅复位
    }
}
```

### [1] 上下半屏行号

HUB75 面板每个行地址同时驱动两行：上半屏行 `row` 和下半屏行 `row+32`。
`ru = 0, rl = 32` → 上半行 0 + 下半行 32。对应 R1/G1/B1(上半) 和 R2/G2/B2(下半)。

### [2] 逐列遍历

128 个像素从左到右。每列数据写入 `porta_bsrr[x]` 和 `portb_bsrr[x]`。

### [3] fb 字节索引和位掩码

```
x=0:   bi=0, bm=0x80  → fb[y][0] 的 bit 7 (MSB) = 最左像素
x=7:   bi=0, bm=0x01  → fb[y][0] 的 bit 0 (LSB) = 第 8 像素
x=8:   bi=1, bm=0x80  → fb[y][1] 的 bit 7
x=127: bi=15, bm=0x01 → fb[y][15] 的 bit 0 = 最右像素
```

### [4] PA_DATA_CLR_MASK 默认全灭

```
PA_DATA_CLR_MASK = ((BS3|BS4|BS5|BS6|BS7) << 16) = 0x00F80000
```

写 BSRR 时，高 16 位的 bit19-23 为 1 → 复位 PA3-PA7。
这是"默认灭"的基础值。后续 if 语句对亮的像素置位。

### [5] BS 优先级

当像素亮时：pa 的低 16 位（置位）和高 16 位（复位）同时设了对应位。
BS（置位）优先于 BR（复位），最终引脚为高。这是 STM32 硬件保证的行为。

### [6] B2 单独处理 — 避免 BS+BR 冲突

旧代码：B2 亮时 `pb = (PB_B2_BS<<16) | PB_B2_BS` → 同时设置位和复位位。
虽然 BS 优先能正确输出，但不优雅。

新代码：按值只选 set 或 reset：
- B2=1: `portb_bsrr[x] = PB_B2_BS` (仅 set)
- B2=0: `portb_bsrr[x] = (PB_B2_BS<<16)` (仅 reset)

**注意**：`portb_bsrr` **不包含 CLK 位**。CLK 在 `shift_out_data` 中单独控制。

## shift_out_data() 逐行解析

```c
static void shift_out_data(void) {
    for (int x = 0; x < 128; x++) {         // [1] 从 x=0 开始
        GPIOA->BSRR = porta_bsrr[x];         // [2] PORTA 数据就位
        GPIOB->BSRR = portb_bsrr[x];         // [3] PORTB B2 数据就位
        __NOP();                              // [4] 建立时间
        GPIOB->BSRR = PB_CLK_BS;             // [5] CLK 上升沿 → 采样!
        __NOP(); __NOP();                     // [6] 保持
        GPIOB->BRR  = PB_CLK_BR;             // [7] CLK 下降沿
    }
}
```

### 每像素的 GPIO 时序

```
时间 →
GPIOA: ────< PORTA 数据 x >────────────────────────────
GPIOB: ────< B2 数据 x >────< CLK=1 >────────< CLK=0 >
              ↑ t=0          ↑ t=42ns    ↑ t=70ns  ↑ t=98ns
                             采样瞬间!
```

### [1] 移位顺序: x=0 先 → 去远端

74HC595 移位链：数据从 SER 输入，每 CLK 脉冲右移 1 位。
经过 128 个 CLK，第 1 位到达最远的寄存器（最右列）。

**x=0（最左像素）先移入 → 到达最右列 → 面板左右方向取决于近端/远端映射。**

若画面反了，把 `for (int x = 0; x < 128; x++)` 改成 `x = 127; x >= 0; x--`。

### [2-3] 数据就位

PORTA: R1(PA3) G1(PA4) B1(PA5) R2(PA6) G2(PA7) — 5 个数据信号同时更新。
PORTB: B2(PB0) — 第 6 个数据信号（下半屏蓝色）。

### [4] __NOP() — 建立时间

每 NOP = 1 个 CPU 周期 @ 72MHz = 13.9ns。1 个 NOP 提供 ~14ns 建立时间。
虽然低于 74HC595 官方要求的 20ns，但在实践中可靠（引脚有额外 RC 延迟）。

### [5] CLK 上升沿

`GPIOB->BSRR = PB_CLK_BS` = `(1 << 13)` = `0x2000`。

写 BSRR 低 16 位 → 仅 set PB13。**不影响 PB0 (B2) 和其他引脚**。
这是关键：B2 已在步骤 [3] 稳定，CLK 独立变化采样正确数据。

### [6] 保持时间

2×NOP = 28ns 保持 CLK 高。74HC595 要求 CLK 高 ≥ 20ns → 满足。

### [7] CLK 下降沿

`GPIOB->BRR = PB_CLK_BR` = `(1 << 13)` = `0x2000`。

写 BRR 低 16 位 → 复位 PB13 → CLK=0。准备下一个像素。
每个像素总时间 ≈ 98ns → 等效 CLK 频率 ≈ 10MHz。

## 为什么不用 SPI 外设

STM32F103 的 SPI 最高 18MHz（APB2=72MHz / 4）。但：
- SPI 是 1 根数据线（MOSI），HUB75 需要 6 根（R1/G1/B1/R2/G2/B2）
- 6 根数据线需要 6 个 SPI → STM32F103 只有 2 个
- 软件 bit-bang 更灵活，~10MHz 等效速度足够 128 列 < 40µs

## 为什么预计算 BSRR 数组

```
方案 A: ISR 内实时计算（极慢）
  for x in 0..127:
    实时读 fb, 位运算, 写 GPIO
  时间: ~200µs @ -Os ← ISR 会超时!

方案 B: 预计算 BSRR 表（本项目）
  prepare_shift_data: 在 ISR 内, 但只写 SRAM, ~92µs
  shift_out_data: 查表 + GPIO 写, ~34µs
```

BSRR 表 (porta_bsrr[128] + portb_bsrr[128]) = 512 + 512 = 1024 字节 SRAM。
用 1KB 换 ISR 内 ~100µs 的节省，完全值得。
