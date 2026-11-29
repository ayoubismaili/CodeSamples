/*
- Wiring:
- CC1101 Pin 1 -> STM32 GND
- CC1101 Pin 2 -> STM32 3V3
- CC1101 Pin 3 -> STM32 PWM/D3 (GDO0)
- CC1101 Pin 4 -> STM32 A2
- CC1101 Pin 5 -> STM32 SCK/D13 (PA5 - SCK)
- CC1101 Pin 6 -> STM32 PWM/MOSI/D11 (PA7 - MOSI)
- CC1101 Pin 7 -> STM32 MISO/D12 (PA6 - MISO)
- CC1101 Pin 8 -> STM32 PWM/D6 (GDO2)
 **/

#include "stm32f4xx_hal.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

/* =========================================================
   PERIPHERAL HANDLES
   ========================================================= */
SPI_HandleTypeDef hspi1;
UART_HandleTypeDef huart2;
TIM_HandleTypeDef htim2;

/* =========================================================
   PIN & CC1101 DEFINITIONS
   ========================================================= */
#define CC1101_CS_PORT          GPIOA
#define CC1101_CS_PIN           GPIO_PIN_4

#define CC1101_GDO0_PORT        GPIOB
#define CC1101_GDO0_PIN         GPIO_PIN_3

#define CC1101_SELECT()         HAL_GPIO_WritePin(CC1101_CS_PORT, CC1101_CS_PIN, GPIO_PIN_RESET)
#define CC1101_DESELECT()       HAL_GPIO_WritePin(CC1101_CS_PORT, CC1101_CS_PIN, GPIO_PIN_SET)

#define CC1101_SRES             0x30
#define CC1101_SRX              0x34
#define CC1101_SIDLE            0x36
#define CC1101_SFRX             0x3A

#define CC1101_PARTNUM          0x30
#define CC1101_VERSION          0x31
#define CC1101_RSSI             0x34

/* =========================================================
   CAPTURE & TARGET REMOTE SIGNATURE PARAMETERS
   ========================================================= */
#define CAPTURE_MAX             1024U
#define BURST_TIMEOUT_MS        100U
#define MIN_VALID_PULSE_US      50U
#define MAX_HEX_BYTES           256U

/* Target remote signature */
#define MIN_BURST_EDGES         24U
#define PREAMBLE_MIN_US         120U
#define PREAMBLE_MAX_US         320U
#define PREAMBLE_TOLERANCE_PCT  35U
#define MIN_MATCH_EDGES         16U
#define SYNC_GAP_MIN_US         2000U
#define SYNC_GAP_MAX_US         8000U

/* PWM pair thresholds (tuned from observed ~440/780 us vs ~835/375 us) */
#define PWM_SHORT_MIN_US        250U
#define PWM_SHORT_MAX_US        600U
#define PWM_LONG_MIN_US         620U
#define PWM_LONG_MAX_US         1150U

typedef struct
{
    uint8_t  matched;
    uint16_t preambleStart;
    uint16_t preambleEdges;
    uint32_t avgHalfBitUs;
    uint16_t syncGapIndex;
    uint32_t syncGapUs;
    char     reason[64];
} RemoteMatchResult;

/* =========================================================
   CAPTURE BUFFERS & STATE
   ========================================================= */
volatile uint32_t pulse_us[CAPTURE_MAX];
volatile uint8_t  pulse_level[CAPTURE_MAX];
volatile uint16_t captureCount = 0;
volatile uint8_t  captureOverflow = 0;

static volatile uint32_t lastCapture = 0;
static volatile uint32_t lastEdgeMs = 0;
static volatile uint8_t  haveLastCapture = 0;
static volatile uint8_t  lastLevel = 0;

static uint32_t burstNumber = 0;

/* =========================================================
   PROTOTYPES
   ========================================================= */
void Error_Handler(void);
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_SPI1_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_TIM2_Init(void);
static void CC1101_ConfigureOOKAsync(void);
static void FullBurstLogger_Run(void);
static void MatchRemoteSignature(uint16_t count, RemoteMatchResult *out);
static void DumpFullBurstDetails(uint16_t count, uint8_t overflow, uint8_t rssiRaw,
                                 const RemoteMatchResult *res);

/* =========================================================
   UART HELPER
   ========================================================= */
static void UART_Printf(const char *format, ...)
{
    char buffer[256];
    va_list args;
    va_start(args, format);
    int len = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if (len > 0)
    {
        if (len >= (int)sizeof(buffer))
            len = (int)sizeof(buffer) - 1;
        HAL_UART_Transmit(&huart2, (uint8_t *)buffer, (uint16_t)len, HAL_MAX_DELAY);
    }
}

/* =========================================================
   SYSTEM CLOCK (16 MHz HSI -> TIM2 tick = 1 us with PSC=15)
   ========================================================= */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    RCC_OscInitStruct.HSIState = RCC_HSI_ON;
    RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
        Error_Handler();

    RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
        Error_Handler();
}

/* =========================================================
   GPIO & PERIPHERAL INIT
   ========================================================= */
static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    CC1101_DESELECT();
    GPIO_InitStruct.Pin = CC1101_CS_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(CC1101_CS_PORT, &GPIO_InitStruct);
}

static void MX_SPI1_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_SPI1_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    GPIO_InitStruct.Pin = GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7;
    GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    GPIO_InitStruct.Alternate = GPIO_AF5_SPI1;
    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

    hspi1.Instance = SPI1;
    hspi1.Init.Mode = SPI_MODE_MASTER;
    hspi1.Init.Direction = SPI_DIRECTION_2LINES;
    hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
    hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
    hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
    hspi1.Init.NSS = SPI_NSS_SOFT;
    hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_16;
    hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
    hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
    hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    if (HAL_SPI_Init(&hspi1) != HAL_OK)
        Error_Handler();
}

static void MX_USART2_UART_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_USART2_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    GPIO_InitStruct.Pin = GPIO_PIN_2 | GPIO_PIN_3;
    GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    GPIO_InitStruct.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

    huart2.Instance = USART2;
    huart2.Init.BaudRate = 115200;
    huart2.Init.WordLength = UART_WORDLENGTH_8B;
    huart2.Init.StopBits = UART_STOPBITS_1;
    huart2.Init.Parity = UART_PARITY_NONE;
    huart2.Init.Mode = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart2) != HAL_OK)
        Error_Handler();
}

static void MX_TIM2_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};
    TIM_IC_InitTypeDef sConfigIC = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_TIM2_CLK_ENABLE();

    GPIO_InitStruct.Pin = CC1101_GDO0_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull = GPIO_PULLDOWN;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
    GPIO_InitStruct.Alternate = GPIO_AF1_TIM2;
    HAL_GPIO_Init(CC1101_GDO0_PORT, &GPIO_InitStruct);

    htim2.Instance = TIM2;
    htim2.Init.Prescaler = 15;
    htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
    htim2.Init.Period = 0xFFFFFFFFU;
    htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    if (HAL_TIM_IC_Init(&htim2) != HAL_OK)
        Error_Handler();

    sConfigIC.ICPolarity = TIM_INPUTCHANNELPOLARITY_BOTHEDGE;
    sConfigIC.ICSelection = TIM_ICSELECTION_DIRECTTI;
    sConfigIC.ICPrescaler = TIM_ICPSC_DIV1;
    sConfigIC.ICFilter = 2;
    if (HAL_TIM_IC_ConfigChannel(&htim2, &sConfigIC, TIM_CHANNEL_2) != HAL_OK)
        Error_Handler();

    HAL_NVIC_SetPriority(TIM2_IRQn, 1, 0);
    HAL_NVIC_EnableIRQ(TIM2_IRQn);
}

void TIM2_IRQHandler(void)
{
    HAL_TIM_IRQHandler(&htim2);
}

/* =========================================================
   CC1101 SPI HELPERS
   ========================================================= */
static uint8_t CC1101_WaitReady(void)
{
    uint32_t start = HAL_GetTick();
    while (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_6) == GPIO_PIN_SET)
    {
        if ((HAL_GetTick() - start) > 100U)
            return 0;
    }
    return 1;
}

static void CC1101_WriteReg(uint8_t address, uint8_t value)
{
    uint8_t data[2] = {address, value};
    CC1101_SELECT();
    if (CC1101_WaitReady())
        HAL_SPI_Transmit(&hspi1, data, 2, 100);
    CC1101_DESELECT();
}

static uint8_t CC1101_ReadStatus(uint8_t address)
{
    uint8_t tx[2] = {(uint8_t)(address | 0xC0U), 0x00U};
    uint8_t rx[2] = {0xFFU, 0xFFU};

    CC1101_SELECT();
    if (!CC1101_WaitReady())
    {
        CC1101_DESELECT();
        return 0xFFU;
    }
    HAL_SPI_TransmitReceive(&hspi1, tx, rx, 2, 100);
    CC1101_DESELECT();
    return rx[1];
}

static void CC1101_Strobe(uint8_t command)
{
    CC1101_SELECT();
    if (CC1101_WaitReady())
        HAL_SPI_Transmit(&hspi1, &command, 1, 100);
    CC1101_DESELECT();
}

static void CC1101_Reset(void)
{
    CC1101_DESELECT();
    HAL_Delay(2);
    CC1101_SELECT();
    HAL_Delay(1);
    CC1101_DESELECT();
    HAL_Delay(2);
    CC1101_Strobe(CC1101_SRES);
    HAL_Delay(10);
}

static void CC1101_ConfigureOOKAsync(void)
{
    CC1101_Reset();

    /* IOCFG2 = 0x00, IOCFG1 = 0x01, IOCFG0 = 0x02 (0x0D = Async serial data out) */
    CC1101_WriteReg(0x00, 0x0D);
    CC1101_WriteReg(0x01, 0x2E);
    CC1101_WriteReg(0x02, 0x0D);

    CC1101_WriteReg(0x07, 0x00);
    CC1101_WriteReg(0x08, 0x30);

    /* 433.92 MHz (26 MHz crystal) */
    CC1101_WriteReg(0x0B, 0x06);
    CC1101_WriteReg(0x0C, 0x00);
    CC1101_WriteReg(0x0D, 0x10);
    CC1101_WriteReg(0x0E, 0xB0);
    CC1101_WriteReg(0x0F, 0x71);

    CC1101_WriteReg(0x10, 0x87);
    CC1101_WriteReg(0x11, 0x7E);

    /* ASK/OOK, sync disabled */
    CC1101_WriteReg(0x12, 0x30);
    CC1101_WriteReg(0x13, 0x22);
    CC1101_WriteReg(0x14, 0x00);
    CC1101_WriteReg(0x15, 0x14);

    CC1101_WriteReg(0x16, 0x07);
    CC1101_WriteReg(0x17, 0x00);
    CC1101_WriteReg(0x18, 0x18);
    CC1101_WriteReg(0x19, 0x16);
    CC1101_WriteReg(0x1A, 0x6C);
    CC1101_WriteReg(0x1B, 0x43);
    CC1101_WriteReg(0x1C, 0x40);
    CC1101_WriteReg(0x1D, 0x91);
    CC1101_WriteReg(0x21, 0x56);
    CC1101_WriteReg(0x22, 0x10);

    CC1101_Strobe(CC1101_SIDLE);
    HAL_Delay(2);
}

/* =========================================================
   INPUT CAPTURE CALLBACK
   ========================================================= */
void HAL_TIM_IC_CaptureCallback(TIM_HandleTypeDef *htim)
{
    if (htim->Instance != TIM2 || htim->Channel != HAL_TIM_ACTIVE_CHANNEL_2)
        return;

    uint32_t currentCapture = HAL_TIM_ReadCapturedValue(&htim2, TIM_CHANNEL_2);
    uint8_t currentLevel = (HAL_GPIO_ReadPin(CC1101_GDO0_PORT, CC1101_GDO0_PIN) == GPIO_PIN_SET) ? 1U : 0U;

    if (!haveLastCapture)
    {
        haveLastCapture = 1;
        lastCapture = currentCapture;
        lastLevel = currentLevel;
        lastEdgeMs = HAL_GetTick();
        return;
    }

    uint32_t dt = currentCapture - lastCapture;

    if (dt >= MIN_VALID_PULSE_US)
    {
        if (captureCount < CAPTURE_MAX)
        {
            pulse_us[captureCount] = dt;
            pulse_level[captureCount] = lastLevel;
            captureCount++;
        }
        else
        {
            captureOverflow = 1;
        }

        lastCapture = currentCapture;
        lastLevel = currentLevel;
        lastEdgeMs = HAL_GetTick();
    }
}

/* =========================================================
   REMOTE SIGNATURE MATCHER & FULL DUMP
   ========================================================= */
static uint8_t WithinTolerance(uint32_t a, uint32_t b, uint32_t tolPct)
{
    uint32_t diff = (a > b) ? (a - b) : (b - a);
    return ((diff * 100U) <= (b * tolPct)) ? 1U : 0U;
}

static void MatchRemoteSignature(uint16_t count, RemoteMatchResult *out)
{
    memset(out, 0, sizeof(*out));

    if (count < MIN_BURST_EDGES)
    {
        snprintf(out->reason, sizeof(out->reason), "too few edges (%u < %u)", count, MIN_BURST_EDGES);
        return;
    }

    uint16_t searchLimit = (count < 24U) ? count : 24U;
    uint16_t bestStart = 0;
    uint16_t bestLen = 0;
    uint32_t bestSumUs = 0;

    for (uint16_t start = 0; start < searchLimit; start++)
    {
        uint32_t p0 = pulse_us[start];
        if (p0 < PREAMBLE_MIN_US || p0 > PREAMBLE_MAX_US)
            continue;

        uint16_t len = 1U;
        uint32_t sumUs = p0;

        for (uint16_t idx = start + 1U; idx < count; idx++)
        {
            uint32_t d = pulse_us[idx];
            if (d < PREAMBLE_MIN_US || d > PREAMBLE_MAX_US)
                break;
            if (pulse_level[idx] == pulse_level[idx - 1U])
                break;
            if (!WithinTolerance(d, p0, PREAMBLE_TOLERANCE_PCT))
                break;

            len++;
            sumUs += d;
        }

        if (len > bestLen)
        {
            bestLen = len;
            bestStart = start;
            bestSumUs = sumUs;
        }
    }

    if (bestLen < MIN_MATCH_EDGES)
    {
        snprintf(out->reason, sizeof(out->reason),
                 "preamble edges %u < %u", bestLen, MIN_MATCH_EDGES);
        return;
    }

    uint16_t afterPreamble = bestStart + bestLen;
    uint16_t gapSearchEnd = (afterPreamble + 4U < count) ? (afterPreamble + 4U) : count;
    uint8_t foundGap = 0;
    uint16_t gapIdx = 0;
    uint32_t gapUs = 0;

    for (uint16_t i = afterPreamble; i < gapSearchEnd; i++)
    {
        if (pulse_us[i] >= SYNC_GAP_MIN_US && pulse_us[i] <= SYNC_GAP_MAX_US)
        {
            foundGap = 1;
            gapIdx = i;
            gapUs = pulse_us[i];
            break;
        }
    }

    if (!foundGap)
    {
        snprintf(out->reason, sizeof(out->reason), "missing sync gap after preamble");
        return;
    }

    out->matched = 1U;
    out->preambleStart = bestStart;
    out->preambleEdges = bestLen;
    out->avgHalfBitUs = bestSumUs / bestLen;
    out->syncGapIndex = gapIdx;
    out->syncGapUs = gapUs;
    snprintf(out->reason, sizeof(out->reason), "OK");
}

static char DecodePWMPair(uint32_t hUs, uint32_t lUs)
{
    uint8_t hShort = (hUs >= PWM_SHORT_MIN_US && hUs <= PWM_SHORT_MAX_US) ? 1U : 0U;
    uint8_t hLong  = (hUs >= PWM_LONG_MIN_US  && hUs <= PWM_LONG_MAX_US)  ? 1U : 0U;
    uint8_t lShort = (lUs >= PWM_SHORT_MIN_US && lUs <= PWM_SHORT_MAX_US) ? 1U : 0U;
    uint8_t lLong  = (lUs >= PWM_LONG_MIN_US  && lUs <= PWM_LONG_MAX_US)  ? 1U : 0U;

    if (hShort && lLong) return '0';
    if (hLong && lShort) return '1';
    return '?';
}

static void DumpFullBurstDetails(uint16_t count, uint8_t overflow, uint8_t rssiRaw,
                                 const RemoteMatchResult *res)
{
    UART_Printf("\r\n================ FULL BURST #%lu ================\r\n",
                (unsigned long)burstNumber);
    UART_Printf("EDGES: %u | RSSI: 0x%02X%s\r\n",
                count, rssiRaw, overflow ? " | [OVERFLOW]" : "");
    UART_Printf("PREAMBLE: %u edges @ idx %u, avg ~%lu us | GAP: %c%lu @ idx %u\r\n",
                res->preambleEdges,
                res->preambleStart,
                (unsigned long)res->avgHalfBitUs,
                pulse_level[res->syncGapIndex] ? 'H' : 'L',
                (unsigned long)res->syncGapUs,
                res->syncGapIndex);

    UART_Printf("--- ALL RAW EDGES ---\r\n");
    for (uint16_t i = 0; i < count; i++)
    {
        UART_Printf("%c%lu ",
                    pulse_level[i] ? 'H' : 'L',
                    (unsigned long)pulse_us[i]);
        if ((i + 1U) % 8U == 0)
            UART_Printf("\r\n");
    }
    if (count % 8U != 0)
        UART_Printf("\r\n");

    /* Attempt PWM bit decoding and HEX byte assembly starting immediately after sync gap */
    uint16_t idx = res->syncGapIndex + 1U;
    if (idx + 1U < count)
    {
        uint8_t  hexBytes[MAX_HEX_BYTES];
        uint16_t hexByteCount = 0;
        uint8_t  curByte = 0;
        uint8_t  curByteBits = 0;
        uint16_t bitCount = 0;

        UART_Printf("--- POST-GAP PWM BITS (0=shortH/longL, 1=longH/shortL) ---\r\n");
        while (idx + 1U < count)
        {
            uint32_t d1 = pulse_us[idx];
            uint8_t  l1 = pulse_level[idx];
            uint32_t d2 = pulse_us[idx + 1U];
            uint8_t  l2 = pulse_level[idx + 1U];

            if (l1 == 1U && l2 == 0U)
            {
                char b = DecodePWMPair(d1, d2);
                UART_Printf("%c", b);

                if (b == '0' || b == '1')
                {
                    bitCount++;
                    curByte = (uint8_t)((curByte << 1U) | ((b == '1') ? 1U : 0U));
                    curByteBits++;

                    if (curByteBits == 8U)
                    {
                        if (hexByteCount < MAX_HEX_BYTES)
                            hexBytes[hexByteCount++] = curByte;
                        curByte = 0;
                        curByteBits = 0;
                    }

                    if (bitCount % 8U == 0)
                        UART_Printf(" ");
                }
                else
                {
                    /* Invalid PWM pair: reset partial byte to avoid bit shift */
                    curByte = 0;
                    curByteBits = 0;
                }

                idx += 2U;
            }
            else
            {
                /* Non-H/L pair (e.g., repeated burst gap/preamble); advance 1 edge */
                UART_Printf("|");
                curByte = 0;
                curByteBits = 0;
                idx += 1U;
            }
        }
        UART_Printf(" (bits: %u)\r\n", bitCount);

        UART_Printf("--- POST-GAP HEX (MSB-first) ---\r\n");
        if (hexByteCount == 0)
        {
            UART_Printf("<no complete bytes>");
        }
        else
        {
            for (uint16_t i = 0; i < hexByteCount; i++)
            {
                UART_Printf("%02X ", hexBytes[i]);
                if ((i + 1U) % 16U == 0)
                    UART_Printf("\r\n");
            }
        }
        if (curByteBits > 0)
        {
            UART_Printf("[rem %u bits: 0x%02X]", curByteBits, curByte);
        }
        UART_Printf("\r\n");
    }

    UART_Printf("==================================================\r\n\r\n");
}

/* =========================================================
   MAIN CAPTURE LOOP
   ========================================================= */
static void FullBurstLogger_Run(void)
{
    UART_Printf("\r\nFULL BURST LOGGER READY (CAPTURE_MAX=%u)\r\n", CAPTURE_MAX);
    UART_Printf("Press remote button to log full burst...\r\n\r\n");

    __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_CC2 | TIM_FLAG_UPDATE);
    if (HAL_TIM_IC_Start_IT(&htim2, TIM_CHANNEL_2) != HAL_OK)
        Error_Handler();

    CC1101_Strobe(CC1101_SRX);

    while (1)
    {
        if (captureCount > 0 && ((HAL_GetTick() - lastEdgeMs) > BURST_TIMEOUT_MS))
        {
            HAL_TIM_IC_Stop_IT(&htim2, TIM_CHANNEL_2);

            uint16_t count = captureCount;
            uint8_t overflow = captureOverflow;
            uint8_t rssiRaw = CC1101_ReadStatus(CC1101_RSSI);
            burstNumber++;

            RemoteMatchResult res;
            MatchRemoteSignature(count, &res);

            if (res.matched)
            {
                DumpFullBurstDetails(count, overflow, rssiRaw, &res);
            }
            else
            {
                UART_Printf("[IGNORED] Burst #%lu (%s)\r\n",
                            (unsigned long)burstNumber, res.reason);
            }

            captureCount = 0;
            captureOverflow = 0;
            haveLastCapture = 0;
            lastCapture = 0;
            lastLevel = 0;

            CC1101_Strobe(CC1101_SIDLE);
            CC1101_Strobe(CC1101_SFRX);
            __HAL_TIM_SET_COUNTER(&htim2, 0);
            __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_CC2 | TIM_FLAG_UPDATE);

            if (HAL_TIM_IC_Start_IT(&htim2, TIM_CHANNEL_2) != HAL_OK)
                Error_Handler();

            CC1101_Strobe(CC1101_SRX);
        }

        HAL_Delay(1);
    }
}

/* =========================================================
   ENTRY POINT
   ========================================================= */
int main(void)
{
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_SPI1_Init();
    MX_USART2_UART_Init();
    MX_TIM2_Init();

    HAL_Delay(200);
    CC1101_ConfigureOOKAsync();

    uint8_t partnum = CC1101_ReadStatus(CC1101_PARTNUM);
    uint8_t version = CC1101_ReadStatus(CC1101_VERSION);
    UART_Printf("CC1101 PARTNUM=0x%02X VERSION=0x%02X\r\n", partnum, version);

    FullBurstLogger_Run();

    while (1)
    {
    }
}

void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}
