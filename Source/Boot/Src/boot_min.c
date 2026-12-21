/* ============================================================================
 *  boot_min.c  -  4KB 최소 부트로더 (STM32L073RZTx, WRP 4KB 섹터 대응)
 *
 *  [ 위치 ]  FLASH 0x08000000 ~ 0x08000FFF (4KB, BOOT_4K.ld)
 *  [ 역할 ]  1) 0x20004FFC 갱신 요청 플래그 확인 -> ROM 부트로더(0x1FF00000) 진입
 *            2) 앱 이미지 헤더(매직/크기/CRC) 검증 -> 정상이면 앱 점프
 *            3) 검증 실패 시에도 ROM 부트로더로 진입해 재기록 가능 상태 유지
 *            4) 부저(PA7 피에조) 알림: 정상 진입 1회 / 폴백(ROM 진입) 3회
 *
 *  [ 원칙 ]
 *   - 플래시 쓰기/소거 없음. 주변장치 초기화 없음(HAL 미사용, CMSIS 레지스터만).
 *   - SystemInit(startup 이 호출) 이후 MSI 2.097MHz 기본 클럭 그대로 동작.
 *   - 시작 시 외부 워치독(TPL5010) DONE 을 1회 피드한다. 주기 피드는 앱 담당.
 *   - 부트로더와 앱이 RAM 최상단 16B 를 공유한다:
 *        0x20004FF0 .. 0x20004FFF  (앱/부트 공통 _estack = 0x20004FF0)
 *        0x20004FFC  BL_REQ 플래그 (매직 0xB007B007 기록 시 갱신 모드)
 *
 *  [ CRC ]  post_build_crc.py / boot_crc.c 와 동일 계열: CRC-32/MPEG-2
 *           poly 0x04C11DB7, init 0xFFFFFFFF, 반전 없음, xorout 없음.
 *           하드웨어 CRC 로 4바이트 워드를 MSB-first 로 밀어 넣고,
 *           4의 배수가 아닌 꼬리 바이트는 같은 상태에서 비트 단위로 이어 계산한다.
 *           CRC 필드(헤더 +0x08)는 0x00000000 으로 치환해 계산한다.
 *
 *  [ 주의 ] 이 파일은 Bootloader 구성에서만 컴파일된다. 같은 폴더의
 *           boot_main.c / boot_info.c / boot_udp_dl.c / boot_slot.c / boot_crc.c
 *           는 .cproject 의 Bootloader 구성에서 제외된다(HAL 의존).
 * ==========================================================================*/

#include "stm32l0xx.h"

/* ------------------------------------------------------------------ 상수 */
#define APP_BASE              (0x08001000u)  /* 부트로더 4KB 뒤 */
#define APP_HDR_OFF           (0x000000C0u)  /* 벡터 테이블 48워드 = 0xC0 */
#define APP_HDR_WORDS         (8u)           /* BootImageHeader_t = 32B */
#define APP_HDR_SIZE          (APP_HDR_WORDS * 4u)
#define APP_HDR_MAGIC         (0xDEADC0DEu)
#define APP_CRC_FIELD_OFF     (APP_HDR_OFF + 0x08u)          /* firmwareCRC */
#define APP_SIZE_MIN          (APP_HDR_OFF + APP_HDR_SIZE)   /* 0xE0 */

#define FLASH_BASE_ADDR       (0x08000000u)
#define FLASHSIZE_REG_ADDR    (0x1FF8007Cu)  /* 공장 기록 Flash 크기(KB) */
#define ROM_BOOTLOADER_ADDR   (0x1FF00000u)  /* 시스템 메모리 부트로더 */

#define BL_REQ_ADDR           (0x20004FFCu)  /* RAM 최상단 마지막 워드 */
#define BL_REQ_MAGIC          (0xB007B007u)

/* 외부 워치독 TPL5010 DONE (앱과 동일 핀: PB5) */
#ifndef RCC_IOPENR_GPIOBEN
#define RCC_IOPENR_GPIOBEN    (1u << 1)
#endif
#define EWD_GPIO_PORT  GPIOB
#define EWD_PIN        (5u)

#define SRAM_START_ADDR       (0x20000000u)
#define SRAM_END_ADDR         (0x20005000u)  /* 20KB */

#define CRC_POLY_MPEG2        (0x04C11DB7u)

/* 부저(피에조) PA7 - 앱과 동일 핀/극성 (main.h Piezo_PWM_Pin / GPIOA) */
#ifndef RCC_IOPENR_GPIOAEN
#define RCC_IOPENR_GPIOAEN    (1u << 0)
#endif
#define PIEZO_PORT            GPIOA
#define PIEZO_PIN             (7u)

/* 부팅 알림음 정책.
 * BOOT_BEEP_ON_ENTRY = 1 이면 정상 부팅에도 1회 짧게 울린다(앱 부팅음과 구분되는 짧은
 * '삑' 1회). 0 이면 폴백(ROM 진입)에서만 울린다. */
#define BOOT_BEEP_ON_ENTRY    (1u)
#define BOOT_BEEP_ON_MS       (40u)
#define BOOT_BEEP_OFF_MS      (0u)
#define BOOT_FAIL_BEEP_CNT    (3u)
#define BOOT_FAIL_BEEP_ON_MS  (120u)
#define BOOT_FAIL_BEEP_OFF_MS (80u)

typedef struct
{
    uint32_t magicNumber;
    uint32_t firmwareSize;
    uint32_t firmwareCRC;
    uint32_t versionMajor;
    uint32_t versionMinor;
    uint32_t versionPatch;
    uint32_t reserved[2];
} BootImageHeader_t;

typedef void (*BootEntry_t)(void);

/* ------------------------------------------------------- Flash 실제 끝 주소 */
/* 128K/192K 두 부품을 같은 바이너리로 커버하기 위해 공장 기록값을 읽는다.
 * 값이 비정상이면 RZT 최대치(192K)로 간주한다. */
static uint32_t FlashEndAddress(void)
{
    uint32_t kb = (uint32_t)(*(volatile uint16_t *)FLASHSIZE_REG_ADDR);

    if ((kb < 64u) || (kb > 512u))
    {
        kb = 192u;
    }

    return FLASH_BASE_ADDR + (kb * 1024u);
}

/* --------------------------------------------------- 외부 워치독 1회 피드 */
/* TPL5010(REXT=150k, tIP~5400s) DONE(PB5) 은 상승 에지에서 내부 타이머를 리셋한다.
 * 이 부트로더는 4KB 예산상 주기 피드를 하지 않는다. 시작 시 1회만 먹이고 이후는
 * 앱이 담당한다(APP_RTC_WAKEUP_PERIOD_MS = 1h 마다 APP_FSM_STATE_WATCHDOG_FEED).
 * 1h < tIP 90min 이므로 부트 구간 1회로 충분하다.
 * HAL 미사용: GPIOB 클럭/MODER 를 CMSIS 레지스터로 직접 설정한다.
 * 리셋 직후 MODER 기본값이 아날로그라, 설정하지 않으면 펄스가 나가지 않는다. */
static void BootFeedExternalWatchdog(void)
{
    uint32_t i;

    RCC->IOPENR |= RCC_IOPENR_GPIOBEN;

    EWD_GPIO_PORT->MODER    = (EWD_GPIO_PORT->MODER    & ~(3u << (EWD_PIN * 2u)))
                            | (1u << (EWD_PIN * 2u));          /* 01 = 출력 */
    EWD_GPIO_PORT->OTYPER  &= ~(1u << EWD_PIN);                /* push-pull */
    EWD_GPIO_PORT->OSPEEDR &= ~(3u << (EWD_PIN * 2u));         /* low speed */
    EWD_GPIO_PORT->PUPDR    = (EWD_GPIO_PORT->PUPDR    & ~(3u << (EWD_PIN * 2u)))
                            | (1u << (EWD_PIN * 2u));          /* pull-up */

    /* DONE 최소 펄스 100ns. MSI 2.097MHz 에서 NOP 64회 = 약 30us (충분한 여유) */
    EWD_GPIO_PORT->BSRR = (1u << EWD_PIN);
    for (i = 0u; i < 64u; i++)
    {
        __NOP();
    }
    EWD_GPIO_PORT->BSRR = (1u << (EWD_PIN + 16u));
}

/* --------------------------------------------------------- ms 지연 / 부저 */
/* 리셋 직후 HCLK = MSI 2.097MHz(SysTick CLKSOURCE=1 이면 HCLK). HAL 미사용이므로
 * SysTick 을 1ms 주기로 돌려 COUNTFLAG 를 폴링한다. 인터럽트는 쓰지 않는다
 * (1ms 마다 LOAD 2096 카운트, 24bit 이므로 문제 없다).
 * 이 함수가 끝나면 SysTick 은 꺼 둔다 - 앱이 자기 SysTick 을 다시 설정한다. */
static void BootDelayMs(uint32_t ms)
{
    SysTick->CTRL = 0u;
    SysTick->LOAD = 2097u - 1u;                 /* 2.097MHz / 1000 */
    SysTick->VAL  = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

    while (ms != 0u)
    {
        while ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) == 0u)
        {
        }
        ms--;
    }

    SysTick->CTRL = 0u;
}

/* 앱의 App_BuzzerBeep 과 같은 구동 방식(능동 부저): high = 울림.
 * 부트로더에는 EEPROM 설정을 읽을 수단이 없으므로 부저 on/off 는 컴파일 상수다.
 * 종료 시 ODR 을 low 로 두어 앱 초기화 전까지 조용하다. */
static void BootBeepPiezo(uint8_t count, uint32_t onMs, uint32_t offMs)
{
    if (count == 0u)
    {
        return;
    }

    RCC->IOPENR |= RCC_IOPENR_GPIOAEN;

    PIEZO_PORT->MODER   = (PIEZO_PORT->MODER   & ~(3u << (PIEZO_PIN * 2u)))
                        | (1u << (PIEZO_PIN * 2u));           /* 01 = 출력 */
    PIEZO_PORT->OTYPER &= ~(1u << PIEZO_PIN);                 /* push-pull */
    PIEZO_PORT->OSPEEDR &= ~(3u << (PIEZO_PIN * 2u));         /* low speed */
    PIEZO_PORT->PUPDR  &= ~(3u << (PIEZO_PIN * 2u));          /* no pull */

    while (count != 0u)
    {
        PIEZO_PORT->BSRR = (1u << PIEZO_PIN);
        BootDelayMs(onMs);
        PIEZO_PORT->BSRR = (1u << (PIEZO_PIN + 16u));
        if (offMs != 0u)
        {
            BootDelayMs(offMs);
        }
        count--;
    }
}

/* ------------------------------------------------------- ROM 부트로더 진입 */
/* AN2606 권고: RCC 를 리셋 상태(HSI16)로 되돌리고 인터럽트를 모두 끈 뒤 점프.
 * 점프 후 ROM 코드가 플래시를 직접 제어하므로 주변장치/클럭은 남기지 않는다. */
static void __attribute__((noreturn)) BootEnterRomBootloader(void)
{
    uint32_t sp;
    uint32_t pc;

    __disable_irq();

    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL  = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;

    NVIC->ICER[0] = 0xFFFFFFFFu;
    NVIC->ICPR[0] = 0xFFFFFFFFu;

    /* HSI16 켜고 대기 */
    RCC->CR |= RCC_CR_HSION;
    while ((RCC->CR & RCC_CR_HSIRDY) == 0u)
    {
    }

    /* SYSCLK = HSI16, PLL/분주비 초기화 */
    RCC->CFGR = 0x00000000u;
    while ((RCC->CFGR & RCC_CFGR_SWS) != 0u)
    {
    }

    RCC->CR &= ~(RCC_CR_PLLON | RCC_CR_CSSON | RCC_CR_HSEON);
    RCC->CSR |= RCC_CSR_RMVF;

    /* 주변장치 클럭 전부 차단 (ROM 부트로더가 필요한 것만 다시 켠다) */
    RCC->IOPENR  = 0x00000000u;
    RCC->AHBENR  = 0x00000000u;
    RCC->APB2ENR = 0x00000000u;
    RCC->APB1ENR = 0x00000000u;

    sp = *(volatile uint32_t *)(ROM_BOOTLOADER_ADDR + 0u);
    pc = *(volatile uint32_t *)(ROM_BOOTLOADER_ADDR + 4u);

    SCB->VTOR = ROM_BOOTLOADER_ADDR;
    __DSB();
    __ISB();

    __set_MSP(sp);
    ((BootEntry_t)pc)();

    while (1)   /* 도달 불가 */
    {
    }
}

/* ------------------------------------------------------------------ 앱 점프 */
static void __attribute__((noreturn)) BootJumpToApp(uint32_t baseAddress)
{
    uint32_t sp = *(volatile uint32_t *)(baseAddress + 0u);
    uint32_t pc = *(volatile uint32_t *)(baseAddress + 4u);

    __disable_irq();

    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL  = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;

    NVIC->ICER[0] = 0xFFFFFFFFu;
    NVIC->ICPR[0] = 0xFFFFFFFFu;

    RCC->AHBENR &= ~RCC_AHBENR_CRCEN;   /* 부트로더가 켠 CRC 클럭 반납 */

    SCB->VTOR = baseAddress;
    __DSB();
    __ISB();

    __set_MSP(sp);
    __set_PRIMASK(0u);
    ((BootEntry_t)pc)();

    while (1)   /* 도달 불가 */
    {
    }
}

/* -------------------------------------------------------------- 이미지 CRC */
/* base 부터 sizeBytes 를 CRC-32/MPEG-2 로 계산. CRC 필드 4바이트는 0 치환. */
static uint32_t BootCalcImageCrc(uint32_t baseAddress, uint32_t sizeBytes)
{
    const uint32_t *pWord = (const uint32_t *)baseAddress;
    uint32_t        words = sizeBytes >> 2;
    uint32_t        skip  = (APP_CRC_FIELD_OFF >> 2);
    uint32_t        i;
    uint32_t        crc;

    RCC->AHBENR |= RCC_AHBENR_CRCEN;   /* HAL 미사용: CMSIS 레지스터 직접 제어 */

    /* RESET 비트는 DR 을 INIT 값(또는 0xFFFFFFFF)으로 되돌린다.
     * 어느 쪽이든 결과가 같도록 INIT 을 0xFFFFFFFF 로 명시한다. */
    CRC->INIT = 0xFFFFFFFFu;
    CRC->POL  = CRC_POLY_MPEG2;
    CRC->CR   = CRC_CR_RESET;

    for (i = 0u; i < words; i++)
    {
        /* 워드 단위로 MSB-first 투입 = 바이트 스트림과 동일 */
        CRC->DR = (i == skip) ? 0x00000000u : __REV(pWord[i]);  /* 메모리 바이트 순서 유지 */
    }

    crc = CRC->DR;

    /* 4의 배수가 아닌 꼬리는 현재 CRC 상태에서 비트 단위로 이어 계산 */
    if ((sizeBytes & 3u) != 0u)
    {
        const uint8_t *pTail = (const uint8_t *)(baseAddress + (words << 2));
        uint32_t       tail  = (sizeBytes & 3u);
        uint32_t       b;
        uint32_t       bit;

        for (b = 0u; b < tail; b++)
        {
            crc ^= ((uint32_t)pTail[b] << 24);
            for (bit = 0u; bit < 8u; bit++)
            {
                crc = ((crc & 0x80000000u) != 0u) ? ((crc << 1) ^ CRC_POLY_MPEG2)
                                                  : (crc << 1);
            }
        }
    }

    return crc;
}

/* ------------------------------------------------------------ 이미지 검증 */
/* 1 = 유효, 0 = 무효. 실패 사유 코드는 남기지 않는다(출력 수단 없음). */
static uint32_t BootIsAppValid(uint32_t baseAddress)
{
    const BootImageHeader_t *pHeader =
        (const BootImageHeader_t *)(baseAddress + APP_HDR_OFF);
    uint32_t sp         = *(volatile uint32_t *)(baseAddress + 0u);
    uint32_t resetEntry = *(volatile uint32_t *)(baseAddress + 4u);
    uint32_t flashEnd   = FlashEndAddress();
    uint32_t maxSize;

    /* 스택 포인터는 SRAM 안, 리셋 벡터는 앱 영역 안이어야 한다 */
    if ((sp <= SRAM_START_ADDR) || (sp > SRAM_END_ADDR))
    {
        return 0u;
    }

    /* 매직/크기 선검사: 손상된 크기로 Flash 밖을 읽지 않도록 먼저 막는다 */
    if (pHeader->magicNumber != APP_HDR_MAGIC)
    {
        return 0u;
    }

    if (baseAddress >= flashEnd)
    {
        return 0u;
    }

    maxSize = flashEnd - baseAddress;

    if ((pHeader->firmwareSize < APP_SIZE_MIN) ||
        (pHeader->firmwareSize > maxSize))
    {
        return 0u;
    }

    if ((resetEntry < baseAddress) ||
        (resetEntry >= (baseAddress + pHeader->firmwareSize)))
    {
        return 0u;
    }

    if (BootCalcImageCrc(baseAddress, pHeader->firmwareSize) != pHeader->firmwareCRC)
    {
        return 0u;
    }

    return 1u;
}

/* --------------------------------------------------------------------- main */
int main(void)
{
    /* 0) 외부 워치독 1회 피드: 이후 주기 피드는 앱이 1시간마다 수행 */
    BootFeedExternalWatchdog();

    /* 1) 갱신 요청 플래그: 앱이 0x20004FFC 에 매직을 쓰고 리셋하면 ROM 으로
     *    (앱이 없으므로 부트로더가 폴백음을 낸다) */
    if (*(volatile uint32_t *)BL_REQ_ADDR == BL_REQ_MAGIC)
    {
        *(volatile uint32_t *)BL_REQ_ADDR = 0x00000000u;   /* 1회성 소비 */
        BootBeepPiezo(BOOT_FAIL_BEEP_CNT, BOOT_FAIL_BEEP_ON_MS, BOOT_FAIL_BEEP_OFF_MS);
        BootEnterRomBootloader();
    }

    /* 2) 앱 검증 실패 시에도 ROM 으로: 재기록 가능한 상태를 유지한다 */
    if (BootIsAppValid(APP_BASE) == 0u)
    {
        BootBeepPiezo(BOOT_FAIL_BEEP_CNT, BOOT_FAIL_BEEP_ON_MS, BOOT_FAIL_BEEP_OFF_MS);
        BootEnterRomBootloader();
    }

#if (BOOT_BEEP_ON_ENTRY != 0u)
    /* 3) 정상 진입 알림: 앱 부팅음(80ms x2)과 구분되는 짧은 1회 */
    BootBeepPiezo(1u, BOOT_BEEP_ON_MS, BOOT_BEEP_OFF_MS);
#endif

    /* 4) 정상: 앱으로 점프 */
    BootJumpToApp(APP_BASE);
}

/* --------------------------------------------------------------- SystemInit */
/* startup_stm32l073rztx.s 의 Reset_Handler 가 bl SystemInit 을 호출한다.
 * Core/Src 는 Bootloader 구성에서 제외되어 있으므로(HAL 의존) 여기서 제공한다.
 *
 * 프로젝트의 Core/Src/system_stm32l0xx.c:153 SystemInit 은 USER_VECT_TAB_ADDRESS 가
 * 정의된 경우에만 VTOR 을 건드리고, 그 매크로는 :84 에서 주석 처리되어 있다.
 * 즉 원본도 사실상 빈 함수다. 여기서는 벡터 테이블 위치만 부트로더 시작점으로
 * 명시해 둔다(리셋 직후 VTOR=0 은 부트 모드에 따라 시스템 메모리를 가리킬 수 있다).
 * 클럭은 리셋 기본값(MSI 2.097MHz)을 그대로 쓴다 — 이 부트로더는 타이밍이 필요 없다. */
void SystemInit(void)
{
    SCB->VTOR = FLASH_BASE_ADDR;
}

/* --------------------------------------------------------- 폴트 시 복구 경로 */
/* Flash 이상/미정의 상태로 폴트가 나면 무한 루프 대신 ROM 부트로더로 넘긴다. */
void HardFault_Handler(void)
{
    BootEnterRomBootloader();
}

void NMI_Handler(void)
{
    BootEnterRomBootloader();
}
