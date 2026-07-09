# 串口二进制协议 & USART1 ISR

## 帧格式

```
┌────────────┬──────────────┬─────────────────┐
│  SYNC (4B) │  LEN  (2B)   │  DATA (NB)      │
│ DE AD BE EF│  uint16 LE    │  N bytes         │
└────────────┴──────────────┴─────────────────┘

mono: LEN=0x0400 (1024)  data=1024B 单通道位图 → 显示白色
RGB:  LEN=0x0C00 (3072)  data=3072B R(1024)+G(1024)+B(1024)
```

### 为什么用 4 字节同步头

- 0xDEADBEEF 在随机位图数据中出现的概率 ≈ (1/256)^4 × 帧长 ≈ 3072/4G ≈ 10^-6/帧
- 比 1 字节 (1/256=0.4%) 或 2 字节 (1/65536=0.0015%) 可靠得多
- 4 字节在二进制协议中几乎不可能巧合触发

### 为什么用长度字段而不是固定大小

- 固件同时支持 mono(1024B) 和 RGB(3072B) 两种模式
- 长度字段让 Python 端决定模式，固件无需预配置
- 将来可以扩展新模式（如 4-bit 灰度）而不改固件协议

## USART1 中断状态机

```
                    ┌──────────────────────────────────┐
                    │                                  │
                    ▼                                  │
    ┌─────────┐  0xDE  ┌─────────┐  0xAD  ┌─────────┐ │
    │ SYNC_B0 │───────→│ SYNC_B1 │───────→│ SYNC_B2 │ │
    │ 等 0xDE │        │ 等 0xAD │        │ 等 0xBE │ │
    └─────────┘        └─────────┘        └────┬────┘ │
         ↑                 │    non-0xAD/0xDE    │      │
         │                 └────────→───────────┘  0xBE │
         │                 non-0xDE                     │
         │           ┌──────────────────────┐           │
         ├←──────────│ 任何状态 non-0xDE    │←──────────┘
         │  (回退)    │ (但 0xDE → SYNC_B1)  │           │
         │           └──────────────────────┘           │
         │                                              │
    ┌────┴────┐  0xEF  ┌────────────┐  len_lo ┌────────┐│
    │ SYNC_B3 │───────→│ LEN_LO     │────────→│LEN_HI  ││
    │ 等 0xEF │        │ 收长度低8位 │         │收高8位 ││
    └─────────┘        └────────────┘         └───┬────┘│
                                                  │     │
                                             len_hi│     │
                                                  ▼     │
    ┌──────────────────────────────────────────────────┐│
    │  SYNC_DATA                                       ││
    │  收 len 个字节 → frame_ready=1 → 回到 SYNC_B0    ││
    └──────────────────────────────────────────────────┘
```

### 状态机代码

```c
void USART1_IRQHandler(void) {
    if (!(USART1->SR & USART_SR_RXNE)) {
        // 无新数据 → 清理错误标志
        if (USART1->SR & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
            (void)USART1->DR;    // 读 DR 清除 ORE
            USART1->SR = 0;      // 写 0 清除其他错误
        }
        return;
    }
    uint8_t b = (uint8_t)USART1->DR;

    switch (sync_state) {
    case SYNC_B0: if (b == 0xDE) sync_state = SYNC_B1; break;
    case SYNC_B1:
        // 0xAD → 继续; 0xDE → 重试(可能上一个 0xDE 是假的);
        // 其他 → 回到 B0
        sync_state = (b == 0xAD) ? SYNC_B2 : (b == 0xDE) ? SYNC_B1 : SYNC_B0;
        break;
    case SYNC_B2:
        sync_state = (b == 0xBE) ? SYNC_B3 : (b == 0xDE) ? SYNC_B1 : SYNC_B0;
        break;
    case SYNC_B3:
        if (b == 0xEF) sync_state = SYNC_LEN_LO;
        else sync_state = (b == 0xDE) ? SYNC_B1 : SYNC_B0;
        break;
    case SYNC_LEN_LO:
        bin_len    = b;               // 低 8 位
        sync_state = SYNC_LEN_HI;
        break;
    case SYNC_LEN_HI:
        bin_len   |= ((uint16_t)b << 8);  // 高 8 位
        bin_idx    = 0;
        sync_state = (bin_len > 0 && bin_len <= 3072) ? SYNC_DATA : SYNC_B0;
        break;
    case SYNC_DATA:
        bin_buf[bin_idx++] = b;
        if (bin_idx >= bin_len) {
            frame_ready = 1;           // ← 通知 main loop
            sync_state  = SYNC_B0;     // 准备收下一帧
        }
        break;
    }
    // ... 清理错误标志 ...
}
```

### 为什么 B1 状态要同时处理 0xAD 和 0xDE

考虑这个字节流: `... 0xDE 0xDE 0xAD 0xBE 0xEF ...`

第一个 0xDE → SYNC_B1。第二个字节又是 0xDE（不是 0xAD）：
- 简单回退到 SYNC_B0 并丢弃这个 0xDE → **丢失真正的同步头！**
- 正确处理：重新当作 SYNC_B1 → 后续 0xAD 匹配 → 成功

### 过载保护 (ORE)

921600bps 下字节间隔 10.85µs。若 main loop 中 `hub75_write_fb_rgb` 关闭 TIM2 中断
时间过长，USART1 ISR 可能被延迟（但不会被阻塞，因 USART1 优先级 6 > TIM2 的 8）。

即使 USART 被延迟，只要在下一个字节到达前 (10.85µs) 读取 DR 就不会 ORE。
USART1 ISR 执行时间 ~0.3µs，完全安全。

### 为什么 USART1 优先级 6 > TIM2 优先级 8

```
TIM2 ISR 执行时间: ~210µs
USART 字节间隔 @921600bps: 10.85µs

TIM2 ISR 期间进入的 USART 字节: 210 / 10.85 ≈ 19 个

若不抢断: 19 个字节全部丢失 (RDR 被覆盖 → ORE)
若可抢断: USART ISR 每次 0.3µs × 19 = 5.7µs → TIM2 延长至 ~216µs ← 可接受!
```

这是典型的"短 ISR 抢断长 ISR"模式。

## main loop 帧处理

```c
while (1) {
    if (frame_ready) {
        frame_ready = 0;

        if (bin_len == 1024) {
            // 单通道: 同数据写 R=G=B → 白色显示
            hub75_write_fb((const uint8_t(*)[16])bin_buf);
        } else if (bin_len == 3072) {
            // RGB 三通道
            hub75_write_fb_rgb(
                (const uint8_t(*)[16])&bin_buf[0],
                (const uint8_t(*)[16])&bin_buf[1024],
                (const uint8_t(*)[16])&bin_buf[2048]
            );
        }
    }
}
```

### 为什么在 main loop 处理而不是 ISR

`hub75_write_fb_rgb` 拷贝 1024-3072 字节 → 在 ISR 内执行太久。
main loop 中执行时可以被 USART1 ISR 抢断，不影响后续字节接收。

`hub75_write_fb_rgb` 内 `NVIC_DisableIRQ(TIM2_IRQn)` 防止写 fb 时 TIM2 ISR
读到半更新的帧缓冲（画面撕裂）。屏蔽时间 = 内存拷贝时间 ≈ 30µs，
对显示影响 = 一次性的 30µs 行周期延长（不累积，不漂移）。

## Python 端打包

```python
SYNC = bytes([0xDE, 0xAD, 0xBE, 0xEF])

def make_frame(data: bytes) -> bytes:
    return SYNC + struct.pack('<H', len(data)) + data

# 发送:
ser.write(make_frame(mono_bitmap))  # 1030 bytes total
```
