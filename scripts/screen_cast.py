#!/usr/bin/env python3
"""
screen_cast.py — 屏幕实时投送 → STM32 HUB75 LED 矩阵
======================================================
二进制协议 (SYNC + LEN + DATA)，921600bps

用法：
  python screen_cast.py COM3
  python screen_cast.py COM3 --mono --fps 20
  python screen_cast.py COM3 --rgb --fps 10

依赖：pip install opencv-python pyserial numpy pillow mss
"""

import cv2
import serial
import numpy as np
import time
import struct
import argparse
import sys
import ctypes

if sys.platform == 'win32':
    ctypes.windll.winmm.timeBeginPeriod(1)

try:
    import mss
    USE_MSS = True
except ImportError:
    USE_MSS = False
    from PIL import ImageGrab

# ─── 常量 ────────────────────────────────────────────
WIDTH      = 128
HEIGHT     = 64
ROW_BYTES  = WIDTH // 8            # 16
CH_SIZE    = HEIGHT * ROW_BYTES    # 1024

SYNC = bytes([0xDE, 0xAD, 0xBE, 0xEF])


def pack_channel(binary: np.ndarray) -> bytes:
    """64×128 二值数组 → 1024 字节位图（MSB=左, 1=亮 0=灭）"""
    bitmap = bytearray(CH_SIZE)
    for y in range(HEIGHT):
        for x in range(0, WIDTH, 8):
            byte_val = 0
            for bit in range(8):
                if binary[y, x + bit]:
                    byte_val |= (1 << (7 - bit))
            bitmap[y * ROW_BYTES + x // 8] = byte_val
    return bytes(bitmap)


def frame_to_mono(bgr: np.ndarray) -> np.ndarray:
    """BGR → 灰度 → Floyd-Steinberg → 1bit 黑白"""
    gray = cv2.cvtColor(bgr, cv2.COLOR_BGR2GRAY)
    resized = cv2.resize(gray, (WIDTH, HEIGHT), interpolation=cv2.INTER_AREA)
    img = resized.astype(np.float32)
    bw = np.zeros((HEIGHT, WIDTH), dtype=np.uint8)
    for y in range(HEIGHT):
        for x in range(WIDTH):
            old = img[y, x]
            q = 255.0 if old >= 128.0 else 0.0
            img[y, x] = q
            bw[y, x] = 1 if q > 0 else 0
            err = old - q
            if x + 1 < WIDTH:
                img[y, x + 1] += err * 7 / 16
            if y + 1 < HEIGHT:
                if x > 0:
                    img[y + 1, x - 1] += err * 3 / 16
                img[y + 1, x] += err * 5 / 16
                if x + 1 < WIDTH:
                    img[y + 1, x + 1] += err * 1 / 16
    return bw


def frame_to_rgb(bgr: np.ndarray
                 ) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """BGR → Floyd-Steinberg → R,G,B 各 1bit"""
    resized = cv2.resize(bgr, (WIDTH, HEIGHT), interpolation=cv2.INTER_AREA)
    img = resized.astype(np.float32)
    r = np.zeros((HEIGHT, WIDTH), dtype=np.uint8)
    g = np.zeros((HEIGHT, WIDTH), dtype=np.uint8)
    b = np.zeros((HEIGHT, WIDTH), dtype=np.uint8)
    for y in range(HEIGHT):
        for x in range(WIDTH):
            old = img[y, x].copy()
            q = np.clip(np.round(old / 128.0) * 255.0, 0, 255)
            img[y, x] = q
            r[y, x] = 1 if q[2] > 0 else 0
            g[y, x] = 1 if q[1] > 0 else 0
            b[y, x] = 1 if q[0] > 0 else 0
            err = old - q
            if x + 1 < WIDTH:
                img[y, x + 1] += err * 7 / 16
            if y + 1 < HEIGHT:
                if x > 0:
                    img[y + 1, x - 1] += err * 3 / 16
                img[y + 1, x] += err * 5 / 16
                if x + 1 < WIDTH:
                    img[y + 1, x + 1] += err * 1 / 16
    return r, g, b


def make_frame(data: bytes) -> bytes:
    """打包: SYNC(4) + len(2 LE) + data"""
    return SYNC + struct.pack('<H', len(data)) + data


def main():
    parser = argparse.ArgumentParser(
        description='屏幕投送 → STM32 HUB75 LED 矩阵')
    parser.add_argument('port', help='串口 (如 COM3)')
    parser.add_argument('--mono', action='store_true', default=True,
                        help='单通道黑白 (默认, 1024B/帧)')
    parser.add_argument('--rgb', action='store_true',
                        help='RGB 三通道 (3072B/帧)')
    parser.add_argument('--fps', type=float, default=15.0,
                        help='目标帧率 (默认 15)')
    parser.add_argument('--baud', type=int, default=921600,
                        help='波特率 (默认 921600)')
    parser.add_argument('--monitor', type=int, default=0,
                        help='显示器编号 (0=主屏)')
    parser.add_argument('--no-dither', action='store_true',
                        help='关闭抖动 (更快)')
    args = parser.parse_args()

    is_mono = not args.rgb

    # ── 串口 ──────────────────────────────────────
    ser = serial.Serial(args.port, args.baud, timeout=1)
    print(f"🔌 {args.port} @ {args.baud}")

    # ── 屏幕捕获 ──────────────────────────────────
    if USE_MSS:
        sct = mss.mss()
        monitor = sct.monitors[args.monitor + 1]
        print(f"🖥️  mss 捕获 显示器{args.monitor} "
              f"({monitor['width']}×{monitor['height']})")
    else:
        print("🖥️  PIL.ImageGrab 捕获 (全屏)")

    # ── 统计 ──────────────────────────────────────
    frame_bytes = CH_SIZE if is_mono else CH_SIZE * 3
    pkt_bytes   = frame_bytes + 6
    tx_ms       = pkt_bytes * 10 / args.baud * 1000
    max_fps     = 1000 / tx_ms
    print(f"   {'单通道黑白' if is_mono else 'RGB'}  "
          f"{frame_bytes}B/帧  传输{tx_ms:.1f}ms  上限~{max_fps:.0f}fps")

    if args.fps > max_fps:
        print(f"⚠️  {args.fps}fps > 上限 {max_fps:.0f}fps!")

    frame_interval = 1.0 / args.fps

    # ── 主循环 ────────────────────────────────────
    print(f"▶️  开始投屏 @ {args.fps} fps... (Ctrl+C 停止)\n")

    frames_sent = 0
    start_time = time.perf_counter()
    last_status = start_time

    try:
        while True:
            t0 = time.perf_counter()

            # 截屏
            if USE_MSS:
                img = sct.grab(monitor)
                frame = np.array(img, dtype=np.uint8)[:, :, :3]  # BGRA→BGR
            else:
                img = ImageGrab.grab(all_screens=True)
                frame = cv2.cvtColor(np.array(img, dtype=np.uint8),
                                     cv2.COLOR_RGB2BGR)
            t_cap = time.perf_counter() - t0

            # 编码
            if is_mono:
                bw = frame_to_mono(frame)
                data = pack_channel(bw)
            else:
                r, g, b = frame_to_rgb(frame)
                data = pack_channel(r) + pack_channel(g) + pack_channel(b)
            t_enc = time.perf_counter() - t0

            # 发送
            ser.write(make_frame(data))
            frames_sent += 1

            tx_dur = time.perf_counter() - t0

            # 帧率控制
            target = start_time + frames_sent * frame_interval
            delay = target - time.perf_counter()
            if delay > 0.002:
                time.sleep(delay - 0.001)
            while time.perf_counter() < target:
                pass

            # 每秒状态
            now = time.perf_counter()
            if now - last_status >= 1.0:
                elapsed = now - start_time
                fps = frames_sent / max(elapsed, 0.001)
                drift = elapsed - frames_sent * frame_interval
                print(f"\r  帧#{frames_sent:5d}  截屏{t_cap*1000:4.0f}ms  "
                      f"编码{t_enc*1000:4.0f}ms  发送{tx_dur*1000:4.0f}ms  "
                      f"~{fps:.1f}fps  漂移{drift:+.2f}s", end='')
                last_status = now

    except KeyboardInterrupt:
        print("\n⏹️  中断")

    finally:
        ser.close()
        elapsed = time.perf_counter() - start_time
        print(f"\n📊 {frames_sent} 帧 / {elapsed:.1f}s "
              f"= {frames_sent/max(elapsed,0.001):.1f} fps")


if __name__ == '__main__':
    main()
