/* ============================================================================
 *  app_image_header.h  -  앱 이미지 헤더(부트로더 CRC 검증용) 레이아웃 정의
 *
 *  [ 배경 ] 이 정의는 원래 Boot/Inc/boot_info.h 에 있었다. 24K 부트로더를
 *  4KB boot_min 으로 교체하면서 Boot/Inc 가 삭제되어 앱이 컴파일되지 않게 됐다
 *  (main.c 가 SUPPORT_BOOTLOADER_UPDATE 구성에서 이 구조체를 인스턴스화한다).
 *
 *  [ 왜 부트로더와 따로 정의하나 ]
 *  boot_min.c 는 4KB 예산과 "HAL/프로젝트 헤더 무의존" 원칙 때문에 Core/Inc 를
 *  include 할 수 없다. 그래서 동일 구조체를 자기 파일 안에 별도로 정의한다.
 *  두 정의가 어긋나면 부트로더가 앱을 거부하므로, 아래 값을 바꿀 때는
 *  Boot/Src/boot_min.c 의 APP_HDR_OFF / APP_CRC_FIELD_OFF / APP_HDR_MAGIC 을
 *  반드시 함께 바꿔야 한다. scripts/post_build_crc.py 도 같은 레이아웃을 쓴다
 *  (매직 자동 탐색 0x40~0x200, CRC 필드 오프셋 매직+8).
 *
 *  [ 배치 ] 링커 스크립트(APP_SLOT_*.ld)가 .isr_vector 바로 뒤에 .image_header
 *  를 놓고, ADDR(.image_header) - ORIGIN(FLASH) == 0xC0 을 ASSERT 한다.
 *  벡터 테이블 48워드(0xC0)가 바뀌면 그 ASSERT 가 먼저 깨진다.
 * ==========================================================================*/
#ifndef APP_IMAGE_HEADER_H
#define APP_IMAGE_HEADER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* 앱 슬롯 시작 주소. 부트로더 4KB(0x08000000~0x08000FFF) 뒤.
 * 128KB 부품은 APP_SLOT_124K.ld, 192KB 부품은 APP_SLOT_188K.ld 가 같은 값을 쓴다. */
#define BOOT_APP_BASE_ADDR           (0x08001000u)

/* 벡터 테이블 크기. .map 의 .isr_vector = 0xC0(48워드) 실측값. */
#define BOOT_IMAGE_HEADER_OFFSET     (0x000000C0u)

/* 헤더 매직. post_build_crc.py 가 0x40~0x200 구간을 4바이트 간격으로 훑어 찾는다. */
#define BOOT_MAGIC_NUMBER            (0xDEADC0DEu)

/* -------------------------------------------------------
 * Image header (32 bytes)
 * firmwareSize / firmwareCRC 는 post_build_crc.py 가 빌드 후 기록한다.
 * ------------------------------------------------------- */
typedef struct
{
    uint32_t magicNumber;     /* +0x00  0xDEADC0DE                      */
    uint32_t firmwareSize;    /* +0x04  CRC 계산 대상 크기(바이트)       */
    uint32_t firmwareCRC;     /* +0x08  CRC32 값 (계산 시 0 치환)        */
    uint32_t versionMajor;    /* +0x0C                                   */
    uint32_t versionMinor;    /* +0x10                                   */
    uint32_t versionPatch;    /* +0x14                                   */
    uint32_t reserved[2];     /* +0x18 ~ +0x1C                           */
} BootImageHeader_t;

/* boot_min.c / post_build_crc.py 와 레이아웃이 고정되어 있으므로 컴파일 타임에 잠근다. */
typedef char BootImageHeader_SizeCheck_t[(sizeof(BootImageHeader_t) == 32u) ? 1 : -1];
typedef char BootImageHeader_CrcFieldCheck_t[
    (__builtin_offsetof(BootImageHeader_t, firmwareCRC) == 0x08u) ? 1 : -1];

#ifdef __cplusplus
}
#endif

#endif /* APP_IMAGE_HEADER_H */
