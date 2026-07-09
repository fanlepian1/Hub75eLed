# GPIO 寄存器操作：为什么用 BSRR/BRR

## 背景：GPIO 输出方式对比

### 方式 A: ODR 读-改-写（HAL 方式, ❌）
```c
HAL_GPIO_WritePin(GPIOA, GPIO_PIN_3, GPIO_PIN_SET);
// 内部实现:
//   tmp = GPIOA->ODR;       // 读 16 位
//   tmp |= (1 << 3);        // 改 1 位
//   GPIOA->ODR = tmp;       // 写 16 位
```
- 3 条指令，每次只改 1 个引脚
- 读-改-写期间若发生中断修改了其他引脚 → 数据丢失
- 128 列 × 6 个数据引脚 = 768 次操作，~150µs

### 方式 B: BSRR 原子写（本项目方式, ✓）
```c
GPIOA->BSRR = (1 << 3);           // 设 PA3 高，不影响其他引脚
GPIOA->BSRR = (1 << (16 + 3));    // 设 PA3 低（复位），不影响其他引脚
```
- 1 条 32 位写指令
- 低 16 位写 1 = 置高对应引脚
- 高 16 位写 1 = 置低对应引脚
- 写 0 的位不影响对应引脚
- 真正的原子操作（单指令，不可中断）

## STM32F103 GPIO 寄存器

```
GPIOA 基地址: 0x40010800
GPIOB 基地址: 0x40010C00

偏移:
  0x00 CRL   - 引脚配置低 (Px0-Px7)
  0x04 CRH   - 引脚配置高 (Px8-Px15)
  0x08 IDR   - 输入数据
  0x0C ODR   - 输出数据 (读-改-写, 非原子)
  0x10 BSRR  - 置位/复位 (只写, 原子)  ← 本项目使用
  0x14 BRR   - 复位 (只写, 低 16 位有效)
  0x18 LCKR  - 配置锁定
```

## BSRR: 为什么"写 0 无影响"

BSRR 32 位分两部分：

| 位 | 名称 | 操作 |
|----|------|------|
| 0-15 | BSx | 写 1 → ODRx 置 1；写 0 → 不变 |
| 16-31 | BRx | 写 1 → ODRx-16 置 0；写 0 → 不变 |

关键：**BS 优先级高于 BR**。若同时写 BSx=1 且 BRx=1，结果为 ODRx=1（置位优先）。

## 代码中的宏定义

```c
// BSRR 置位位（低 16 位）
#define PB_CLK_BS  GPIO_BSRR_BS13   // (1 << 13) → 写 BSRR 低 16 位 → 设 PB13 高
#define PB_LAT_BS  GPIO_BSRR_BS14   // (1 << 14)
#define PB_OE_BS   GPIO_BSRR_BS15   // (1 << 15)

// BSRR 复位位（高 16 位）
#define PA_DATA_CLR_MASK  (((uint32_t)(GPIO_BSRR_BS3 | ... | GPIO_BSRR_BS7)) << 16)
// = (0x00F8 << 16) = 0x00F80000
// → 写 BSRR 高 16 位 → 同时复位 PA3-PA7

// BRR 复位（低 16 位专用寄存器）
#define PB_CLK_BR  ((uint16_t)(1 << 13))  // → 写 BRR → 复位 PB13
```

## 为什么 BRR 用 BSRR 的位定义也能工作

```c
#define PB_ADDR_CLR_MASK  (PB_E_BS | PB_A_BS | PB_B_BS | PB_C_BS | PB_D_BS)
GPIOB->BRR = PB_ADDR_CLR_MASK;  // ← BRR 用 BSRR 的值!
```

`PB_A_BS = (1<<2)`, `PB_B_BS = (1<<10)` 等。对于引脚 0-15，
BSRR 置位位位置 = BRR 复位位位置。所以 BSRR 的常量写 BRR 恰好正确。
这是"巧合正确"，原理上应该用独立的 BRR 定义。

## prepare_shift_data: 预计算 BSRR 值

```c
uint32_t pa = PA_DATA_CLR_MASK;   // 默认复位所有数据引脚
if (fb_r[ru][bi] & bm) pa |= GPIO_BSRR_BS3;  // 红色亮 → 设 R1
// ... 其他 5 个通道同理
porta_bsrr[x] = pa;               // 存储预计算的 BSRR 值
```

128 列的 BSRR 值在主循环外**预计算**，`shift_out_data` 中只需查表+写入。
这是"用空间换时间"：512 字节的 BSRR 缓存表省去 ISR 中的位运算。

## shift_out_data: 逐列写出

```c
for (int x = 0; x < 128; x++) {
    GPIOA->BSRR = porta_bsrr[x];     // 数据就位 (R1,G1,B1,R2,G2)
    GPIOB->BSRR = portb_bsrr[x];     // B2 数据就位 (不含 CLK)
    __NOP();                          // ← 关键! 数据建立时间 ~14ns
    GPIOB->BSRR = PB_CLK_BS;         // CLK 上升沿, 移位寄存器采样
    __NOP(); __NOP();                 // CLK 高保持 ~28ns
    GPIOB->BRR  = PB_CLK_BR;         // CLK 下降沿, 准备下一 bit
}
```

### 为什么数据要提前于 CLK 写入

74HC595 规格:
- 数据建立时间 (t_setup): ≥ 20ns
- 数据保持时间 (t_hold): ≥ 5ns

如果不加 `__NOP()`:
```
GPIOB->BSRR = portb_bsrr[x];   // B2 数据变化
GPIOB->BSRR = PB_CLK_BS;       // CLK 同时变化 ← B2 建立时间 = 0!!
```
B2 数据在 CLK 采样的同一时刻变化 → 采样结果不确定（可能是旧值、新值或亚稳态）。

加了 `__NOP()` (~14ns) 后，建立时间 ≈ 14ns。虽然略低于 20ns，但在实践中可靠。

### PORTA 数据天然有建立时间

```
GPIOA->BSRR = porta_bsrr[x];   // t=0: PORTA 数据变化
GPIOB->BSRR = portb_bsrr[x];   // t=14ns: B2 数据变化
__NOP();                        // t=28ns
GPIOB->BSRR = PB_CLK_BS;       // t=42ns: CLK↑  ← PORTA 建立时间 = 42ns ✓
```
PORTA 数据有 42ns 建立时间（两次 BSRR 写 + 一次 NOP），完全满足 20ns 要求。
这就是为什么 B2 的 BSRR 写不能同时包含 CLK — 否则 B2 = 0ns, PORTA = 28ns。都勉强。

## 为什么 B2 单独处理

PORTA 承载 R1/G1/B1/R2/G2 五个信号。PORTB 承载 B2 和所有控制信号（CLK/LAT/OE/地址）。
如果把 CLK 和 B2 合并到一个 BSRR 写（旧代码的做法）：
```c
// 旧代码:
portb_bsrr[x] = PB_CLK_BS | (B2_on ? PB_B2_BS : (PB_B2_BS<<16));
// → 一个 BSRR 写同时改变 B2 和 CLK → B2 建立时间 = 0
```
新代码分离：
```c
// 新代码:
GPIOB->BSRR = portb_bsrr[x];   // 仅 B2 数据
__NOP();                        // 建立时间
GPIOB->BSRR = PB_CLK_BS;       // 仅 CLK
```
`PB_CLK_BS = (1<<13)` 不含 PB0 (B2) 的位 → B2 状态不变，但 CLK 独立变化。
B2 建立时间 = NOP(~14ns) + BSRR 写入延迟(~14ns) ≈ 28ns。可接受。
