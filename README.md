# Hub75eLed — STM32F103 HUB75 128×64 RGB LED 矩阵驱动

基于 STM32F103C8T6 的 HUB75 接口 LED 矩阵驱动，全寄存器操作，TIM2 中断扫描，
二进制串口协议实时接收视频帧。

## 硬件

| 引脚 | HUB75 信号 | STM32 |
|------|-----------|-------|
| R1   | 上半屏红   | PA3   |
| G1   | 上半屏绿   | PA4   |
| B1   | 上半屏蓝   | PA5   |
| R2   | 下半屏红   | PA6   |
| G2   | 下半屏绿   | PA7   |
| B2   | 下半屏蓝   | PB0   |
| A    | 行地址 0   | PB2   |
| B    | 行地址 1   | PB10  |
| C    | 行地址 2   | PB11  |
| D    | 行地址 3   | PB12  |
| E    | 行地址 4   | PB1   |
| CLK  | 移位时钟   | PB13  |
| LAT  | 锁存       | PB14  |
| OE   | 输出使能   | PB15  |

## 性能

| 指标 | 值 |
|------|-----|
| 分辨率 | 128×64 |
| 颜色 | 8 色 (RGB 各 1bit) |
| 帧率 | 89 fps |
| 移位时钟 | ~8 MHz 等效 |
| RAM | ~8.8 KB / 20 KB |
| Flash | ~8.5 KB / 64 KB |

## 构建 & 烧录

```bash
cd build/Debug
ninja -j4
STM32_Programmer_CLI -c port=SWD mode=UR reset=HWrst -d Hub75eLed.hex -v -s
```

## C API (`hub75.h`)

### 初始化

```c
void hub75_init(void);
```
初始化帧缓冲、GPIO、TIM2 中断，启动扫描。上电后屏幕全黑，等待数据。

### 像素操作

```c
void hub75_set_pixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b);
```
设置单个像素。`x`: 0-127, `y`: 0-63, `r/g/b`: 0=灭, 非0=亮。超出范围自动忽略。

### 帧缓冲写入

```c
void hub75_clear(void);
```
全屏清零（黑屏）。

```c
void hub75_write_fb(const uint8_t src[64][16]);
```
单通道位图 → 同时写入 R/G/B 三通道，显示为白色。`src`: 1024 字节，MSB=最左像素。

```c
void hub75_write_fb_r(const uint8_t src[64][16]);
```
仅写入红色通道，绿/蓝清零。

```c
void hub75_write_fb_rgb(const uint8_t r[64][16],
                        const uint8_t g[64][16],
                        const uint8_t b[64][16]);
```
分别写入 R/G/B 三通道，每个 1024 字节。

### 亮度

```c
void hub75_set_brightness(uint8_t level);   // 0-255
void hub75_set_oe_cycles(uint16_t cycles);  // 直接设 OE 延时周期数
```

### 帧计数

```c
extern volatile uint32_t hub75_frame_count;  // 每完整帧 +1
```

---

## 串口二进制协议

### 帧格式

```
┌──────────┬──────────┬──────────────┐
│ SYNC (4) │ LEN  (2) │ DATA (N)     │
│DE AD BE EF│ LE u16   │ N bytes      │
└──────────┴──────────┴──────────────┘
```

| 模式 | N (DATA 长度) | 总包长 | 内容 |
|------|--------------|--------|------|
| mono | 1024 | 1030 B | 单通道位图 → 显示为白色 |
| RGB  | 3072 | 3078 B | R(1024) + G(1024) + B(1024) |

- **LEN**: 2 字节 little-endian uint16，DATA 长度
- 位图格式: 每字节 8 像素，MSB=最左像素，1=亮 0=灭
- 行序: 从上到下，每行 16 字节
- 9600-921600 bps 自适应，固件按字节中断接收

### 带宽参考 (921600 bps)

| 模式 | 字节/帧 | 30fps | 60fps | 上限 |
|------|--------|-------|-------|------|
| mono | 1030 | 33% | 67% | ~89 fps |
| RGB  | 3078 | 100% | - | ~30 fps |

---

## Python 脚本

### `play.py` — MP4 实时转码 + 串口发送

```bash
# 基本用法（单通道黑白，25fps）
python play.py badapple.mp4 COM3

# 指定帧率
python play.py badapple.mp4 COM3 --fps 30

# 固定抽帧（每 3 帧取 1）
python play.py badapple.mp4 COM3 --step 3

# RGB 彩色模式
python play.py video.mp4 COM3 --rgb --fps 15

# 循环 + 从第 500 帧开始
python play.py badapple.mp4 COM3 --loop --start-frame 500

# 关抖动（纯 8 色，更快）
python play.py badapple.mp4 COM3 --no-dither
```

| 参数 | 默认 | 说明 |
|------|------|------|
| `video` | 必填 | MP4 文件路径 |
| `port` | 必填 | 串口，如 COM3 |
| `--mono` | 默认开启 | 单通道黑白 (1024B/帧) |
| `--rgb` | - | RGB 三通道 (3072B/帧) |
| `--fps` | 25 | 目标帧率 |
| `--step` | - | 每 N 帧取 1（优先于 --fps） |
| `--baud` | 921600 | 波特率 |
| `--loop` | - | 循环播放 |
| `--no-dither` | - | 关闭 Floyd-Steinberg 抖动 |
| `--start-frame` | 0 | 从第 N 帧开始 |

### `mp4_to_hex.py` — MP4 → hex 文件（离线转换）

```bash
python mp4_to_hex.py badapple.mp4 --mono --fps 10
# → badapple_10fps.hex

python mp4_to_hex.py badapple.mp4 --mono --step 3 --max-frames 200 --loop
# → badapple_Xfps.hex (200帧循环)
```

| 参数 | 说明 |
|------|------|
| `-o` | 输出文件路径 |
| `--mono` | 单通道黑白 |
| `--fps` | 目标帧率 |
| `--step` | 每 N 帧取 1 |
| `--no-dither` | 关抖动 |
| `--max-frames` | 最多输出帧数 |
| `--loop` | 循环（配合 --max-frames） |

### `send_hex.py` — hex 文件串口发送

```bash
python send_hex.py COM3 badapple_10fps.hex --fps 10 --loop
```

### `screen_cast.py` — 屏幕实时投屏

```bash
python screen_cast.py COM3 --fps 15
```

### 依赖

```bash
pip install opencv-python pyserial numpy
# screen_cast 额外需要:
pip install pillow mss
```

---

## 故障排查

| 现象 | 原因 | 解决 |
|------|------|------|
| 屏幕全黑 | 亮度太低 / 无数据 | 调高亮度 或 发送数据 |
| 画面左右反 | 面板移位方向反向 | `hub75.c` shift_out_data 循环改回 `x--` |
| 逐行扫描可见 | ISR 超时 | 确认 `#pragma GCC optimize ("-Os")` 生效 |
| 播放比预期慢 | 帧率超出串口带宽 | 降低 fps 或 用 mono 模式 |
| 花屏/乱码 | 同步丢失 | 检查 GND 连接，降低波特率 |
