#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

#include "board.h"
#include "clock_config.h"
#include "pin_mux.h"
#include "fsl_debug_console.h"
#include "fsl_common.h"
#include "fsl_port.h"
#include "fsl_gpio.h"
#include "fsl_adc16.h"
#include "fsl_i2c.h"
#include "fsl_ftm.h"
#include "fsl_lpuart.h"
#include "MK66F18.h"

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

/* ------------------------------------------------------------------ */
/* Building model                                                      */
/* ------------------------------------------------------------------ */
#define BUILD_X 3
#define BUILD_Y 3
#define BUILD_Z 3
#define ROOM_COUNT (BUILD_X * BUILD_Y * BUILD_Z)

/* ------------------------------------------------------------------ */
/* Task timing                                                         */
/* ------------------------------------------------------------------ */
#define SENSOR_TASK_PERIOD_MS          200
#define BUTTON_TASK_PERIOD_MS          25
#define SERVICE_TASK_PERIOD_MS         200
#define UI_TASK_PERIOD_MS              500   /* slower snapshot rate so UART TX can drain */

#define SW3_LONG_PRESS_MS              1200

/* ------------------------------------------------------------------ */
/* Analog channels                                                     */
/* FRDM-K66F Arduino headers:                                          */
/*   A0 = PTB2  = ADC0_SE12                                            */
/*   A1 = PTB3  = ADC0_SE13                                            */
/*   A2 = PTB10 = ADC0_SE10                                            */
/*   A3 = PTB11 = ADC0_SE11                                            */
/* ------------------------------------------------------------------ */
#define LM35_ADC_CHANNEL               12U   /* A0 / PTB2  */
#define FLAME_ADC_CHANNEL              13U   /* A1 / PTB3  */
#define MQ2_ADC_CHANNEL                10U   /* A2 / PTB10 */

/* ------------------------------------------------------------------ */
/* Sensor thresholds                                                   */
/* Temp trigger is absolute (LM35 hard limit)                          */
/* Flame/smoke triggers are ADAPTIVE: whichever is larger of a fixed   */
/* floor or a percentage of the current rolling baseline.              */
/* ------------------------------------------------------------------ */
#define TEMP_THRESHOLD_C_X100          3500     /* 35.00 C */
#define TEMP_RAW_PLAUSIBLE_MAX         20000U   /* raw > this => sensor unplugged / floating */

/*
 * A disconnected / floating ADC pin picks up EM noise and can read anything.
 * We treat readings very close to the rails (near 0 or near full-scale) as
 * suspect "floating pin" values and suppress flag triggering for that channel.
 * A properly wired flame or MQ2 module output sits somewhere in the middle
 * of the range, not pinned at 0 or 65535.
 */
#define SENSOR_RAW_FLOAT_HIGH          62000U   /* > this => probably floating high */
#define SENSOR_RAW_FLOAT_LOW           500U     /* < this => probably floating low  */

/*
 * Flame/smoke trigger thresholds. A sample triggers when its delta from the
 * rolling baseline exceeds max(fixed_floor, baseline * pct/100) for
 * TRIGGER_CONSECUTIVE_SAMPLES in a row.
 *
 * History of this tuning:
 *   35% -> flame never latched (real match deltas ~5000, threshold ~12500)
 *   15% -> flame just barely missed (delta ~5000 vs threshold ~5500)
 *   10% -> false-triggered on ambient noise (single-sample spikes of 9000+)
 *
 * Real fix: back to ~20% AND require multiple consecutive spikes to latch,
 * which rejects the single-sample noise transients while still catching a
 * sustained flame (which stays elevated for seconds).
 */
#define FLAME_THRESHOLD_FIXED_FLOOR    3000U
#define SMOKE_THRESHOLD_FIXED_FLOOR    4000U
#define FLAME_THRESHOLD_BASELINE_PCT   15U      /* trigger = max(floor, baseline*pct/100) */
#define SMOKE_THRESHOLD_BASELINE_PCT   25U

/*
 * Debounce: require this many consecutive over-threshold samples before we
 * latch the flag. At SENSOR_TASK_PERIOD_MS = 200 ms, 3 samples = 600 ms of
 * sustained spike. A real flame easily produces >600 ms of elevated reading;
 * electrical noise / single-sample transients do not.
 */
#define TRIGGER_CONSECUTIVE_SAMPLES    3U   /* 600 ms of sustained spike to latch */

/* ------------------------------------------------------------------ */
/* Moving-average / rolling baseline settings                          */
/* ------------------------------------------------------------------ */
#define BASELINE_WINDOW                16U     /* samples averaged for baseline */
#define BASELINE_WARMUP_SAMPLES        BASELINE_WINDOW
#define BASELINE_FREEZE_FACTOR_PCT     20U     /* sample within +/-20% of baseline is "quiet" */
#define BASELINE_FREEZE_ABS_MIN        500U    /* absolute floor for the freeze window */

/* MQ2 needs longer to settle than TMP/flame because of its internal heater. */
#define SMOKE_WARMUP_EXTRA_SAMPLES     16U     /* +3.2 s beyond generic warmup */

/* ------------------------------------------------------------------ */
/* GPIO pins                                                           */
/* ------------------------------------------------------------------ */
#define LED_RED_GPIO                   GPIOC
#define LED_RED_PIN                    9U
#define LED_GREEN_GPIO                 GPIOE
#define LED_GREEN_PIN                  6U
#define LED_BLUE_GPIO                  GPIOA
#define LED_BLUE_PIN                   11U

#define BUZZER_GPIO                    GPIOC
#define BUZZER_PIN                     8U

#define VIB_PWM_FTM                    FTM0
#define VIB_PWM_CHANNEL                kFTM_Chnl_1

#define SW2_GPIO                       GPIOD
#define SW2_PORT                       PORTD
#define SW2_PIN                        11U
#define SW3_GPIO                       GPIOA
#define SW3_PORT                       PORTA
#define SW3_PIN                        10U

/* ------------------------------------------------------------------ */
/* Peripherals                                                         */
/* ------------------------------------------------------------------ */
#define LCD_I2C_BASE                   I2C1
#define LCD_I2C_CLK_FREQ               CLOCK_GetFreq(kCLOCK_BusClk)
#define LCD_ADDR                       0x27U

#define HOST_UART                      LPUART0
#define HOST_UART_CLK_FREQ             CLOCK_GetFreq(kCLOCK_PllFllSelClk)
#define HOST_UART_BAUD                 115200U

#define ADC_TIMEOUT_LOOPS              1000000U
#define ADC_INVALID_READING            0xFFFFU

#define LCD_BACKLIGHT                  0x08U
#define LCD_ENABLE                     0x04U
#define LCD_RS                         0x01U

#define LCD_BACKLIGHT_BOOT_ON          true
#define LCD_BACKLIGHT_RUN_ON           true
#define LCD_CONTRAST_TEST_BOOT_MS      4000

typedef enum
{
    ROOM_NORMAL = 0,
    ROOM_WARNING,
    ROOM_ALERT,
    ROOM_PREDICTED
} room_state_t;

typedef enum
{
    FLAG_TEMP = 0,
    FLAG_FLAME,
    FLAG_SMOKE,
    FLAG_FIRE,
    FLAG_ADJ_FIRE,
    FLAG_WARNING,
    FLAG_COUNT
} flag_select_t;

/* Rolling-baseline circular buffer for one analog channel */
typedef struct
{
    uint16_t buf[BASELINE_WINDOW];
    uint32_t sum;
    uint8_t  head;
    uint8_t  count;    /* saturates at BASELINE_WINDOW */
    uint16_t baseline; /* mean of buf[0..count-1] */
} rolling_avg_t;

typedef struct
{
    uint8_t id;
    uint8_t x;
    uint8_t y;
    uint8_t z;

    bool firePresent;
    bool adjacentRoomFirePresent;
    bool tempFlag;
    bool flameFlag;
    bool smokeFlag;
    bool warningFlag;

    uint16_t tempRaw;
    int32_t  tempCx100;

    uint16_t flameRaw;
    uint16_t smokeRaw;

    /* deltas vs. the moving-average baseline */
    uint16_t tempDeltaRaw;
    uint16_t flameDeltaRaw;
    uint16_t smokeDeltaRaw;

    uint8_t sensorCount;
    room_state_t state;
} room_unit_t;

typedef struct
{
    room_unit_t rooms[ROOM_COUNT];
    uint8_t selectedRoom;
    uint8_t selectedFlag;
} building_model_t;

typedef struct
{
    bool uartDirectOk;
    bool adcOk;
    bool lcdOk;
    bool gpioOk;
    bool pwmOk;
    bool mutexOk;
    uint16_t adcTempRaw;
    uint16_t adcFlameRaw;
    uint16_t adcSmokeRaw;
} startup_test_t;

static building_model_t g_building;
static SemaphoreHandle_t g_modelMutex;

/* Digital-twin: Python-driven hall alarm flag. Defined here so ServiceTask
 * and UiTask (which read it) can see it. Details in TwinTask block below. */
static volatile bool g_hall_alarm_active = false;
static adc16_config_t g_adcConfig;
static adc16_channel_config_t g_adcChannelConfig;
static i2c_master_config_t g_i2cConfig;
static bool g_pwmInitialized = false;
static bool g_lcdInitialized = false;
static bool g_lcdBacklightOn = LCD_BACKLIGHT_BOOT_ON;

/* One rolling baseline per analog channel on the selected room */
static rolling_avg_t g_tempAvg;
static rolling_avg_t g_flameAvg;
static rolling_avg_t g_smokeAvg;

/* ------------------------------------------------------------------ */
/* Utility                                                             */
/* ------------------------------------------------------------------ */

/* AI-assisted documentation:
 * The following function description and comments were drafted with the help
 * of an AI assistant; code logic and behavior remain authored and reviewed
 * by the developer.
 */
static void ErrorTrap(const char *msg)
{
    PRINTF("FATAL: %s\r\n", msg);
    __disable_irq();
    while (1)
    {
    }
}

/*
 * AI-assisted documentation:
 * This comment block explaining HostPrintf behavior, buffer sizing, and
 * thread-safety considerations was written with the assistance of an AI.
 * The function implementation remains authored and maintained by the developer.
 *
 * Print via the SDK debug console (this is what routes to the OpenSDA CDC /
 * COMx port that PuTTY sees). Buffer bumped to 512 because the full snapshot
 * line is ~330 chars; the old 256-byte buffer was silently truncating and
 * dropping the terminating \r\n\r\n, which made lines run together.
 *
 * Thread safety: we don't call HostPrintf from an ISR and we call it OUTSIDE
 * the model mutex, so tasks can never deadlock through it. The DbgConsole
 * itself serializes internally on the LPSCI/LPUART transmit ring buffer.
 */
static void HostPrintf(const char *fmt, ...)
{
    char buffer[1024];
    int written;
    va_list args;
    va_start(args, fmt);
    written = vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (written < 0)
    {
        return;
    }
    if ((size_t)written >= sizeof(buffer))
    {
        buffer[sizeof(buffer) - 1U] = '\0';
    }
    DbgConsole_Printf("%s", buffer);
}

/* AI-assisted documentation: This function’s description and naming of
 * return behavior were reviewed with AI; implementation is developer-authored.
 */
static status_t HostUartWriteDirect(const char *msg)
{
    return LPUART_WriteBlocking(HOST_UART, (const uint8_t *)msg, strlen(msg));
}

static void BusyDelayUs(uint32_t us)
{
    SDK_DelayAtLeastUs(us, CLOCK_GetFreq(kCLOCK_CoreSysClk));
}

static void BusyDelayMs(uint32_t ms)
{
    SDK_DelayAtLeastUs(ms * 1000U, CLOCK_GetFreq(kCLOCK_CoreSysClk));
}

static const char *SelectedFlagName(uint8_t f)
{
    switch (f)
    {
        case FLAG_TEMP:     return "tempFlag";
        case FLAG_FLAME:    return "flameFlag";
        case FLAG_SMOKE:    return "smokeFlag";
        case FLAG_FIRE:     return "fire";
        case FLAG_ADJ_FIRE: return "adjFire";
        case FLAG_WARNING:  return "warning";
        default:            return "unknown";
    }
}

static uint8_t SelectedFlagValue(const room_unit_t *r, uint8_t f)
{
    switch (f)
    {
        case FLAG_TEMP:     return r->tempFlag ? 1U : 0U;
        case FLAG_FLAME:    return r->flameFlag ? 1U : 0U;
        case FLAG_SMOKE:    return r->smokeFlag ? 1U : 0U;
        case FLAG_FIRE:     return r->firePresent ? 1U : 0U;
        case FLAG_ADJ_FIRE: return r->adjacentRoomFirePresent ? 1U : 0U;
        case FLAG_WARNING:  return r->warningFlag ? 1U : 0U;
        default:            return 0U;
    }
}

static uint32_t g_lastSrs0 = 0U;
static uint32_t g_lastSrs1 = 0U;

/*
 * Decode SRS0/SRS1 into a short human-readable cause. On K66F:
 *   SRS0 bit 7 POR, bit 6 PIN (external reset), bit 5 WDOG, bit 4 LOL,
 *        bit 3 LOC, bit 2 LVD, bit 1 (reserved), bit 0 Wakeup
 *   SRS1 bit 5 SACKERR, bit 4 EZPT, bit 3 MDM_AP, bit 2 SW, bit 1 CORE LOCKUP
 * A brownout / VDD sag typically shows as LVD (SRS0 bit 2) or POR (bit 7).
 */
static void PrintResetCause(void)
{
    uint32_t srs0 = RCM->SRS0;
    uint32_t srs1 = RCM->SRS1;
    char causes[128];
    size_t len = 0U;

    g_lastSrs0 = srs0;
    g_lastSrs1 = srs1;

    causes[0] = '\0';

    #define APPEND_CAUSE(str) do { \
        size_t _n = strlen(str); \
        if ((len + _n + 2U) < sizeof(causes)) { \
            if (len > 0U) { causes[len++] = ','; causes[len++] = ' '; } \
            memcpy(&causes[len], (str), _n); len += _n; causes[len] = '\0'; \
        } \
    } while (0)

    if (srs0 & 0x80U) APPEND_CAUSE("POR");
    if (srs0 & 0x40U) APPEND_CAUSE("PIN");
    if (srs0 & 0x20U) APPEND_CAUSE("WDOG");
    if (srs0 & 0x10U) APPEND_CAUSE("LOL");
    if (srs0 & 0x08U) APPEND_CAUSE("LOC");
    if (srs0 & 0x04U) APPEND_CAUSE("LVD (brownout)");
    if (srs0 & 0x01U) APPEND_CAUSE("WAKEUP");

    if (srs1 & 0x20U) APPEND_CAUSE("SACKERR");
    if (srs1 & 0x10U) APPEND_CAUSE("EZPT");
    if (srs1 & 0x08U) APPEND_CAUSE("MDM_AP");
    if (srs1 & 0x04U) APPEND_CAUSE("SW");
    if (srs1 & 0x02U) APPEND_CAUSE("LOCKUP");

    if (len == 0U)
    {
        (void)strcpy(causes, "unknown");
    }

    #undef APPEND_CAUSE

    HostPrintf("RESET  ||  SRS0 = 0x%02lX  ||  SRS1 = 0x%02lX  ||  cause = %s\r\n\r\n",
               (unsigned long)srs0,
               (unsigned long)srs1,
               causes);
}

/*
 * NOTE: A previous revision of this file tried to enable the K66F Low-Voltage
 * Warning (LVW) via PMC->LVDSC2. That path could hardfault on some SDK header
 * variants (missing masks / write-only bits) and put the target in a boot
 * loop reporting "cause = SW" repeatedly. The LVW feature is a nice-to-have,
 * not worth the boot-loop risk, so it has been removed. Reset-cause decoding
 * below is still very useful and stays.
 */

/* ------------------------------------------------------------------ */
/* Building setup                                                      */
/* ------------------------------------------------------------------ */
static void PopulateBuilding(void)
{
    uint8_t idx = 0;
    memset(&g_building, 0, sizeof(g_building));

    for (uint8_t z = 0; z < BUILD_Z; z++)
    {
        for (uint8_t y = 0; y < BUILD_Y; y++)
        {
            for (uint8_t x = 0; x < BUILD_X; x++)
            {
                room_unit_t *r = &g_building.rooms[idx];
                memset(r, 0, sizeof(*r));
                r->id = idx;
                r->x = x;
                r->y = y;
                r->z = z;
                r->state = ROOM_NORMAL;
                idx++;
            }
        }
    }

    g_building.selectedRoom = 13U;
    g_building.selectedFlag = FLAG_TEMP;
}

static void ClearAllFlags(room_unit_t *r)
{
    r->tempFlag = false;
    r->flameFlag = false;
    r->smokeFlag = false;
    r->firePresent = false;
    r->adjacentRoomFirePresent = false;
    r->warningFlag = false;
}

static void ClearRuntimeState(building_model_t *b)
{
    for (uint8_t i = 0; i < ROOM_COUNT; i++)
    {
        room_unit_t *r = &b->rooms[i];
        ClearAllFlags(r);
        r->tempRaw = 0U;
        r->tempCx100 = 0;
        r->flameRaw = 0U;
        r->smokeRaw = 0U;
        r->tempDeltaRaw = 0U;
        r->flameDeltaRaw = 0U;
        r->smokeDeltaRaw = 0U;
        r->sensorCount = 0U;
        r->state = ROOM_NORMAL;
    }
}

static void ToggleSelectedFlag(room_unit_t *r, uint8_t selectedFlag)
{
    switch (selectedFlag)
    {
        case FLAG_TEMP:     r->tempFlag = !r->tempFlag; break;
        case FLAG_FLAME:    r->flameFlag = !r->flameFlag; break;
        case FLAG_SMOKE:    r->smokeFlag = !r->smokeFlag; break;
        case FLAG_FIRE:     r->firePresent = !r->firePresent; break;
        case FLAG_ADJ_FIRE: r->adjacentRoomFirePresent = !r->adjacentRoomFirePresent; break;
        case FLAG_WARNING:  r->warningFlag = !r->warningFlag; break;
        default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Board init                                                          */
/* ------------------------------------------------------------------ */
static void InitBoardManual(void)
{
    BOARD_InitBootPins();
    BOARD_InitBootClocks();
    BOARD_InitDebugConsole();
}

static void InitGpioManual(void)
{
    CLOCK_EnableClock(kCLOCK_PortA);
    CLOCK_EnableClock(kCLOCK_PortC);
    CLOCK_EnableClock(kCLOCK_PortD);
    CLOCK_EnableClock(kCLOCK_PortE);

    gpio_pin_config_t ledCfg = {kGPIO_DigitalOutput, 1};
    gpio_pin_config_t buzCfg = {kGPIO_DigitalOutput, 0};
    gpio_pin_config_t inCfg  = {kGPIO_DigitalInput, 0};

    PORT_SetPinMux(PORTC, LED_RED_PIN, kPORT_MuxAsGpio);
    PORT_SetPinMux(PORTE, LED_GREEN_PIN, kPORT_MuxAsGpio);
    PORT_SetPinMux(PORTA, LED_BLUE_PIN, kPORT_MuxAsGpio);
    GPIO_PinInit(LED_RED_GPIO, LED_RED_PIN, &ledCfg);
    GPIO_PinInit(LED_GREEN_GPIO, LED_GREEN_PIN, &ledCfg);
    GPIO_PinInit(LED_BLUE_GPIO, LED_BLUE_PIN, &ledCfg);

    PORT_SetPinMux(PORTC, BUZZER_PIN, kPORT_MuxAsGpio);
    GPIO_PinInit(BUZZER_GPIO, BUZZER_PIN, &buzCfg);

    PORT_SetPinMux(SW2_PORT, SW2_PIN, kPORT_MuxAsGpio);
    PORT_SetPinMux(SW3_PORT, SW3_PIN, kPORT_MuxAsGpio);

    PORT_SetPinConfig(SW2_PORT, SW2_PIN, &(const port_pin_config_t){
        kPORT_PullUp, kPORT_FastSlewRate, kPORT_PassiveFilterEnable,
        kPORT_OpenDrainDisable, kPORT_LowDriveStrength,
        kPORT_MuxAsGpio, kPORT_UnlockRegister});

    PORT_SetPinConfig(SW3_PORT, SW3_PIN, &(const port_pin_config_t){
        kPORT_PullUp, kPORT_FastSlewRate, kPORT_PassiveFilterEnable,
        kPORT_OpenDrainDisable, kPORT_LowDriveStrength,
        kPORT_MuxAsGpio, kPORT_UnlockRegister});

    GPIO_PinInit(SW2_GPIO, SW2_PIN, &inCfg);
    GPIO_PinInit(SW3_GPIO, SW3_PIN, &inCfg);
}

/*
 * Explicitly mux the Arduino-header analog pins to analog function.
 * A0 = PTB2  = ADC0_SE12 (LM35)
 * A1 = PTB3  = ADC0_SE13 (flame)
 * A2 = PTB10 = ADC0_SE10 (MQ2 smoke)
 */
static void InitAnalogPins(void)
{
    CLOCK_EnableClock(kCLOCK_PortB);

    PORT_SetPinMux(PORTB, 2U,  kPORT_PinDisabledOrAnalog);
    PORT_SetPinMux(PORTB, 3U,  kPORT_PinDisabledOrAnalog);
    PORT_SetPinMux(PORTB, 10U, kPORT_PinDisabledOrAnalog);
}

static void InitAdcManual(void)
{
    CLOCK_EnableClock(kCLOCK_Adc0);
    ADC16_GetDefaultConfig(&g_adcConfig);
    g_adcConfig.resolution = kADC16_ResolutionSE16Bit;
    ADC16_Init(ADC0, &g_adcConfig);
    ADC16_EnableHardwareTrigger(ADC0, false);

    if (kStatus_Success != ADC16_DoAutoCalibration(ADC0))
    {
        ErrorTrap("ADC calibration failed");
    }
}

static void InitI2CManual(void)
{
    CLOCK_EnableClock(kCLOCK_PortC);
    CLOCK_EnableClock(kCLOCK_I2c1);

    PORT_SetPinConfig(PORTC, 10U, &(const port_pin_config_t){
        kPORT_PullUp, kPORT_FastSlewRate, kPORT_PassiveFilterDisable,
        kPORT_OpenDrainEnable, kPORT_LowDriveStrength,
        kPORT_MuxAlt2, kPORT_UnlockRegister});

    PORT_SetPinConfig(PORTC, 11U, &(const port_pin_config_t){
        kPORT_PullUp, kPORT_FastSlewRate, kPORT_PassiveFilterDisable,
        kPORT_OpenDrainEnable, kPORT_LowDriveStrength,
        kPORT_MuxAlt2, kPORT_UnlockRegister});

    I2C_MasterGetDefaultConfig(&g_i2cConfig);
    g_i2cConfig.baudRate_Bps = 100000U;
    I2C_MasterInit(LCD_I2C_BASE, &g_i2cConfig, LCD_I2C_CLK_FREQ);
}

static void InitUartManual(void)
{
    lpuart_config_t config;

    CLOCK_EnableClock(kCLOCK_PortB);
    CLOCK_EnableClock(kCLOCK_Lpuart0);
    PORT_SetPinMux(PORTB, 16U, kPORT_MuxAlt3);
    PORT_SetPinMux(PORTB, 17U, kPORT_MuxAlt3);

    LPUART_GetDefaultConfig(&config);
    config.baudRate_Bps = HOST_UART_BAUD;
    config.enableTx = true;
    config.enableRx = true;
    LPUART_Init(HOST_UART, &config, HOST_UART_CLK_FREQ);
}

static void InitPwmManual(void)
{
    ftm_config_t ftmInfo;
    ftm_chnl_pwm_signal_param_t pwmParam;

    memset(&ftmInfo, 0, sizeof(ftmInfo));
    memset(&pwmParam, 0, sizeof(pwmParam));

    CLOCK_EnableClock(kCLOCK_PortC);
    CLOCK_EnableClock(kCLOCK_Ftm0);
    PORT_SetPinMux(PORTC, 5U, kPORT_MuxAlt4);

    FTM_GetDefaultConfig(&ftmInfo);
    ftmInfo.prescale = kFTM_Prescale_Divide_128;
    FTM_Init(VIB_PWM_FTM, &ftmInfo);

    pwmParam.chnlNumber = VIB_PWM_CHANNEL;
    pwmParam.level = kFTM_HighTrue;
    pwmParam.dutyCyclePercent = 0U;
    pwmParam.firstEdgeDelayPercent = 0U;
    pwmParam.enableDeadtime = false;

    if (kStatus_Success != FTM_SetupPwm(VIB_PWM_FTM, &pwmParam, 1U,
                                        kFTM_EdgeAlignedPwm, 200U,
                                        CLOCK_GetFreq(kCLOCK_BusClk)))
    {
        ErrorTrap("FTM PWM setup failed");
    }

    FTM_StartTimer(VIB_PWM_FTM, kFTM_SystemClock);
    g_pwmInitialized = true;
}

/* ------------------------------------------------------------------ */
/* ADC read with per-sample averaging                                  */
/* ------------------------------------------------------------------ */
static uint16_t ReadAdcChannel(uint32_t channel)
{
    uint32_t timeout;
    uint32_t sum = 0U;
    const uint8_t samples = 8U;

    g_adcChannelConfig.channelNumber = channel;
    g_adcChannelConfig.enableInterruptOnConversionCompleted = false;
    g_adcChannelConfig.enableDifferentialConversion = false;

    /* Throwaway conversion after channel switch to allow S/H settling */
    ADC16_SetChannelConfig(ADC0, 0U, &g_adcChannelConfig);

    timeout = ADC_TIMEOUT_LOOPS;
    while ((0U == (kADC16_ChannelConversionDoneFlag & ADC16_GetChannelStatusFlags(ADC0, 0U))) &&
           (timeout > 0U))
    {
        timeout--;
    }

    if (timeout == 0U)
    {
        return ADC_INVALID_READING;
    }

    (void)ADC16_GetChannelConversionValue(ADC0, 0U);

    for (uint8_t i = 0; i < samples; i++)
    {
        ADC16_SetChannelConfig(ADC0, 0U, &g_adcChannelConfig);

        timeout = ADC_TIMEOUT_LOOPS;
        while ((0U == (kADC16_ChannelConversionDoneFlag & ADC16_GetChannelStatusFlags(ADC0, 0U))) &&
               (timeout > 0U))
        {
            timeout--;
        }

        if (timeout == 0U)
        {
            return ADC_INVALID_READING;
        }

        sum += ADC16_GetChannelConversionValue(ADC0, 0U);
    }

    return (uint16_t)(sum / samples);
}

/*
 * LM35DZ: 10 mV per C, 0 mV at 0 C, no offset.
 * mV     = raw * 3300 / 65535
 * Cx100  = mV * 10
 */
static int32_t TempRawToCx100(uint16_t raw)
{
    int32_t mv;

    if (raw == ADC_INVALID_READING)
    {
        return -99999;
    }

    mv = ((int32_t)raw * 3300) / 65535;
    return mv * 10;
}

/* ------------------------------------------------------------------ */
/* Rolling baseline helpers                                            */
/* ------------------------------------------------------------------ */
static void RollingAvgReset(rolling_avg_t *a)
{
    memset(a, 0, sizeof(*a));
}

static void RollingAvgSeed(rolling_avg_t *a, uint16_t seed)
{
    for (uint8_t i = 0; i < BASELINE_WINDOW; i++)
    {
        a->buf[i] = seed;
    }
    a->sum = (uint32_t)seed * BASELINE_WINDOW;
    a->head = 0U;
    a->count = BASELINE_WINDOW;
    a->baseline = seed;
}

static uint16_t RollingAvgAbsDelta(const rolling_avg_t *a, uint16_t sample)
{
    if (a->count == 0U)
    {
        return 0U;
    }
    return (sample >= a->baseline)
         ? (uint16_t)(sample - a->baseline)
         : (uint16_t)(a->baseline - sample);
}

static bool RollingAvgSampleIsQuiet(const rolling_avg_t *a, uint16_t sample)
{
    uint16_t delta = RollingAvgAbsDelta(a, sample);
    uint32_t pctLimit = ((uint32_t)a->baseline * BASELINE_FREEZE_FACTOR_PCT) / 100U;
    uint16_t limit = (pctLimit > BASELINE_FREEZE_ABS_MIN) ? (uint16_t)pctLimit : BASELINE_FREEZE_ABS_MIN;
    return (delta <= limit);
}

/*
 * Push a new sample. Return the absolute delta vs the baseline that was in
 * effect BEFORE this push.
 *
 * The tricky part is deciding whether the sample should be rolled INTO the
 * baseline or held OUT of it (treated as a spike):
 *
 *  1. After warmup: use RollingAvgSampleIsQuiet(), which is baseline-relative.
 *  2. During warmup, we have no reliable baseline yet, so use a fixed seed:
 *     the very first sample is trusted, and subsequent samples must be within
 *     +/-BASELINE_FREEZE_ABS_MIN of that seed to be counted. Anything wider
 *     is a boot-time spike (e.g. flame present when the board reset) and is
 *     ignored so it can't poison the baseline permanently high.
 *
 * This fixes a bug where a reset in the middle of a flame test would let the
 * spiked flame samples become the new baseline, after which no further
 * threshold could ever be crossed.
 */
static uint16_t RollingAvgUpdate(rolling_avg_t *a, uint16_t sample)
{
    uint16_t delta = RollingAvgAbsDelta(a, sample);
    bool isSpike;

    if (a->count >= BASELINE_WARMUP_SAMPLES)
    {
        /* Fully warmed up: use baseline-relative freeze window. */
        isSpike = !RollingAvgSampleIsQuiet(a, sample);
    }
    else if (a->count == 0U)
    {
        /* First-ever sample: always trust it. */
        isSpike = false;
    }
    else
    {
        /* During warmup: use a WIDE fixed window (+/-4000 counts) around the
         * very first sample. Wide enough to accept normal ambient noise so
         * warmup can complete, but tight enough to reject an actual flame
         * spike (which produces deltas of 5000+ from ambient).
         *
         * If we're too strict here, noisy ambient samples get rejected and
         * `count` never advances -> `warm` never becomes true -> flags can
         * never latch. Been there. */
        uint16_t seed = a->buf[0];
        uint16_t diff = (sample > seed) ? (uint16_t)(sample - seed)
                                        : (uint16_t)(seed - sample);
        isSpike = (diff > 4000U);
    }

    if (isSpike)
    {
        /* Spike: do not incorporate into baseline. */
        return delta;
    }

    if (a->count < BASELINE_WINDOW)
    {
        a->buf[a->head] = sample;
        a->sum += sample;
        a->head = (uint8_t)((a->head + 1U) % BASELINE_WINDOW);
        a->count++;
    }
    else
    {
        a->sum -= a->buf[a->head];
        a->buf[a->head] = sample;
        a->sum += sample;
        a->head = (uint8_t)((a->head + 1U) % BASELINE_WINDOW);
    }

    a->baseline = (uint16_t)(a->sum / a->count);
    return delta;
}

static bool RollingAvgWarm(const rolling_avg_t *a)
{
    return (a->count >= BASELINE_WARMUP_SAMPLES);
}

static uint16_t AdaptiveThreshold(uint16_t baseline, uint16_t floor, uint8_t pct)
{
    uint32_t byPct = ((uint32_t)baseline * pct) / 100U;
    return (byPct > floor) ? (uint16_t)byPct : floor;
}

/* ------------------------------------------------------------------ */
/* Output control                                                      */
/* ------------------------------------------------------------------ */
static void SetRgb(bool redOn, bool greenOn, bool blueOn)
{
    GPIO_PinWrite(LED_RED_GPIO, LED_RED_PIN, redOn ? 0U : 1U);
    GPIO_PinWrite(LED_GREEN_GPIO, LED_GREEN_PIN, greenOn ? 0U : 1U);
    GPIO_PinWrite(LED_BLUE_GPIO, LED_BLUE_PIN, blueOn ? 0U : 1U);
}

static void SetBuzzer(bool on)
{
    GPIO_PinWrite(BUZZER_GPIO, BUZZER_PIN, on ? 1U : 0U);
}

static void SetVibrationDuty(uint8_t duty)
{
    if (duty > 100U)
    {
        duty = 100U;
    }

    FTM_UpdatePwmDutycycle(VIB_PWM_FTM, VIB_PWM_CHANNEL, kFTM_EdgeAlignedPwm, duty);
    FTM_SetSoftwareTrigger(VIB_PWM_FTM, true);
}

/* ------------------------------------------------------------------ */
/* LCD                                                                 */
/* ------------------------------------------------------------------ */
static uint8_t LcdBacklightMask(void)
{
    return g_lcdBacklightOn ? LCD_BACKLIGHT : 0x00U;
}

static status_t LcdWriteBytes(const uint8_t *data, size_t len)
{
    i2c_master_transfer_t xfer;
    memset(&xfer, 0, sizeof(xfer));
    xfer.slaveAddress = LCD_ADDR;
    xfer.direction = kI2C_Write;
    xfer.data = (uint8_t *)data;
    xfer.dataSize = len;
    xfer.flags = kI2C_TransferDefaultFlag;
    return I2C_MasterTransferBlocking(LCD_I2C_BASE, &xfer);
}

static bool LcdWriteExpander(uint8_t value)
{
    value |= LcdBacklightMask();
    return (LcdWriteBytes(&value, 1U) == kStatus_Success);
}

static void LcdPulse(uint8_t data)
{
    (void)LcdWriteExpander(data | LCD_ENABLE);
    BusyDelayUs(1U);
    (void)LcdWriteExpander((uint8_t)(data & (uint8_t)(~LCD_ENABLE)));
    BusyDelayUs(50U);
}

static void LcdWrite4Bits(uint8_t nibbleWithFlags)
{
    (void)LcdWriteExpander(nibbleWithFlags);
    LcdPulse(nibbleWithFlags);
}

static void LcdSend(uint8_t value, uint8_t mode)
{
    uint8_t high = (uint8_t)(value & 0xF0U);
    uint8_t low  = (uint8_t)((value << 4) & 0xF0U);
    LcdWrite4Bits(high | mode);
    LcdWrite4Bits(low | mode);
}

static void LcdCommand(uint8_t cmd)
{
    LcdSend(cmd, 0U);
}

static void LcdData(uint8_t data)
{
    LcdSend(data, LCD_RS);
}

static void LcdClear(void)
{
    LcdCommand(0x01U);
    BusyDelayMs(2U);
}

static void LcdSetCursor(uint8_t row, uint8_t col)
{
    static const uint8_t rowOffsets[2] = {0x00U, 0x40U};
    LcdCommand((uint8_t)(0x80U | (rowOffsets[row % 2U] + col)));
}

static void LcdPrintPadded(const char *text)
{
    char buf[17];
    size_t len = strlen(text);
    if (len > 16U) len = 16U;
    memset(buf, ' ', 16U);
    memcpy(buf, text, len);
    buf[16] = '\0';

    for (uint8_t i = 0; i < 16U; i++)
    {
        LcdData((uint8_t)buf[i]);
    }
}

static void LcdSetBacklight(bool on)
{
    g_lcdBacklightOn = on;
    (void)LcdWriteExpander(0x00U);
}

static bool LcdInit(void)
{
    BusyDelayMs(50U);
    (void)LcdWriteExpander(0x00U);
    BusyDelayMs(20U);

    LcdWrite4Bits(0x30U);
    BusyDelayMs(5U);
    LcdWrite4Bits(0x30U);
    BusyDelayUs(150U);
    LcdWrite4Bits(0x30U);
    BusyDelayUs(150U);
    LcdWrite4Bits(0x20U);
    BusyDelayUs(150U);

    LcdCommand(0x28U);
    LcdCommand(0x0CU);
    LcdCommand(0x06U);
    LcdClear();

    g_lcdInitialized = true;
    return true;
}

static bool LcdProbe(void)
{
    uint8_t dummy = LcdBacklightMask();
    return (LcdWriteBytes(&dummy, 1U) == kStatus_Success);
}

/*
 * I2C bus recovery.
 *
 * When EMI (from a piezo lighter or a flame near the sensor) glitches a byte
 * mid-transfer, the PCF8574 LCD backpack can be left holding SDA low waiting
 * for a clock that will never come. From then on, the K66F sees SDA stuck low
 * and can't start any new transaction -> the LCD freezes even though the CPU
 * is fine.
 *
 * The standard recovery: reconfigure SCL as a GPIO, toggle it 9 times, then
 * issue a manual STOP condition on SDA. That flushes any stuck slave, after
 * which we can safely re-init I2C and the LCD from scratch.
 */
static void I2CBusRecover(void)
{
    /* Reconfigure PTC10 (SCL) and PTC11 (SDA) as GPIOs briefly. */
    PORT_SetPinMux(PORTC, 10U, kPORT_MuxAsGpio);
    PORT_SetPinMux(PORTC, 11U, kPORT_MuxAsGpio);

    gpio_pin_config_t sclCfg = { kGPIO_DigitalOutput, 1U };
    gpio_pin_config_t sdaCfg = { kGPIO_DigitalInput,  0U };
    GPIO_PinInit(GPIOC, 10U, &sclCfg);
    GPIO_PinInit(GPIOC, 11U, &sdaCfg);

    /* Clock SCL 9 times to flush any slave stuck holding SDA. */
    for (int i = 0; i < 9; i++)
    {
        GPIO_PinWrite(GPIOC, 10U, 0U);
        BusyDelayUs(5U);
        GPIO_PinWrite(GPIOC, 10U, 1U);
        BusyDelayUs(5U);
    }

    /* Manual STOP: SDA goes low while SCL is high, then SDA goes high. */
    GPIO_PinInit(GPIOC, 11U, &sclCfg);  /* SDA as output, initially high */
    GPIO_PinWrite(GPIOC, 11U, 0U);
    BusyDelayUs(5U);
    GPIO_PinWrite(GPIOC, 10U, 1U);
    BusyDelayUs(5U);
    GPIO_PinWrite(GPIOC, 11U, 1U);
    BusyDelayUs(5U);

    /* Re-mux pins back to I2C and re-init the peripheral + LCD. */
    InitI2CManual();
    g_lcdInitialized = false;
    (void)LcdInit();
}

static void LcdWriteLine(const char *line1, const char *line2)
{
    if (!g_lcdInitialized) return;

    /* Try a probe first. If the bus is stuck, run recovery before we write
     * the actual content -- otherwise the two SetCursor/PrintPadded calls
     * will each pile onto a hung bus and waste time. */
    if (!LcdProbe())
    {
        I2CBusRecover();
        if (!g_lcdInitialized) return;   /* recovery couldn't get it back */
    }

    LcdSetCursor(0U, 0U);
    LcdPrintPadded(line1);
    LcdSetCursor(1U, 0U);
    LcdPrintPadded(line2);
}

/* ------------------------------------------------------------------ */
/* Buttons                                                             */
/* ------------------------------------------------------------------ */
static bool IsPressed(GPIO_Type *gpio, uint32_t pin)
{
    return GPIO_PinRead(gpio, pin) == 0U;
}

static void UpdateSelectedFlagLed(uint8_t selectedFlag)
{
    switch (selectedFlag)
    {
        case FLAG_TEMP:     SetRgb(false, true, false);  break;
        case FLAG_FLAME:    SetRgb(true, false, false);  break;
        case FLAG_SMOKE:    SetRgb(false, false, true);  break;
        case FLAG_FIRE:     SetRgb(true, true, false);   break;
        case FLAG_ADJ_FIRE: SetRgb(true, false, true);   break;
        case FLAG_WARNING:  SetRgb(false, true, true);   break;
        default:            SetRgb(false, false, false); break;
    }
}

/* ------------------------------------------------------------------ */
/* Reports                                                             */
/* ------------------------------------------------------------------ */
static void PrintThresholdReport(void)
{
    HostPrintf("THRESHOLDS  ||  tempC = 35.00  ||  flameFloor = %u  ||  smokeFloor = %u  ||  flamePct = %u  ||  smokePct = %u  ||  baselineWin = %u\r\n\r\n",
               FLAME_THRESHOLD_FIXED_FLOOR,
               SMOKE_THRESHOLD_FIXED_FLOOR,
               (unsigned)FLAME_THRESHOLD_BASELINE_PCT,
               (unsigned)SMOKE_THRESHOLD_BASELINE_PCT,
               (unsigned)BASELINE_WINDOW);
}

static void StartupOutputVerification(startup_test_t *t)
{
    memset(t, 0, sizeof(*t));

    t->uartDirectOk = (HostUartWriteDirect("\r\n=== STARTUP UART DIRECT TEST OK ===\r\n\r\n") == kStatus_Success);

    SetRgb(true, false, false);
    BusyDelayMs(80);
    SetRgb(false, true, false);
    BusyDelayMs(80);
    SetRgb(false, false, true);
    BusyDelayMs(80);
    SetRgb(false, false, false);

    SetBuzzer(true);
    BusyDelayMs(60);
    SetBuzzer(false);
    t->gpioOk = true;

    if (g_pwmInitialized)
    {
        SetVibrationDuty(30U);
        BusyDelayMs(120);
        SetVibrationDuty(0U);
        t->pwmOk = true;
    }

    t->adcTempRaw  = ReadAdcChannel(LM35_ADC_CHANNEL);
    t->adcFlameRaw = ReadAdcChannel(FLAME_ADC_CHANNEL);
    t->adcSmokeRaw = ReadAdcChannel(MQ2_ADC_CHANNEL);

    t->adcOk = (t->adcTempRaw  != ADC_INVALID_READING) &&
               (t->adcFlameRaw != ADC_INVALID_READING) &&
               (t->adcSmokeRaw != ADC_INVALID_READING);

    t->lcdOk = LcdProbe();
    t->mutexOk = (g_modelMutex != NULL);
}

static void PrintStartupReport(const startup_test_t *t)
{
    HostPrintf("\r\n========== STARTUP SELF TEST ==========\r\n");
    HostPrintf("UART direct TX      : %s\r\n", t->uartDirectOk ? "PASS" : "FAIL");
    HostPrintf("GPIO outputs        : %s\r\n", t->gpioOk ? "PASS" : "FAIL");
    HostPrintf("PWM vibration       : %s\r\n", t->pwmOk ? "PASS" : "FAIL");
    HostPrintf("ADC read path       : %s\r\n", t->adcOk ? "PASS" : "FAIL");
    HostPrintf("LCD I2C probe       : %s\r\n", t->lcdOk ? "PASS" : "FAIL");
    HostPrintf("Mutex create        : %s\r\n", t->mutexOk ? "PASS" : "FAIL");
    HostPrintf("Ambient LM35 raw    : %u\r\n", t->adcTempRaw);
    HostPrintf("Ambient flame raw   : %u\r\n", t->adcFlameRaw);
    HostPrintf("Ambient smoke raw   : %u\r\n", t->adcSmokeRaw);
    HostPrintf("=======================================\r\n\r\n");
}

/* ------------------------------------------------------------------ */
/* Logic                                                               */
/* ------------------------------------------------------------------ */
static void EvaluateRooms(building_model_t *b)
{
    for (uint8_t i = 0; i < ROOM_COUNT; i++)
    {
        room_unit_t *r = &b->rooms[i];

        r->sensorCount = (uint8_t)r->tempFlag + (uint8_t)r->flameFlag + (uint8_t)r->smokeFlag;

        if (r->warningFlag)                   r->state = ROOM_WARNING;
        else if (r->firePresent)              r->state = ROOM_ALERT;
        else if (r->adjacentRoomFirePresent)  r->state = ROOM_PREDICTED;
        else                                  r->state = ROOM_NORMAL;
    }
}

static void ApplyAlertOutputs(room_state_t state)
{
    switch (state)
    {
        case ROOM_ALERT:
            SetBuzzer(true);
            SetVibrationDuty(85U);
            break;
        case ROOM_WARNING:
            SetBuzzer(true);
            SetVibrationDuty(45U);
            break;
        case ROOM_PREDICTED:
            SetBuzzer(false);
            SetVibrationDuty(15U);
            break;
        default:
            SetBuzzer(false);
            SetVibrationDuty(0U);
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Tasks                                                               */
/* ------------------------------------------------------------------ */
static void SensorTask(void *arg)
{
    (void)arg;

    while (1)
    {
        if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
        {
            room_unit_t *r = &g_building.rooms[g_building.selectedRoom];
            bool tempTriggered  = false;
            bool flameTriggered = false;
            bool smokeTriggered = false;
            bool warm;
            uint16_t flameThr;
            uint16_t smokeThr;
            static uint8_t tempConsecutive  = 0U;
            static uint8_t flameConsecutive = 0U;
            static uint8_t smokeConsecutive = 0U;

            r->tempRaw  = ReadAdcChannel(LM35_ADC_CHANNEL);
            r->flameRaw = ReadAdcChannel(FLAME_ADC_CHANNEL);
            r->smokeRaw = ReadAdcChannel(MQ2_ADC_CHANNEL);

            r->tempCx100 = TempRawToCx100(r->tempRaw);

            r->tempDeltaRaw  = RollingAvgUpdate(&g_tempAvg,  r->tempRaw);
            r->flameDeltaRaw = RollingAvgUpdate(&g_flameAvg, r->flameRaw);
            r->smokeDeltaRaw = RollingAvgUpdate(&g_smokeAvg, r->smokeRaw);

            /* All three rolling averages must reach BASELINE_WARMUP_SAMPLES
             * before any flag can arm. Previously smoke required an extra
             * SMOKE_WARMUP_EXTRA_SAMPLES/2 buffer to let the MQ2 heater
             * settle, but that gate blocked flame and temp flags from arming
             * for ~5 s after boot even when they had valid deltas -- bad for
             * the flame demo. The MQ2's spike freeze window will handle
             * heater drift correctly on its own. */
            warm = RollingAvgWarm(&g_tempAvg) &&
                   RollingAvgWarm(&g_flameAvg) &&
                   RollingAvgWarm(&g_smokeAvg);

            flameThr = AdaptiveThreshold(g_flameAvg.baseline,
                                         FLAME_THRESHOLD_FIXED_FLOOR,
                                         FLAME_THRESHOLD_BASELINE_PCT);
            smokeThr = AdaptiveThreshold(g_smokeAvg.baseline,
                                         SMOKE_THRESHOLD_FIXED_FLOOR,
                                         SMOKE_THRESHOLD_BASELINE_PCT);

            if (warm)
            {
                /* Temp: only trip if reading is plausible AND above threshold.
                 * Prevents a floating/miswired LM35 pin from latching tempFlag on. */
                bool tempSpike  = (r->tempRaw != ADC_INVALID_READING) &&
                                  (r->tempRaw <= TEMP_RAW_PLAUSIBLE_MAX) &&
                                  (r->tempCx100 >= TEMP_THRESHOLD_C_X100);
                /* Reject readings that look like a floating / disconnected
                 * pin. A pin with no sensor attached picks up mains hum and
                 * produces huge random deltas that would false-trigger the
                 * flag. Detect by looking at the raw ADC value: real sensors
                 * output somewhere in the middle of the range, floating pins
                 * tend to pin near 0 or near full-scale. */
                bool flameConnected = (r->flameRaw > SENSOR_RAW_FLOAT_LOW) &&
                                      (r->flameRaw < SENSOR_RAW_FLOAT_HIGH);
                bool smokeConnected = (r->smokeRaw > SENSOR_RAW_FLOAT_LOW) &&
                                      (r->smokeRaw < SENSOR_RAW_FLOAT_HIGH);

                bool flameSpike = flameConnected && (r->flameDeltaRaw >= flameThr);
                bool smokeSpike = smokeConnected && (r->smokeDeltaRaw >= smokeThr);

                /* Debounce: a single spike is not enough. Require
                 * TRIGGER_CONSECUTIVE_SAMPLES in a row of over-threshold
                 * readings to reject one-off noise transients while still
                 * catching a sustained flame or smoke event. */
                if (tempSpike)
                {
                    if (tempConsecutive < 255U) tempConsecutive++;
                }
                else
                {
                    tempConsecutive = 0U;
                }

                if (flameSpike)
                {
                    if (flameConsecutive < 255U) flameConsecutive++;
                }
                else
                {
                    flameConsecutive = 0U;
                }

                if (smokeSpike)
                {
                    if (smokeConsecutive < 255U) smokeConsecutive++;
                }
                else
                {
                    smokeConsecutive = 0U;
                }

                if (tempConsecutive  >= TRIGGER_CONSECUTIVE_SAMPLES) tempTriggered  = true;
                if (flameConsecutive >= TRIGGER_CONSECUTIVE_SAMPLES) flameTriggered = true;
                if (smokeConsecutive >= TRIGGER_CONSECUTIVE_SAMPLES) smokeTriggered = true;
            }
            else
            {
                /* Not warm yet -- reset debounce counters so a boot-time spike
                 * doesn't get credit for consecutive samples before warmup. */
                tempConsecutive  = 0U;
                flameConsecutive = 0U;
                smokeConsecutive = 0U;
            }

            /* Sensors are LATCH-ONLY: they can raise a flag 0 -> 1, but never
             * clear it back to 0. Clearing is manual only:
             *   - SW3 short press: toggle the selected flag
             *   - SW3 long press : clear all flags in the selected room
             * This lets a demo trigger persist and prevents the sensor task
             * from stomping on user toggles. */
            if (tempTriggered)  r->tempFlag  = true;
            if (flameTriggered) r->flameFlag = true;
            if (smokeTriggered) r->smokeFlag = true;

            xSemaphoreGive(g_modelMutex);
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_TASK_PERIOD_MS));
    }
}

static void ButtonTask(void *arg)
{
    (void)arg;
    bool lastSw2 = false;
    bool lastSw3 = false;
    TickType_t sw3PressStart = 0;
    bool sw3LongHandled = false;

    while (1)
    {
        bool sw2 = IsPressed(SW2_GPIO, SW2_PIN);
        bool sw3 = IsPressed(SW3_GPIO, SW3_PIN);

        /* Digital-twin protocol: exact strings the Python visualizer looks
         * for on button press edges. These MUST stay verbatim -- Anthony's
         * script starts/stops audio when it sees them. */
        if (sw2 && !lastSw2)
        {
            HostPrintf("ButtonTask: SW2 pressed.\r\n");

            if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
            {
                g_building.selectedFlag = (uint8_t)((g_building.selectedFlag + 1U) % FLAG_COUNT);
                UpdateSelectedFlagLed(g_building.selectedFlag);
                xSemaphoreGive(g_modelMutex);
            }
        }

        if (sw3 && !lastSw3)
        {
            HostPrintf("ButtonTask: SW3 pressed.\r\n");
            sw3PressStart = xTaskGetTickCount();
            sw3LongHandled = false;
        }

        if (sw3)
        {
            TickType_t heldTicks = xTaskGetTickCount() - sw3PressStart;
            if ((!sw3LongHandled) && (heldTicks >= pdMS_TO_TICKS(SW3_LONG_PRESS_MS)))
            {
                if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
                {
                    ClearAllFlags(&g_building.rooms[g_building.selectedRoom]);
                    xSemaphoreGive(g_modelMutex);
                }
                sw3LongHandled = true;
            }
        }

        if ((!sw3) && lastSw3)
        {
            if (!sw3LongHandled)
            {
                if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
                {
                    ToggleSelectedFlag(&g_building.rooms[g_building.selectedRoom], g_building.selectedFlag);
                    xSemaphoreGive(g_modelMutex);
                }
            }
        }

        lastSw2 = sw2;
        lastSw3 = sw3;
        vTaskDelay(pdMS_TO_TICKS(BUTTON_TASK_PERIOD_MS));
    }
}

static void ServiceTask(void *arg)
{
    (void)arg;

    while (1)
    {
        if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
        {
            room_unit_t *r = &g_building.rooms[g_building.selectedRoom];

            /*
             * Derive warning / fire from sensor flag counts.
             *
             *   warning = any 1 of 3 sensor flags set
             *   fire    = any 2 of 3 sensor flags set
             *             OR 1 of 3 flags set AND an adjacent room is on fire
             *
             * Both flags are LATCH-ONLY here (raised by evaluation, cleared
             * manually via SW3 short/long press). This matches the sensor-flag
             * latch behaviour so the whole alarm system is consistent. */
            uint8_t flagCount = (uint8_t)((r->tempFlag  ? 1U : 0U) +
                                          (r->flameFlag ? 1U : 0U) +
                                          (r->smokeFlag ? 1U : 0U));

            /* Hall fire declared by Python twin over UART also raises
             * warning immediately, so the existing LED/buzzer/motor
             * pipeline reacts without waiting for a physical sensor. */
            if ((flagCount >= 1U) || g_hall_alarm_active)
            {
                r->warningFlag = true;
            }

            if (flagCount >= 2U)
            {
                r->firePresent = true;
            }
            else if ((flagCount >= 1U) && r->adjacentRoomFirePresent)
            {
                r->firePresent = true;
            }

            EvaluateRooms(&g_building);
            ApplyAlertOutputs(r->state);
            UpdateSelectedFlagLed(g_building.selectedFlag);

            xSemaphoreGive(g_modelMutex);
        }

        vTaskDelay(pdMS_TO_TICKS(SERVICE_TASK_PERIOD_MS));
    }
}

/*
 * UI task now copies the model snapshot into local variables while holding
 * the mutex, releases it, THEN does the UART print and LCD write. This
 * prevents the sensor task from blocking on the mutex whenever the host
 * terminal is slow to drain UART bytes.
 */
static void UiTask(void *arg)
{
    (void)arg;
    char line1[17];
    char line2[17];

    /* Local snapshot copies (kept small and stack-allocated). */
    int32_t  snapTempCx100;
    uint16_t snapTempBase, snapFlameBase, snapSmokeBase;
    uint16_t snapTempDelta, snapFlameDelta, snapSmokeDelta;
    uint16_t snapFlameRaw, snapSmokeRaw;
    uint8_t  snapSelectedFlag;
    bool     snapTempFlag, snapFlameFlag, snapSmokeFlag;
    bool     snapFire, snapAdjFire, snapWarning;
    uint8_t  snapFlagValue;

    while (1)
    {
        if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
        {
            room_unit_t *r = &g_building.rooms[g_building.selectedRoom];
            const char *flagName = SelectedFlagName(g_building.selectedFlag);

            snapTempCx100    = r->tempCx100;
            snapTempBase     = g_tempAvg.baseline;
            snapFlameBase    = g_flameAvg.baseline;
            snapSmokeBase    = g_smokeAvg.baseline;
            snapTempDelta    = r->tempDeltaRaw;
            snapFlameDelta   = r->flameDeltaRaw;
            snapSmokeDelta   = r->smokeDeltaRaw;
            snapFlameRaw     = r->flameRaw;
            snapSmokeRaw     = r->smokeRaw;
            snapSelectedFlag = g_building.selectedFlag;
            snapTempFlag     = r->tempFlag;
            snapFlameFlag    = r->flameFlag;
            snapSmokeFlag    = r->smokeFlag;
            snapFire         = r->firePresent;
            snapAdjFire      = r->adjacentRoomFirePresent;
            snapWarning      = r->warningFlag;
            snapFlagValue    = SelectedFlagValue(r, g_building.selectedFlag);

            snprintf(line1, sizeof(line1), "%s", flagName);
            snprintf(line2, sizeof(line2), "VALUE=%u", snapFlagValue);

            xSemaphoreGive(g_modelMutex);
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(UI_TASK_PERIOD_MS));
            continue;
        }

        /* Print outside the mutex so a slow terminal never stalls sensors. */
        {
            int32_t absTemp = (snapTempCx100 < 0) ? -snapTempCx100 : snapTempCx100;
            long whole = (long)(snapTempCx100 / 100);
            long frac  = (long)(absTemp % 100);

            /* Split into TWO shorter prints so a single truncation event
             * can't destroy the whole snapshot line. Also includes flameRaw
             * and smokeRaw so we can see what raw ADC values are driving
             * any false triggers. */
            HostPrintf(
                "tempC = %ld.%02ld  ||  tempBase = %u  ||  flameBase = %u  ||  smokeBase = %u  ||  tempDelta = %u  ||  flameDelta = %u  ||  smokeDelta = %u  ||  flameRaw = %u  ||  smokeRaw = %u\r\n",
                whole,
                frac,
                snapTempBase,
                snapFlameBase,
                snapSmokeBase,
                snapTempDelta,
                snapFlameDelta,
                snapSmokeDelta,
                snapFlameRaw,
                snapSmokeRaw
            );
            HostPrintf(
                "    selectedFlag = %s  ||  tempFlag = %u  ||  flameFlag = %u  ||  smokeFlag = %u  ||  fire = %u  ||  adjFire = %u  ||  warning = %u\r\n",
                SelectedFlagName(snapSelectedFlag),
                snapTempFlag  ? 1U : 0U,
                snapFlameFlag ? 1U : 0U,
                snapSmokeFlag ? 1U : 0U,
                snapFire      ? 1U : 0U,
                snapAdjFire   ? 1U : 0U,
                snapWarning   ? 1U : 0U
            );

            /* Digital-twin telemetry: single compact line the Python
             * visualizer can regex-parse per tick. Keep keys stable. */
            HostPrintf(
                "TWIN  ||  room=%u  ||  tempCx100=%ld  ||  flameRaw=%u  ||  smokeRaw=%u  ||  tempFlag=%u  ||  flameFlag=%u  ||  smokeFlag=%u  ||  warning=%u  ||  fire=%u  ||  adjFire=%u  ||  hall=%u\r\n\r\n",
                (unsigned)g_building.selectedRoom,
                (long)snapTempCx100,
                snapFlameRaw,
                snapSmokeRaw,
                snapTempFlag  ? 1U : 0U,
                snapFlameFlag ? 1U : 0U,
                snapSmokeFlag ? 1U : 0U,
                snapWarning   ? 1U : 0U,
                snapFire      ? 1U : 0U,
                snapAdjFire   ? 1U : 0U,
                g_hall_alarm_active ? 1U : 0U
            );
        }

        /* LCD write is also outside the mutex; if I2C stalls it won't hang
         * the sensor task. */
        LcdWriteLine(line1, line2);

        vTaskDelay(pdMS_TO_TICKS(UI_TASK_PERIOD_MS));
    }
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* Digital Twin protocol                                               */
/*                                                                     */
/* Anthony's Python visualizer parses these exact tokens on the host   */
/* UART (LPUART0, the USB debug console at 115200):                    */
/*                                                                     */
/*  Emitted by K66F:                                                   */
/*     "ButtonTask: SW2 pressed.\r\n"       -> play sound              */
/*     "ButtonTask: SW3 pressed.\r\n"       -> stop sound              */
/*     "TWIN  ||  ...key=val pairs...\r\n"  -> update visualization    */
/*                                                                     */
/*  Received by K66F (line-terminated with \r or \n):                  */
/*     "FIRE_ON"   -> hall_alarm_active = true  (force warning state)  */
/*     "FIRE_OFF"  -> hall_alarm_active = false                        */
/*                                                                     */
/* hall_alarm_active is OR'd into warningFlag by ServiceTask, so the   */
/* existing LED / buzzer / motor pipeline lights up when the Python    */
/* twin declares a hall fire. */
/* ------------------------------------------------------------------ */

/*
 * Polls LPUART0 non-blocking for lines from the Python twin. Line
 * terminator is \r or \n, buffer capped at 16 bytes. Any longer input
 * is dropped. Only two commands are recognized -- everything else is
 * silently ignored so a noisy serial stream can't corrupt state.
 */
static void TwinTask(void *arg)
{
    (void)arg;
    char buf[16];
    uint8_t idx = 0U;

    HostPrintf("TwinTask running: listening for FIRE_ON/FIRE_OFF on host UART.\r\n");

    while (1)
    {
        uint32_t stat = LPUART_GetStatusFlags(HOST_UART);

        if (stat & kLPUART_RxDataRegFullFlag)
        {
            uint8_t ch = LPUART_ReadByte(HOST_UART);

            if (ch == '\r' || ch == '\n')
            {
                if (idx > 0U)
                {
                    buf[idx] = '\0';

                    if (strcmp(buf, "FIRE_ON") == 0)
                    {
                        g_hall_alarm_active = true;
                        HostPrintf("TwinTask: parsed FIRE_ON  -> hall_alarm_active = true\r\n");
                    }
                    else if (strcmp(buf, "FIRE_OFF") == 0)
                    {
                        g_hall_alarm_active = false;
                        HostPrintf("TwinTask: parsed FIRE_OFF -> hall_alarm_active = false\r\n");

                        /* Also clear the latched warning so the alarm
                         * pipeline drops back to idle. Sensor flags are
                         * left alone -- physical sensors clear via SW3. */
                        if (xSemaphoreTake(g_modelMutex, portMAX_DELAY) == pdTRUE)
                        {
                            room_unit_t *r = &g_building.rooms[g_building.selectedRoom];
                            r->warningFlag = false;
                            xSemaphoreGive(g_modelMutex);
                        }
                    }

                    idx = 0U;
                }
            }
            else if (idx < (sizeof(buf) - 1U))
            {
                buf[idx++] = (char)ch;
            }
            else
            {
                /* overflow: drop the buffer */
                idx = 0U;
            }
        }
        else
        {
            /* No byte pending; sleep briefly so we don't hog CPU. */
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

int main(void)
{
    startup_test_t startup;

    InitBoardManual();
    InitGpioManual();
    InitAnalogPins();
    InitAdcManual();
    InitI2CManual();
    InitUartManual();
    InitPwmManual();

    PopulateBuilding();

    g_modelMutex = xSemaphoreCreateMutex();
    if (g_modelMutex == NULL)
    {
        ErrorTrap("Mutex create failed");
    }

    PrintResetCause();

    if (LcdInit())
    {
        /* Skip the long contrast-adjust screen on POR (cold boot from power
         * loss / brownout) so recovery is fast; keep it on user PIN reset. */
        bool skipContrastScreen = ((g_lastSrs0 & 0x84U) != 0U); /* POR or LVD */
        if (!skipContrastScreen)
        {
            LcdWriteLine("ADJUST CONTRAST", "TURN LCD POT...");
            BusyDelayMs(LCD_CONTRAST_TEST_BOOT_MS);
        }
        LcdWriteLine("Smart Fire Sys", "Booting...");
    }

    StartupOutputVerification(&startup);
    PrintStartupReport(&startup);

    /* Seed baselines with startup ambients so early samples produce sane
     * deltas, but ClearRuntimeState() still runs AFTER so every flag starts
     * at 0 and no trigger can fire during warm-up. */
    RollingAvgReset(&g_tempAvg);
    RollingAvgReset(&g_flameAvg);
    RollingAvgReset(&g_smokeAvg);
    RollingAvgSeed(&g_tempAvg,  startup.adcTempRaw);
    RollingAvgSeed(&g_flameAvg, startup.adcFlameRaw);
    RollingAvgSeed(&g_smokeAvg, startup.adcSmokeRaw);

    ClearRuntimeState(&g_building);
    LcdSetBacklight(LCD_BACKLIGHT_RUN_ON);

    PrintThresholdReport();
    UpdateSelectedFlagLed(g_building.selectedFlag);
    HostPrintf("MODE  ||  LM35DZ + adaptive rolling-baseline spike detection\r\n\r\n");
    HostPrintf("Smart fire system starting...\r\n\r\n");

    if (xTaskCreate(SensorTask,  "sensor",  512, NULL, configMAX_PRIORITIES - 2, NULL) != pdPASS)
    {
        ErrorTrap("Sensor task create failed");
    }

    if (xTaskCreate(ButtonTask,  "buttons", 384, NULL, configMAX_PRIORITIES - 2, NULL) != pdPASS)
    {
        ErrorTrap("Button task create failed");
    }

    if (xTaskCreate(ServiceTask, "service", 384, NULL, configMAX_PRIORITIES - 3, NULL) != pdPASS)
    {
        ErrorTrap("Service task create failed");
    }

    /* TwinTask temporarily disabled while investigating boot loop. The
     * Python visualizer still gets the TWIN telemetry emitted from UiTask;
     * only inbound FIRE_ON/FIRE_OFF is offline until this is re-enabled. */
#if 0
    if (xTaskCreate(TwinTask,    "twin",    384, NULL, configMAX_PRIORITIES - 3, NULL) != pdPASS)
    {
        ErrorTrap("TwinTask create failed");
    }
#endif

    if (xTaskCreate(UiTask,      "ui",      512, NULL, configMAX_PRIORITIES - 4, NULL) != pdPASS)
    {
        ErrorTrap("UI task create failed");
    }

    vTaskStartScheduler();

    ErrorTrap("Scheduler returned");
    return 0;
}
