/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : HUB75 128×64 LED Matrix — 串口二进制帧接收
  *
  * 协议（与 scripts/play.py 配合）：
  *   4B sync (DE AD BE EF) + 2B len (LE) + N B data
  *   mono: N=1024  RGB: N=3072
  ******************************************************************************
  */
/* USER CODE END Header */

#include "main.h"
#include "hub75.h"

RTC_HandleTypeDef hrtc;
UART_HandleTypeDef huart1;

/* ── 串口二进制帧接收（状态机）──────────────────── */
#define BIN_MAX_DATA    3072

static uint8_t  bin_buf[BIN_MAX_DATA];
static uint16_t bin_idx;            /* 当前接收到的数据字节数 */
static uint16_t bin_len;            /* 期望帧长度 (1024 or 3072) */
static uint8_t  sync_state;        /* 同步状态 0..5 */
static volatile uint8_t frame_ready;

enum {
    SYNC_B0 = 0,  /* 等 0xDE */
    SYNC_B1,      /* 等 0xAD */
    SYNC_B2,      /* 等 0xBE */
    SYNC_B3,      /* 等 0xEF */
    SYNC_LEN_LO,  /* 长度低字节 */
    SYNC_LEN_HI,  /* 长度高字节 */
    SYNC_DATA,    /* 收数据 */
};

void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_RTC_Init(void);
static void MX_USART1_UART_Init(void);

/* ── USART1 ISR（二进制协议状态机）───────────────── */

void USART1_IRQHandler(void) {
    if (!(USART1->SR & USART_SR_RXNE)) {
        if (USART1->SR & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
            (void)USART1->DR;
            USART1->SR = 0;
        }
        return;
    }
    uint8_t b = (uint8_t)USART1->DR;

    switch (sync_state) {
    case SYNC_B0: if (b == 0xDE) sync_state = SYNC_B1; break;
    case SYNC_B1: sync_state = (b == 0xAD) ? SYNC_B2 : (b == 0xDE) ? SYNC_B1 : SYNC_B0; break;
    case SYNC_B2: sync_state = (b == 0xBE) ? SYNC_B3 : (b == 0xDE) ? SYNC_B1 : SYNC_B0; break;
    case SYNC_B3:
        if (b == 0xEF) { sync_state = SYNC_LEN_LO; }
        else { sync_state = (b == 0xDE) ? SYNC_B1 : SYNC_B0; }
        break;
    case SYNC_LEN_LO:
        bin_len   = b;
        sync_state = SYNC_LEN_HI;
        break;
    case SYNC_LEN_HI:
        bin_len  |= ((uint16_t)b << 8);
        bin_idx   = 0;
        if (bin_len > 0 && bin_len <= BIN_MAX_DATA) {
            sync_state = SYNC_DATA;
        } else {
            sync_state = SYNC_B0;  /* invalid length, restart */
        }
        break;
    case SYNC_DATA:
        bin_buf[bin_idx++] = b;
        if (bin_idx >= bin_len) {
            frame_ready = 1;
            sync_state  = SYNC_B0;
        }
        break;
    }

    if (USART1->SR & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        (void)USART1->DR;
        USART1->SR = 0;
    }
}

/* ── main ────────────────────────────────────────── */

int main(void) {
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_RTC_Init();
    MX_USART1_UART_Init();

    USART1->CR1 |= USART_CR1_RXNEIE;
    NVIC_SetPriority(USART1_IRQn, 6);
    NVIC_EnableIRQ(USART1_IRQn);

    hub75_init();
    hub75_set_brightness(150);

    while (1) {
        if (frame_ready) {
            frame_ready = 0;

            if (bin_len == 1024) {
                /* 单通道 → 写 R=G=B（白色） */
                hub75_write_fb((const uint8_t(*)[HUB75_ROW_BYTES])bin_buf);
            } else if (bin_len == 3072) {
                /* RGB: R[0..1023] G[1024..2047] B[2048..3071] */
                hub75_write_fb_rgb(
                    (const uint8_t(*)[HUB75_ROW_BYTES])&bin_buf[0],
                    (const uint8_t(*)[HUB75_ROW_BYTES])&bin_buf[1024],
                    (const uint8_t(*)[HUB75_ROW_BYTES])&bin_buf[2048]
                );
            }
            /* unknown length → discard */
        }
    }
}

/* ================================================================
 * CubeMX 生成
 * ================================================================ */

void SystemClock_Config(void) {
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
    RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE | RCC_OSCILLATORTYPE_LSE;
    RCC_OscInitStruct.HSEState = RCC_HSE_ON;
    RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
    RCC_OscInitStruct.LSEState = RCC_LSE_ON;
    RCC_OscInitStruct.HSIState = RCC_HSI_ON;
    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
        Error_Handler();

    RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                                | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
        Error_Handler();

    PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_RTC;
    PeriphClkInit.RTCClockSelection = RCC_RTCCLKSOURCE_LSE;
    if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
        Error_Handler();
}

static void MX_RTC_Init(void) {
    hrtc.Instance = RTC;
    hrtc.Init.AsynchPrediv = RTC_AUTO_1_SECOND;
    hrtc.Init.OutPut = RTC_OUTPUTSOURCE_ALARM;
    if (HAL_RTC_Init(&hrtc) != HAL_OK)
        Error_Handler();
}

static void MX_USART1_UART_Init(void) {
    huart1.Instance = USART1;
    huart1.Init.BaudRate = 921600;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart1) != HAL_OK)
        Error_Handler();
}

static void MX_GPIO_Init(void) {
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOA, R1_Pin|G1_Pin|B1_Pin|R2_Pin|G2_Pin, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOB, B2_Pin|E_Pin|A_Pin|B_Pin|C_Pin|D_Pin
                           |CLK_Pin|LAT_Pin|OE_Pin, GPIO_PIN_RESET);

    GPIO_InitStruct.Pin = R1_Pin|G1_Pin|B1_Pin|R2_Pin|G2_Pin;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

    GPIO_InitStruct.Pin = B2_Pin|E_Pin|A_Pin|B_Pin|C_Pin|D_Pin
                         |CLK_Pin|LAT_Pin|OE_Pin;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);
}

void Error_Handler(void) {
    __disable_irq();
    while (1) {}
}
