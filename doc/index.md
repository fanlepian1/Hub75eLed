# Hub75eLed 原理文档

## 目录

| 文档 | 内容 |
|------|------|
| [architecture.md](architecture.md) | 总体架构、数据流、两条流水线、关键设计决策 |
| [hub75-protocol.md](hub75-protocol.md) | HUB75 协议原理、一行的完整时序、时序图 |
| [gpio-registers.md](gpio-registers.md) | BSRR/BRR 寄存器详解、为什么不用 HAL、数据建立时间 |
| [timer-isr.md](timer-isr.md) | TIM2 配置逐行解释、ISR 逐行解析、自适应行周期 |
| [shift-register.md](shift-register.md) | 帧缓冲格式、prepare_shift_data / shift_out_data 逐行解析 |
| [uart-protocol.md](uart-protocol.md) | 二进制协议帧格式、USART1 状态机、优先级设计 |
| [brightness.md](brightness.md) | OE 占空比亮度控制、内联汇编 vs C 循环、时序预算 |

## 阅读顺序建议

1. **architecture.md** — 先了解全局
2. **hub75-protocol.md** — 理解 HUB75 如何工作
3. **timer-isr.md** — 核心：TIM2 ISR 每一行的作用
4. **gpio-registers.md** — 为什么快
5. **shift-register.md** — 数据如何变成像素
6. **brightness.md** — 亮度控制的细节
7. **uart-protocol.md** — PC→STM32 如何通信
