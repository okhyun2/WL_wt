/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "app_build_config.h"
#include "app_maint_cli.h"
#ifdef SUPPORT_BOOTLOADER_UPDATE
#include "boot_info.h"
#endif // SUPPORT_BOOTLOADER_UPDATE

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "app_clock.h"
#include "app_ertc.h"
#include "app_error.h"
#include "app_system.h"
#include <string.h>
#include "app_log.h"
#include "app_meter.h"
#include "app_meter_storage.h"
#include "app_aux.h"

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

#ifdef SUPPORT_BOOTLOADER_UPDATE
/* -------------------------------------------------------
 * Firmware image header for bootloader update
 * Placed at BOOT_APP_BASE_ADDR + BOOT_IMAGE_HEADER_OFFSET
 * firmwareSize and firmwareCRC are filled by post_build_crc.py
 * ------------------------------------------------------- */
__attribute__((section(".image_header"), used))
const BootImageHeader_t gImageHeader =
{
    .magicNumber  = BOOT_MAGIC_NUMBER,   /* 0xDEADC0DE */
    .firmwareSize = 0u,                  /* Filled by post_build_crc.py */
    .firmwareCRC  = 0u,                  /* Filled by post_build_crc.py */
    .versionMajor = 1u,
    .versionMinor = 0u,
    .versionPatch = 0u,
    .reserved     = {0u, 0u},
};
#endif // SUPPORT_BOOTLOADER_UPDATE

/* 메인 루프 health 플래그 */
volatile uint8_t  g_wwdg_main_loop_alive = 0;
/* EWI 카운터 (가상 timeout 연장용) */
volatile uint32_t g_wwdg_ewi_count = 0;

static uint8_t g_appClockBackupRecoveryApplied = APP_FALSE;

static HAL_StatusTypeDef App_ClockWaitLseReady(uint32_t timeoutMs)
{
  uint32_t tickstart = HAL_GetTick();

  while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
  {
    if ((HAL_GetTick() - tickstart) > timeoutMs)
    {
      return HAL_TIMEOUT;
    }
  }

  return HAL_OK;
}

static void App_ClockRecoverBackupDomainOnce(uint8_t forceReset)
{
  uint32_t csr = RCC->CSR;
  uint8_t resetNeeded = APP_FALSE;

  if (g_appClockBackupRecoveryApplied == APP_TRUE)
  {
    return;
  }

  if (forceReset == APP_TRUE)
  {
    resetNeeded = APP_TRUE;
  }
  else if (((csr & RCC_CSR_RTCSEL) != RCC_CSR_RTCSEL_LSE) ||
           ((csr & RCC_CSR_RTCEN) == 0u))
  {
    resetNeeded = APP_TRUE;
  }
  else
  {
    resetNeeded = APP_FALSE;
  }

  if (resetNeeded == APP_TRUE)
  {
    __HAL_RCC_BACKUPRESET_FORCE();
    __HAL_RCC_BACKUPRESET_RELEASE();
    g_appClockBackupRecoveryApplied = APP_TRUE;
  }
}

static HAL_StatusTypeDef App_ClockStartLseWithRetry(void)
{
  uint32_t attempt;

  SET_BIT(RCC->CSR, RCC_CSR_LSEON);

  for (attempt = 0u; attempt < APP_CLOCK_LSE_RETRY_COUNT; ++attempt)
  {
    if (App_ClockWaitLseReady(APP_CLOCK_LSE_READY_TIMEOUT_MS) == HAL_OK)
    {
      HAL_Delay(APP_CLOCK_LSE_POST_READY_SETTLE_MS);
      return HAL_OK;
    }

    if ((attempt == 0u) && (g_appClockBackupRecoveryApplied == APP_FALSE))
    {
      App_ClockRecoverBackupDomainOnce(APP_TRUE);
    }

    CLEAR_BIT(RCC->CSR, RCC_CSR_LSEON);
    HAL_Delay(APP_CLOCK_LSE_RETRY_OFF_DELAY_MS);
    SET_BIT(RCC->CSR, RCC_CSR_LSEON);
    HAL_Delay(APP_CLOCK_LSE_RETRY_ON_DELAY_MS);
  }

  return HAL_TIMEOUT;
}

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
RTC_HandleTypeDef hrtc;
ADC_HandleTypeDef hadc;

CRC_HandleTypeDef hcrc;

I2C_HandleTypeDef hi2c1;
I2C_HandleTypeDef hi2c2;
I2C_HandleTypeDef hi2c3;

UART_HandleTypeDef hlpuart1;
UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;

#if 0 //no use
LPTIM_HandleTypeDef hlptim1;
#endif

WWDG_HandleTypeDef hwwdg;

/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_RTC_Init(void);
static void MX_GPIO_Init(void);
static void MX_CRC_Init(void);
static void MX_I2C1_Init(void);
static void MX_I2C2_Init(void);
static void MX_I2C3_Init(void);
static void MX_LPUART1_UART_Init(void);
static void MX_USART1_UART_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_ADC_Init(void);
#if 0 //no use
static void LPTIM1_Start(void);
static void LPTIM1_Stop(void);
static void MX_LPTIM1_Init(void);
#endif
static void MX_WWDG_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */
  if (App_ClockInit() != APP_STATUS_OK)
  {
    Error_Handler();
  }
  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_CRC_Init();
  MX_I2C1_Init(); //eRTC (RV-3032, V0.4 board)
  MX_I2C2_Init(); //nfc
  MX_I2C3_Init(); //aux(temp,moisture)
  MX_LPUART1_UART_Init(); //nbiot
  MX_USART1_UART_Init(); //debug
  MX_USART2_UART_Init(); //meter
  MX_ADC_Init();
#if (APP_ERTC_ENABLE == APP_TRUE)
  /* [V0.4 eRTC] RV-3032 CLKOUT 32.768kHz confirm (I2C1).
   * V0.3 board: probe NACK -> skip silently (LSI fallback unchanged).
   * Runs before App_SystemInit() so CLKOUT is up before LSE background polling. */
  {
    AppStatus_t ertcStatus = App_ErtcProbe();
    if (ertcStatus == APP_STATUS_OK)
    {
      (void)App_ErtcEnsureClkout32k();
    }
  }
#endif
#if 0 //no use
  MX_LPTIM1_Init();
#endif
  MX_RTC_Init();
  /* USER CODE BEGIN 2 */
  if (App_SystemInit() != APP_STATUS_OK)
  {
    Error_Handler();
  }

  /* [MCLI-EARLY-LATCH 2026-11-30] 모듈 초기화가 끝난 직후(FSM 진입 전) 매직을 포착한다.
   * App_SystemInit() 이전은 로그레벨/스토리지가 확정되지 않아 진단 출력이 불안정하고,
   * FSM 진입 이후는 BootTrack(attach 최대 600s) 때문에 진입 시각이 가변이다.
   * 여기서 잡아 두면 PC 도구는 리셋 직후부터 스트리밍만 하면 되고, 세션은
   * f/w 준비 시점(App_SystemRunWakeDataCollection 진입)에 열린다. */
#if (APP_MAINT_CLI_EARLY_LISTEN == APP_TRUE)
  (void)App_MaintCliEarlyListen(APP_MAINT_CLI_EARLY_LISTEN_MS);
#endif

  /* [[TIMEBASE]] eRTC/base 시각 세팅은 여기서 하지 않는다.
   * LSE 확정(App_ClockConfirmLseAtBoot) 이후로 이동했다 - 아래 [TIMEBASE] 블록 참조.
   * 이동 이유: 이 지점은 아직 LSI 구간이라 (a) LSI로 계산된 기준시각이 스케줄/hold
   * deadline에 눌어붙고 (b) IsUpdatedRTC()가 곧 "시각 유효"로 오독되었다. */

  /* NBIoT 다수 장치 동시 접속 방지: 부팅 시 장치별 고정 오프셋 지연.
   워치독(MX_WWDG_Init)이 아직 시작되지 않았고, FSM/메인루프도
   아직 진입 전이므로 이 지점에서는 단순 HAL_Delay 사용이 안전함. */
  /* NBIoT 다수 장치 동시 접속 방지: 부팅 시 장치별 고정 오프셋 지연.
     TEST12는 NB-IoT 접속 전에 정지하므로 이 지연이 불필요 -> 건너뛴다. */
#if !((APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 12u))
  {
    uint32_t deviceHash = App_ClockGetDeviceUidHash();
    /* 매 부팅 랜덤화. 시간 기반 값(HAL_GetTick/SysTick->VAL)은 부팅 시퀀스가
     * 결정적이면 매번 같아서 엔트로피가 없다(실측: delay 고정). 확실한 엔트로피는
     * ADC 열노이즈 -- VBAT/VREFINT 리딩 LSB가 부팅마다 흔들린다(실측 2728~2731).
     * 시간 기반 지터도 함께 혼합한다. */
    uint32_t adcNoise  = Battery_ReadAdcNoiseSeed(); /* raw 열노이즈 32샘플 혼합 */
    uint32_t bootJitter = (HAL_GetTick() * 2654435761u) ^ SysTick->VAL ^
                          adcNoise ^ deviceHash;
    uint32_t offsetSec = (APP_NBIOT_BOOT_OFFSET_MAX_SEC == 0u)
                             ? 1u
                             : ((bootJitter % APP_NBIOT_BOOT_OFFSET_MAX_SEC) + 1u);
    uint32_t randomMs = bootJitter % 1000u;
    uint32_t offsetMs = (offsetSec * 1000u) + randomMs;

    APP_LOGN("MAIN", "Boot NBIoT offset delay=%lu ms (uidHash=0x%08lX)",
             (unsigned long)offsetMs, (unsigned long)deviceHash);

    HAL_Delay(offsetMs);
  }
#endif

  #if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE)
  /* EPC 시험 세션 시작 마커 - APP_EPC_TEST_MODE_ENABLE=0 이면 이 블록 전체가
     전처리 단계에서 제거되어 운영 빌드 코드/바이너리에 전혀 남지 않는다. */
  EPC_LOGI("session start testId=%s fw=%s",
           APP_EPC_TEST_ID_STRING,
           APP_FW_VERSION_STRING);
  EPC_LOGI("test=%s,seq=0,event=BOOT", APP_EPC_TEST_ID_STRING);

  #if (APP_EPC_ACTIVE_TEST_ID == 3u) && (APP_EPC_TEST3_WATCHDOG_DISABLE_EXTERNAL_FEED == APP_TRUE)
  {
    int waitSec = 0;
    uint8_t  markerWritten = APP_FALSE;
    while(1)
    {
        if (markerWritten == APP_FALSE)
        {
            /* 피드를 처음으로 건너뛰는 순간에만 마커를 기록한다.
               (이미 SystemInit 단계에서 PWR_CR_DBP가 열려있으므로
                여기서 별도 backup domain unlock은 필요 없음) */
            RTC->BKP2R = EXT_WATCHDOG_TEST_ARM_MAGIC;
            markerWritten = APP_TRUE;
        }
      EPC_LOGI("test=%s, wait watchdog(%dm:%ds)", APP_EPC_TEST_ID_STRING, waitSec/60, waitSec%60);
      HAL_Delay(5000);
      waitSec += 5;
    }
  }
  #endif

  /* ------------------------------------------------------------
   *  TEST12: 전원 이상 및 복구 신뢰성
   *  카운터 읽기/증가/저장 및 판정 로그만 출력하고, 아래 MX_WWDG_Init()
   *  호출 지점까지 도달하지 않도록 여기서 정지한다.
   * ------------------------------------------------------------ */
  #if (APP_EPC_ACTIVE_TEST_ID == 12u)
  {
    AppDeviceConfig_t cfg;
    AppStatus_t loadStatus;
    AppStatus_t saveStatus;
    uint8_t     chkOk;

    (void)memset(&cfg, 0, sizeof(cfg));
    loadStatus = App_DeviceConfigLoad(&cfg);

    if (loadStatus == APP_STATUS_OK)
    {
      /* 이전 슬롯 정상 로드 */
      chkOk = APP_TRUE;
    }
    else if (loadStatus == APP_STATUS_NOT_INITIALIZED)
    {
      /* 최초 부팅: 유효 슬롯 없음 -> 손상이 아니라 정상 초기 상태 */
      App_DeviceConfigSetDefaults(&cfg);
      chkOk = APP_TRUE;
    }
    else
    {
      /* 그 외 오류(슬롯 CRC 불일치 등) -> 손상으로 취급, 기본값 복구 */
      App_DeviceConfigSetDefaults(&cfg);
      chkOk = APP_FALSE;
    }

    cfg.bootCount++;
    cfg.bootCountValid = 1u;

    saveStatus = App_DeviceConfigSave(&cfg);

    if (saveStatus != APP_STATUS_OK)
    {
      /* 저장 자체가 실패 -> 이번 사이클은 "미증가"로 남는다 */
      EPC_LOGI("test=%s,COUNTER=%05lu,CHK=SAVE_FAIL",
               APP_EPC_TEST_ID_STRING, (unsigned long)cfg.bootCount);
    }
    else
    {
      EPC_LOGI("test=%s,COUNTER=%05lu,CHK=%s",
               APP_EPC_TEST_ID_STRING, (unsigned long)cfg.bootCount,
               (chkOk == APP_TRUE) ? "OK" : "RECOVERED");
    }

    /* UART 로그가 물리적으로 다 나갈 시간 확보 후 정지 마커 출력 */
    HAL_Delay(APP_EPC_TEST12_UART_FLUSH_DELAY_MS);
    EPC_LOGI("test=%s,halt=1", APP_EPC_TEST_ID_STRING);
    HAL_Delay(20u);

    /* 워치독(MX_WWDG_Init) 호출 이전이므로 WWDG 미기동 상태.
       여기서 멈추면 이후 리셋은 오직 외부 전원 재인가로만 발생한다. */
    __disable_irq();
    while (1)
    {
      /* intentionally halted for TEST12 */
    }
  }
  #endif /* APP_EPC_ACTIVE_TEST_ID == 12u */

  #endif


#if 0 //no use
  LPTIM1_Start(); //add periodic wakeup source. max 4min
#endif

  /* [LSE-STUCK] 워치독 기동 직전 부팅 LSE 확정 - READY 대기(8s x3)+정착+전환+CSS 무장
   * 동기 완료. 이 구간은 MX_WWDG_Init 이전이라 동기 대기 중 피드 부담이 없다.
   * 실패 시(3회 소진) 부저 알림 1회 - mgmt 페이로드에 LSE_FAIL flag가 실리고,
   * 전송 성공 + 게이트 TRUE 조건에서만 영구 sleep 훅이 동작한다(기본 게이트 FALSE). */
  App_ClockConfirmLseAtBoot();

  /* [[TIMEBASE]] 기준시각(base) 세팅 - LSE 확정 이후로 이동.
   * 여기까지 오면 발진 소스(LSE, 실패 시 LSI 폴백)가 확정된 상태다. 그 위에서만
   * base를 세팅하고, ServiceTxSchedule / MeterSchedule / Alarm* / UsimHold 는
   * 반드시 이 블록 이후에 초기화·계산된다(메인 루프 진입 후 첫 스케줄 계산).
   * time_valid 계열은 네트웍 동기(App_ClockMarkTimeSynced) 전까지 0으로 유지된다. */
#if (APP_ERTC_ENABLE == APP_TRUE)
  {
    AppDateTime_t ertcNow;
    if ((App_ErtcProbe() == APP_STATUS_OK) && (App_ErtcIsTimeValid() != 0u) &&
        (App_ErtcReadTime(&ertcNow) == APP_STATUS_OK))
    {
      RTC_SetTime(ertcNow.year, ertcNow.month, ertcNow.day,
                  ertcNow.hour, ertcNow.minute, ertcNow.second);
      g_timeSrc = APP_TIME_SRC_LAST_KNOWN;   /* eRTC 백업 시각 - 실 날짜에 가깝지만 동기는 아님 */
      APP_LOGN("ERTC", "boot time restored from eRTC");
      APP_LOGW("ERTC", "time set (%04u-%02u-%02u %02u:%02u:%02u) src=%s",
               (unsigned int)ertcNow.year, (unsigned int)ertcNow.month,
               (unsigned int)ertcNow.day, (unsigned int)ertcNow.hour,
               (unsigned int)ertcNow.minute, (unsigned int)ertcNow.second,
               App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc));
    }
    else
    {
      RTC_SetTime(APP_DEFAULT_RTC_YEAR, APP_DEFAULT_RTC_MONTH, APP_DEFAULT_RTC_DAY,
                  APP_DEFAULT_RTC_HOUR, APP_DEFAULT_RTC_MIN, APP_DEFAULT_RTC_SEC);
      g_timeSrc = APP_TIME_SRC_DEFAULT;
      APP_LOGW("ERTC", "eRTC time unavailable -> default base time set (%04u-%02u-%02u %02u:%02u:%02u) src=%s",
               (unsigned int)APP_DEFAULT_RTC_YEAR, (unsigned int)APP_DEFAULT_RTC_MONTH,
               (unsigned int)APP_DEFAULT_RTC_DAY, (unsigned int)APP_DEFAULT_RTC_HOUR,
               (unsigned int)APP_DEFAULT_RTC_MIN, (unsigned int)APP_DEFAULT_RTC_SEC,
               App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc));
    }
    g_timeBaseSet = 1u;
    APP_LOGN("CLK", "timebase ready src=%s osc=%s",
             App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc),
             App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()));
  }
#else
  RTC_SetTime(APP_DEFAULT_RTC_YEAR, APP_DEFAULT_RTC_MONTH, APP_DEFAULT_RTC_DAY,
              APP_DEFAULT_RTC_HOUR, APP_DEFAULT_RTC_MIN, APP_DEFAULT_RTC_SEC);
  g_timeSrc     = APP_TIME_SRC_DEFAULT;
  g_timeBaseSet = 1u;
  APP_LOGW("CLK", "timebase ready src=DEFAULT osc=%s (eRTC disabled)",
           App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()));
#endif

  if (App_ClockIsLseStuckFlagged() == APP_TRUE)
  {
    HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_SET);
    HAL_Delay(3000);
    HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_RESET);

    APP_LOGW("MAIN", "[[LSE-STUCK]] boot confirm failed -> buzzer + mgmt LSE_FAIL flag armed");
  }

  MX_WWDG_Init();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */

    /* 메인 루프 정상 동작 표시 */
    APP_WWDGFeed();

    App_SystemProcess();

    /* [MAINT-CLI] 창/세션은 부팅 구간에서 동기 처리된다. 평상시 비용 0. */
    App_MaintCliPoll();
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
  RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  HAL_PWR_EnableBkUpAccess();

  Get_BootInfo(&g_boot_info);

  /** Configure the main internal regulator output voltage
  */
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  App_ClockRecoverBackupDomainOnce(APP_FALSE);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */

  if (App_ClockBootStartLsiFirst() != APP_STATUS_OK) /* MSI도 여기서 같이 켜짐 */
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
   */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK|RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_MSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }

  PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_USART1|RCC_PERIPHCLK_USART2|RCC_PERIPHCLK_LPUART1|RCC_PERIPHCLK_I2C3;
  
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief ADC Initialization Function
  * @param None
  * @retval None
  */
static void MX_ADC_Init(void)
{

  /* USER CODE BEGIN ADC_Init 0 */

  /* USER CODE END ADC_Init 0 */

  ADC_ChannelConfTypeDef sConfig = {0};

  /* USER CODE BEGIN ADC_Init 1 */

  /* USER CODE END ADC_Init 1 */

  /** Configure the global features of the ADC (Clock, Resolution, Data Alignment and number of conversion)
  */
  hadc.Instance = ADC1;
  hadc.Init.OversamplingMode = DISABLE;
  hadc.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV1;
  hadc.Init.Resolution = ADC_RESOLUTION_12B;
  hadc.Init.SamplingTime = ADC_SAMPLETIME_160CYCLES_5;
  hadc.Init.ScanConvMode = ADC_SCAN_DIRECTION_FORWARD;
  hadc.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc.Init.ContinuousConvMode = DISABLE;
  hadc.Init.DiscontinuousConvMode = DISABLE;
  hadc.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc.Init.ExternalTrigConv = ADC_SOFTWARE_START;
  hadc.Init.DMAContinuousRequests = DISABLE;
  hadc.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  hadc.Init.Overrun = ADC_OVR_DATA_PRESERVED;
  hadc.Init.LowPowerAutoWait = DISABLE;
  hadc.Init.LowPowerFrequencyMode = ENABLE;
  hadc.Init.LowPowerAutoPowerOff = DISABLE;
  if (HAL_ADC_Init(&hadc) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure for the selected ADC regular channel to be converted.
  */
  sConfig.Channel = ADC_CHANNEL_1;
  sConfig.Rank = ADC_RANK_CHANNEL_NUMBER;
  if (HAL_ADC_ConfigChannel(&hadc, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN ADC_Init 2 */

  /* USER CODE END ADC_Init 2 */

}

/**
  * @brief CRC Initialization Function
  * @param None
  * @retval None
  */
static void MX_CRC_Init(void)
{

  /* USER CODE BEGIN CRC_Init 0 */

  /* USER CODE END CRC_Init 0 */

  /* USER CODE BEGIN CRC_Init 1 */

  /* USER CODE END CRC_Init 1 */
  hcrc.Instance = CRC;
  hcrc.Init.DefaultPolynomialUse = DEFAULT_POLYNOMIAL_ENABLE;
  hcrc.Init.DefaultInitValueUse = DEFAULT_INIT_VALUE_ENABLE;
  hcrc.Init.InputDataInversionMode = CRC_INPUTDATA_INVERSION_NONE;
  hcrc.Init.OutputDataInversionMode = CRC_OUTPUTDATA_INVERSION_DISABLE;
  hcrc.InputDataFormat = CRC_INPUTDATA_FORMAT_BYTES;
  if (HAL_CRC_Init(&hcrc) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN CRC_Init 2 */

  /* USER CODE END CRC_Init 2 */

}

/**
  * @brief I2C1 Initialization Function (eRTC RV-3032, V0.4 board)
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{
  hi2c1.Instance = I2C1;
  hi2c1.Init.Timing = 0x00000708; //PCLK1-2Mhz. 708:100Khz (timing aligned with I2C2/3)
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c1, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c1, 0) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2C2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C2_Init(void)
{

  /* USER CODE BEGIN I2C2_Init 0 */

  /* USER CODE END I2C2_Init 0 */

  /* USER CODE BEGIN I2C2_Init 1 */

  /* USER CODE END I2C2_Init 1 */
  hi2c2.Instance = I2C2;
  hi2c2.Init.Timing = 0x00000708; //PCLK1-2Mhz. 708:100Khz
  hi2c2.Init.OwnAddress1 = 0;
  hi2c2.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c2.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c2.Init.OwnAddress2 = 0;
  hi2c2.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
  hi2c2.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c2.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c2) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Analogue filter
  */
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c2, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Digital filter
  */
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c2, 0) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C2_Init 2 */

  /* USER CODE END I2C2_Init 2 */

}

/**
  * @brief I2C3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C3_Init(void)
{

  /* USER CODE BEGIN I2C3_Init 0 */

  /* USER CODE END I2C3_Init 0 */

  /* USER CODE BEGIN I2C3_Init 1 */

  /* USER CODE END I2C3_Init 1 */
  hi2c3.Instance = I2C3;
  hi2c3.Init.Timing = 0x00000708; //PCLK1-2Mhz. 708:100Khz
  hi2c3.Init.OwnAddress1 = 0;
  hi2c3.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c3.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c3.Init.OwnAddress2 = 0;
  hi2c3.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
  hi2c3.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c3.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c3) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Analogue filter
  */
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c3, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Digital filter
  */
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c3, 0) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C3_Init 2 */

  /* USER CODE END I2C3_Init 2 */

}

#if 0 //no use
#if 0 //optimize for del
static void disable_lptim_wakeup(void)
{
    __HAL_LPTIM_WAKEUPTIMER_EXTI_DISABLE_IT();
}
#endif

#if 0 //optimize for del
static void enable_lptim_wakeup(void)
{
    __HAL_LPTIM_WAKEUPTIMER_EXTI_ENABLE_IT();
}
#endif

#define LPTIM1_ARR  (1023U)   // 32.768kHz / 32 / 1024 = 1Hz

/**
 * @brief  Start LPTIM1
 */
void LPTIM1_Start(void)
{
    if (HAL_LPTIM_GetState(&hlptim1) != HAL_LPTIM_STATE_READY)
    {
        HAL_LPTIM_Counter_Stop_IT(&hlptim1);
    }

    if (HAL_LPTIM_Counter_Start_IT(&hlptim1, APP_SYSTEM_LPTIM1_ARR) != HAL_OK)
    {
        Error_Handler();
    }
}

/**
 * @brief  Stop LPTIM1 
 */
void LPTIM1_Stop(void)
{
    if (HAL_LPTIM_Counter_Stop_IT(&hlptim1) != HAL_OK)
    {
        Error_Handler();
    }
}

/**
  * @brief LPTIM1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_LPTIM1_Init(void)
{

  /* USER CODE BEGIN LPTIM1_Init 0 */

  /* USER CODE END LPTIM1_Init 0 */

  /* USER CODE BEGIN LPTIM1_Init 1 */

  /* USER CODE END LPTIM1_Init 1 */
  hlptim1.Instance = LPTIM1;
  hlptim1.Init.Clock.Source = LPTIM_CLOCKSOURCE_APBCLOCK_LPOSC;
  hlptim1.Init.Clock.Prescaler = APP_SYSTEM_LPTIM1_PRESCALER;
  hlptim1.Init.Trigger.Source = LPTIM_TRIGSOURCE_SOFTWARE;
  hlptim1.Init.OutputPolarity = LPTIM_OUTPUTPOLARITY_HIGH;
  hlptim1.Init.UpdateMode      = LPTIM_UPDATE_IMMEDIATE;
  hlptim1.Init.CounterSource = LPTIM_COUNTERSOURCE_INTERNAL;
  if (HAL_LPTIM_Init(&hlptim1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN LPTIM1_Init 2 */

  /* USER CODE END LPTIM1_Init 2 */

}
#endif

/**
  * @brief LPUART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_LPUART1_UART_Init(void)
{

  /* USER CODE BEGIN LPUART1_Init 0 */

  /* USER CODE END LPUART1_Init 0 */

  /* USER CODE BEGIN LPUART1_Init 1 */

  /* USER CODE END LPUART1_Init 1 */
  hlpuart1.Instance = LPUART1;
  hlpuart1.Init.BaudRate = 9600;
  hlpuart1.Init.WordLength = UART_WORDLENGTH_8B;
  hlpuart1.Init.StopBits = UART_STOPBITS_1;
  hlpuart1.Init.Parity = UART_PARITY_NONE;
  hlpuart1.Init.Mode = UART_MODE_TX_RX;
  hlpuart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  hlpuart1.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  hlpuart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&hlpuart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN LPUART1_Init 2 */

  // wait stable condition. if not, received first byte is gabage data.
  {
    /* 핀 안정화 대기 */
    HAL_Delay(10);

    /* 모든 에러 플래그 클리어 */
    __HAL_UART_CLEAR_FLAG(&hlpuart1, UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);

    /* 수신 버퍼 강제 플러시 */
    __HAL_UART_SEND_REQ(&hlpuart1, UART_RXDATA_FLUSH_REQUEST);

    /* IDLE 플래그 클리어 */
    __HAL_UART_CLEAR_IDLEFLAG(&hlpuart1);

    /* 최종 안정화 */
    HAL_Delay(5);
  }

  /* USER CODE END LPUART1_Init 2 */

}

/**
  * @brief USART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART1_UART_Init(void)
{

  /* USER CODE BEGIN USART1_Init 0 */

  /* USER CODE END USART1_Init 0 */

  /* USER CODE BEGIN USART1_Init 1 */

  /* USER CODE END USART1_Init 1 */
  huart1.Instance = USART1;
  huart1.Init.BaudRate = 115200;
  huart1.Init.WordLength = UART_WORDLENGTH_8B;
  huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE;
  huart1.Init.Mode = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  huart1.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart1.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART1_Init 2 */

  // wait stable condition. if not, received first byte is gabage data.
  {
    /* 핀 안정화 대기 */
    HAL_Delay(10);

    /* 모든 에러 플래그 클리어 */
    __HAL_UART_CLEAR_FLAG(&huart1, UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);

    /* 수신 버퍼 강제 플러시 */
    __HAL_UART_SEND_REQ(&huart1, UART_RXDATA_FLUSH_REQUEST);

    /* IDLE 플래그 클리어 */
    __HAL_UART_CLEAR_IDLEFLAG(&huart1);

    /* 최종 안정화 */
    HAL_Delay(5);
  }

  /* USER CODE END USART1_Init 2 */

}

/**
  * @brief USART2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{

  /* USER CODE BEGIN USART2_Init 0 */

  /* USER CODE END USART2_Init 0 */

  /* USER CODE BEGIN USART2_Init 1 */

  /* USER CODE END USART2_Init 1 */
  huart2.Instance = USART2;
  huart2.Init.BaudRate = APP_METER_BAUDRATE;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  huart2.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart2.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART2_Init 2 */

  // wait stable condition. if not, received first byte is gabage data.
  {
    /* 핀 안정화 대기 */
    HAL_Delay(10);

    /* 모든 에러 플래그 클리어 */
    __HAL_UART_CLEAR_FLAG(&huart2, UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);

    /* 수신 버퍼 강제 플러시 */
    __HAL_UART_SEND_REQ(&huart2, UART_RXDATA_FLUSH_REQUEST);

    /* IDLE 플래그 클리어 */
    __HAL_UART_CLEAR_IDLEFLAG(&huart2);

    /* 최종 안정화 */
    HAL_Delay(5);
  }

  /* USER CODE END USART2_Init 2 */

}

/**
 * @brief RTC Initialization Function
 * @param None
 * @retval None
 */
static void MX_RTC_Init(void)
{

  /* USER CODE BEGIN RTC_Init 0 */

  /* USER CODE END RTC_Init 0 */

  /* USER CODE BEGIN RTC_Init 1 */

  /* USER CODE END RTC_Init 1 */

  /** Initialize RTC Only
  */
  hrtc.Instance = RTC;
  hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
  {
    uint8_t isLse = (App_ClockGetActiveRtcSource() == APP_RTC_CLOCK_SOURCE_LSE) ? APP_TRUE : APP_FALSE;
    hrtc.Init.AsynchPrediv = isLse ? APP_RTC_LSE_ASYNC_PREDIV : APP_RTC_LSI_ASYNC_PREDIV;
    hrtc.Init.SynchPrediv = isLse ? APP_RTC_LSE_SYNC_PREDIV : APP_RTC_LSI_SYNC_PREDIV;
  }
  hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
  hrtc.Init.OutPutRemap = RTC_OUTPUT_REMAP_NONE;
  hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
  hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;
  if (HAL_RTC_Init(&hrtc) != HAL_OK)
  {
    Error_Handler();
  }

#if 0
  /** Enable the WakeUp
  */
  if (HAL_RTCEx_SetWakeUpTimer_IT(&hrtc, 0, RTC_WAKEUPCLOCK_RTCCLK_DIV16) != HAL_OK)
  {
    Error_Handler();
  }
#endif  
  /* USER CODE BEGIN RTC_Init 2 */


  /* USER CODE END RTC_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOH_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(NBIoT_EN_GPIO_Port, NBIoT_EN_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(NBIoT_RST_GPIO_Port, NBIoT_RST_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(Charge_BOOT0_GPIO_Port, Charge_BOOT0_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(WD_FEED_GPIO_Port, WD_FEED_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(Meter_UART_Loop_GPIO_Port, Meter_UART_Loop_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pins : NBIoT_EN_Pin NBIoT_RST_Pin */
  GPIO_InitStruct.Pin = NBIoT_EN_Pin|NBIoT_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

  /*Configure GPIO pins : Piezo_PWM_Pin */
  GPIO_InitStruct.Pin = Piezo_PWM_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(Piezo_PWM_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : WD_FEED_Pin */
  GPIO_InitStruct.Pin = WD_FEED_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(WD_FEED_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : eRTC_INT_Pin */
  GPIO_InitStruct.Pin = eRTC_INT_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING; /* RTC_INT: INT low pulse on event */
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(eRTC_INT_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : NFC_ED_Pin */
  GPIO_InitStruct.Pin = NFC_ED_Pin; //actvie low
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(NFC_ED_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : Charge_BOOT0_Pin */
  GPIO_InitStruct.Pin = Charge_BOOT0_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(Charge_BOOT0_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : Meter_UART_Loop_Pin */
  GPIO_InitStruct.Pin = Meter_UART_Loop_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(Meter_UART_Loop_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  //Booting Buzzer
  {
    uint8_t index;

    for (index = 0u; index < 2; index++)
    {
      HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_SET);
      HAL_Delay(80);
      HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_RESET);
      HAL_Delay(50);
    }
  }

  /* USER CODE END MX_GPIO_Init_2 */
}

/* ============================================================
 * WWDG 초기화 (EWI 활성화)
 * ============================================================ */
static void MX_WWDG_Init(void)
{
    __HAL_RCC_WWDG_CLK_ENABLE();

    hwwdg.Instance       = WWDG;
    hwwdg.Init.Prescaler = WWDG_PRESCALER_8;
    hwwdg.Init.Window    = 0x7F;
    hwwdg.Init.Counter   = 0x7F;
    hwwdg.Init.EWIMode   = WWDG_EWI_ENABLE;   /* ← EWI 활성화 */

    /* WWDG IRQ 설정 (NVIC) */
    HAL_NVIC_SetPriority(WWDG_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(WWDG_IRQn);

    if (HAL_WWDG_Init(&hwwdg) != HAL_OK)
    {
        Error_Handler();
    }
}
void HAL_WWDG_EarlyWakeupCallback(WWDG_HandleTypeDef *hwwdg_handle)
{
    if (g_wwdg_main_loop_alive)
    {
        /* 메인 루프가 정상 → 카운터 리셋 후 Refresh */
        g_wwdg_main_loop_alive = 0;
        g_wwdg_ewi_count       = 0;     /* ← 여기서 초기화! */
        HAL_WWDG_Refresh(hwwdg_handle);
    }
    else if (g_wwdg_ewi_count < EWI_MAX_COUNT)
    {
        /* 메인 루프 hang 상태지만 아직 유예 기간 → Refresh로 버티기 */
        g_wwdg_ewi_count++;
        HAL_WWDG_Refresh(hwwdg_handle);
    }
    else
    {
        /* 비상 처리 (백업 RAM 저장 등) */
        /* Refresh 하지 않음 → 1 tick 후 리셋 */
        /* 디버그 정보 저장 (백업 레지스터는 1µs 내 가능) */
        //HAL_PWR_EnableBkUpAccess();
        /* Defensive: ensure backup domain write access */
        PWR->CR |= PWR_CR_DBP;
        RTC->BKP0R = WWDG_RESET_MAGIC; /* 리셋 원인 표식 */
        RTC->BKP1R = 0x12345678; // some_critical_data;
        RTC->BKP2R = 0x00020002; // some_critical_data;
        RTC->BKP3R = 0x00030003; // some_critical_data;
        RTC->BKP4R = 0x00040004; // some_critical_data;

        /* Refresh 하지 않음 → 잠시 후 자연스럽게 리셋 */
        /* HAL_WWDG_Refresh()를 호출하지 않음 */

        UNUSED(hwwdg_handle);
    }
}
void APP_WWDGFeed(void)
{
  g_wwdg_main_loop_alive = 1;
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  App_ErrorRecord(APP_STATUS_FATAL, __FILE__, __LINE__);
  App_ErrorTrap();
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
