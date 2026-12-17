/* [FW-UPD 2026-12-17] 앱 슬롯 링커 - APP @ 0x08001000, LENGTH = 124K
 *
 *  부트로더 4KB(0x08000000~0x08000FFF) 뒤에 앱을 배치한다.
 *  .image_header 는 벡터 테이블(0xC0) 바로 뒤에 온다.
 *  post_build_crc.py --base 0x08001000 이 이 헤더에 firmwareSize/firmwareCRC 를 채운다.
 *  128KB MCU 전용. 0x08001000 + 124K = 0x08020000 (128KB 끝).
 *  [ 상태 ] APP_BUILD_IS_PRODUCTION=TRUE(로그 전면 차단) 빌드에서만 들어간다.
 *          STRIP_VERBOSE=TRUE/PROD=FALSE 실측 155.21KB 는 124KB 를 31.21KB 초과한다.
 *          로그 유지 결정이 나면 LENGTH 재산정 필요.
 *
 *  RAM 최상단 16B(0x20004FF0~0x20004FFF)는 부트로더-앱 공유 플래그 영역으로 비워 둔다.
 *    BL_REQ_ADDR = 0x20004FFC (마지막 워드, 매직 0xB007B007)
 *    _estack     = 0x20004FF0 (그 아래에서 스택 시작 -> 플래그와 12B 간격)
 *  STM32L073RZTX_FLASH.ld 도 _estack 을 0x20004FF0 으로 통일한다.
 */
ENTRY(Reset_Handler)

_estack = 0x20004FF0;
_Min_Heap_Size = 0x400;
_Min_Stack_Size = 0x800;

MEMORY
{
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 20K
  FLASH (rx)  : ORIGIN = 0x08001000, LENGTH = 124K
}

SECTIONS
{
  .isr_vector : { . = ALIGN(4); KEEP(*(.isr_vector)) . = ALIGN(4); } > FLASH

  .image_header :
  {
    . = ALIGN(4);
    KEEP(*(.image_header))
    . = ALIGN(4);
  } > FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text) *(.text*) *(.rodata) *(.rodata*)
    KEEP(*(.init)) KEEP(*(.fini))
    . = ALIGN(4);
    _etext = .;
  } > FLASH
  _sidata = LOADADDR(.data);
  .data : { . = ALIGN(4); _sdata = .; *(.data) *(.data*) . = ALIGN(4); _edata = .; } > RAM AT> FLASH
  .bss  : { . = ALIGN(4); _sbss = .; *(.bss) *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
  ._user_heap_stack : { . = ALIGN(8); end = .; _end = end; . = . + _Min_Heap_Size; . = . + _Min_Stack_Size; } > RAM
}

ASSERT(ADDR(.image_header) - ORIGIN(FLASH) == 0xC0, "image_header must land at app_base+0xC0 (vector table must be 0xC0)")

