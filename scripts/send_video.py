#!/usr/bin/env python3
"""
send_video.py — 将视频实时转换为 128×64 RGB 位图，通过串口发送到 STM32 HUB75 LED 矩阵

协议：
  4B 同步头 + R[1024B] + G[1024B] + B[1024B] = 3076B/帧
  每通道 1bit/像素，共 8 色 (RGB 各 on/off)

依赖：pip install opencv-python pyserial numpy
"""

import cv2
import serial
import os
import time
import sys
import argparse
import numpy as np

# ─── 常量 ────────────────────────────────────────────
WIDTH      = 128
HEIGHT     = 64
ROW_BYTES  = WIDTH // 8            # 16
CH_SIZE    = HEIGHT * ROW_BYTES    # 1024 (单通道)
FRAME_SIZE = CH_SIZE * 3           # 3072 (RGB)
SYNC_MSB   = bytes([0xDE, 0xAD, 0xBE, 0xEF])  # weight=500
SYNC_LSB   = bytes([0xDE, 0xAD, 0xBE, 0xEE])  # weight=250


def pack_channel(binary):
    """将 64×128 的二值数组打包为 1024 字节位图"""
    bitmap = bytearray(CH_SIZE)
    for y in range(HEIGHT):
        for x in range(0, WIDTH, 8):
            byte_val = 0
            for bit in range(8):
                if binary[y, x + bit]:
                    byte_val |= (1 << (7 - bit))
            bitmap[y * ROW_BYTES + x // 8] = byte_val
    return bitmap


def frame_to_frc(frame_bgr):
    """
    FRC 2-bit: 返回 (msb_data, lsb_data) 各 3072B
    每通道 2bit → 4 级 → 64 色，Floyd-Steinberg 抖动
    """
    resized = cv2.resize(frame_bgr, (WIDTH, HEIGHT), interpolation=cv2.INTER_AREA)
    img = resized.astype(np.float32)

    msb = [np.zeros((HEIGHT, WIDTH), dtype=np.uint8) for _ in range(3)]
    lsb = [np.zeros((HEIGHT, WIDTH), dtype=np.uint8) for _ in range(3)]

    for y in range(HEIGHT):
        for x in range(WIDTH):
            old = img[y, x].copy()
            q = np.clip(np.round(old / 85.0) * 85.0, 0, 255)
            img[y, x] = q
            for c in range(3):
                v = int(q[c] / 85.0)  # 0-3
                msb[c][y, x] = (v >> 1) & 1
                lsb[c][y, x] = v & 1
            err = old - q
            if x+1 < WIDTH:          img[y, x+1] += err*7/16
            if y+1 < HEIGHT:
                if x>0:              img[y+1, x-1] += err*3/16
                img[y+1, x]         += err*5/16
                if x+1 < WIDTH:      img[y+1, x+1] += err*1/16

    m = pack_channel(msb[2])+pack_channel(msb[1])+pack_channel(msb[0])
    l = pack_channel(lsb[2])+pack_channel(lsb[1])+pack_channel(lsb[0])
    return m, l


def main():
    parser = argparse.ArgumentParser(
        description='发送视频到 STM32 HUB75 LED 矩阵')
    parser.add_argument('video', help='视频文件路径 (如 badapple.mp4)')
    parser.add_argument('port', help='串口 (如 COM3)')
    parser.add_argument('--baud', type=int, default=921600,
                        help='波特率 (默认 921600)')
    parser.add_argument('--fps', type=float, default=10.0,
                        help='目标帧率 (默认 10)')
    parser.add_argument('--loop', action='store_true',
                        help='循环播放')
    args = parser.parse_args()

    # 打开视频
    cap = cv2.VideoCapture(args.video)
    if not cap.isOpened():
        print(f"❌ 无法打开视频: {args.video}")
        sys.exit(1)

    src_fps = cap.get(cv2.CAP_PROP_FPS)
    total_frames = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    print(f"📽️  视频: {args.video}")
    print(f"    原始: {src_fps:.1f} fps, {total_frames} 帧, "
          f"{total_frames/src_fps:.1f}s")

    # 计算帧抽取步长
    step = max(1, round(src_fps / args.fps))
    target_fps = src_fps / step
    print(f"    输出: 每 {step} 帧取 1 帧 → {target_fps:.1f} fps")

    # 打开串口
    ser = serial.Serial(args.port, args.baud, timeout=1)
    print(f"🔌 串口: {args.port} @ {args.baud} baud")

    frame_interval = 1.0 / target_fps
    tx2 = (FRAME_SIZE + 4) * 10 / args.baud * 2
    print(f"⏱️  帧间隔: {frame_interval*1000:.0f}ms, "
          f"FRC×2 传输 {tx2*1000:.0f}ms, "
          f"空闲 {(frame_interval - tx2)*1000:.0f}ms")
    print("▶️  开始发送... (Ctrl+C 停止)")

    abs_video = os.path.abspath(args.video)
    os.startfile(abs_video)
    print("🎬 系统播放器已启动")
    time.sleep(0.5)

    frames_sent = 0
    frames_read = 0
    start_time = time.time()

    try:
        while True:
            ret, frame = cap.read()
            if not ret:
                if args.loop:
                    cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
                    frames_read = 0
                    print("\n🔄 循环播放")
                    continue
                else:
                    print("\n✅ 视频播放完毕")
                    break

            frames_read += 1

            # 只处理每 step 帧
            if (frames_read - 1) % step != 0:
                continue

            t0 = time.perf_counter()
            msb, lsb = frame_to_frc(frame)
            t_conv = time.perf_counter() - t0

            ser.write(SYNC_LSB)
            ser.write(lsb)
            ser.write(SYNC_MSB)
            ser.write(msb)

            frames_sent += 1

            # 帧率控制
            elapsed = time.time() - start_time
            expected = frames_sent * frame_interval
            sleep_time = expected - elapsed
            if sleep_time > 0:
                time.sleep(sleep_time)

            print(f"\r  帧 #{frames_sent:5d}  "
                  f"转换 {t_conv*1000:4.1f}ms  "
                  f"实际 ~{1.0/max(time.perf_counter()-t0, 0.001):5.1f}fps",
                  end='')

    except KeyboardInterrupt:
        print("\n⏹️  用户中断")

    finally:
        ser.close()
        cap.release()
        elapsed = time.time() - start_time
        avg_fps = frames_sent / elapsed if elapsed > 0 else 0
        print(f"\n📊 统计: {frames_sent} 帧 / {elapsed:.1f}s "
              f"= {avg_fps:.1f} fps 平均")


if __name__ == '__main__':
    main()
