/**
 ******************************************************************************
 * @file    hub75.h
 * @brief   HUB75 RGB LED Matrix Driver for STM32F103C8T6
 * @details 驱动 128×64 HUB75 面板，全寄存器操作，零 HAL 依赖。
 *
 *          架构：
 *          - 3 个帧缓冲区 (R,G,B)，各 1KB，8像素/字节，1=亮 0=灭
 *          - 每个像素 RGB 只有开关两种状态 → 8 色
 *          - 亮度通过 OE 引脚 PWM 控制（TIM2_CH2 硬件比较）
 *          - 32 行均匀扫描，无 BCM，无频闪
 *          - 行周期 ~200μs，帧率 ~156Hz，远超闪烁融合阈值
 *
 *          引脚：
 *            PORTA: R1(PA3), G1(PA4), B1(PA5), R2(PA6), G2(PA7)
 *            PORTB: B2(PB0),  E(PB1),  A(PB2),  B(PB10), C(PB11),
 *                   D(PB12), CLK(PB13), LAT(PB14), OE(PB15)
 ******************************************************************************
 */

#ifndef HUB75_H
#define HUB75_H

#include <stdint.h>

/* 面板尺寸 */
#define HUB75_WIDTH      128
#define HUB75_HEIGHT     64

/* 每行字节数 = 128像素 / 8位每字节 = 16 */
#define HUB75_ROW_BYTES  (HUB75_WIDTH / 8)

void hub75_init(void);

/**
 * @brief  设置一个像素的颜色
 * @param  x  列 (0–127)
 * @param  y  行 (0–63)
 * @param  r  红 (0=灭, 非0=亮)
 * @param  g  绿 (0=灭, 非0=亮)
 * @param  b  蓝 (0=灭, 非0=亮)
 * @note   超出范围自动忽略。直接写帧缓冲区位图。
 */
void hub75_set_pixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b);

/**
 * @brief  清空帧缓冲区（全灭）
 */
void hub75_clear(void);

/**
 * @brief  设置全局亮度
 * @param  level  0–255 (0=最暗/灭, 255=最亮)
 * @note   通过 OE 引脚 PWM 实现。在一次行扫描周期内，
 *         OE 亮的时间 = level/255 × 行周期。
 *         0 = OE 始终关闭（显示全黑）
 *         255 = OE 始终打开（最大亮度）
 *         可随时调用，ISR 安全。
 */
void hub75_set_brightness(uint8_t level);

/**
 * @brief  主循环中重复调用（目前为空操作）
 */
/** 直接设置 OE 延时周期数（用于 FRC 帧权重控制） */
void hub75_set_oe_cycles(uint16_t cycles);
void hub75_refresh(void);

/**
 * @brief  快速复制帧到显示缓冲（用于视频流等场景）
 * @param  src  128×64 位图 (16字节×64行 = 1KB)，1=白 0=黑
 * @note   同时写入 R/G/B 三个缓冲，显示为白色。
 */
void hub75_copy_frame(const uint8_t src[HUB75_HEIGHT][HUB75_ROW_BYTES]);

/** ISR 帧计数器，每帧+1，调试用 */
extern volatile uint32_t hub75_frame_count;

/** 直接写帧缓冲（无中间拷贝），stream 用 */
void hub75_write_fb(const uint8_t src[HUB75_HEIGHT][HUB75_ROW_BYTES]);

/**
 * @brief  仅写入红色通道帧缓冲（绿/蓝清零）
 * @param  src  128×64 位图 (16字节×64行 = 1KB)，1=红色亮 0=灭
 */
void hub75_write_fb_r(const uint8_t src[HUB75_HEIGHT][HUB75_ROW_BYTES]);

/**
 * @brief  分别写入 RGB 三个通道（视频流 RGB 模式）
 * @param  r  红色位图 128×64 (1024B)
 * @param  g  绿色位图
 * @param  b  蓝色位图
 */
void hub75_write_fb_rgb(const uint8_t r[HUB75_HEIGHT][HUB75_ROW_BYTES],
                        const uint8_t g[HUB75_HEIGHT][HUB75_ROW_BYTES],
                        const uint8_t b[HUB75_HEIGHT][HUB75_ROW_BYTES]);

#endif /* HUB75_H */
