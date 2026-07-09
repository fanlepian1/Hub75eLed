# 串口二进制协议 & DMA 接收

## 帧格式

```
┌────────────┬──────────────┬─────────────────┐
│  SYNC (4B) │  LEN  (2B)   │  DATA (NB)      │
│ DE AD BE EF│  uint16 LE    │  N bytes         │
└────────────┴──────────────┴─────────────────┘

mono: LEN=0x0400 (1024)  data=1024B 单通道位图 → 显示白色
RGB:  LEN=0x0C00 (3072)  data=3072B R(1024)+G(1024)+B(1024)
```

## 为什么用 DMA 而不是中断

### 中断方式的问题

921600bps 下每 10.85µs 来一个字节。TIM2 ISR 执行时间 ~210µs。
若 USART 优先级低于 TIM2，一个 TIM2 ISR 期间会丢 ~19 个字节（UART 只有 1 字节 FIFO）。
若 USART 优先级高于 TIM2，USART ISR 会抢断 TIM2 ~19 次，累积延迟 ~6µs。可接受但不够优雅。

### DMA 方式的优势

```
中断方式:  每字节 → CPU 进 ISR → 读 DR → 存内存 → 出 ISR
           × 1030 次/帧 (mono) = 1030 次 ISR / 帧

DMA 方式:  1030 字节全由 DMA 硬件搬运，CPU 完全不参与逐字节传输
           只在整帧收完时进 1 次 ISR（对 mono 是 2 次，因为分两阶段）
```

**DMA 不占用 CPU 周期，不和 TIM2 抢总线，不产生任何定时抖动。**

## DMA 两阶段接收

因为帧长度可变（1024 或 3072），不能一次 DMA 收完。分两阶段：

```
阶段0: DMA 收 6B 包头
  DE AD BE EF 04 00
  └─sync──┘ └─len=1024─┘

  DMA 收到 6B → TC 中断 →
    校验 sync == DEADBEEF ?
    提取 len = 1024
    重新配置 DMA: CNDTR = len, CMAR = dma_buf
    dma_phase = 1

阶段1: DMA 收 1024B 数据
  [1024 bytes of pixel data]

  DMA 收到 1024B → TC 中断 →
    frame_ready = 1
    重新配置 DMA: CNDTR = 6, CMAR = dma_buf (准备收下一帧头)
    dma_phase = 0
```

### 为什么复用 dma_buf

阶段 0 收的 6 字节直接放在 dma_buf 的前 6 字节。阶段 1 收的数据**覆盖** dma_buf 的全部 N 字节。

因为阶段 0 结束后已提取 `frame_len`，不再需要包头数据。
这样只需一个 3072 字节的 buffer（单口 RAM 仅 20KB，省内存）。

## DMA 通道配置

STM32F103 DMA1 Channel5 固定映射到 USART1_RX。

```c
static void MX_DMA_Init(void) {
    RCC->AHBENR |= RCC_AHBENR_DMA1EN;        // [1] 开 DMA 时钟

    DMA1_Channel5->CCR  = 0;                  // [2] 先清配置
    DMA1_Channel5->CPAR = (uint32_t)&USART1->DR;  // [3] 外设地址 = 数据寄存器
    DMA1_Channel5->CMAR = (uint32_t)dma_buf;       // [4] 内存地址
    DMA1_Channel5->CNDTR = HDR_LEN;                // [5] 传输次数 = 6
    DMA1_Channel5->CCR  = DMA_CCR_MINC        // [6] 内存自增
                        | DMA_CCR_TCIE        // [7] 传输完成中断
                        | DMA_CCR_PL_0;       // [8] 优先级中

    NVIC_SetPriority(DMA1_Channel5_IRQn, 6);  // [9]
    NVIC_EnableIRQ(DMA1_Channel5_IRQn);

    USART1->CR3 |= USART_CR3_DMAR;             // [10] UART 使能 DMA 接收
    DMA1_Channel5->CCR |= DMA_CCR_EN;          // [11] 启动
}
```

### 逐行解释

**[1]** DMA1 挂在 AHB 总线，使用前必须开时钟。

**[2]** 先清零确保干净状态。

**[3] CPAR = Peripheral Address。设置外设地址为 USART1 的数据寄存器 (DR)。
     USART 每收到一个字节，硬件自动将 DR 内容发给 DMA。

**[4] CMAR = Memory Address。内存起始地址 = dma_buf。

**[5] CNDTR = Number of Data to Transfer。传输次数。DMA 每收一个字节 CNDTR--，
    减到 0 时触发"传输完成"事件。初始 = 6（等待收包头）。

**[6] MINC = Memory Increment。每传输一次，CMAR 自增 1（指向下一个字节）。
    PINC=0（外设地址不自增，始终指向 DR）。

**[7] TCIE = Transfer Complete Interrupt Enable。CNDTR 减到 0 时触发中断。

**[8] PL = Priority Level。DMA 通道优先级 = 中。多个 DMA 同时请求时仲裁用。

**[9] NVIC 优先级 6，同之前 USART1 ISR。DMA 收完一帧后通知 CPU。

**[10] DMAR = DMA Receive Enable。USART 收到字节后不是触发 RXNE 中断，
     而是向 DMA 发送请求信号。每个字节自动由 DMA 搬运，CPU 完全不参与。

**[11] EN = Enable。启动 DMA 传输。

## DMA ISR 状态机

```
DMA 传输完成 (CNDTR→0)
        │
        ▼
  ┌──────────────┐
  │ dma_phase == 0│── 刚收完 6B 包头
  └──────┬───────┘
         │
    dma_buf[0..3] == DEADBEEF ?
     │ yes              │ no
     ▼                  ▼
  提取 len           重收 6B
  len 有效?          (等下一个 sync)
     │ yes  │ no
     ▼     ▼
  收 len B  重收 6B
  phase=1
         │
         ▼
  ┌──────────────┐
  │ dma_phase == 1│── 收完 N 字节数据
  └──────┬───────┘
         │
    frame_ready = 1
    重收 6B (准备下一帧)
    phase = 0
```

### 关键代码

```c
void DMA1_Channel5_IRQHandler(void) {
    if (!(DMA1->ISR & DMA_ISR_TCIF5)) return;

    DMA1->IFCR = DMA_IFCR_CTCIF5;          // 清 TC 标志（写 1 清）
    DMA1_Channel5->CCR &= ~DMA_CCR_EN;      // 暂停 DMA 才能改 CMAR/CNDTR

    if (dma_phase == 0) {
        // 校验 sync 头，提取 len
        if (sync_ok && len_valid) {
            // 重新配置 DMA 收数据
            DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
            DMA1_Channel5->CNDTR = frame_len;
            DMA1_Channel5->CCR  |= DMA_CCR_EN;
            dma_phase = 1;
            return;
        }
        // sync 错 → 重收 6B
        DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
        DMA1_Channel5->CNDTR = HDR_LEN;
        DMA1_Channel5->CCR  |= DMA_CCR_EN;
    } else {
        // 数据收完 → 设标志，启动下一帧头接收
        frame_ready = 1;
        dma_phase   = 0;
        DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
        DMA1_Channel5->CNDTR = HDR_LEN;
        DMA1_Channel5->CCR  |= DMA_CCR_EN;
    }
}
```

### 为什么重新配置必须关 DMA

DMA 运行时 CNDTR 是只读的（硬件自动递减）。要改 CNDTR 和 CMAR，
必须先清 EN 位暂停通道，改完再开。这是 STM32F1 DMA 的硬件要求。

## Sync 容错

如果数据流中偶然出现 DEADBEEF（概率约 10^-6），阶段 0 会错误识别为包头。
提取的 `len` 大概率是随机值 → 超出 1..3072 范围 → 被拒绝 → 重收 6B。
即使通过了长度校验，阶段 1 会收 `len` 字节，
然后 `frame_ready` 触发 → `hub75_write_fb` 写垃圾数据 → 显示花屏一帧。
下一帧 DMA 重新同步，恢复正常。单帧花屏在 89fps 下几乎不可见。

## 和中断方式的内存对比

| | 中断方式 | DMA 方式 |
|---|---|---|
| 缓冲 | hex_buf[6144] + bin_buf[3072] = 9216B | dma_buf[3072] = 3072B |
| ISR 调用/帧 | 1030 次 (mono) | 2 次 |
| CPU 占用 | 每字节 ~0.3µs ISR | 0（硬件搬运） |
| TIM2 抖动 | +6µs (抢断累积) | 0 |
