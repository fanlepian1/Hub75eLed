/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : HUB75 128×64 LED Matrix — DMA 串口接收
  *
  * 协议（与 scripts/play.py 配合）：
  *   4B sync (DE AD BE EF) + 2B len (LE) + NB data
  *
  * DMA 两阶段接收：
  *   阶段0: 收 6B 包头 → 提取长度 → 切换到阶段1
  *   阶段1: 收 len 字节数据 → frame_ready → 回到阶段0
  *   整个过程中 CPU 不参与逐字节搬运
  ******************************************************************************
  */
/* USER CODE END Header */

#include "main.h"
#include "hub75.h"

RTC_HandleTypeDef hrtc;
UART_HandleTypeDef huart1;

/* ── DMA 帧接收 ──────────────────────────────────── */
#define HDR_LEN    6                /* sync(4) + len(2) */
#define MAX_DATA   3072

static uint8_t  dma_buf[MAX_DATA];  /* 复用：先收头(前6B)，再收数据 */
static volatile uint8_t dma_phase;  /* 0=收头, 1=收数据 */
static volatile uint8_t frame_ready;
static uint16_t frame_len;

void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_RTC_Init(void);
static void MX_USART1_UART_Init(void);
static void MX_DMA_Init(void);

/* ── DMA1 Channel5 ISR（USART1_RX）───────────────── */

void DMA1_Channel5_IRQHandler(void) {
    if (!(DMA1->ISR & DMA_ISR_TCIF5)) return;

    DMA1->IFCR = DMA_IFCR_CTCIF5;          /* 清传输完成标志 */
    DMA1_Channel5->CCR &= ~DMA_CCR_EN;      /* 暂停 DMA */

    if (dma_phase == 0) {
        /* ── 阶段0: 刚收完 6 字节包头 ────────────── */
        if (dma_buf[0] == 0xDE && dma_buf[1] == 0xAD &&
            dma_buf[2] == 0xBE && dma_buf[3] == 0xEF) {

            frame_len = dma_buf[4] | ((uint16_t)dma_buf[5] << 8);

            if (frame_len > 0 && frame_len <= MAX_DATA) {
                DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
                DMA1_Channel5->CNDTR = frame_len;
                DMA1_Channel5->CCR  |= DMA_CCR_EN;
                dma_phase = 1;
                return;
            }
        }
        /* 同步头不对 → 重收 6 字节（错位 1 字节的对齐后面补） */
        /* 实际上这里做简单回退：重新收 6B。若数据流中有假 sync，
           下一帧会因 sync 校验失败自动丢弃。 */
        DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
        DMA1_Channel5->CNDTR = HDR_LEN;
        DMA1_Channel5->CCR  |= DMA_CCR_EN;
        dma_phase = 0;
    } else {
        /* ── 阶段1: 收完 frame_len 字节数据 ──────── */
        frame_ready = 1;
        dma_phase   = 0;
        /* 启动下一帧头接收 */
        DMA1_Channel5->CMAR  = (uint32_t)dma_buf;
        DMA1_Channel5->CNDTR = HDR_LEN;
        DMA1_Channel5->CCR  |= DMA_CCR_EN;
    }
}

/* ── main ────────────────────────────────────────── */

int main(void) {
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_RTC_Init();
    MX_USART1_UART_Init();
    MX_DMA_Init();

    hub75_init();
    hub75_set_brightness(150);

    while (1) {
        if (frame_ready) {
            frame_ready = 0;

            if (frame_len == 1024) {
                hub75_write_fb((const uint8_t(*)[HUB75_ROW_BYTES])dma_buf);
            } else if (frame_len == 3072) {
                hub75_write_fb_rgb(
                    (const uint8_t(*)[HUB75_ROW_BYTES])&dma_buf[0],
                    (const uint8_t(*)[HUB75_ROW_BYTES])&dma_buf[1024],
                    (const uint8_t(*)[HUB75_ROW_BYTES])&dma_buf[2048]
                );
            }
        }
    }
}

/* ================================================================
 * CubeMX 生成 + DMA 初始化
 * ================================================================ */

static void MX_DMA_Init(void) {
    /* 使能 DMA1 时钟 */
    RCC->AHBENR |= RCC_AHBENR_DMA1EN;

    /* ── DMA1 Channel5: USART1_RX ─────────────────
     * 外设→内存, 8bit, 普通模式(非循环), 内存自增 */
    DMA1_Channel5->CCR  = 0;
    DMA1_Channel5->CPAR = (uint32_t)&USART1->DR;   /* 外设地址 */
    DMA1_Channel5->CMAR = (uint32_t)dma_buf;        /* 内存地址 */
    DMA1_Channel5->CNDTR = HDR_LEN;                  /* 先收 6B 头 */
    DMA1_Channel5->CCR  = DMA_CCR_MINC              /* 内存自增 */
                        | DMA_CCR_TCIE              /* 传输完成中断 */
                        | DMA_CCR_PL_0;             /* 中优先级 */

    /* NVIC */
    NVIC_SetPriority(DMA1_Channel5_IRQn, 6);
    NVIC_EnableIRQ(DMA1_Channel5_IRQn);

    /* 使能 USART1 DMA 接收 */
    USART1->CR3 |= USART_CR3_DMAR;

    /* 启动 DMA */
    DMA1_Channel5->CCR |= DMA_CCR_EN;
}

/* ── 以下 CubeMX 生成 ────────────────────────────── */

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
