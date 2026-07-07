/**
 ******************************************************************************
 * @file    hub75.c
 * @brief   HUB75 RGB LED Matrix Driver — 128×64, 1bit/color
 * @details 全寄存器操作，ISR 内所有关键函数强制 -Os 编译。
 *          CLK ≈ 8 MHz 等效（每像素 ~120ns）。
 *          帧率 125 Hz @ ROW_TIME_US=250，亮度 OE_MAX_CYCLES=2000。
 ******************************************************************************
 */

#include "main.h"
#include "hub75.h"

/* 强制 -Os 编译整个文件 — Debug 的 -O0 会让 ISR 膨胀到 400+µs
 * 导致定时器溢出，帧率降到 ~0.5 fps（肉眼可见逐行扫描）。 */
#pragma GCC push_options
#pragma GCC optimize ("-Os")

#define ROW_TIME_US      350U    /* 行周期 µs → 89 fps，给 ISR 充足余量 */
#define OE_MAX_CYCLES    1600    /* 最大亮度时的 NOP 循环次数 */

/* ── GPIO 位定义 ─────────────────────────────────── */
#define PA_DATA_CLR_MASK  (((uint32_t)(GPIO_BSRR_BS3 | GPIO_BSRR_BS4 \
                         | GPIO_BSRR_BS5 | GPIO_BSRR_BS6 | GPIO_BSRR_BS7)) << 16)
#define PB_B2_BS   GPIO_BSRR_BS0
#define PB_E_BS    GPIO_BSRR_BS1
#define PB_A_BS    GPIO_BSRR_BS2
#define PB_B_BS    GPIO_BSRR_BS10
#define PB_C_BS    GPIO_BSRR_BS11
#define PB_D_BS    GPIO_BSRR_BS12
#define PB_CLK_BS  GPIO_BSRR_BS13
#define PB_LAT_BS  GPIO_BSRR_BS14
#define PB_OE_BS   GPIO_BSRR_BS15
#define PB_CLK_BR  ((uint16_t)(1 << 13))
#define PB_LAT_BR  ((uint16_t)(1 << 14))
#define PB_OE_BR   ((uint16_t)(1 << 15))
#define PB_ADDR_CLR_MASK  (PB_E_BS | PB_A_BS | PB_B_BS | PB_C_BS | PB_D_BS)

/* ── 帧缓冲 & 预计算 ────────────────────────────── */
static uint8_t fb_r[HUB75_HEIGHT][HUB75_ROW_BYTES];
static uint8_t fb_g[HUB75_HEIGHT][HUB75_ROW_BYTES];
static uint8_t fb_b[HUB75_HEIGHT][HUB75_ROW_BYTES];
static uint32_t porta_bsrr[HUB75_WIDTH];
static uint32_t portb_bsrr[HUB75_WIDTH];

static volatile uint8_t  disp_row;
static volatile uint8_t  brightness = 255;
static volatile uint16_t oe_on_cycles = OE_MAX_CYCLES;
static volatile uint8_t  first_tick;
volatile uint32_t hub75_frame_count = 0;

/* ── 行地址查找表 (5-bit 二进制编码) ───────────── */
static const uint16_t row_addr_set[32] = {
    [0]=0,[1]=PB_A_BS,[2]=PB_B_BS,[3]=PB_A_BS|PB_B_BS,
    [4]=PB_C_BS,[5]=PB_A_BS|PB_C_BS,[6]=PB_B_BS|PB_C_BS,[7]=PB_A_BS|PB_B_BS|PB_C_BS,
    [8]=PB_D_BS,[9]=PB_A_BS|PB_D_BS,[10]=PB_B_BS|PB_D_BS,[11]=PB_A_BS|PB_B_BS|PB_D_BS,
    [12]=PB_C_BS|PB_D_BS,[13]=PB_A_BS|PB_C_BS|PB_D_BS,[14]=PB_B_BS|PB_C_BS|PB_D_BS,
    [15]=PB_A_BS|PB_B_BS|PB_C_BS|PB_D_BS,
    [16]=PB_E_BS,[17]=PB_E_BS|PB_A_BS,[18]=PB_E_BS|PB_B_BS,[19]=PB_E_BS|PB_A_BS|PB_B_BS,
    [20]=PB_E_BS|PB_C_BS,[21]=PB_E_BS|PB_A_BS|PB_C_BS,[22]=PB_E_BS|PB_B_BS|PB_C_BS,
    [23]=PB_E_BS|PB_A_BS|PB_B_BS|PB_C_BS,
    [24]=PB_E_BS|PB_D_BS,[25]=PB_E_BS|PB_A_BS|PB_D_BS,[26]=PB_E_BS|PB_B_BS|PB_D_BS,
    [27]=PB_E_BS|PB_A_BS|PB_B_BS|PB_D_BS,
    [28]=PB_E_BS|PB_C_BS|PB_D_BS,[29]=PB_E_BS|PB_A_BS|PB_C_BS|PB_D_BS,
    [30]=PB_E_BS|PB_B_BS|PB_C_BS|PB_D_BS,[31]=PB_E_BS|PB_A_BS|PB_B_BS|PB_C_BS|PB_D_BS,
};

/* ── 内联辅助 ───────────────────────────────────── */
static void set_row_address(uint8_t row) {
    GPIOB->BRR  = PB_ADDR_CLR_MASK;
    GPIOB->BSRR = row_addr_set[row];
}

/* 预计算 128 列的 BSRR 值（数据 + 保持 CLK 低） */
static void prepare_shift_data(uint8_t row) {
    uint8_t ru = row, rl = row + 32;
    for (int x = 0; x < HUB75_WIDTH; x++) {
        uint8_t bi = x >> 3, bm = 1 << (7 - (x & 7));
        /* PORTA: R1,G1,B1,R2,G2 — 先清后置，BS 优先保证正确 */
        uint32_t pa = PA_DATA_CLR_MASK;
        if (fb_r[ru][bi] & bm) pa |= GPIO_BSRR_BS3;
        if (fb_g[ru][bi] & bm) pa |= GPIO_BSRR_BS4;
        if (fb_b[ru][bi] & bm) pa |= GPIO_BSRR_BS5;
        if (fb_r[rl][bi] & bm) pa |= GPIO_BSRR_BS6;
        if (fb_g[rl][bi] & bm) pa |= GPIO_BSRR_BS7;
        porta_bsrr[x] = pa;
        /* PORTB: 只有 B2，不混入 CLK（CLK 在 shift_out_data 里单独控制） */
        if (fb_b[rl][bi] & bm)
            portb_bsrr[x] = PB_B2_BS;                    /* set B2 only */
        else
            portb_bsrr[x] = ((uint32_t)PB_B2_BS) << 16;  /* reset B2 only */
    }
}

/* 移出 128 列 — 数据先稳定 → CLK↑ 采样 → CLK↓。
 * x=0 先移（去远端），x=127 后移（留近端）。 */
static void shift_out_data(void) {
    for (int x = 0; x < HUB75_WIDTH; x++) {
        GPIOA->BSRR = porta_bsrr[x];      /* PORTA data */
        GPIOB->BSRR = portb_bsrr[x];      /* PORTB B2  data (no CLK) */
        __NOP();                           /* setup time ~14ns */
        GPIOB->BSRR = PB_CLK_BS;          /* CLK ↑ sample */
        __NOP(); __NOP();                  /* hold + pulse width */
        GPIOB->BRR  = PB_CLK_BR;          /* CLK ↓ */
    }
}

/* ============ PUBLIC API ============ */

void hub75_init(void) {
    for (int y = 0; y < HUB75_HEIGHT; y++)
        for (int b = 0; b < HUB75_ROW_BYTES; b++)
            fb_r[y][b] = fb_g[y][b] = fb_b[y][b] = 0;
    disp_row    = 0;
    first_tick  = 1;
    brightness  = 255;
    oe_on_cycles = OE_MAX_CYCLES;

    GPIOB->BSRR = PB_OE_BS;              /* OE = HIGH (off) */
    prepare_shift_data(0);
    shift_out_data();                    /* 预载行 0 数据（全 0） */

    /* TIM2: 1 MHz (72 MHz / 72), 自由运行 */
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    TIM2->PSC = 71;
    TIM2->ARR = 0xFFFF;
    TIM2->CR1 = 0;
    TIM2->CCR1 = 1000;                   /* 第一帧延时 1ms */
    TIM2->DIER = TIM_DIER_CC1IE;
    TIM2->SR   = 0;
    TIM2->EGR  = TIM_EGR_UG;            /* 加载 prescaler + 复位 CNT */
    NVIC_SetPriority(TIM2_IRQn, 8);
    NVIC_EnableIRQ(TIM2_IRQn);
    TIM2->CR1 |= TIM_CR1_CEN;

    /* TIM4: 保留兼容，不使能中断 */
    RCC->APB1ENR |= RCC_APB1ENR_TIM4EN;
    TIM4->PSC = 71;
    TIM4->ARR = 100;
    TIM4->CR1 = TIM_CR1_OPM;
    TIM4->DIER = 0;
    TIM4->SR   = 0;
    NVIC_SetPriority(TIM4_IRQn, 8);
    NVIC_EnableIRQ(TIM4_IRQn);
}

void hub75_set_pixel(uint8_t x, uint8_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x >= HUB75_WIDTH || y >= HUB75_HEIGHT) return;
    uint8_t bi = x >> 3, bm = 1 << (7 - (x & 7));
    NVIC_DisableIRQ(TIM2_IRQn);
    if (r) fb_r[y][bi] |=  bm; else fb_r[y][bi] &= ~bm;
    if (g) fb_g[y][bi] |=  bm; else fb_g[y][bi] &= ~bm;
    if (b) fb_b[y][bi] |=  bm; else fb_b[y][bi] &= ~bm;
    NVIC_EnableIRQ(TIM2_IRQn);
}

void hub75_clear(void) {
    NVIC_DisableIRQ(TIM2_IRQn);
    for (int y = 0; y < HUB75_HEIGHT; y++)
        for (int b = 0; b < HUB75_ROW_BYTES; b++)
            fb_r[y][b] = fb_g[y][b] = fb_b[y][b] = 0;
    NVIC_EnableIRQ(TIM2_IRQn);
}

void hub75_set_brightness(uint8_t level) {
    brightness   = level;
    oe_on_cycles = (uint16_t)(((uint32_t)OE_MAX_CYCLES * level) / 255);
}

void hub75_set_oe_cycles(uint16_t cycles) {
    oe_on_cycles = cycles;
}

void hub75_write_fb(const uint8_t src[HUB75_HEIGHT][HUB75_ROW_BYTES]) {
    NVIC_DisableIRQ(TIM2_IRQn);
    for (int y = 0; y < HUB75_HEIGHT; y++)
        for (int b = 0; b < HUB75_ROW_BYTES; b++) {
            uint8_t v = src[y][b];
            fb_r[y][b] = v; fb_g[y][b] = v; fb_b[y][b] = v;
        }
    NVIC_EnableIRQ(TIM2_IRQn);
}

void hub75_write_fb_r(const uint8_t src[HUB75_HEIGHT][HUB75_ROW_BYTES]) {
    NVIC_DisableIRQ(TIM2_IRQn);
    for (int y = 0; y < HUB75_HEIGHT; y++)
        for (int b = 0; b < HUB75_ROW_BYTES; b++)
            { fb_r[y][b] = src[y][b]; fb_g[y][b] = 0; fb_b[y][b] = 0; }
    NVIC_EnableIRQ(TIM2_IRQn);
}

void hub75_write_fb_rgb(const uint8_t r[HUB75_HEIGHT][HUB75_ROW_BYTES],
                        const uint8_t g[HUB75_HEIGHT][HUB75_ROW_BYTES],
                        const uint8_t b[HUB75_HEIGHT][HUB75_ROW_BYTES]) {
    NVIC_DisableIRQ(TIM2_IRQn);
    for (int y = 0; y < HUB75_HEIGHT; y++)
        for (int x = 0; x < HUB75_ROW_BYTES; x++) {
            fb_r[y][x] = r[y][x];
            fb_g[y][x] = g[y][x];
            fb_b[y][x] = b[y][x];
        }
    NVIC_EnableIRQ(TIM2_IRQn);
}

void hub75_refresh(void) {}

/* ============ ISRs ============ */

void TIM4_IRQHandler(void) {}

void TIM2_IRQHandler(void) {
    TIM2->SR = ~TIM_SR_CC1IF;
    uint16_t row_start = TIM2->CNT;

    GPIOB->BSRR = PB_OE_BS;            /* OE OFF */

    if (!first_tick) {
        set_row_address(disp_row);
        GPIOB->BSRR = PB_LAT_BS;
        __NOP(); __NOP(); __NOP();
        GPIOB->BRR  = PB_LAT_BR;
    } else {
        GPIOB->BSRR = PB_LAT_BS;
        __NOP(); __NOP(); __NOP();
        GPIOB->BRR  = PB_LAT_BR;
        first_tick = 0;
    }

    GPIOB->BRR = PB_OE_BR;             /* OE ON — LED 点亮 */

    /* 亮度延时 — 内联汇编，严格 4 cy/iter。
     * C 循环编译器生成 7-9 cy/iter，累积后 ISR 必定超时。 */
    {
        uint16_t d = oe_on_cycles;
        if (d) {
            __asm__ volatile (
                "1: subs %0, #1\n"
                "   nop\n"
                "   bne  1b\n"
                : "+r" (d)
            );
        }
    }

    GPIOB->BSRR = PB_OE_BS;            /* OE OFF */

    disp_row++;
    if (disp_row >= 32) { disp_row = 0; hub75_frame_count++; }

    prepare_shift_data(disp_row);
    shift_out_data();

    TIM2->CCR1 = row_start + ROW_TIME_US;
}

#pragma GCC pop_options
