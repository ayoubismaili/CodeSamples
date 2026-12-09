/**
 * Wiring:
 *
 * https://myosuploads3.banggood.com/products/20240513/20240513042647ESP01S.pdf (Look Page 5 for Pin Numbers)
 *
 * ESP-01S Pin 1 (GND) -> STM32 GND
 * ESP-01S Pin 2 (IO2) -> (Unused)
 * ESP-01S Pin 3 (IO0) -> (Unused)
 * ESP-01S Pin 4 (RXD) -> STM32 D8
 * ESP-01S Pin 5 (TXD) -> STM32 D2
 * ESP-01S Pin 6 (EN)  -> STM32 3V3
 * ESP-01S Pin 7 (RST) -> (Unused)
 * ESP-01S Pin 8 (VCC) -> STM32 3V3
 */


/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : STM32F446RE + ESP-01S UART AT test
  *                   USART1: ESP-01S
  *                   USART2: ST-Link Virtual COM Port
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

#ifndef HAL_DMA_MODULE_ENABLED
#error "Enable HAL DMA in stm32f4xx_hal_conf.h."
#endif

#include <string.h>
#include <stdio.h>
#include <stdint.h>

/* ======================== Configuration ======================== */

#define ESP_DMA_RX_BUF_SIZE   4096U
#define ESP_RX_BUF_SIZE       4096U
#define ESP_UART_TIMEOUT      1000U
#define ESP_POWERUP_DELAY     2000U
#define WIFI_SSID             "************"
#define WIFI_PASSWORD         "************"
#define HTTP_SERVER_PORT      80U

/* ======================== UART & DMA Handles =================== */

UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;
DMA_HandleTypeDef hdma_usart1_rx;

/* ======================== Variables ============================ */

static uint8_t dma_rx_buffer[ESP_DMA_RX_BUF_SIZE];
static uint16_t dma_read_pos = 0U;

static char rx_buffer[ESP_RX_BUF_SIZE];
static char tx_cmd_buffer[256U];
static char http_resp_buffer[1024U];

static const char HTTP_HTML_BODY[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
    "<title>STM32 HTTP Server</title></head>"
    "<body><h1>Hello from STM32F446RE + ESP-01S</h1>"
    "<p>Generic response served for any request.</p></body></html>";

/* ======================== Prototypes =========================== */

void SystemClock_Config(void);
void Error_Handler(void);

static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_USART1_UART_Init(void);
static void MX_USART2_UART_Init(void);

static void Debug_Print(const char *msg);
static void ESP_FlushRxBuffer(void);

static HAL_StatusTypeDef ESP_SendCommand(const char *command);

static HAL_StatusTypeDef ESP_ReceiveResponse(
    char *buffer,
    uint16_t max_size,
    uint32_t timeout
);

static HAL_StatusTypeDef ESP_ReceiveUntil(
    char *buffer,
    uint16_t max_size,
    const char *success_token,
    uint32_t timeout
);

static HAL_StatusTypeDef ESP_WaitForHttpRequest(
    char *buffer,
    uint16_t max_size,
    int *out_link_id
);

static HAL_StatusTypeDef ESP_SendHttpResponse(int link_id);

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

/* ======================== DMA RX Helpers ======================= */

static uint16_t ESP_GetDmaWriteIndex(void)
{
    uint16_t remaining = (uint16_t)__HAL_DMA_GET_COUNTER(&hdma_usart1_rx);
    if (remaining > ESP_DMA_RX_BUF_SIZE)
    {
        return 0U;
    }
    return (uint16_t)(ESP_DMA_RX_BUF_SIZE - remaining);
}

static void ESP_FlushRxBuffer(void)
{
    dma_read_pos = ESP_GetDmaWriteIndex();
}

/* ======================== Send AT Command ====================== */

static HAL_StatusTypeDef ESP_SendCommand(const char *command)
{
    if (command == NULL)
    {
        return HAL_ERROR;
    }

    ESP_FlushRxBuffer();

    return HAL_UART_Transmit(
        &huart1,
        (uint8_t *)command,
        (uint16_t)strlen(command),
        1000U
    );
}

/* ======================== Receive ESP Response ================= */

static HAL_StatusTypeDef ESP_ReceiveUntil(
    char *buffer,
    uint16_t max_size,
    const char *success_token,
    uint32_t timeout
)
{
    uint16_t index = 0U;
    uint32_t start_time = HAL_GetTick();

    if ((buffer == NULL) || (max_size < 2U) || (success_token == NULL))
    {
        return HAL_ERROR;
    }

    memset(buffer, 0, max_size);

    while ((HAL_GetTick() - start_time) < timeout)
    {
        uint16_t write_pos = ESP_GetDmaWriteIndex();

        while (dma_read_pos != write_pos)
        {
            char received_byte = (char)dma_rx_buffer[dma_read_pos];
            dma_read_pos = (uint16_t)((dma_read_pos + 1U) % ESP_DMA_RX_BUF_SIZE);

            if (index < (max_size - 1U))
            {
                buffer[index++] = received_byte;
                buffer[index] = '\0';
            }
            else
            {
                return HAL_ERROR;
            }

            if (strstr(buffer, success_token) != NULL)
            {
                return HAL_OK;
            }

            if ((strstr(buffer, "ERROR") != NULL) ||
                (strstr(buffer, "FAIL") != NULL) ||
                (strstr(buffer, "SEND FAIL") != NULL))
            {
                return HAL_ERROR;
            }
        }
    }

    return HAL_TIMEOUT;
}

static HAL_StatusTypeDef ESP_ReceiveResponse(
    char *buffer,
    uint16_t max_size,
    uint32_t timeout
)
{
    return ESP_ReceiveUntil(buffer, max_size, "OK", timeout);
}

/* ======================== HTTP Server Helpers ================== */

static HAL_StatusTypeDef ESP_WaitForHttpRequest(
    char *buffer,
    uint16_t max_size,
    int *out_link_id
)
{
    uint16_t index = 0U;
    int link_id = -1;
    uint8_t saw_ipd = 0U;
    uint32_t last_rx_tick = 0U;

    if ((buffer == NULL) || (max_size < 2U) || (out_link_id == NULL))
    {
        return HAL_ERROR;
    }

    memset(buffer, 0, max_size);
    *out_link_id = -1;

    while (1)
    {
        uint16_t write_pos = ESP_GetDmaWriteIndex();

        while (dma_read_pos != write_pos)
        {
            char received_byte = (char)dma_rx_buffer[dma_read_pos];
            dma_read_pos = (uint16_t)((dma_read_pos + 1U) % ESP_DMA_RX_BUF_SIZE);

            if (index < (max_size - 1U))
            {
                buffer[index++] = received_byte;
                buffer[index] = '\0';
            }
            else
            {
                /* Buffer full: still return what was captured for this connection */
                if (link_id >= 0)
                {
                    *out_link_id = link_id;
                    return HAL_OK;
                }
                index = 0U;
                buffer[0] = '\0';
            }

            if (saw_ipd == 0U)
            {
                char *ipd = strstr(buffer, "+IPD,");
                if (ipd != NULL)
                {
                    int parsed_id = -1;
                    int parsed_len = 0;
                    if (sscanf(ipd, "+IPD,%d,%d:", &parsed_id, &parsed_len) == 2)
                    {
                        if ((parsed_id >= 0) && (parsed_id <= 4) && (parsed_len > 0))
                        {
                            link_id = parsed_id;
                            saw_ipd = 1U;
                            last_rx_tick = HAL_GetTick();
                        }
                    }
                }
            }
            else
            {
                last_rx_tick = HAL_GetTick();
            }
        }

        /* Once +IPD payload data has arrived, wait briefly for remaining chunks */
        if ((saw_ipd != 0U) && ((HAL_GetTick() - last_rx_tick) > 60U))
        {
            *out_link_id = link_id;
            return HAL_OK;
        }

        HAL_Delay(5U);
    }
}

static HAL_StatusTypeDef ESP_SendHttpResponse(int link_id)
{
    int body_len = (int)strlen(HTTP_HTML_BODY);
    int resp_len = snprintf(
        http_resp_buffer,
        sizeof(http_resp_buffer),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s",
        body_len,
        HTTP_HTML_BODY
    );

    if ((resp_len <= 0) || ((size_t)resp_len >= sizeof(http_resp_buffer)))
    {
        return HAL_ERROR;
    }

    int cmd_len = snprintf(
        tx_cmd_buffer,
        sizeof(tx_cmd_buffer),
        "AT+CIPSEND=%d,%d\r\n",
        link_id,
        resp_len
    );

    if ((cmd_len <= 0) || ((size_t)cmd_len >= sizeof(tx_cmd_buffer)))
    {
        return HAL_ERROR;
    }

    if (HAL_UART_Transmit(&huart1, (uint8_t *)tx_cmd_buffer, (uint16_t)cmd_len, 1000U) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if (ESP_ReceiveUntil(rx_buffer, sizeof(rx_buffer), ">", 3000U) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if (HAL_UART_Transmit(&huart1, (uint8_t *)http_resp_buffer, (uint16_t)resp_len, 2000U) != HAL_OK)
    {
        return HAL_ERROR;
    }

    (void)ESP_ReceiveResponse(rx_buffer, sizeof(rx_buffer), 3000U);

    int close_len = snprintf(
        tx_cmd_buffer,
        sizeof(tx_cmd_buffer),
        "AT+CIPCLOSE=%d\r\n",
        link_id
    );

    if ((close_len > 0) && ((size_t)close_len < sizeof(tx_cmd_buffer)))
    {
        (void)HAL_UART_Transmit(&huart1, (uint8_t *)tx_cmd_buffer, (uint16_t)close_len, 1000U);
        (void)ESP_ReceiveResponse(rx_buffer, sizeof(rx_buffer), 1000U);
    }

    return HAL_OK;
}

/* ======================== Main ================================== */

int main(void)
{
    HAL_Init();

    SystemClock_Config();

    MX_GPIO_Init();
    MX_DMA_Init();
    MX_USART1_UART_Init();
    MX_USART2_UART_Init();

    if (HAL_UART_Receive_DMA(&huart1, dma_rx_buffer, ESP_DMA_RX_BUF_SIZE) != HAL_OK)
    {
        Error_Handler();
    }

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
                            else
                            {
                                Debug_Print("Enabling multiple connections (AT+CIPMUX=1)...\r\n");

                                if (ESP_SendCommand("AT+CIPMUX=1\r\n") != HAL_OK)
                                {
                                    Debug_Print("[ERROR] AT+CIPMUX=1 transmission failed.\r\n");
                                }
                                else
                                {
                                    HAL_StatusTypeDef mux_status = ESP_ReceiveResponse(
                                        rx_buffer,
                                        sizeof(rx_buffer),
                                        2000U
                                    );

                                    if (rx_buffer[0] != '\0')
                                    {
                                        Debug_Print(rx_buffer);
                                        Debug_Print("\r\n");
                                    }

                                    if (mux_status == HAL_OK)
                                    {
                                        int srv_written = snprintf(
                                            tx_cmd_buffer,
                                            sizeof(tx_cmd_buffer),
                                            "AT+CIPSERVER=1,%u\r\n",
                                            (unsigned int)HTTP_SERVER_PORT
                                        );

                                        Debug_Print("Starting HTTP server on port 80 (AT+CIPSERVER=1,80)...\r\n");

                                        if ((srv_written <= 0) || ((size_t)srv_written >= sizeof(tx_cmd_buffer)))
                                        {
                                            Debug_Print("[ERROR] AT+CIPSERVER command too long.\r\n");
                                        }
                                        else if (ESP_SendCommand(tx_cmd_buffer) != HAL_OK)
                                        {
                                            Debug_Print("[ERROR] AT+CIPSERVER transmission failed.\r\n");
                                        }
                                        else
                                        {
                                            HAL_StatusTypeDef srv_status = ESP_ReceiveResponse(
                                                rx_buffer,
                                                sizeof(rx_buffer),
                                                2000U
                                            );

                                            if (rx_buffer[0] != '\0')
                                            {
                                                Debug_Print(rx_buffer);
                                                Debug_Print("\r\n");
                                            }

                                            if (srv_status == HAL_OK)
                                            {
                                                Debug_Print("[SUCCESS] HTTP server listening on port 80.\r\n");

                                                while (1)
                                                {
                                                    int client_id = -1;
                                                    HAL_StatusTypeDef req_status = ESP_WaitForHttpRequest(
                                                        rx_buffer,
                                                        sizeof(rx_buffer),
                                                        &client_id
                                                    );

                                                    if ((req_status == HAL_OK) && (client_id >= 0))
                                                    {
                                                        Debug_Print("\r\n[REQUEST] Incoming HTTP data:\r\n");
                                                        Debug_Print(rx_buffer);
                                                        Debug_Print("\r\n");

                                                        HAL_GPIO_TogglePin(GPIOA, GPIO_PIN_5);

                                                        if (ESP_SendHttpResponse(client_id) == HAL_OK)
                                                        {
                                                            Debug_Print("[SENT] Generic HTTP 200 response.\r\n");
                                                        }
                                                        else
                                                        {
                                                            Debug_Print("[ERROR] Failed sending HTTP response.\r\n");
                                                        }
                                                    }
                                                }
                                            }
                                            else
                                            {
                                                Debug_Print("[ERROR] AT+CIPSERVER failed.\r\n");
                                            }
                                        }
                                    }
                                    else
                                    {
                                        Debug_Print("[ERROR] AT+CIPMUX=1 failed.\r\n");
                                    }
                                }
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

/* ======================== DMA Initialization =================== */

static void MX_DMA_Init(void)
{
    __HAL_RCC_DMA2_CLK_ENABLE();

    HAL_NVIC_SetPriority(DMA2_Stream2_IRQn, 5U, 0U);
    HAL_NVIC_EnableIRQ(DMA2_Stream2_IRQn);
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

        hdma_usart1_rx.Instance = DMA2_Stream2;
        hdma_usart1_rx.Init.Channel = DMA_CHANNEL_4;
        hdma_usart1_rx.Init.Direction = DMA_PERIPH_TO_MEMORY;
        hdma_usart1_rx.Init.PeriphInc = DMA_PINC_DISABLE;
        hdma_usart1_rx.Init.MemInc = DMA_MINC_ENABLE;
        hdma_usart1_rx.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
        hdma_usart1_rx.Init.MemDataAlignment = DMA_MDATAALIGN_BYTE;
        hdma_usart1_rx.Init.Mode = DMA_CIRCULAR;
        hdma_usart1_rx.Init.Priority = DMA_PRIORITY_HIGH;
        hdma_usart1_rx.Init.FIFOMode = DMA_FIFOMODE_DISABLE;

        if (HAL_DMA_Init(&hdma_usart1_rx) != HAL_OK)
        {
            Error_Handler();
        }

        __HAL_LINKDMA(uartHandle, hdmarx, hdma_usart1_rx);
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
