/* [FW-UPD 2026-12-17] 최소 부트로더 링커 - BOOT 4K @ 0x08000000
 *
 *  구성 A(4KB 최소 부트로더) 전용. STM32L0 의 WRP 는 4KB 섹터 단위이므로
 *  부트로더 크기를 4KB 경계에 맞춘다.
 *  역할: 앱 이미지 CRC 검증 -> 업데이트 요청 확인 -> ROM 부트로더 진입 또는 앱 점프.
 *  플래시에 쓰지 않고, 주변장치 초기화도 하지 않는다(DeInit 불필요).
 *
 *  RAM 최상단 16B(0x20004FF0~0x20004FFF)는 부트로더-앱 공유 플래그 영역으로 비워 둔다.
 *    BL_REQ_ADDR = 0x20004FFC (마지막 워드, 매직 0xB007B007)
 *    _estack     = 0x20004FF0 (그 아래에서 스택 시작 -> 플래그와 12B 간격)
 *  앱 링커(APP_SLOT_*.ld)와 STM32L073RZTX_FLASH.ld 도 _estack 을 0x20004FF0 으로 통일한다.
 *
 *  [ 미구현 ] Boot/Src 의 boot_info.c / boot_udp_dl.c 는 HAL + 플래시 저장 + UDP FOTA 로
 *  약 686줄이다. 4KB 예산에는 boot_slot.c + boot_crc.c + 최소 main + startup + HW CRC 만
 *  넣는다. APP_SUPPORT_FOTA/DFOTA 는 0 이므로 UDP 경로는 제외 대상이다.
 */
ENTRY(Reset_Handler)

_estack = 0x20004FF0;
_Min_Heap_Size = 0x0;
_Min_Stack_Size = 0x200;

MEMORY
{
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 20K
  FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 4K
}

SECTIONS
{
  .isr_vector : { . = ALIGN(4); KEEP(*(.isr_vector)) . = ALIGN(4); } > FLASH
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

ASSERT(_etext <= 0x08001000, "bootloader exceeds 4KB WRP sector")

