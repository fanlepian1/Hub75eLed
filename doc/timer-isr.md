# TIM2 定时器 & 中断服务程序

## 定时器配置

```c
// hub75_init()
RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;   // 1. 开 TIM2 时钟
TIM2->PSC = 71;                         // 2. 预分频
TIM2->ARR = 0xFFFF;                     // 3. 自动重载（自由运行）
TIM2->CR1 = 0;                          // 4. 控制寄存器
TIM2->CCR1 = 1000;                      // 5. 首次中断时间
TIM2->DIER = TIM_DIER_CC1IE;           // 6. 使能 CC1 中断
TIM2->SR = 0;                           // 7. 清所有标志
TIM2->EGR = TIM_EGR_UG;                // 8. 生成更新事件
NVIC_SetPriority(TIM2_IRQn, 8);        // 9. 中断优先级
NVIC_EnableIRQ(TIM2_IRQn);             //10. 使能 NVIC
TIM2->CR1 |= TIM_CR1_CEN;              //11. 启动计数器
```

### 逐行解释

#### 1. 时钟使能
TIM2 挂在 APB1 总线上。必须先开时钟才能访问寄存器。

#### 2. PSC = 71 — 为什么是 71
```
系统时钟: HSE 8MHz × PLL9 = 72MHz
APB1 时钟: 72MHz / 2 = 36MHz  (APB1CLKDivider = HCLK_DIV2)
TIM2 时钟: 2 × 36MHz = 72MHz  (APB1 prescaler > 1 时，定时器时钟 ×2)

CK_CNT = 72MHz / (71 + 1) = 1 MHz = 1µs/tick
```
PSC = 71 让计数器 1µs 加 1，方便直接以 µs 为单位编程。

#### 3. ARR = 0xFFFF — 自由运行模式
16 位计数器最大值为 65535。ARR 设最大意味着计数器自由运行，
从 0 计数到 65535，然后溢出回 0（约 65.5ms 一个循环）。
行周期由 CCR1 控制，ARR 只决定溢出周期。

#### 4. CR1 = 0
- CEN=0: 暂不启动
- UDIS=0: 更新事件使能
- ARPE=0: ARR 无预装载（直接写生效）

#### 5. CCR1 = 1000 — 启动延时
首次中断在 1000µs (1ms) 后触发。这个延时确保 `main()` 中的
`hub75_set_brightness` 和 `draw_test_pattern` 在首次 ISR 前完成。

#### 6. DIER = TIM_DIER_CC1IE
仅使能 CC1 比较中断。不使能更新中断（UIE=0），避免 ARR 溢出时多余的中断。

#### 7. SR = 0 — 清标志
写 0 到 SR 清所有中断标志，避免挂起的中断在使能后立刻触发。

#### 8. EGR = TIM_EGR_UG — 为什么必须加
`EGR->UG` 生成软件更新事件。这个事件**必须**在 CEN 之前触发，因为：
- 将 PSC 预分频值（71）从影子寄存器加载到实际分频器
- 将 ARR 值加载到影子寄存器
- 复位计数器 CNT 到 0
- 复位预分频器计数器

若不加 UG，PSC 的值要等到第一次计数器溢出时才加载（可能是 65ms 后），
在此之前 TIM2 以默认 PSC=0 运行（72MHz/1 = 72MHz, 0.014µs/tick），
计数速度完全错误。

#### 9. NVIC 优先级 8
0=最高, 15=最低。TIM2=8 低于 USART1=6，可被 UART 中断抢断。

#### 10-11. 使能并启动
NVIC 使能 + CR1.CEN 置 1 → 计数器从 0 开始递增。

## TIM2_IRQHandler 逐行解析

```c
void TIM2_IRQHandler(void) {
    TIM2->SR = ~TIM_SR_CC1IF;          // [A] 清中断标志
    uint16_t row_start = TIM2->CNT;    // [B] 读当前计数值

    GPIOB->BSRR = PB_OE_BS;            // [C] OE=OFF (暗场)

    if (!first_tick) {                 // [D] 首次跳过行地址设置
        set_row_address(disp_row);     // [E] 设置行地址
        GPIOB->BSRR = PB_LAT_BS;       // [F] LAT 上升沿
        __NOP(); __NOP(); __NOP();      // [F] 保持 ~42ns
        GPIOB->BRR  = PB_LAT_BR;       // [F] LAT 下降沿
    } else {
        GPIOB->BSRR = PB_LAT_BS;        // [G] first_tick: 只 LAT
        __NOP(); __NOP(); __NOP();
        GPIOB->BRR  = PB_LAT_BR;
        first_tick = 0;
    }

    GPIOB->BRR = PB_OE_BR;             // [H] OE=ON (LED 亮)

    { uint16_t d = oe_on_cycles;       // [I] 亮度延时
      while (d--) __NOP(); }

    GPIOB->BSRR = PB_OE_BS;            // [J] OE=OFF

    disp_row++;                         // [K] 下一行
    if (disp_row >= 32) {               // [K] 行号回绕
        disp_row = 0;
        hub75_frame_count++;
    }

    prepare_shift_data(disp_row);      // [L] 预计算下一行数据
    shift_out_data();                   // [M] 移位输出

    TIM2->CCR1 = row_start + 350;      // [N] 设定下次中断时间
}
```

### [A] 清 CC1IF

`TIM2->SR = ~TIM_SR_CC1IF` = 写 `0xFFFD` 到 SR。

写 0 的位 → 清对应标志
写 1 的位 → 不影响（STM32F1 定时器 SR 位是 rc_w0: 读可清, 写 0 清）

所以只有 bit 1 (CC1IF) 被清零，其他位保持不变。

### [B] 读 row_start

`row_start = TIM2->CNT`。此时 CNT 非常接近 CCR1 值（刚触发比较匹配）。
由于中断延迟（~12 个 CPU 周期 ≈ 0.17µs），CNT 略大于 CCR1。

### [C] OE OFF

`GPIOB->BSRR = PB_OE_BS` → PB15=1 → OE 高电平 → LED 输出禁用。
这是暗场开始，消除鬼影。

### [D] first_tick 判断

首次 ISR (first_tick=1) 时，行地址已由 GPIO 初始化为 0，对应 row 0。
`hub75_init` 中 `prepare_shift_data(0); shift_out_data()` 预载了 row 0 的数据。
首次 ISR 只需 LAT 锁存，不需重新设行地址。

后续 ISR (first_tick=0) 需要先设新的行地址再 LAT。

### [E] set_row_address

```c
GPIOB->BRR  = PB_ADDR_CLR_MASK;   // 先清 A/B/C/D/E
GPIOB->BSRR = row_addr_set[row];  // 再设新地址
```
先清后设，防止短暂的多行选中（glitch）。

### [F] LAT 脉冲

BSRR → LAT=1（上升沿锁存），3×NOP 保持 ~42ns，BRR → LAT=0。
74HC595 最小 LAT 脉宽 = 20ns。42ns 有安全余量。

### [G] first_tick 处理

first_tick 的 LAT 同上，但跳过 set_row_address（行地址已经是 0）。
然后 `first_tick = 0`，后续 ISR 走正常路径。

### [H] OE ON

`GPIOB->BRR = PB_OE_BR` → PB15=0 → LED 亮。

### [I] 亮度延时（见 brightness.md）

```c
uint16_t d = oe_on_cycles;   // 非 volatile! 寄存器化
while (d--) __NOP();          // 内联汇编保证 4 cy/iter
```
- `d` 不声明 volatile → 编译器将其放在寄存器中
- `while(d--)` → `subs r, #1` (1cy) + `nop` (1cy) + `bne` (2cy) = 4cy/iter
- volatile 版本: `subs` + `nop` + `strh` + `ldrh` + `cmp` + `bne` = ~9cy/iter

### [J] OE OFF

结束显示，准备移位。

### [K] 行号递增

disp_row 在 0-31 循环。回绕时 `hub75_frame_count++`。

### [L] prepare_shift_data

预计算 128 列的 BSRR 值。见 `shift-register.md`。

### [M] shift_out_data

将预计算的 BSRR 值逐列写出。见 `shift-register.md`。

### [N] 设定下次中断

```c
TIM2->CCR1 = row_start + 350;
```

**这是自适应行周期的核心**：每次 ISR 以 ISR 开始时的 CNT 为基准加上 350µs。
即使 ISR 执行时间有波动（200-210µs），下次中断始终在 `row_start + 350` 触发。

**溢出处理**：16 位加法自然溢出。如 `65000 + 350 = 65350 → wrap to 214`。
当 CNT 从 65535 溢出到 0 再计数到 214 时触发。总延时仍为 ~350µs。

### 为什么不能设固定的 CCR1

❌ 错误做法：`TIM2->CCR1 += 350;`
每个 ISR 有微小的时间差异（中断延迟、分支预测等），`+=` 会累积误差，
一段时间后定时器漂移严重。

✓ 正确做法：`TIM2->CCR1 = row_start + 350;`
始终以 ISR 入口时刻为绝对基准，不累积误差。

## ISR 时间预算

```
亮度延时 (1600×4):    89 µs
prepare_shift_data:   92 µs
shift_out_data:       34 µs
ISR 开销:             10 µs
──────────────────────────
总计:                225 µs < 350 µs ✓
```
