# 亮度控制

## 原理：OE 占空比

LED 亮度 = 电流 × 点亮时间比例。

HUB75 面板的 OE 引脚控制所有 LED 驱动器的输出使能：
- OE=0 → LED 亮
- OE=1 → LED 灭

亮度控制 = 调节 OE 在每行周期中为低的时间比例（占空比）。

```
行周期 = 350µs
┌──────────┬──────────────────────┬──────────┐
│ OE=OFF   │ OE=ON (LED 亮)       │ OE=OFF   │
│ ~125µs   │ oe_on_cycles × 14ns  │ ~剩余    │
│ (暗场+移位)│ ← 亮度由这段长度决定 →  │          │
└──────────┴──────────────────────┴──────────┘
```

## 实现：NOP 延时循环

```c
// hub75_set_brightness(level):
oe_on_cycles = (uint16_t)(((uint32_t)OE_MAX_CYCLES * level) / 255);

// TIM2 ISR 内:
GPIOB->BRR = PB_OE_BR;              // OE=0 → LED 亮
{ uint16_t d = oe_on_cycles;         // 加载延时计数
  while (d--) __NOP(); }             // 忙等待
GPIOB->BSRR = PB_OE_BS;             // OE=1 → LED 灭
```

## 为什么用 NOP 循环而不是定时器硬件 PWM

### 方案 A: TIM PWM（❌ 不能用）
TIM2 的 PWM 输出需要通过 CH1-CH4 引脚。
CH1=PA0, CH2=PA1, CH3=PA2, CH4=PA3（或通过重映射）。
OE 在 PB15 — 没有任何 TIM2 通道能输出到 PB15。
TIM3/TIM4 通道也不能映射到 PB15。
→ **硬件 PWM 方案不可行。**

### 方案 B: NOP 忙等待（✓ 本项目方案）
直接在 ISR 中延时。简单、可靠、不需额外硬件。

**缺点**: 占用 CPU。但 TIM2 ISR 本身就独占这段时间，CPU 没有其他任务。

## 为什么内联汇编而不是 C 循环

### C 循环（`-Os` 编译）

```c
uint16_t d = oe_on_cycles;   // 非 volatile
while (d--) __NOP();
```

编译器生成的汇编 @ `-Os`:
```
ldrh  r3, [oe_on_cycles]    // 加载
uxth  r3, r3                // 零扩展 ← 多余!
cbnz  r3, loop              // 为 0 跳过
b     done
loop:
nop
subs  r3, #1
b.n   check                 // ← 跳回 uxth+cbnz!
check:
uxth  r3, r3
cbnz  r3, loop
done:
```

**每轮 7 个周期**！因为编译器将 `d--` 后的检查展开成了 `uxth + cbnz`，
且循环结构是"先 NOP, 再减, 再跳回检查"。

### 内联汇编（本项目）

```c
uint16_t d = oe_on_cycles;
if (d) {
    __asm__ volatile (
        "1: subs %0, #1\n"   // 减 1 (1 cy)
        "   nop\n"            // 空操作 (1 cy)
        "   bne  1b\n"        // 非零跳回 (2 cy taken)
        : "+r" (d)
    );
}
```

汇编输出:
```
subs  r3, #1     // 1 cy
nop              // 1 cy
bne   loop       // 2 cy (taken)
```

**每轮精确 4 个周期**。`subs` 同时更新标志位，`bne` 直接判断。

### 性能对比

| 方案 | cy/iter | 2000 次延时 | OE_MAX_CYCLES=1600 时 |
|------|---------|------------|----------------------|
| C 循环 | 7 | 14000 cy = 194 µs | ❌ ISR 超时 |
| 内联汇编 | 4 | 8000 cy = 111 µs | ✓ 余量 114 µs |

内联汇编节省的 83µs 是 ISR 能否在 350µs 内完成的关键。

## OE_MAX_CYCLES 的选择

```
OE_MAX_CYCLES = 1600

延时 @ 255 亮度: 1600 × 4 cy = 6400 cy = 89 µs → 占空比 89/350 = 25%
延时 @ 200 亮度: 1254 × 4 cy = 5016 cy = 70 µs → 占空比 70/350 = 20%
延时 @ 128 亮度:  803 × 4 cy = 3212 cy = 45 µs → 占空比 45/350 = 13%
```

OE_MAX_CYCLES 的选择约束：
1. **上限**: 延时 + prepare + shift + overhead < 350µs
2. **下限**: 亮度要足够可见

```
最大亮度 ISR: 89 + 92 + 34 + 10 = 225 µs < 350 µs ✓
```

若 OE_MAX_CYCLES = 2000:
```
延时 @ 255: 2000 × 4 = 8000 cy = 111 µs
ISR 总: 111 + 92 + 34 + 10 = 247 µs < 350 µs ✓ (余量 103µs)
```

当前 1600 是保守选择。实际可安全提升到 2000。

## LED 非线性 & 伽马

人眼对低亮度变化敏感，对高亮度不敏感。线性 PWM 占空比的感知亮度是非线性的。

当前实现: `oe_on_cycles ∝ level`（线性）。
改进方向: 添加伽马校正表 `oe_on_cycles = gamma_table[level]`。

## Python 端 FRC（帧率控制）亮度

`mp4_to_hex.py` 和旧 `send_video.py` 使用 2-bit FRC 实现 64 色：
- MSB 帧 weight=500, LSB 帧 weight=250 (2:1)
- MSB 贡献 2/3 视觉亮度, LSB 贡献 1/3
- 人眼时间积分 → 4 级有效亮度 × RGB 各 4 级 = 64 色

`play.py` 当前使用 Floyd-Steinberg 抖动到 1bit（纯黑白），
不使用 FRC。如需 FRC，在 Python 端生成 MSB+LSB 帧交替发送。
