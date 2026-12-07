/**
- Wiring:
 *
- https://myosuploads3.banggood.com/products/20240513/20240513042647ESP01S.pdf (Look Page 5 for Pin Numbers)
 *
- ESP-01S Pin 1 (GND) -> STM32 GND
- ESP-01S Pin 2 (IO2) -> (Unused)
- ESP-01S Pin 3 (IO0) -> (Unused)
- ESP-01S Pin 4 (RXD) -> STM32 D8
- ESP-01S Pin 5 (TXD) -> STM32 D2
- ESP-01S Pin 6 (EN)  -> STM32 3V3
- ESP-01S Pin 7 (RST) -> (Unused)
- ESP-01S Pin 8 (VCC) -> STM32 3V3
 */


/**
  ******************************************************************************
- @file           : main.c
- @brief          : STM32F446RE + ESP-01S UART AT test
-                   USART1: ESP-01S
-                   USART2: ST-Link Virtual COM Port
  ******************************************************************************
  */

#ifndef STM32F446xx
#error "Missing STM32F446xx device macro."
#endif

#ifndef USE_HAL_DRIVER
#error "Missing USE_HAL_DRIVER macro."
#endif

#include "stm32f4xx_hal.h"

#ifndef HAL_UART_MODULE_ENABLED
#error "Enable HAL UART in stm32f4xx_hal_conf.h."
#endif

#include <string.h>
#include <stdio.h>
#include <stdint.h>

/* ======================== Configuration ======================== */

#define ESP_RX_BUF_SIZE       512U
#define ESP_UART_TIMEOUT      1000U
#define ESP_POWERUP_DELAY     2000U
#define WIFI_SSID             "************"
#define WIFI_PASSWORD         "************"

/* ======================== UART Handles ========================== */

UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;

/* ======================== Variables ============================ */

static char rx_buffer[ESP_RX_BUF_SIZE];
static char tx_cmd_buffer[256U];

/* ======================== Prototypes =========================== */

void SystemClock_Config(void);
void Error_Handler(void);

static void MX_GPIO_Init(void);
static void MX_USART1_UART_Init(void);
static void MX_USART2_UART_Init(void);

static void Debug_Print(const char *msg);

static HAL_StatusTypeDef ESP_SendCommand(const char *command);

static HAL_StatusTypeDef ESP_ReceiveResponse(
    char *buffer,
    uint16_t max_size,
    uint32_t timeout
);

/* ======================== Debug UART =========================== */

static void Debug_Print(const char *msg)
{
    if (msg != NULL)
    {
        HAL_UART_Transmit(
            &huart2,
            (uint8_t *)msg,
            (uint16_t)strlen(msg),
            HAL_MAX_DELAY
        );
    }
}

/* ======================== Send AT Command ====================== */

static HAL_StatusTypeDef ESP_SendCommand(const char *command)
{
    if (command == NULL)
    {
        return HAL_ERROR;
    }

    return HAL_UART_Transmit(
        &huart1,
        (uint8_t *)command,
        (uint16_t)strlen(command),
        1000U
    );
}

/* ======================== Receive ESP Response ================= */

static HAL_StatusTypeDef ESP_ReceiveResponse(
    char *buffer,
    uint16_t max_size,
    uint32_t timeout
)
{
    uint8_t received_byte;
    uint16_t index = 0U;

    uint32_t start_time = HAL_GetTick();

    if ((buffer == NULL) || (max_size < 2U))
    {
        return HAL_ERROR;
    }

    memset(buffer, 0, max_size);

    while ((HAL_GetTick() - start_time) < timeout)
    {
        HAL_StatusTypeDef status = HAL_UART_Receive(
            &huart1,
            &received_byte,
            1U,
            10U
        );

        if (status == HAL_OK)
        {
            if (index < (max_size - 1U))
            {
                buffer[index++] = (char)received_byte;
                buffer[index] = '\0';
            }
            else
            {
                return HAL_ERROR;
            }

            /* Check for successful AT response */
            if (strstr(buffer, "OK") != NULL)
            {
                return HAL_OK;
            }

            /* Check for ESP8266 error response */
            if ((strstr(buffer, "ERROR") != NULL) || (strstr(buffer, "FAIL") != NULL))
            {
                return HAL_ERROR;
            }
        }
        else if (status == HAL_ERROR)
        {
            return HAL_ERROR;
        }
    }

    /* Timeout without a recognized response */
    return HAL_TIMEOUT;
}

/* ======================== Main ================================== */

int main(void)
{
    HAL_Init();

    SystemClock_Config();

    MX_GPIO_Init();
    MX_USART1_UART_Init();
    MX_USART2_UART_Init();

    HAL_Delay(ESP_POWERUP_DELAY);

    Debug_Print("\r\n");
    Debug_Print("====================================\r\n");
    Debug_Print(" STM32F446RE + ESP-01S AT TEST\r\n");
    Debug_Print("====================================\r\n");

    uint8_t esp_ready = 0U;

    Debug_Print("Setting Station mode (AT+CWMODE=1)...\r\n");

    if (ESP_SendCommand("AT+CWMODE=1\r\n") != HAL_OK)
    {
        Debug_Print("[ERROR] AT+CWMODE=1 transmission failed.\r\n");
    }
    else
    {
        HAL_StatusTypeDef mode_status = ESP_ReceiveResponse(
            rx_buffer,
            sizeof(rx_buffer),
            2000U
        );

        if (rx_buffer[0] != '\0')
        {
            Debug_Print(rx_buffer);
            Debug_Print("\r\n");
        }

        if (mode_status == HAL_OK)
        {
            int written = snprintf(
                tx_cmd_buffer,
                sizeof(tx_cmd_buffer),
                "AT+CWJAP=\"%s\",\"%s\"\r\n",
                WIFI_SSID,
                WIFI_PASSWORD
            );

            Debug_Print("Connecting to Wi-Fi (AT+CWJAP)...\r\n");

            if ((written <= 0) || ((size_t)written >= sizeof(tx_cmd_buffer)))
            {
                Debug_Print("[ERROR] AT+CWJAP command too long.\r\n");
            }
            else if (ESP_SendCommand(tx_cmd_buffer) != HAL_OK)
            {
                Debug_Print("[ERROR] AT+CWJAP transmission failed.\r\n");
            }
            else
            {
                HAL_StatusTypeDef join_status = ESP_ReceiveResponse(
                    rx_buffer,
                    sizeof(rx_buffer),
                    12000U
                );

                Debug_Print("\r\nESP8266 WIFI CONNECT:\r\n");

                if (rx_buffer[0] != '\0')
                {
                    Debug_Print(rx_buffer);
                    Debug_Print("\r\n");
                }

                if (join_status == HAL_OK)
                {
                    Debug_Print("Querying assigned IP (AT+CIFSR)...\r\n");

                    if (ESP_SendCommand("AT+CIFSR\r\n") != HAL_OK)
                    {
                        Debug_Print("[ERROR] AT+CIFSR transmission failed.\r\n");
                    }
                    else
                    {
                        HAL_StatusTypeDef ip_status = ESP_ReceiveResponse(
                            rx_buffer,
                            sizeof(rx_buffer),
                            2000U
                        );

                        Debug_Print("\r\nESP8266 IP ADDRESS:\r\n");

                        if (rx_buffer[0] != '\0')
                        {
                            Debug_Print(rx_buffer);
                            Debug_Print("\r\n");
                        }

                        if (ip_status == HAL_OK)
                        {
                            char *ip_start = strstr(rx_buffer, "+CIFSR:STAIP,\"");
                            if (ip_start != NULL)
                            {
                                ip_start += strlen("+CIFSR:STAIP,\"");
                                char *ip_end = strchr(ip_start, '"');
                                if (ip_end != NULL)
                                {
                                    *ip_end = '\0';
                                    Debug_Print("[SUCCESS] Connected. IP: ");
                                    Debug_Print(ip_start);
                                    Debug_Print("\r\n");
                                    esp_ready = 1U;
                                }
                            }

                            if (esp_ready == 0U)
                            {
                                Debug_Print("[ERROR] Could not parse STAIP from AT+CIFSR.\r\n");
                            }
                        }
                        else if (ip_status == HAL_ERROR)
                        {
                            Debug_Print("[ERROR] AT+CIFSR returned an error or UART failed.\r\n");
                        }
                        else
                        {
                            Debug_Print("[ERROR] AT+CIFSR response timeout.\r\n");
                        }
                    }
                }
                else if (join_status == HAL_ERROR)
                {
                    Debug_Print("[ERROR] Wi-Fi connection failed (ERROR/FAIL).\r\n");
                }
                else
                {
                    Debug_Print("[ERROR] Wi-Fi connection timeout.\r\n");
                }
            }
        }
        else if (mode_status == HAL_ERROR)
        {
            Debug_Print("[ERROR] AT+CWMODE=1 returned an error or UART failed.\r\n");
        }
        else
        {
            Debug_Print("[ERROR] AT+CWMODE=1 response timeout.\r\n");
        }
    }

    Debug_Print("\r\nEntering LED status mode...\r\n");

    while (1)
    {
        HAL_GPIO_TogglePin(GPIOA, GPIO_PIN_5);

        if (esp_ready != 0U)
        {
            /* Slow blink: successful communication */
            HAL_Delay(500U);
        }
        else
        {
            /* Fast blink: communication failure */
            HAL_Delay(100U);
        }
    }
}

/* ======================== UART GPIO Initialization ============= */

void HAL_UART_MspInit(UART_HandleTypeDef *uartHandle)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    if (uartHandle->Instance == USART1)
    {
        __HAL_RCC_GPIOA_CLK_ENABLE();
        __HAL_RCC_USART1_CLK_ENABLE();

        /* PA9 = USART1_TX, PA10 = USART1_RX */

        GPIO_InitStruct.Pin = GPIO_PIN_9 | GPIO_PIN_10;
        GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
        GPIO_InitStruct.Alternate = GPIO_AF7_USART1;

        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
    }

    else if (uartHandle->Instance == USART2)
    {
        __HAL_RCC_GPIOA_CLK_ENABLE();
        __HAL_RCC_USART2_CLK_ENABLE();

        /* PA2 = USART2_TX, PA3 = USART2_RX */

        GPIO_InitStruct.Pin = GPIO_PIN_2 | GPIO_PIN_3;
        GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
        GPIO_InitStruct.Alternate = GPIO_AF7_USART2;

        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
    }
}

/* ======================== Clock Configuration ================== */

void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();

    __HAL_PWR_VOLTAGESCALING_CONFIG(
        PWR_REGULATOR_VOLTAGE_SCALE1
    );

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState = RCC_HSE_BYPASS;

    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM = 8;
    RCC_OscInitStruct.PLL.PLLN = 360;
    RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
    RCC_OscInitStruct.PLL.PLLQ = 2;
    RCC_OscInitStruct.PLL.PLLR = 2;

    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
    {
        Error_Handler();
    }

    if (HAL_PWREx_EnableOverDrive() != HAL_OK)
    {
        Error_Handler();
    }

    RCC_ClkInitStruct.ClockType =
        RCC_CLOCKTYPE_HCLK |
        RCC_CLOCKTYPE_SYSCLK |
        RCC_CLOCKTYPE_PCLK1 |
        RCC_CLOCKTYPE_PCLK2;

    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

    if (HAL_RCC_ClockConfig(
            &RCC_ClkInitStruct,
            FLASH_LATENCY_5
        ) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ======================== USART1 Initialization ================= */

static void MX_USART1_UART_Init(void)
{
    huart1.Instance = USART1;

    huart1.Init.BaudRate = 115200;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(&huart1) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ======================== USART2 Initialization ================= */

static void MX_USART2_UART_Init(void)
{
    huart2.Instance = USART2;

    huart2.Init.BaudRate = 115200;
    huart2.Init.WordLength = UART_WORDLENGTH_8B;
    huart2.Init.StopBits = UART_STOPBITS_1;
    huart2.Init.Parity = UART_PARITY_NONE;
    huart2.Init.Mode = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(&huart2) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ======================== GPIO Initialization ================== */

static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();

    HAL_GPIO_WritePin(
        GPIOA,
        GPIO_PIN_5,
        GPIO_PIN_RESET
    );

    GPIO_InitStruct.Pin = GPIO_PIN_5;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;

    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
}

/* ======================== Error Handler ======================== */

void Error_Handler(void)
{
    __disable_irq();

    while (1)
    {
    }
}
