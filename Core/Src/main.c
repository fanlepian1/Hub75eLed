/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body — HUB75 128×64 LED Matrix
  ******************************************************************************
  */
/* USER CODE END Header */

#include "main.h"
#include "hub75.h"

/* Private variables ---------------------------------------------------------*/
RTC_HandleTypeDef hrtc;
UART_HandleTypeDef huart1;

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_RTC_Init(void);
static void MX_USART1_UART_Init(void);

/**
  * @brief  绘制 8 色测试条纹
  *         每个色条 16 列宽：红 绿 蓝 黄 青 洋红 白 黑
  */
static void draw_test_pattern(void) {
    hub75_clear();
    for (int y = 0; y < HUB75_HEIGHT; y++) {
        for (int cx = 0; cx < 8; cx++) {
            int x0 = cx * 16;
            int x1 = x0 + 16;
            for (int x = x0; x < x1; x++) {
                switch (cx) {
                case 0: hub75_set_pixel(x, y, 1, 0, 0); break; /* 红   */
                case 1: hub75_set_pixel(x, y, 0, 1, 0); break; /* 绿   */
                case 2: hub75_set_pixel(x, y, 0, 0, 1); break; /* 蓝   */
                case 3: hub75_set_pixel(x, y, 1, 1, 0); break; /* 黄   */
                case 4: hub75_set_pixel(x, y, 0, 1, 1); break; /* 青   */
                case 5: hub75_set_pixel(x, y, 1, 0, 1); break; /* 洋红 */
                case 6: hub75_set_pixel(x, y, 1, 1, 1); break; /* 白   */
                case 7: /* 黑 — already cleared */      break;
                }
            }
        }
    }
}

/**
  * @brief  The application entry point.
  */
int main(void) {
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_RTC_Init();
    /* UART 仅初始化硬件（TX/RX 引脚），不使能中断。
     * 后续需要视频流时取消注释 USART1_IRQHandler 即可。 */
    MX_USART1_UART_Init();

    hub75_init();
    hub75_set_brightness(200);   /* ~35% 占空比，清晰可见 */

    draw_test_pattern();

    while (1) {
        /* 主循环空闲 — 显示由 TIM2 ISR 驱动 */
    }
}

/* ================================================================
 * 以下为 CubeMX 生成的初始化代码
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
