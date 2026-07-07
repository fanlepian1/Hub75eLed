#!/usr/bin/env python3
"""
play.py — MP4 实时转码 + 串口发送 → STM32 HUB75 LED 矩阵
==========================================================
二进制协议（921600bps 下轻松 60fps+）：
  4B sync (DE AD BE EF) + 2B len (LE) + N B data
  mono: N=1024 (128×64×1bit)  RGB: N=3072

用法：
  python play.py badapple.mp4 COM3 --mono --fps 30
  python play.py video.mp4 COM3 --fps 15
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


def frame_to_mono(frame_bgr: np.ndarray) -> np.ndarray:
    """BGR → 灰度 → Floyd-Steinberg 抖动 → 1bit 黑白"""
    gray = cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2GRAY)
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


def frame_to_rgb(frame_bgr: np.ndarray
                 ) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """BGR → Floyd-Steinberg 抖动 → R,G,B 三通道 1bit"""
    resized = cv2.resize(frame_bgr, (WIDTH, HEIGHT),
                         interpolation=cv2.INTER_AREA)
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
        description='MP4 → STM32 HUB75 LED 矩阵 (二进制协议)')
    parser.add_argument('video', help='MP4 视频')
    parser.add_argument('port', help='串口 (如 COM3)')
    parser.add_argument('--mono', action='store_true',
                        help='单通道黑白 (1024B/帧, 默认)')
    parser.add_argument('--rgb', action='store_true',
                        help='RGB 三通道 (3072B/帧)')
    parser.add_argument('--fps', type=float, default=25.0,
                        help='目标帧率 (默认 25)')
    parser.add_argument('--step', type=int, default=None,
                        help='每 N 帧取 1')
    parser.add_argument('--baud', type=int, default=921600,
                        help='波特率 (默认 921600)')
    parser.add_argument('--loop', action='store_true', help='循环')
    parser.add_argument('--no-dither', action='store_true', help='关抖动')
    parser.add_argument('--start-frame', type=int, default=0,
                        help='起始帧')
    args = parser.parse_args()

    # ── 默认 mono ──────────────────────────────────
    is_mono = not args.rgb

    # ── 打开视频 ──────────────────────────────────
    cap = cv2.VideoCapture(args.video)
    if not cap.isOpened():
        print(f"❌ 无法打开: {args.video}")
        sys.exit(1)

    src_fps = cap.get(cv2.CAP_PROP_FPS)
    total = int(cap.get(cv2.CAP_PROP_FRAME_COUNT)) or 999999
    print(f"📽️  {args.video}: {src_fps:.1f}fps, {total} 帧")

    if args.step:
        step = args.step
        target_fps = src_fps / step
    else:
        step = max(1, round(src_fps / args.fps))
        target_fps = src_fps / step

    frame_bytes = CH_SIZE if is_mono else CH_SIZE * 3
    pkt_bytes   = frame_bytes + 6   # sync(4) + len(2)
    tx_ms       = pkt_bytes * 10 / args.baud * 1000
    max_fps     = 1000 / tx_ms

    print(f"   {'单通道黑白' if is_mono else 'RGB'}  "
          f"{frame_bytes}B/帧  包{pkt_bytes}B  "
          f"传输{tx_ms:.1f}ms  上限~{max_fps:.0f}fps")
    print(f"   每 {step} 帧取 1 → {target_fps:.1f} fps")

    if target_fps > max_fps:
        print(f"⚠️  目标 {target_fps:.0f}fps > 上限 {max_fps:.0f}fps!"
              f" 需 ≥{pkt_bytes*10*target_fps:.0f} baud")

    # ── 串口 ──────────────────────────────────────
    ser = serial.Serial(args.port, args.baud, timeout=1)
    print(f"🔌 {args.port} @ {args.baud}")

    if args.start_frame > 0:
        cap.set(cv2.CAP_PROP_POS_FRAMES, args.start_frame)
        print(f"⏭  跳至第 {args.start_frame} 帧")

    frame_interval = 1.0 / target_fps

    # ── 主循环 ──────────────────────────────────────
    print("▶️  开始... (Ctrl+C 停止)\n")

    frames_sent = 0
    frames_read = 0
    start_time = time.perf_counter()
    last_status = start_time

    try:
        while True:
            ret, frame = cap.read()
            if not ret:
                if args.loop:
                    cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
                    frames_read = 0
                    start_time = time.perf_counter()
                    frames_sent = 0
                    print("🔄 循环\n")
                    continue
                break

            frames_read += 1
            if (frames_read - 1) % step != 0:
                continue

            # 编码
            t0 = time.perf_counter()
            if is_mono:
                bw = frame_to_mono(frame)
                data = pack_channel(bw)
            else:
                r, g, b = frame_to_rgb(frame)
                data = pack_channel(r) + pack_channel(g) + pack_channel(b)
            t_enc = time.perf_counter() - t0

            # 发送二进制帧
            pkt = make_frame(data)
            ser.write(pkt)
            frames_sent += 1

            tx_dur = time.perf_counter() - t0

            # 精确帧率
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
                print(f"\r  帧#{frames_sent:6d}  编码{t_enc*1000:4.0f}ms  "
                      f"发送{tx_dur*1000:4.0f}ms  ~{fps:.1f}fps  "
                      f"漂移{drift:+.2f}s", end='')
                last_status = now

    except KeyboardInterrupt:
        print("\n⏹️  中断")

    finally:
        ser.close()
        cap.release()
        elapsed = time.time() - start_time
        print(f"\n📊 {frames_sent} 帧 / {elapsed:.1f}s "
              f"= {frames_sent/max(elapsed,0.001):.1f} fps")


if __name__ == '__main__':
    main()
