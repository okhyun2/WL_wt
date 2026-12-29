#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
WL_wt 계량기 UART 유지보수 도구 (현장 설치자용)
=================================================
대상 펌웨어 : WL_wt @ APP_SUPPORT_DEFAULTS
접속 경로   : 계량기 UART (USART2 / PA2 PA3) ─ USB-Serial 3.3V TTL
프로토콜    : WLWT ASCII 라인 프로토콜 (8N1 115200)
펌웨어 기록 : STM32CubeProgrammer CLI (8E1, auto-baud)

이 파일은 단일 실행 파일로 패키징되는 것을 전제로 작성되었습니다.
  빌드: pyinstaller --onefile --noconsole --name WLWT_FieldTool wlwt_field_tool.py

저작권: ACO / WL_wt 프로젝트 내부 도구
"""

import os
import sys
import re
import time
import queue
import threading
import subprocess
import platform
import glob
import json
import struct
import tempfile
import tkinter as tk
from tkinter import ttk, messagebox, filedialog
from dataclasses import dataclass, field
from typing import Optional, List, Tuple, Callable

def _settings_path() -> str:
    """앱 설정 저장 위치 (CubeProgrammer 수동 경로 등)."""
    if platform.system() == "Windows":
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
        d = os.path.join(base, "WLWT_FieldTool")
    else:
        d = os.path.join(os.path.expanduser("~"), ".config", "wlwt_field_tool")
    try:
        os.makedirs(d, exist_ok=True)
    except Exception:
        pass
    return os.path.join(d, "settings.json")


def _load_settings() -> dict:
    try:
        with open(_settings_path(), "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


def _save_settings(data: dict) -> None:
    try:
        with open(_settings_path(), "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=2)
    except Exception:
        pass


# [CLI-ONLY 2026-12-15] CLI 경로 판별.
#  STM32CubeProgrammer.exe(GUI) 가 CLI 로 채택되면 verify() 의 '--version' 실행이
#  GUI 를 띄우고 java 오류/타임아웃을 낸다. 파일 이름으로 엄격히 거른다.
CLI_NAMES = ("stm32_programmer_cli.exe", "stm32_programmer_cli")


def _is_cli_path(p) -> bool:
    try:
        return bool(p) and os.path.basename(str(p)).lower() in CLI_NAMES and os.path.isfile(p)
    except Exception:
        return False


# 창/작업표시줄 아이콘 (64x64 PNG, base64)
# exe 파일 아이콘은 빌드 시 wlwt.ico 로 지정한다(build_exe.bat / make_release.bat 참조).
_ICON_PNG_B64 = (
    "iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAKxUlEQVR4nN2bf4xcVRXHP+fe9+b3zG5/LASlrSxQ+kOoQqsL"
    "VSkUthWUQHSJP/4wwcREQUnU+AcxikYTo/6jiTFR0fiPEDCRABqo1l8RxRAwgK38UIRSbOz25+7Mm3nz3r3HP97sdrfbQpmZ"
    "ziLfZDbZefPePef7zj33nHPvERZCOh8PE7a6dnqbCDcAY4quEqie4J7XDRSmBXkReESVX0z/o/oQ3OMAk11G5/5e5t/+ZQNf"
    "8QC19ds/JMjnFS4RMah60AX3vw4hIMKMzAKPKfrtqV0P3pVdP6Zj59czyC5Uzts+YvL8QExwPepR7xTUgxgWEPa6xazMYqwg"
    "BvXpvT7mE/V/Pjg5l4SOQtkXS9aPr3BqdogN1miapIiajuL/x1CPipcgDNSlT1vx44d37XhpRmchmxtU12xdIiZ8WIy9QF2S"
    "IBIusuT9hWoiNgzVu2fUJ5unn955GMAwMSGAF7E/ERu8MZUHEAnVJYnY4AIR+xPAMzEhAjC0bvsHscE9mdkTLLKopxdKKkEY"
    "4NKJo7sf/Llw+eVBbTL/uJjgrepTD2IXW8bTC3ViAqM+/fvUSHyxqR0obEXshepT3vjKA4hVn4LYC2sHClsNyo2SOXr/are+"
    "geBFDCg3GlTHVD2LstxJFrQMHmI6gd2YUWRlFuENOMgRQZ1DXboYJAiqKLLSiFAZeHhrDD5qUN2wkdrGd+EbdcQM2gAVESqL"
    "suTNvO+l22/Alsoc/cvvUF2cHGPw894YXDOivG4DpfPXkl85SmXDJnwzgoFbwSIQIADes3T8OiQIEWDp+HWL5AwHTYAYXKtJ"
    "8bw1VC8ew8dNfNyictEllNdcuChWMNDRRARNU5Ze/X5MoYh6n+XsQZhZgfcDz7cHR4AIPm5SWHUutXe8Gxc1EGMRY/HNiOrF"
    "YxTPW4NrNQcakgxsJBGDb7dZetW12EoV9W72mnqHKRRZetX70DRFBugPBkOACL4dk3/zSoYuvQIXRfPWfTEW14yovePdFFaN"
    "4tutgTnF00+ACBIE+GbEkiveSzC8BE0Tjg881aXYao2lV16LbzaRIBgICaePABHEWLTdJj10kMKqUYbfczW+GZ0w6hNjcFHE"
    "0OYrKI6uJjl0AG23EWNPKxFSW7et/yGYMeAcLmpQHF3NkiuvobZpM7ZcQZ07uUKqiLW4Rp2pRx/m8G9/RfP5Z7GlMlgLvv8J"
    "a98JEGtxUYQtlRi5/iMsuep92HIF34xeWfkZdEgwxRKuUefwbx5g8t6fzT5TnXvl+1+rvP0kQKzF1acpnHM+Z3/yCxRGV+Pq"
    "U6hzmdmfqimrot4j1mIrNVrPP8ve73+T1r+fy1aQPpLQNwIy5aeobNjEilu/mL3BqIHY3vItdSm2VMY3I176zteoP/EotlLr"
    "Gwl9cYJisnlbWreBFZ+9HQnzuGbUs/IAYoPsWWGeFZ+9ndK6DbhGPXOOfUDvBHTW+HDkTFbcchtiA3wS901AyAj2SYzYgBW3"
    "3EY4cia+HfdldeiDBQjqUs762M2Ey8/Ax60FygtgJft0O6AYi49bhMvP4KyP3ZxVkvqQOfREgBiLi+oMXbqF2qbNpPUpxM5X"
    "3gBthSMpHE6h6XsgwVrS+hS1TZsZunQLLup9KvREgHqHyRdYds0Hshj+uDdigIaHs/L4j6/INW9elY/WVk3a8N2/OyHLKJdd"
    "8wFMvjAvp+gG3Xupmbre299JcXT1glzeAJGHdw7b5HsXlqby1jiAT1OQrz4TVe/elxQqFvxrXYOMwbeaFEdXU1n/Nqb/9ldM"
    "qdx1kNS1BQiCek9142WItehxhVUHlC361TWl6bw1vu0xiccA8qULSvVzCvi4S0tQsmCpuvGyLF7owRd0TYC6FFupUlq9Hp+0"
    "EZn/9mMPo2Xj3lQw3oHkDIQGkuxF6YbhsB17MF3ILmLwSZvS6vWdwCjtVo0uCRBB04Tc8jMJl42gSTJvSVIyxRqpzn7p51wD"
    "qCfeCF0W5EXQJCFcNkJu+ZlZdtnlktg9Ac4RLBvB5IudozPHoEBB4PlI7c7JJGc7+nsgZ/D/jlzw1yMuLHXjA2YHUUy+SLBs"
    "5NRyjJOgKwJm5n9QrWXz/wQ1fQVCgdufiaq/3p8UZnzUE1Np7jNPNWpN39tOrHaSpqBa68kP9BSrShCe1IspEAhEDvnc7qi2"
    "ooAPjOieptoZC+k5uZWODD2gSwIU6YTAqnpS7mdICAX+E2MUJS+zZ/B6gpBZgW/HnRpid3OpKwKyrVTBTR2B9JXn38zBupzM"
    "/79niEDqMhlEun5md05QFQkCkgOTuFbjlDYz+n7C0Bhcq0FyYDKrH3a5t9gDASHJwf209+9DwrBrAboePwxp799HcnB/5gcG"
    "SgAziVCDaPeTmDCXnSQdEFQ9JswR7X5ydoOlW3QfCZJZwdSjD2cp8AB3c0QMPm4x9ejDSBAuCMNfC7qX2ntMoUD03G4au57A"
    "FEvoaajaHg/1HlMs0dj1BNFzuzGFQk/V4t5emwiocuD+u7ONzQFs5ogA3mdjqvZcFeqNAO+xxTL1px7j0M4HsNXhnhKTV0O2"
    "ezTMoZ0PUH/qMWyx+zR4Bj1PXFWPLZb47513ED27C1uunRYS1KXYco3o2V389847sMVSXxxv755LFaxF2zF7v/t1ksl92HJv"
    "KeqCIVyKLVdJJvex97tfR9txtlPUh6W3P67be0y+SHv/Pl74xm3EL79IUBvOsrRehFTNss7aMPHLL/LCN26jvX9floH2yeH2"
    "d2fIWFwrIqjWOOumWxm69HJ8HHeWSTn14y/eo6qYfAGTz3P0L39g34+/Qzo9hS2Ueq4DzpO5unbbtIj07aygGINPEjRNGH7P"
    "OCPXf5j8m1eiaYqPW52lUmFOAquzfwUxBpMvIEFA/PIeJu+9kyN/3IEEISYM+7jUCqpal9ra8V0Yuw71mQR9eXbWd+Ua0wRD"
    "wwyNbWHosi0UVp2LLVey5MX7Y9NDMsVRxTXqtF78F0f//HuOPvJ70qNHsOUqWRdM34xVESN4t1tq67bdISa4SX3i+n1aXIxF"
    "XYKLIkw+T/5NKymMnk/h7LcQLB3BlkoAuCgiPTRJa+8LtJ5/jvg/e/BxjC2VEBv21eQzqBMTWvXpj6W2fts2MA+irveo4kSY"
    "08Gl7RifJFkyY0zmyQGcyyxCBBOGSC7P/E61fkMVsQJ++2AbJjpkdISYOwOYmX2nT+kZzG+YOOWWGWMEQRbpRO+po1MbEn8y"
    "Z7mgZWZiwnLPPa62dvw+CXLv17S9oGlKBBpRjPN+oEfYuoGqYoxQLhZOdDGRIBdq2r5/6h87rmNiwr5q25wRIWrFfPSG8UMT"
    "1245Wq83jbX2dWkIzjmplIv+l799pPqju+5fXsjnjlWsT9I2FwAevmymn/7KwSXrx692nh0S5I41TooR571svOiC5nu3jE3F"
    "SWLD4wgwxiwKId77eeaYOCf5MHSHjk7ZH955HyKoqmrWOJkLZxsnn955cG7jZAcnb51VVe9VTa1c8hwXK3hVacbt7quSPaCY"
    "D9VYM6ceoiCi0/XIiOBFzKm2zs7glZunXTo/wfGqFPO5dOyS9XvzQeC89rRP+ZrgnJdHHt91dqPZDM1x1SgbBN00TzP3u4Xt"
    "88IYyEpBq4AYI9qIYtm6+eI9v/rptx4CQgbXeyNA+8ZPfWnrvQ/96dxKuaDea7ZVgEyD7kFPrX3+fxEaTHiMOL7FAAAAAElF"
    "TkSuQmCC"
)


def _apply_window_icon(win) -> None:
    """창 아이콘을 설정한다. 실패해도 앱 동작에는 영향이 없다."""
    try:
        import base64 as _b64
        img = tk.PhotoImage(data=_ICON_PNG_B64, format="png")
        win.iconphoto(True, img)
        win._icon_ref = img          # GC 방지
    except Exception:
        pass


APP_TITLE = "WL_wt 현장 유지보수 도구"
APP_VERSION = "4.2.3"   # [CLI-ONLY 2026-12-15] GUI exe 를 CLI 로 오인해 실행하던 문제 수정   # [CUBE-GUI-FIX 2026-12-15] GUI 실행 환경 정리 + .lnk 우선 + 생존 확인
# [v3.14.0 2026-12-03] 설정 항목을 운영/장치/정보 3분류 탭으로 분리.
#   - 펌웨어 MCLI `CFG OP|DEV|INFO` 와 1:1 (qrep_domain, mgmt_domain 포함)
#   - 적용은 "변경분만" SET (diff) · 서버 주소/포트/검침기번호는 경고 후 적용
#   - 클라이언트에서 형식·범위를 먼저 검증하고, 저장 후 전체 값을 재조회해 확인
SESSION_IDLE_LIMIT = 120.0   # 펌웨어 APP_MAINT_CLI_EARLY_SESSION_IDLE_MS

# ──────────────────────────────────────────────────────────────
# 통신 규격 (펌웨어와 합의된 값)
# ──────────────────────────────────────────────────────────────
CLI_BAUD = 115200           # 앱 유지보수 모드 (8N1 고정)
# [BOOT-SPLIT 2026-12-18] 부트로더/앱 플래시 분할 주소.
#   부트로더 4KB @ 0x08000000 (boot_min), 앱 @ 0x08001000 (Linker/APP_SLOT_*.ld).
#   앱 전용 hex 를 0x08000000 에 쓰면 부트로더를 덮어쓴다. 반드시 구간을 확인한다.
BOOT_BASE_ADDR = "0x08000000"
APP_BASE_ADDR  = "0x08001000"
BOOT_REGION_END = 0x08001000


def hex_covers_bootloader(path: str) -> bool:
    """Intel HEX 가 부트로더 영역(0x08000000~0x08000FFF)에 데이터를 담고 있는지.

    [BOOT-SPLIT] `-e all` 은 풀칩 소거라 4KB 부트로더도 지운다. 따라서 erase all 을
    쓰려면 같은 hex 가 부트로더를 다시 써야 한다(make_combined.py 산출물).
    앱 전용 hex 로 erase all 을 하면 장치가 부트로더 없이 남아 SWD 로만 복구된다.
    """
    base = 0
    try:
        with open(path, "r", errors="ignore") as fh:
            for line in fh:
                line = line.strip()
                if not line.startswith(":") or len(line) < 11:
                    continue
                try:
                    n = int(line[1:3], 16)
                    addr = int(line[3:7], 16)
                    typ = int(line[7:9], 16)
                except ValueError:
                    continue
                if typ == 0x04:
                    base = int(line[9:13], 16) << 16
                elif typ == 0x02:
                    base = int(line[9:13], 16) << 4
                elif typ == 0x00 and n:
                    start = base + addr
                    if start < BOOT_REGION_END and (start + n) > 0x08000000:
                        return True
    except OSError:
        return False
    return False


# ──────────────────────────────────────────────────────────────
# [APP-UPDATE 2026-12-21] 앱 전용 갱신용 hex 분석
#   부트로더(4KB)는 건드리지 않고 앱 슬롯만 기록하려면, 파일이 정말 앱 전용인지
#   (0x08001000 시작 / 부트로더 구간 미포함) 확인해야 한다. 더불어 이미지 헤더의
#   저장 CRC 가 실제 계산값과 맞는지 파일 단계에서 미리 대조한다.
#   CRC 는 펌웨어(post_build_crc.py)와 동일한 CRC-32/MPEG-2
#   (poly 0x04C11DB7, init 0xFFFFFFFF, 반전/ xorout 없음).
# ──────────────────────────────────────────────────────────────
APP_BASE_ADDR_INT = 0x08001000


def _hex_range(path: str) -> Tuple[int, int]:
    """[BOOT-GUARD 2026-12-21] Intel HEX 가 덮는 (최소, 최대다음) 절대 주소."""
    hi = 0
    lo, hi_end = 0, 0
    try:
        with open(path, "r", errors="replace") as fh:
            for line in fh:
                line = line.strip()
                if len(line) < 11 or line[0] != ":":
                    continue
                try:
                    n = int(line[1:3], 16)
                    off = int(line[3:7], 16)
                    typ = int(line[7:9], 16)
                except ValueError:
                    continue
                if typ == 4:
                    try:
                        hi = int(line[9:13], 16) << 16
                    except ValueError:
                        continue
                elif typ == 0 and n:
                    start = hi + off
                    if lo == 0 or start < lo:
                        lo = start
                    if start + n > hi_end:
                        hi_end = start + n
    except OSError:
        return 0, 0
    return lo, hi_end


def _hex_max_addr(path: str) -> int:
    """[FLASH-GUARD 2026-12-21] Intel HEX 가 덮는 마지막 바이트 다음 주소(절대).

    CubeProgrammer 에 넘기기 전에 "이 이미지가 부품 Flash 안에 들어가는가"를
    확인하려고 쓴다. 확장 선형 주소 레코드(:02000004)를 반영한다.
    """
    hi = 0
    end_max = 0
    try:
        with open(path, "r", errors="replace") as fh:
            for line in fh:
                line = line.strip()
                if len(line) < 11 or line[0] != ":":
                    continue
                try:
                    n = int(line[1:3], 16)
                    off = int(line[3:7], 16)
                    typ = int(line[7:9], 16)
                except ValueError:
                    continue
                if typ == 4:
                    try:
                        hi = int(line[9:13], 16) << 16
                    except ValueError:
                        continue
                elif typ == 0 and n:
                    end = hi + off + n
                    if end > end_max:
                        end_max = end
    except OSError:
        return 0
    return end_max
FW_FLASHSIZE_REG = 0x1FF8007C     # 공장 기록 Flash 크기(KB). 부품 실물 기준 유일한 근거
FW_EEPROM_ADDR = 0x08080000      # 데이터 EEPROM (2KB) — 설정·검침이력·시리얼
FW_EEPROM_LEN = 0x100            # 앞 256B 만 대조(충분)
FW_HDR_OFF = 0xC0                # BootImageHeader_t 위치 (벡터 테이블 48워드)
FW_HDR_MAGIC = 0xDEADC0DE

# 진행률 구간 가중치 (전체 %). 155KB 기록만 해도 UART 115200 8E1 에서
# 60~90초, -v 검증이 또 같은 시간이라 검증을 별도 구간으로 떼어 둔다.
FW_STAGE_RANGE = {
    "connect": (10.0, 15.0),
    "erase":   (15.0, 25.0),
    "write":   (25.0, 75.0),
    "verify":  (75.0, 95.0),
}
FW_STAGE_TEXT = {
    "connect": "연결 중",
    "erase":   "소거 중",
    "write":   "기록 중",
    "verify":  "검증 중",
}

# [PROGRESS-SMOOTH 2026-12-21] CubeProgrammer CLI 는 stdout 이 파이프면 4KB 블록
# 버퍼로 출력한다(터미널이 아니므로 line buffering 이 아니다). 그래서 진행 막대가
# 몇 초간 멈춰 있다가 한꺼번에 쏟아진다 — 실측 로그에도 "2% 4% ... 48%" 가 한 줄로
# 도착했다. 자식 프로세스의 버퍼링은 우리가 바꿀 수 없으므로(PTY 없이는 불가),
# 버스트 사이를 '경과 시간'으로 메워 막대가 부드럽게 흐르게 한다. 실제 퍼센트가
# 도착하면 그 값이 우선한다.
#   실측 처리량: 158,888 B / 54.219 s = 2,930 B/s (115200 8E1, 약 23.4 kbps 실효)
FW_BPS_DEFAULT = 2930.0
FW_RAMP_TICK = 0.2          # 보간 갱신 주기 (s)
FW_RAMP_CAP = 0.96          # 단계 안에서 보간이 도달할 수 있는 최대 비율
FW_VERIFY_FACTOR = 1.15     # 검증 예상 = 실측 기록시간 x 1.15
FW_REENTER_SEC = 240.0      # 업데이트 후 자동 재진입 대기 (전원 재인가 여유)

_CRC_TABLE = None


def _crc_table():
    global _CRC_TABLE
    if _CRC_TABLE is None:
        t = []
        for i in range(256):
            c = (i << 24) & 0xFFFFFFFF
            for _ in range(8):
                c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if (c & 0x80000000) else ((c << 1) & 0xFFFFFFFF)
            t.append(c)
        _CRC_TABLE = t
    return _CRC_TABLE


def _mpeg2_crc32(data: bytes) -> int:
    t = _crc_table()
    crc = 0xFFFFFFFF
    for b in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ t[((crc >> 24) ^ b) & 0xFF]
    return crc


def hex_app_info(path: str) -> dict:
    """앱 전용 hex 를 해석해 시작주소/크기/CRC 를 돌려준다.

    반환: {ok, msg, base, size, magic, stored, calc, covers_boot}
      stored = 이미지 헤더(+0x08)에 박힌 CRC 필드
      calc   = 같은 필드를 0 으로 치환해 계산한 CRC (일치해야 정상 산출물)
    """
    segs = []
    base = 0
    covers_boot = False
    try:
        with open(path, "r", errors="ignore") as fh:
            for line in fh:
                line = line.strip()
                if not line.startswith(":") or len(line) < 11:
                    continue
                try:
                    n = int(line[1:3], 16)
                    addr = int(line[3:7], 16)
                    typ = int(line[7:9], 16)
                except ValueError:
                    continue
                if typ == 0x04:
                    base = int(line[9:13], 16) << 16
                elif typ == 0x02:
                    base = int(line[9:13], 16) << 4
                elif typ == 0x00 and n:
                    start = base + addr
                    if start < BOOT_REGION_END and (start + n) > 0x08000000:
                        covers_boot = True
                    if start >= APP_BASE_ADDR_INT:
                        segs.append((start, bytes.fromhex(line[9:9 + n * 2])))
    except OSError as e:
        return {"ok": False, "msg": f"파일을 읽을 수 없습니다: {e}", "covers_boot": False}

    if not segs:
        return {"ok": False, "msg": "앱 영역(0x08001000~)에 데이터가 없습니다.",
                "covers_boot": covers_boot}

    lo = min(a for a, _ in segs)
    hi = max(a + len(b) for a, b in segs)
    img = bytearray(hi - lo)
    for a, b in segs:
        img[a - lo:a - lo + len(b)] = b

    out = {"ok": True, "msg": "", "base": lo, "size": len(img),
           "covers_boot": covers_boot, "magic": 0, "stored": 0, "calc": 0}

    if lo != APP_BASE_ADDR_INT:
        out["ok"] = False
        out["msg"] = (f"시작 주소가 0x{lo:08X} 입니다. 앱 전용 hex 는 "
                      f"0x{APP_BASE_ADDR_INT:08X} 에서 시작해야 합니다.")
        return out

    if len(img) < FW_HDR_OFF + 0x20:
        out["ok"] = False
        out["msg"] = "이미지가 너무 작아 헤더를 읽을 수 없습니다."
        return out

    out["magic"] = int.from_bytes(img[FW_HDR_OFF:FW_HDR_OFF + 4], "little")
    out["stored"] = int.from_bytes(img[FW_HDR_OFF + 8:FW_HDR_OFF + 12], "little")
    probe = bytearray(img)
    probe[FW_HDR_OFF + 8:FW_HDR_OFF + 12] = b"\x00\x00\x00\x00"
    out["calc"] = _mpeg2_crc32(bytes(probe))

    if out["magic"] != FW_HDR_MAGIC:
        out["ok"] = False
        out["msg"] = f"이미지 헤더 magic 이 0x{out['magic']:08X} 입니다 (0xDEADC0DE 아님)."
    return out


BOOT_BAUD = 115200          # ROM 부트로더 (8E1, auto-baud)
MAGIC = b"WLWT"             # 계량기 프레임(0x68 0x0F ...)과 구분되는 매직
MAGIC_FRAME = MAGIC + b"\x01\x00\r\n"
MAGIC_ACK = "WLWT-READY"
ENTER_WAIT_SEC = 90.0        # 진입 대기 시간 (매직 재전송)
FW_BYE = "WLWT-FW"
ENTRY_WINDOW_SEC = 3        # 펌웨어 진입 창 (피에조 울린 시점부터)
RETRY_INTERVAL = 0.25       # 매직 재전송 간격 (s)

# config 키 정의: (키, 표시이름, 단위, 편집가능, 허용값 or None)
# 배터리 저전압 경고 임계 (펌웨어 batt_mv 는 mV 정수)
BATT_LOW_MV = 2700

# ──────────────────────────────────────────────────────────────
# [CFG-GROUPS 2026-12-03] 설정 항목 스키마 — 펌웨어 MCLI 의 CFG OP / DEV / INFO 와 1:1
#   (키, 표시이름, 분류, 형식, 단위, 최소, 최대, 허용값, 설명)
#   분류: op=운영 설정, dev=장치 설정, info=정보
#   형식: ro=읽기전용, int=정수, combo=고정목록, text=문자열
# ──────────────────────────────────────────────────────────────
GROUPS: List[Tuple[str, str]] = [
    ("op",   "운영 설정"),
    ("dev",  "장치 설정"),
    ("info", "정보"),
]
# [PLATFORM-ENV 2026-12-09] LGU 플랫폼 등록 서버는 2가지 중 1가지로만 설정한다.
#   개발기 : lbk.onem2mstp.uplus.co.kr / 5783
#   상용기 : mef.onem2mstp.uplus.co.kr / 443
#  화면은 1개 선택 항목이지만, 펌웨어로는 종전과 같이 platform_domain/platform_port
#  2개 키로 나누어 전송한다(펌웨어 수정 불필요).
PLATFORM_ENV_DEV_LABEL  = "\uac1c\ubc1c\uae30 (lbk \u00b7 5783)"
PLATFORM_ENV_PROD_LABEL = "\uc0c1\uc6a9\uae30 (mef \u00b7 443)"
PLATFORM_ENVS = {
    PLATFORM_ENV_DEV_LABEL:  ("lbk.onem2mstp.uplus.co.kr", "5783"),
    PLATFORM_ENV_PROD_LABEL: ("mef.onem2mstp.uplus.co.kr", "443"),
}
PLATFORM_WIRE_KEYS = ("platform_domain", "platform_port")

CONFIG_SPECS: List[Tuple[str, str, str, str, str,
                         Optional[int], Optional[int],
                         Optional[List[str]], str]] = [
    # ── 운영 설정 (CFG OP) ─────────────────────────────
    ("metering_h",     "검침 주기",           "op", "combo", "시간", None, None,
     ["0", "1", "2", "3", "4", "6", "12"],
     "0 = 자동 · 계량기를 읽어 저장하는 주기"),
    ("reporting_h",    "보고 주기",           "op", "combo", "시간", None, None,
     ["0", "1", "2", "3", "4", "6", "12"],
     "0 = 검침 주기와 동일 · 서버로 보고하는 주기"),
    ("spread_h",       "분산 간격",           "op", "combo", "시간", None, None,
     ["0", "1", "2", "3", "4", "6"],
     "보고 시각을 흩뿌리는 폭 · 서버 동시 접속 분산"),

    # ── 장치 설정 (CFG DEV) ────────────────────────────
    ("meter_kind",     "계량기 종류",         "dev", "combo", "", None, None,
     ["meter", "sc1xx"],
     "meter = 일반(1200bps) · sc1xx = 600bps · 다음 검침부터 적용"),
    ("buzzer",         "부저",                "dev", "combo", "", None, None,
     ["on", "off"],
     "NB-IoT 전송 성공 시 1회 · 부팅음은 설정과 무관하게 동작"),
    # [OFFPEAK-MODE 2026-12-04] auto = 통신 상태에 따라 알고리즘이 결정, on/off = 강제
    ("offpeak_only",   "비혼잡 한정 송신",    "dev", "combo", "", None, None,
     ["auto", "on", "off"],
     "auto = 통신 상태에 따라 자동 · on = 강제 켬: 창 밖이면 송신 보류(서비스 주기 제한) "
     "· off = 강제 끔: 창 무시하고 항상 송신(24시간 넘게 막히면 1회 강제 송신)"),
    ("offpeak_start",  "비혼잡 시간 시작",    "dev", "combo", "시", None, None,
     [str(i) for i in range(0, 24)],
     "비혼잡 창 시작 시각(0~23) · on 일 때 이 시각부터 송신 허용"),
    ("offpeak_end",    "비혼잡 시간 종료",    "dev", "combo", "시", None, None,
     [str(i) for i in range(0, 24)],
     "비혼잡 창 종료 시각(미포함) · 시작과 같으면 저장 거부"),
    ("server_domain",  "서비스 서버",         "dev", "text", "", None, None, None,
     "검침 데이터 UDP 대상 (도메인 또는 IPv4) · 바꾸면 즉시 통신 두절 가능"),
    ("service_port",   "서비스 포트",         "dev", "int",  "", 1, 65535, None,
     "서비스 UDP 포트 · 기본 7001"),
    # [MGMT-INDEP 2026-12-03] 관제 서버는 서비스 서버와 독립 운영(상속 없음).
    ("mgmt_domain",    "관제 서버",           "dev", "text", "", None, None, None,
     "관제 UDP 대상 (도메인 또는 IPv4) · 서비스 서버와 독립 · 기본 acorp2.iptime.org"),
    ("mgmt_port",      "관제 포트",           "dev", "int",  "", 1, 65535, None,
     "관제 UDP 포트 · 기본 6001"),
    ("qrep_domain",    "품질리포트 서버",     "dev", "text", "", None, None, None,
     "품질리포트 UDP 대상 (도메인 또는 IPv4) · 비우면 기본값 사용"),
    ("qrep_port",      "품질리포트 포트",     "dev", "int",  "", 1, 65535, None,
     "품질리포트 UDP 포트 · 기본 50000"),
    # [PLATFORM-ENV 2026-12-09] 플랫폼 등록 대상. EEPROM 저장.
    #  문자열 직접 입력 대신 개발기/상용기 중 1개를 고른다.
    #  펌웨어로는 종전과 같이 domain/port 2개 키로 나누어 전송한다.
    ("platform_env",    "플랫폼 등록 서버",   "dev", "combo", "", None, None,
     [PLATFORM_ENV_DEV_LABEL, PLATFORM_ENV_PROD_LABEL],
     "개발기 lbk.onem2mstp.uplus.co.kr:5783 / 상용기 mef.onem2mstp.uplus.co.kr:443"),
    # [SERVCODE-CFG 2026-12-15] LG U+ 플랫폼 서비스 코드. AT+QLWEPNS=0,<code> 에 들어간다.
    #  정확히 4자 / 영문 대문자 + 숫자 / 특수문자 불가. 펌웨어 devcfg[226..229] 저장.
    ("platform_servcode", "서비스 코드",      "dev", "text", "", None, None, None,
     "플랫폼 등록 서비스 코드 4자리 · 영문 대문자와 숫자만 · 기본 ADJ1"),
    ("rsrp_weak",      "약전계 RSRP",         "dev", "int",  "dBm", -140, -40, None,
     "이 값 이하 = 약전계 · 보고 주기를 자동으로 늘림"),
    ("rssi_weak",      "약전계 RSSI",         "dev", "int",  "dBm", -140, -40, None,
     "RSRP 와 함께 판정 · 둘 중 하나만 걸려도 약전계"),
    ("rsrp_xweak",     "극약전계 RSRP",       "dev", "int",  "dBm", -140, -40, None,
     "약전계보다 낮아야(더 음수) 함 · 극약전계 판정"),
    ("rsrp_margin",    "복귀 여유",           "dev", "int",  "dB", 0, 20, None,
     "약전계 해제 히스테리시스(dB) · 이만큼 좋아져야 복귀"),
    ("pre_abort_rsrp", "pre-attach 중단 RSRP", "dev", "int", "dBm", -140, -40, None,
     "이 값 이하면 attach 시도 중단 · 배터리 소모 절감"),
    ("pre_abort_rssi", "pre-attach 중단 RSSI", "dev", "int", "dBm", -140, -40, None,
     "이 값 이하면 attach 시도 중단 · 배터리 소모 절감"),
    # [SNR-XWEAK 2026-12-04] 극약전계 SNR 임계값. 0 이 유효값이라 음수 전용 범위가 아니다.
    ("snr_xweak",      "극약전계 SNR",        "dev", "int",  "dB", -30, 30, None,
     "이 값 이하 = 극약전계 · RSRP 기준과 OR 판정 · 재전송이 폭증하는 구간"),
    # [WEAK-REPORT 2026-12-04] 약전계 보고 주기 = 적응 주기 사다리의 시작점.
    ("weak_report_h",  "약전계 보고 주기",     "dev", "combo", "시간", None, None,
     ["1", "2", "3", "4", "6", "8", "12", "24"],
     "약전계 판정 시 기준 주기 · 여기서 2h→24h 사다리가 시작된다"),

    # ── 정보 (CFG INFO) ────────────────────────────────
    ("fw_ver",         "펌웨어 버전",         "info", "ro",   "", None, None, None,
     "모듈 펌웨어 버전 (읽기 전용)"),
    ("dev_serial",     "단말 시리얼",         "info", "ro",   "", None, None, None,
     "20자리 단말기번호 (읽기 전용) · [DEV-SERIAL20] 앞 10자리=년도2+제조사1+모델1+HW1+LOT5, "
     "뒤 10자리=우편3+망·통신사1+일련6 · 미주입은 우편 000+통신사 0 ('F' 표기 폐지)"),
    ("serial_no",      "단말 시리얼 일련번호", "info", "text", "", None, None, None,
     "숫자 10자리 = 우편3 + 망·통신사1(1~7) + 일련번호6 · 000/0/8·9/000000 거부 "
     "· 부여 후 변경 금지 · 미주입이면 부팅 때 경고음"),
    ("imei",           "IMEI",               "info", "ro",   "", None, None, None,
     "모듈에서 읽은 값 (읽기 전용)"),
    ("imsi",           "IMSI",               "info", "ro",   "", None, None, None,
     "모듈에서 읽은 값 (읽기 전용)"),
    ("iccid",          "ICCID",              "info", "ro",   "", None, None, None,
     "모듈에서 읽은 값 (읽기 전용) · 실패 시 n/a"),
    ("rsrp",           "현재 RSRP",          "info", "ro",   "dBm", None, None, None,
     "이번 부팅에서 측정한 값 (읽기 전용)"),
    ("rsrp_cached",    "직전 보고 RSRP",      "info", "ro",   "dBm", None, None, None,
     "마지막 보고 시점의 RSRP (읽기 전용)"),
    ("batt_mv",        "배터리 전압",         "info", "ro",   "mV", None, None, None,
     "단말 배터리 실측 전압 (읽기 전용)"),
    ("rec_count",      "저장 레코드",         "info", "ro",   "개", None, None, None,
     "아직 서버로 못 보낸 검침 레코드 수 (읽기 전용)"),
]

CONFIG_KEYS = [(s[0], s[1], s[4], s[3] != "ro", s[7]) for s in CONFIG_SPECS]   # 하위호환
SPEC_BY_KEY = {s[0]: s for s in CONFIG_SPECS}
EDITABLE_KEYS = {s[0] for s in CONFIG_SPECS if s[3] != "ro"}
KEY_LABEL = {s[0]: s[1] for s in CONFIG_SPECS}
KEY_UNIT = {s[0]: s[4] for s in CONFIG_SPECS}
KEY_CHOICES = {s[0]: s[7] for s in CONFIG_SPECS}
GROUP_LABEL = dict(GROUPS)
# [PLATFORM-ENV] 실제 전송 키 2개는 화면에 항목으로 나오지 않지만(선택 1개로 합쳐짐)
#  적용 확인 대화상자에 이름이 필요하므로 라벨만 따로 둔다.
KEY_LABEL.setdefault("platform_domain", "플랫폼 서버")
KEY_LABEL.setdefault("platform_port", "플랫폼 포트")
# 적용 전 경고를 한 번 더 띄우는 키 (통신 두절 위험)
RISKY_KEYS = {"server_domain", "mgmt_domain", "qrep_domain",
              "service_port", "mgmt_port", "qrep_port", "serial_no",
              "platform_domain", "platform_port", "platform_env"}
# 음수 dBm 만 허용하는 키
NEG_DBM_KEYS = {"rsrp_weak", "rssi_weak", "rsrp_xweak",
                "pre_abort_rsrp", "pre_abort_rssi"}
_HOST_RE = re.compile(r"^[A-Za-z0-9]([A-Za-z0-9.\-]{0,46}[A-Za-z0-9])?$")


def valid_host(s: str) -> bool:
    """도메인 또는 IPv4 리터럴 형식 검사(펌웨어 app_net_classify_host 와 같은 취지)."""
    if not s or len(s) >= 48:
        return False
    if not _HOST_RE.match(s):
        return False
    if s.count(".") == 3 and all(p.isdigit() for p in s.split(".")):
        return all(0 <= int(p) <= 255 for p in s.split("."))
    return True


# [BUZZER-NORM 2026-12-09] 부저 표기 통일.
#  종전에는 ("on","1","true") 가 아니면 무조건 "off" 로 표시했다. 그래서 펌웨어가
#  다른 표기(예: Y / enabled / 대문자 혼합 등)를 돌려주면 화면이 "off" 로 뜨고,
#  손대지 않은 부저까지 off 로 덮어쓸 위험이 있었다.
#  모르는 표기는 "" 로 두고 표시도 전송도 하지 않는다.
BUZZER_ON_TOKENS  = ("on", "1", "true", "yes", "y", "enable", "enabled")
BUZZER_OFF_TOKENS = ("off", "0", "false", "no", "n", "disable", "disabled")


def norm_buzzer(raw) -> str:
    """"on" / "off" / ""(표기 미확인) 로 정규화."""
    low = str(raw if raw is not None else "").strip().lower()
    if low in BUZZER_ON_TOKENS:
        return "on"
    if low in BUZZER_OFF_TOKENS:
        return "off"
    return ""


def check_value(key: str, raw: str) -> Tuple[str, str]:
    """(정규화된 값, 오류문구). 오류가 없으면 두 번째 항목이 빈 문자열."""
    spec = SPEC_BY_KEY.get(key)
    if spec is None:
        return raw.strip(), ""
    fmt, lo, hi, choices = spec[3], spec[5], spec[6], spec[7]
    val = (raw or "").strip()
    if fmt == "ro":
        return val, ""
    if key == "mgmt_domain":
        if len(val) >= 48:
            return val, "주소는 47자 이내여야 합니다."
        return (val, "") if valid_host(val) else (val, "도메인 또는 IPv4 형식이 아닙니다.")
    # [SERVCODE-CFG 2026-12-15] 정확히 4자, 영문 대문자/숫자만. 소문자·특수문자·공백 거부.
    #  펌웨어 App_DeviceConfigServCodeValid 와 같은 규칙(한쪽만 느슨하면 저장 시 ERR).
    if key == "platform_servcode":
        if len(val) != 4:
            return val, "서비스 코드는 정확히 4자여야 합니다."
        if not re.fullmatch(r"[A-Z0-9]{4}", val):
            return val, "영문 대문자와 숫자만 사용할 수 있습니다(특수문자·소문자 불가)."
        return val, ""

    if key == "buzzer":
        # 펌웨어는 on/off · 1/0 · true/false 를 모두 받는다. 화면 표기는 on/off 로 통일.
        nb = norm_buzzer(val)
        if nb:
            return nb, ""
        return val, "허용값: on, off"
    if fmt == "combo":
        if val not in (choices or []):
            return val, "허용값: " + ", ".join(choices or [])
        return val, ""
    if fmt == "int":
        try:
            iv = int(val, 10)
        except ValueError:
            return val, "정수를 입력하십시오."
        if lo is not None and iv < lo:
            return val, f"{lo} 이상이어야 합니다."
        if hi is not None and iv > hi:
            return val, f"{hi} 이하여야 합니다."
        if key in NEG_DBM_KEYS and iv >= 0:
            return val, "음수 dBm 값을 입력하십시오."
        return str(iv), ""
    if fmt == "text":
        if key == "serial_no":
            # [DEV-SERIAL20 2026-12-29] 하위 10자리 체계 = 우편3 + 망·통신사1 + 일련번호6.
            # 펌웨어 App_MeterServerOptionsSetSerialNo() 검증 규칙과 동일하게 사전 검증한다.
            if not re.fullmatch(r"[0-9]{10}", val):
                return val, "숫자 10자리로 입력하십시오 (우편3 + 망·통신사1 + 일련번호6)."
            if val[:3] == "000":
                return val, "설치지역(우편 앞 3자리) 000 은 미주입 표지라 사용할 수 없습니다."
            if val[3] == "0":
                return val, "망·통신사 코드 0 은 미주입 표지입니다 (1~7 입력)."
            if val[3] in "89":
                return val, "망·통신사 코드 8·9 는 예약 코드입니다 (1~7 입력)."
            if val[4:] == "000000":
                return val, "일련번호 000000 은 사용할 수 없습니다."
            return val, ""
        if not (1 <= len(val) < 48):
            return val, "1~47자로 입력하십시오."
        return (val, "") if valid_host(val) else (val, "도메인 또는 IPv4 형식이 아닙니다.")
    return val, ""


# ──────────────────────────────────────────────────────────────
# 예외
# ──────────────────────────────────────────────────────────────
class LinkError(Exception):
    pass


class ProtocolError(Exception):
    pass


class Cancelled(Exception):
    """사용자가 작업을 중지했을 때. 오류 대화상자를 띄우지 않기 위해 LinkError 와 구분한다."""


# ──────────────────────────────────────────────────────────────
# 시리얼 링크 (WLWT ASCII 라인 프로토콜)
# ──────────────────────────────────────────────────────────────
class WlwtLink:
    """장치와의 라인 기반 통신. pyserial 이 없으면 사용 불가 상태로 남는다."""

    def __init__(self, log: Callable[[str], None]):
        self._log = log
        self.ser = None
        self.port = None
        self.parity = "N"
        # [EXIT-GUARD 2026-11-30] 장치가 WLWT-READY 로 응답한 적이 있는지.
        # 세션이 없는데 EXIT 를 115200 으로 보내면, 1200bps 로 복원된 계량기 회선에
        # 프레이밍 오류 잡음을 흘린다. 응답을 받은 경우에만 EXIT 를 보낸다.
        self.ready_seen = False
        # 진입 대기 중 실제로 받은 바이트 수 (화면 표시용).
        self.rx_bytes = 0
        # 직전 명령에서 실제로 받은 원시 바이트 (응답 없음 진단용).
        self.last_raw = bytearray()
        # [SESSION-KEEPALIVE 2026-11-30] 명령/응답 직렬화용 잠금과 마지막 활동 시각.
        self._io_lock = threading.RLock()
        self.last_activity = time.time()
        self._keep_alive = False
        self._in_command = False

    # ── 가용성 ───────────────────────────────────────────
    @staticmethod
    def serial_available() -> bool:
        try:
            import serial  # noqa: F401
            return True
        except Exception:
            return False

    @staticmethod
    def list_ports() -> List[Tuple[str, str]]:
        try:
            from serial.tools import list_ports as lp
        except Exception:
            return []
        out = []
        for p in lp.comports():
            desc = p.description or ""
            if p.hwid:
                desc = f"{desc} [{p.hwid}]"
            out.append((p.device, desc))
        return out

    # ── 열기/닫기 ────────────────────────────────────────
    def open(self, port: str, baud: int = CLI_BAUD, parity: str = "N") -> None:
        import serial
        self.close()
        try:
            self.ser = serial.Serial(
                port=port,
                baudrate=baud,
                bytesize=8,
                parity=parity,
                stopbits=1,
                # [RX-LATENCY 2026-11-30] 0.2 -> 0.02.
                # read(1) 이 0.2초 블록하면 _readline(0.05) 의 마감이 무의미해져
                # 응답 확인이 최대 200ms 늦어진다. 20ms 면 충분하다.
                timeout=0.02,
                write_timeout=2.0,
            )
        except Exception as e:
            raise LinkError(f"포트를 열 수 없습니다: {port}\n{e}")
        self.port = port
        self.parity = parity
        self.ready_seen = False
        self._log(f"포트 열림: {port} @ {baud} 8{parity}1")

    def close(self) -> None:
        if self.ser is not None:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None
        self.ready_seen = False

    @property
    def is_open(self) -> bool:
        return self.ser is not None and self.ser.is_open

    # ── 저수준 ───────────────────────────────────────────
    def _write(self, data: bytes) -> None:
        if not self.is_open:
            raise LinkError("포트가 열려 있지 않습니다.")
        self.ser.write(data)
        self.ser.flush()

    def _readline(self, timeout: float, on_tick=None) -> Optional[str]:
        """개행까지 읽는다. 타임아웃이면 None. on_tick(elapsed) 로 진행을 알린다."""
        if not self.is_open:
            raise LinkError("포트가 열려 있지 않습니다.")
        t_start = time.time()
        deadline = t_start + timeout
        next_tick = t_start + 3.0
        buf = bytearray()
        while time.time() < deadline:
            if on_tick is not None and time.time() >= next_tick:
                next_tick = time.time() + 3.0
                try:
                    on_tick(time.time() - t_start)
                except Exception:
                    pass
            chunk = self.ser.read(1)
            if not chunk:
                continue
            self.rx_bytes += 1
            self.last_activity = time.time()
            if len(self.last_raw) < 192:
                self.last_raw += chunk
            if chunk in (b"\r", b"\n"):
                if buf:
                    break
                continue
            buf += chunk
            if len(buf) > 4000:
                break
        if not buf:
            return None
        try:
            text = buf.decode("ascii", errors="replace")
        except Exception:
            return None
        # [NUL-STRIP 2026-11-30] 유휴 구간에 섞여 들어오는 0x00(부유 회선 잡음)과
        # 제어문자를 제거한다. 실측 16:47:47 수신이 "\x00WLWT-READY" 로 왔는데
        # 선두 NUL 때문에 라인 비교가 어긋날 수 있다.
        text = "".join(ch for ch in text if ch == " " or (31 < ord(ch) < 127))
        text = text.strip()
        return text or None

    def drain(self) -> None:
        """수신 버퍼 비우기 (이전 세션 잔여 데이터 제거)."""
        if not self.is_open:
            return
        try:
            self.ser.reset_input_buffer()
        except Exception:
            pass

    # ── 회선 정리 ────────────────────────────────────────
    def _quiesce(self, quiet: float = 0.15, limit: float = 1.5) -> int:
        """조용해질 때까지 읽어 버린다. 버린 바이트 수를 돌려준다.

        [QUIESCE 2026-11-30] 진입 대기 중에는 매직 프레임을 0.25초마다 보냈다.
        장치가 그 프레임을 다 소화하기 전에 다음 명령을 밀어 넣으면, 장치 쪽
        라인 버퍼에 매직 꼬리(01 00 CR LF)와 명령이 뒤섞여 응답이 사라진다
        (실측 17:11:19 진입 성공 -> 17:11:29 CFG 응답 없음). 명령을 보내기 전에
        회선이 조용해질 때까지 기다린다.
        """
        if not self.is_open:
            return 0
        got = 0
        t_end = time.time() + limit
        last_rx = time.time()
        while time.time() < t_end:
            chunk = self.ser.read(64)
            if chunk:
                got += len(chunk)
                last_rx = time.time()
            elif (time.time() - last_rx) >= quiet:
                break
            else:
                time.sleep(0.01)
        return got

    def _open_command_line(self) -> None:
        """장치의 미완성 라인을 닫고 버퍼를 비운 뒤 명령을 받을 준비를 한다."""
        self._quiesce()
        self.drain()
        # 빈 줄: 장치가 매직 꼬리 등으로 들고 있던 미완성 라인을 완결시켜 버린다.
        self._write(b"\r\n")
        self._quiesce(quiet=0.12, limit=0.6)
        self.drain()

    def _resync(self) -> None:
        """세션을 다시 연다(매직 재전송 후 응답 확인)."""
        self._quiesce(quiet=0.15, limit=0.8)
        self.drain()
        for _ in range(6):
            self._write(MAGIC_FRAME)
            if self._readline(0.4) is not None:
                self.ready_seen = True
                break

    # ── 프로토콜 ─────────────────────────────────────────
    def wait_magic(self, deadline_sec: float = ENTER_WAIT_SEC,
                   progress: Optional[Callable] = None,
                   cancel: Optional[threading.Event] = None) -> None:
        """매직을 계속 재전송하며 진입창을 기다린다.

        펌웨어의 진입창은 알림음 직후 3초뿐이라, 한 번만 보내면 타이밍을
        맞추기 어렵다. 창이 열릴 때까지 반복 전송해 타이밍 의존을 없앤다.

        전송 간격은 next_tx 로 절대 시각을 관리한다. 종전에는 "t_end 까지 읽기"
        루프였는데, 응답이 오면 그 루프를 빠져나가 간격을 건너뛰었다. 장치가
        계속 데이터를 보내는 상황(깨진 매직 반복)에서 포트가 폭주했고,
        실측 2초에 4만 프레임까지 올라가 장치 RX 버퍼를 넘칠 수 있었다.
        """
        t0 = time.time()
        last = ""
        n = 0
        next_tx = t0
        self.rx_bytes = 0
        # [RX-DRAIN-FIX 2026-11-30] drain 은 시작할 때 한 번만.
        # 종전에는 프레임을 보낼 때마다 drain() 했는데, 장치가 방금 보낸
        # WLWT-READY 가 그 순간 버퍼에 있으면 그대로 버려졌다.
        # (장치는 세션 중 매 프레임마다 ACK 를 재전송하므로 경합이 상시 발생)
        self.drain()

        while (time.time() - t0) < deadline_sec:
            if cancel is not None and cancel.is_set():
                raise Cancelled("사용자가 진입 대기를 중지했습니다.")

            # 대기 중에도 계속 읽는다(응답을 놓치지 않기 위함).
            line = self._readline(0.05)
            if line is not None:
                last = line
                if MAGIC_ACK in line:
                    self.ready_seen = True
                    self._log(f"장치 응답 확인: {line}")
                    return


            now = time.time()
            if now < next_tx:
                continue

            self._write(MAGIC_FRAME)
            n += 1
            next_tx = now + RETRY_INTERVAL

            # 진행 상황은 화면(대기 표시)으로만 알린다.
            if (n % 4) == 0 and progress is not None:
                try:
                    progress(time.time() - t0, last)
                except Exception:
                    pass

        raise LinkError(
            "장치가 응답하지 않습니다 (" + f"{deadline_sec:.0f}초 동안 매직 재전송).\n\n"
            "확인 사항:\n"
            "  · 계량기 신호선이 분리되어 있는지\n"
            "  · PC TX → 단말기 RX / PC RX → 단말기 TX 결선\n"
            "  · 자석으로 리셋해 알림음이 울렸는지\n"
            "  · 포트 번호가 맞는지 (다른 프로그램이 점유하지 않았는지)\n"
            f"  · 수신 바이트: {self.rx_bytes}B\n"
            f"  · 마지막 수신: {last or '없음'}")

    def handshake(self, attempts: int = 3) -> None:
        """짧은 1회성 핸드셰이크 (하위 호환용)."""
        self.wait_magic(max(1.0, attempts * 0.5))

    # ── 세션 유지 (유휴 종료 방지) ───────────────────────
    def start_keepalive(self, log=None, interval: float = 30.0) -> None:
        """유지보수 세션이 유휴로 닫히지 않게 주기적으로 신호를 보낸다.

        [SESSION-KEEPALIVE 2026-11-30] 펌웨어는 **마지막 수신 바이트**로부터
        APP_MAINT_CLI_EARLY_SESSION_IDLE_MS(120초)가 지나면 세션을 닫는다
        (McliRunSession: while ((HAL_GetTick() - s_lastRxMs) < idleTimeoutMs)).
        설정을 읽고(17:16:21) 값을 고쳐 적용하기까지(17:23:29) 7분이 걸리면
        그 사이 세션이 이미 닫혀 SET/ERASE 가 전부 무응답이 된다.
        'WLWT' 한 줄은 장치가 WLWT-READY 로 응답하며 수신 시각을 갱신하므로,
        잡음 꼬리가 붙는 매직 프레임 대신 ASCII 한 줄을 보낸다.
        """
        self.stop_keepalive()
        self._keep_alive = True

        def loop():
            while self._keep_alive and self.is_open:
                if self._in_command:
                    # [KEEPALIVE-YIELD 2026-11-30] 명령이 진행 중이면 신호를 보내지
                    # 않는다. 장치가 플래시를 지우는 동안 보낸 WLWT 는 RX 버퍼에
                    # 쌓였다가 소거 완료 후 첫 줄로 읽혀 응답을 덮어쓴다.
                    time.sleep(0.5)
                    continue
                if (time.time() - self.last_activity) >= interval:
                    try:
                        with self._io_lock:
                            self.drain()
                            self._write(b"WLWT\r\n")
                            self._readline(0.6)
                        self.last_activity = time.time()
                    except Exception:
                        return
                time.sleep(0.5)

        threading.Thread(target=loop, daemon=True).start()
        if log:
            log(f"세션 유지 시작 — {interval:.0f}초마다 신호를 보내 세션 만료(120초)를 막습니다.")

    def stop_keepalive(self) -> None:
        self._keep_alive = False

    def session_idle_left(self) -> float:
        """세션이 닫히기까지 남은 시간(초). 펌웨어 유휴 한도 120초 기준."""
        return max(0.0, SESSION_IDLE_LIMIT - (time.time() - self.last_activity))

    def command(self, cmd: str, timeout: float = 3.0,
                progress=None) -> Tuple[str, List[str]]:
        """명령 실행. 세션 유지 스레드와 겹치지 않도록 직렬화한다."""
        with self._io_lock:
            self._in_command = True
            try:
                return self._command_locked(cmd, timeout, progress)
            finally:
                self._in_command = False

    def _command_locked(self, cmd: str, timeout: float = 3.0,
                        progress=None) -> Tuple[str, List[str]]:
        # (응답 정규화는 _readline 에서 NUL/제어문자를 제거하는 것으로 처리한다.)
        """명령 전송 후 (상태, 본문줄들) 반환. 상태는 OK/ERR/기타."""
        # [JUNK-RETRY 2026-11-30] 매직 프레임 잔여 바이트가 세션 첫 줄로 들어가면
        # 장치가 "ERR 1 unknown_cmd" 를 내보내고, 그것이 첫 명령의 응답으로 잡힌다
        # (실측 16:53:21). 잡음 응답이면 비우고 한 번 더 보낸다.
        for attempt in range(2):
            self.drain()
            self._write((cmd + "\r\n").encode("ascii"))
            self.last_activity = time.time()
            self._in_command = True
            first = self._readline(timeout, on_tick=progress)
            if first is None:
                raise ProtocolError(
                    f"응답 없음 (명령: {cmd})\n\n"
                    f"유지보수 세션이 닫혔을 수 있습니다(장치 유휴 한도 "
                    f"{SESSION_IDLE_LIMIT:.0f}초).\n"
                    f"자석으로 장치를 다시 리셋한 뒤 2단계에서 진입하십시오.")
            if "unknown_cmd" in first and attempt == 0:
                self._log("잡음 응답(unknown_cmd) 무시하고 재시도")
                time.sleep(0.2)
                continue
            break

        lines: List[str] = []
        if first.startswith("OK"):
            rest = first[2:].strip()
            if rest:
                lines.append(rest)
            # [BODY-IDLE 2026-11-30] 본문은 "다음 줄이 올 때까지의 유휴 시간"으로
            # 끊는다. 종전에는 줄마다 timeout(기본 3초, CONFIRM 은 30초)을 통째로
            # 기다렸다. 본문이 없는 응답("OK" 한 줄)에서는 종결자 '.' 가 오지 않아
            # 그대로 timeout 만큼 멈췄다 — 실측: 장치는 14초에 "erase cfg done" 을
            # 찍고 OK 를 보냈는데 GUI 는 CONFIRM 응답을 30초 더 기다렸다.
            # 장치는 줄 사이 간격이 수 ms 이므로 0.8초 유휴면 충분하다.
            while True:
                ln = self._readline(min(0.8, timeout), on_tick=progress)
                if ln is None or ln == ".":
                    break
                lines.append(ln)
            return "OK", lines
        if first.startswith("ERR"):
            return "ERR", [first]
        return "OTHER", [first]

    # ── 편의 명령 ────────────────────────────────────────
    def get_config(self) -> dict:
        # [CFG-ROBUST 2026-11-30] 1차 시도에서 응답이 없으면 세션을 재동기화하고
        # 다시 시도한다. 진입 직후 장치 라인 버퍼가 매직 꼬리로 어긋나 있으면
        # 두 번째 시도에서 정상 응답이 온다.
        last = None
        for attempt in range(3):
            try:
                self._open_command_line()
                st, lines = self.command("CFG", timeout=4.0)
                if st == "OK":
                    break
                last = ProtocolError(f"설정 조회 실패: {lines}")
            except ProtocolError as e:
                last = e
            if attempt < 2:
                self._log(f"설정 조회 무응답 — 세션 재동기화 후 재시도 ({attempt + 2}/3)")
                self._resync()
        else:
            raise last
        if st != "OK":
            raise last
        if st != "OK":
            raise ProtocolError(f"설정 조회 실패: {lines}")
        cfg = {}
        for ln in lines:
            if "=" in ln:
                k, v = ln.split("=", 1)
                cfg[k.strip()] = v.strip()
        return cfg

    def set_config(self, key: str, value: str) -> None:
        st, lines = self.command(f"SET {key} {value}")
        if st != "OK":
            raise ProtocolError(f"설정 변경 거부됨: {lines[0] if lines else '사유 없음'}")

    def erase(self, scope: str, progress=None) -> str:
        """2단계 확인. scope = CFG | ALL. 확인 토큰을 반환한다.

        [ERASE-PROGRESS 2026-11-30] 실제 소거는 플래시 페이지 소거 + 기본값 재기록
        이라 CFG 14초, ALL 은 그보다 길다. 그동안 아무 표시가 없으면 멈춘 것처럼
        보이므로 진행 시간을 콜백으로 알린다.
        """
        st, lines = self.command(f"ERASE {scope}", timeout=15.0)
        if st == "OK":
            return ""  # 토큰 없는 구현(이미 완료)
        if lines and lines[0].startswith("CONFIRM"):
            parts = lines[0].split()
            token = parts[1] if len(parts) > 1 else scope
            st2, lines2 = self.command(f"CONFIRM {token}", timeout=180.0,
                                       progress=progress)
            if st2 != "OK":
                raise ProtocolError(f"초기화 실패: {lines2}")
            return token
        raise ProtocolError(f"초기화 요청 거부됨: {lines or '응답 없음'}")

    FW_ENTER_ACK_SEC = 4.0      # WLWT-FW 확인 대기

    def enter_fw_mode(self, attempts: int = 3, on_line=None) -> str:
        """장치를 BOOT0 상태로 리셋시킨다. 실제로 받은 줄을 돌려준다.

        [FW-ENTER-RETRY 2026-12-21] 실측 19:3x: 6단계에서 업데이트 모드 전환이
        되지 않았다. 종전에는 FW 를 **한 번만** 보내고 3초 기다린 뒤 실패로 끝냈다.
        기기 쪽 라인 버퍼에 잔여 바이트가 남아 있으면 FW 가 잘린 명령으로 처리되어
        ("F" 만 도착하고 줄이 끝나지 않음) 장치가 아무 응답도 하지 않는다.
        이제 ① 보내기 전에 회선을 완전히 정리하고 ② 실패하면 세션을 다시 연 뒤
        재시도하며 ③ 받은 줄을 모두 보존해 화면에 그대로 보여 준다.
        """
        seen = []
        attempts = max(1, int(attempts))
        for i in range(attempts):
            try:
                self._quiesce(quiet=0.15, limit=1.0)
            except Exception:
                pass
            self.drain()
            # 미완성 라인을 끊는다. 이후 FW 가 줄의 첫 토큰이 된다.
            self._write(b"\r\n")
            time.sleep(0.15)
            self.drain()
            self._write(b"FW\r\n")
            self.last_activity = time.time()
            t0 = time.time()
            while time.time() - t0 < self.FW_ENTER_ACK_SEC:
                ln = self._readline(0.4)
                if ln is None:
                    continue
                txt = ln.strip()
                if not txt:
                    continue
                seen.append(txt)
                if on_line is not None:
                    try:
                        on_line(txt)
                    except Exception:
                        pass
                if FW_BYE in ln:
                    return " | ".join(seen[-4:])
            if i + 1 < attempts:
                try:
                    self._resync()
                except Exception:
                    pass
                time.sleep(0.3)
        raise ProtocolError(
            "장치가 업데이트 모드 전환을 확인하지 않았습니다.\n"
            f"받은 줄: {(' | '.join(seen[-8:]) if seen else '없음')}\n\n"
            "확인 순서 — ① 2단계 [진입]이 완료됐는지 ② 장치가 유휴 한도로 세션을 "
            "닫지 않았는지(다시 진입) ③ [업데이트 모드 전환] 버튼으로 단독 시도")

    def exit_session(self) -> None:
        # [EXIT-GUARD] 장치가 응답한 적이 없으면 세션이 열려 있지 않다.
        # 이때 EXIT 를 보내면 1200bps 로 복원된 계량기 회선에 잡음이 들어간다.
        if not self.ready_seen:
            return
        try:
            self.drain()
            self._write(b"EXIT\r\n")
            self._readline(1.0)
        except Exception:
            pass
        self.ready_seen = False


# ──────────────────────────────────────────────────────────────
# STM32CubeProgrammer CLI 연동
# ──────────────────────────────────────────────────────────────
class ProgrammerCli:
    """설치된 CubeProgrammer CLI 를 찾아 실행하고 단계 진행을 보고한다."""

    STEP_IDLE = "대기"
    STEP_CONNECT = "연결 중"
    STEP_ERASE = "소거 중"
    STEP_WRITE = "기록 중"
    STEP_VERIFY = "검증 중"
    STEP_DONE = "완료"

    def __init__(self):
        self.path: Optional[str] = None
        self._cache: Optional[str] = None
        self.last_search: List[str] = []

    # ── 탐색 ─────────────────────────────────────────────
    def _load_override(self) -> Optional[str]:
        d = _load_settings()
        dirty = False
        for key in ("programmer_cli", "programmer_cli_cached"):
            p = d.get(key)
            if _is_cli_path(p):
                return p
            if p:
                # [CLI-ONLY] 예전 버전이 저장한 GUI exe 등 잘못된 값 제거
                d.pop(key, None)
                dirty = True
        if dirty:
            _save_settings(d)
        return None

    def _remember(self, path: str) -> None:
        """[FAST-BOOT 2026-11-30] 찾은 경로를 저장한다.

        종전에는 매 실행마다 레지스트리 조회 -> 표준 경로 -> 드라이브 전체
        os.walk 를 다시 돌았다. Program Files 트리를 훑는 데만 수십 초가 걸려
        "도구 준비 완료 (39.4초)" 가 나왔다(실측). 한 번 찾으면 다음부터는
        settings.json 에서 즉시 읽어 준비 시간이 1초대로 줄어든다.
        """
        d = _load_settings()
        if d.get("programmer_cli_cached") != path:
            d["programmer_cli_cached"] = path
            _save_settings(d)

    def set_override(self, path: str) -> None:
        """사용자가 직접 지정한 경로를 저장한다."""
        d = _load_settings()
        d["programmer_cli"] = path
        _save_settings(d)
        self.path = path
        self._cache = path

    def clear_override(self) -> None:
        d = _load_settings()
        d.pop("programmer_cli", None)
        _save_settings(d)
        self._cache = None
        self.path = None

    def _from_registry(self) -> List[str]:
        """레지스트리에서 설치 경로를 찾는다 (언인스톨 항목 + App Paths + 전용 키)."""
        out: List[str] = []
        try:
            import winreg  # type: ignore
        except Exception:
            return out

        exe = "STM32_Programmer_CLI.exe"

        def add_dir(d):
            if d:
                d = d.strip('"').rstrip("\\")
                out.append(os.path.join(d, "bin", exe))
                out.append(os.path.join(d, exe))
                out.append(os.path.join(d, "STM32CubeProgrammer", "bin", exe))

        # (a) ST 전용 키
        for hive in (winreg.HKEY_LOCAL_MACHINE, winreg.HKEY_CURRENT_USER):
            for key in (r"SOFTWARE\STMicroelectronics\STM32CubeProgrammer",
                        r"SOFTWARE\WOW6432Node\STMicroelectronics\STM32CubeProgrammer",
                        r"SOFTWARE\STMicroelectronics\STM32Cube\STM32CubeProgrammer"):
                try:
                    with winreg.OpenKey(hive, key) as k:
                        for val in ("InstallPath", "Install_Dir", "Path", "InstallLocation"):
                            try:
                                v, _ = winreg.QueryValueEx(k, val)
                                add_dir(v)
                            except OSError:
                                continue
                except OSError:
                    continue

        # (b) App Paths
        for hive in (winreg.HKEY_LOCAL_MACHINE, winreg.HKEY_CURRENT_USER):
            for prefix in (r"SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths",
                           r"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\App Paths"):
                key = prefix + "\\" + exe
                try:
                    with winreg.OpenKey(hive, key) as k:
                        v, _ = winreg.QueryValueEx(k, "")
                        if v:
                            out.append(v.strip('"'))
                except OSError:
                    continue

        # (c) 언인스톨 목록 (DisplayName 에 STM32CubeProgrammer 포함)
        for hive, base in ((winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall"),
                           (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall"),
                           (winreg.HKEY_CURRENT_USER, r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall")):
            try:
                with winreg.OpenKey(hive, base) as root:
                    n = winreg.QueryInfoKey(root)[0]
            except OSError:
                continue
            for idx in range(n):
                try:
                    sub = winreg.EnumKey(root, idx)
                except OSError:
                    continue
                try:
                    with winreg.OpenKey(hive, base + "\\" + sub) as k:
                        try:
                            name, _ = winreg.QueryValueEx(k, "DisplayName")
                        except OSError:
                            continue
                        if not name or "stm32cubeprogrammer" not in str(name).lower().replace(" ", ""):
                            continue
                        for val in ("InstallLocation", "DisplayIcon"):
                            try:
                                v, _ = winreg.QueryValueEx(k, val)
                            except OSError:
                                continue
                            if not v:
                                continue
                            v = str(v).strip('"')
                            if v.lower().endswith(".exe"):
                                # [CLI-ONLY] DisplayIcon 은 GUI exe 를 가리킨다.
                                # exe 자체가 아니라 같은 폴더의 CLI 를 후보로 넣는다.
                                exe_dir = os.path.dirname(v)
                                out.append(os.path.join(exe_dir, exe))
                                add_dir(os.path.dirname(exe_dir))
                            else:
                                add_dir(v)
                except OSError:
                    continue
        return out

    def _from_known_paths(self) -> List[str]:
        """표준 설치 경로 + 모든 드라이브 문자."""
        out: List[str] = []
        sysname = platform.system()
        if sysname == "Windows":
            exe = "STM32_Programmer_CLI.exe"
            env = os.environ.get("STM32CUBEPROGRAMMER_HOME") or os.environ.get("STM32CUBEPROG_PATH")
            if env:
                out.append(os.path.join(env, "bin", exe))
                out.append(os.path.join(env, exe))
            subdirs = [
                os.path.join("STMicroelectronics", "STM32Cube", "STM32CubeProgrammer", "bin"),
                os.path.join("STMicroelectronics", "STM32CubeProgrammer", "bin"),
                os.path.join("STMicroelectronics", "STM32CubeProgrammer", "bin", "STM32CubeProgrammer"),
                os.path.join("ST", "STM32CubeProgrammer", "bin"),
                os.path.join("ST", "STM32Cube", "STM32CubeProgrammer", "bin"),
                os.path.join("STM32CubeProgrammer", "bin"),
            ]
            roots = []
            for drv in "CDEFGHIJKLMNOPQRSTUVWXYZ":
                r = drv + ":\\"
                if os.path.isdir(r):
                    roots.append(r)
            for r in roots:
                for base in ("Program Files", "Program Files (x86)", "ST", ""):
                    for sub in subdirs:
                        out.append(os.path.join(r, base, sub, exe))
            # 사용자 홈 / 로컬앱데이터
            for env_name in ("LOCALAPPDATA", "APPDATA", "ProgramData", "USERPROFILE"):
                b = os.environ.get(env_name)
                if b:
                    for sub in subdirs:
                        out.append(os.path.join(b, sub, exe))
        else:
            exe = "STM32_Programmer_CLI"
            out += [
                f"/usr/local/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/{exe}",
                f"/opt/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/{exe}",
                os.path.expanduser(f"~/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin/{exe}"),
                f"/Applications/STMicroelectronics/STM32Cube/STM32CubeProgrammer/"
                f"STM32CubeProgrammer.app/Contents/MacOs/bin/{exe}",
                f"/Applications/STMicroelectronics/STM32Cube/STM32CubeProgrammer/"
                f"STM32CubeProgrammer.app/Contents/Resources/bin/{exe}",
            ]
        w = self._which("STM32_Programmer_CLI.exe" if sysname == "Windows" else "STM32_Programmer_CLI")
        if w:
            out.append(w)
        return out

    def _from_drive_scan(self) -> List[str]:
        """설치 폴더를 얕게 훑는다 (표준 경로가 모두 빗나간 경우의 최후 수단)."""
        if platform.system() != "Windows":
            return []
        exe = "STM32_Programmer_CLI.exe"
        out: List[str] = []
        seeds = []
        for drv in "CDEFGHIJKLMNOPQRSTUVWXYZ":
            r = drv + ":\\"
            if not os.path.isdir(r):
                continue
            for base in (os.path.join(r, "Program Files"), os.path.join(r, "Program Files (x86)"),
                         r, os.path.join(r, "ST"), os.path.join(r, "STMicroelectronics")):
                if os.path.isdir(base):
                    seeds.append(base)
        for seed in seeds:
            base_depth = seed.rstrip("\\").count(os.sep)
            for dirpath, dirnames, filenames in os.walk(seed):
                if dirpath.count(os.sep) - base_depth >= 4:
                    dirnames[:] = []
                    continue
                dirnames[:] = [d for d in dirnames if d.lower() not in
                               ("windows", "winsxs", "temp", "cache", "node_modules", ".git")]
                if exe in filenames:
                    out.append(os.path.join(dirpath, exe))
        return out

    def locate(self, force: bool = False) -> Optional[str]:
        """설치된 STM32_Programmer_CLI 를 찾는다.

        우선순위: 사용자 지정 > 레지스트리 > 표준 경로 > 드라이브 스캔.
        self.last_search 에 탐색 근거를 남겨 진단에 사용한다.
        """
        if not force and _is_cli_path(self._cache):
            self.path = self._cache
            return self._cache

        self.last_search = []

        ov = self._load_override()
        if ov:
            self.last_search.append(f"사용자 지정: {ov}")
            self._cache, self.path = ov, ov
            return ov

        seen = set()
        stages = (
            ("레지스트리", self._from_registry()),
            ("표준 경로", self._from_known_paths()),
            ("드라이브 검색", self._from_drive_scan()),
        )
        for label, cands in stages:
            self.last_search.append(f"[{label}] 후보 {len(cands)}개")
            for c in cands:
                if not c or c in seen:
                    continue
                seen.add(c)
                if _is_cli_path(c):
                    self.last_search.append(f"  발견: {c}")
                    self._cache, self.path = c, c
                    self._remember(c)
                    return c
        self._cache = None
        self.path = None
        return None

    def verify(self, path: Optional[str] = None) -> Tuple[bool, str]:
        """찾은 실행 파일이 실제로 동작하는지 확인한다."""
        exe = path or self.path or self.locate()
        if not exe:
            return False, "경로 없음"
        if not _is_cli_path(exe):
            # [CLI-ONLY] GUI(STM32CubeProgrammer.exe)를 '--version' 으로 실행하지 않는다.
            return False, f"CLI 실행 파일이 아닙니다: {os.path.basename(str(exe))}"
        kw = {}
        if platform.system() == "Windows":
            kw["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            r = subprocess.run([exe, "--version"], capture_output=True, text=True,
                               timeout=15, cwd=os.path.dirname(exe) or None,
                               errors="replace", **kw)
            out = (r.stdout or "") + (r.stderr or "")
            # 첫 줄은 '-----' 장식선이므로 버전 번호를 직접 찾는다.
            m = re.search(r"STM32CubeProgrammer\s+(?:version\s*:?\s*)?v?(\d+(?:\.\d+)+)",
                          out, re.I)
            line = next((l.strip() for l in out.splitlines()
                         if l.strip() and l.strip().strip("-")), "")
            if r.returncode == 0:
                return True, (f"v{m.group(1)}" if m else line[:80]) or "정상"

            return False, f"종료 코드 {r.returncode}: {line[:60]}"
        except subprocess.TimeoutExpired:
            return False, "응답 시간 초과 (15초)"
        except Exception as e:
            return False, str(e)[:80]

    @staticmethod
    def _which(name: str) -> Optional[str]:
        import shutil
        return shutil.which(name)

    # ── 실행 ─────────────────────────────────────────────
    def run_kwargs(self) -> dict:
        """CLI 는 자기 폴더의 DLL 을 찾으므로 cwd 를 실행 파일 위치로 둔다."""
        d = os.path.dirname(self.path) if self.path else None
        return {"cwd": d} if d and os.path.isdir(d) else {}

    def build_args(self, port: str, filename: str,
                   addr: str = None, erase_all: bool = True,
                   quiet: bool = True, reset: bool = True) -> List[str]:
        """STM32_Programmer_CLI 인자 목록.

        [BOOT-SPLIT 2026-12-18] 종전 기본값은 addr=0x08000000 + `-e all` 이었다.
        부트로더가 4KB 로 앞에 상주하는 구조에서는 이 조합이 부트로더를 지우고
        그 자리에 앱을 쓴다. 이제 주소를 hex 내용으로 판정하고, 부트로더를 포함하지
        않는 hex 에 erase_all 을 요구하면 예외로 막는다.
        """
        if addr is None:
            addr = BOOT_BASE_ADDR if hex_covers_bootloader(filename) else APP_BASE_ADDR

        if erase_all and not hex_covers_bootloader(filename):
            raise ValueError(
                "이 hex 는 부트로더(0x08000000~0x08000FFF)를 포함하지 않습니다.\n"
                "-e all 은 풀칩 소거라 부트로더가 사라지고 SWD 로만 복구됩니다.\n"
                "부트로더까지 포함한 *_combined.hex 를 쓰거나, "
                "이미 소거된 앱 영역에만 기록하십시오.")

        args = [
            self.path or "STM32_Programmer_CLI",
            # [PARITY-WARN 2026-11-30] "parity=even" 을 넣으면 CLI 가
            # "Warning: Wrong connect parameter: parity=even" 를 출력한다.
            # ST UART 부트로더 기본값이 이미 even 이므로 인자를 빼서 경고를 없앤다.
            "-c", f"port={port}", f"br={BOOT_BAUD}",
        ]
        if erase_all:
            args += ["-e", "all"]
        args += ["-w", filename, addr, "-v"]
        if reset:
            args += ["-rst"]
        # [PROGRESS 2026-12-21] -q 는 "Download in Progress [====] 42%" 출력까지
        # 함께 끈다. 진행률을 쓰려면 -q 를 빼고 이 툴이 로그를 걸러야 한다.
        if quiet:
            args += ["-q"]
        # [FLASH-GUARD 2026-12-21] 부품 Flash(F_SIZE 실측)보다 큰 이미지는 보내지 않는다.
        #  128K 부품에 App192(155.2KB)를 기록하면 0x08020000 너머에서 실패해 앱이
        #  반쪽만 남고 장치가 부트로더에 갇힌다. 보내기 전에 막고 구성을 알려 준다.
        try:
            base_int = int(str(addr), 16)
        except ValueError:
            base_int = 0
        # [BOOT-GUARD 2026-12-21] 이미지가 부트로더 구간(0x08000000~0x08000FFF)을
        #  덮으면 거부한다. WRP 를 걸지 않는 구성에서 부트로더를 지키는 최소 방어선.
        _lo, _hi = _hex_range(filename)
        if _lo and _lo < BOOT_REGION_END and _hi > 0x08000000:
            raise ValueError(
                f"이 hex 는 부트로더 구간을 덮습니다 (0x{_lo:08X} ~ 0x{_hi:08X}).\n"
                "부트로더(0x08000000~0x08000FFF)는 현장에서 기록하지 않습니다.\n"
                "앱 전용 hex(0x08001000 시작)를 쓰거나, 부트로더는 SWD 로 퓨징하십시오.")

        kb_chip = int(getattr(self, "flash_kb", 0) or 0)
        if kb_chip and base_int >= APP_BASE_ADDR_INT:
            img_end = _hex_max_addr(filename)
            limit = 0x08000000 + kb_chip * 1024
            if img_end and img_end > limit:
                raise ValueError(
                    f"이 이미지는 Flash {kb_chip} KB 부품에 들어가지 않습니다.\n"
                    f"  이미지 끝  0x{img_end:08X}\n"
                    f"  Flash 끝  0x{limit:08X}  ({img_end - limit:,} B 초과)\n\n"
                    f"128K 부품이면 App128 구성(앱 슬롯 126,976 B 이하)으로 다시 빌드하고,\n"
                    f"192K 부품이면 F_SIZE 판독값을 먼저 확인하십시오.")
        return args

    # ── 실행 (진행률 스트리밍) ───────────────────────────
    def stream(self, args: List[str], on_line=None, on_pct=None,
               timeout: float = 900.0) -> Tuple[int, str]:
        """[PROGRESS 2026-12-21] CLI 출력을 실시간으로 읽어 진행률을 뽑는다.

        CLI 는 진행 막대를 캐리지리턴(\\r)으로 같은 줄을 덮어가며 그린다. 텍스트
        모드로 읽으면 \\r 이 \\n 으로 변환돼 막대가 수십 줄로 쌓이므로, 바이너리로
        받아 \\r 과 \\n 을 모두 구분자로 쓴다(어느 쪽이든 동작).
        """
        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            proc = subprocess.Popen(
                args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL, close_fds=True,
                **self.run_kwargs(), **kwargs)
        except Exception as e:
            return -1, f"실행 실패: {e}"

        fd = proc.stdout.fileno()
        buf = b""
        t0 = time.time()
        try:
            while True:
                if (time.time() - t0) > timeout:
                    try:
                        proc.kill()
                    except Exception:
                        pass
                    return -1, "시간 초과로 중단했습니다."
                try:
                    chunk = os.read(fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk
                while True:
                    # [PROGRESS-SMOOTH 2026-12-21] \b(0x08) 도 구분자로 쓴다.
                    # CLI 는 막대를 백스페이스로 되돌리며 다시 그리는데, 종전에는
                    # \r 과 \n 만 잘라서 \b 로 이어진 진행 조각이 개행을 만날 때까지
                    # 한 덩어리로 쌓였다(증상: 막대가 멈췄다가 한 줄로 폭발).
                    idx = [i for i in (buf.find(b"\n"), buf.find(b"\r"),
                                       buf.find(b"\b")) if i >= 0]
                    if not idx:
                        break
                    i = min(idx)
                    raw, buf = buf[:i], buf[i + 1:]
                    self._emit_line(raw, on_line, on_pct)
            if buf:
                self._emit_line(buf, on_line, on_pct)
        finally:
            try:
                proc.stdout.close()
            except Exception:
                pass
        try:
            rc = proc.wait(timeout=30)
        except Exception:
            rc = -1
        return rc, ""

    @staticmethod
    def _emit_line(raw: bytes, on_line, on_pct):
        """한 조각을 해석해 진행률/로그로 나눈다.

        [PROGRESS-SMOOTH 2026-12-21]
          · 제어문자(\b, \x00 등)를 먼저 제거한다. 화면에 마름모(⯁)로 찍히던 원인.
          · 퍼센트는 '가장 마지막' 값을 쓴다. 한 조각에 여러 개가 들어오면
            첫 값(2%)이 아니라 최신 값(48%)이 맞다.
          · 퍼센트 줄은 로그에 남기지 않고 진행률만 갱신한다(막대 잔해 방지).
          · 단계 전환을 알리는 문구는 퍼센트가 없어도 로그로 남긴다.
        """
        text = raw.decode("utf-8", "replace")
        text = "".join(ch for ch in text if ch >= " " or ch == "\t").strip()
        if not text:
            return

        pcts = re.findall(r"(\d{1,3})\s*%", text)
        if pcts and on_pct is not None:
            try:
                on_pct(min(100, int(pcts[-1])))
            except ValueError:
                pass
            # 진행/막대 줄은 로그에 남기지 않는다. 단, 완료·오류는 남긴다.
            keep = re.search(r"(complete|Complete|Verif|verified|Error|error|Fail|fail|Warning)",
                             text)
            if keep is None:
                return
            if len(pcts) > 1:
                text = re.sub(r"\s*\d{1,3}\s*%", "", text).strip()
                if not text:
                    return

        if on_line is not None:
            on_line(text)

    def read_mem(self, port: str, addr: int, length: int,
                 timeout: float = 40.0) -> Tuple[bool, bytes, str]:
        """플래시/EEPROM 을 읽어 바이트로 돌려준다 (-r)."""
        if not _is_cli_path(self.path):
            self.path = self.locate()
        if not _is_cli_path(self.path):
            return False, b"", "STM32CubeProgrammer 를 찾을 수 없습니다."
        tmp = os.path.join(tempfile.gettempdir(),
                           f"wlwt_rd_{os.getpid()}_{addr:08X}.bin")
        try:
            if os.path.exists(tmp):
                os.remove(tmp)
        except OSError:
            pass
        args = [self.path, "-c", f"port={port}", f"br={BOOT_BAUD}",
                "-r", f"0x{addr:08X}", f"0x{length:X}", tmp, "-q"]
        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            r = subprocess.run(args, capture_output=True, text=True,
                               timeout=timeout, errors="replace",
                               **self.run_kwargs(), **kwargs)
        except Exception as e:
            return False, b"", f"읽기 실패: {e}"
        log = ((r.stdout or "") + (r.stderr or "")).strip()
        data = b""
        try:
            with open(tmp, "rb") as fh:
                data = fh.read()
        except OSError:
            pass
        finally:
            try:
                os.remove(tmp)
            except OSError:
                pass
        if r.returncode != 0 or len(data) < length:
            return False, data, log or f"exit code {r.returncode}"
        return True, data, log

    def reset_device(self, port: str, timeout: float = 20.0) -> Tuple[bool, str]:
        """기록 후 장치를 리셋해 새 앱으로 기동시킨다."""
        if not _is_cli_path(self.path):
            self.path = self.locate()
        if not _is_cli_path(self.path):
            return False, "STM32CubeProgrammer 를 찾을 수 없습니다."
        args = [self.path, "-c", f"port={port}", f"br={BOOT_BAUD}", "-rst"]
        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            r = subprocess.run(args, capture_output=True, text=True,
                               timeout=timeout, errors="replace",
                               **self.run_kwargs(), **kwargs)
        except Exception as e:
            return False, f"리셋 실패: {e}"
        if r.returncode == 0:
            return True, ""
        return False, ((r.stdout or "") + (r.stderr or "")).strip()[:200]

    @staticmethod
    def parse_info(log: str) -> dict:
        """-ob displ 출력에서 칩/RDP 정보를 뽑는다.

        [CHIP-INFO 2026-11-30] GUI 는 접속하면 Device information 에
        칩 이름·Flash 크기·RDP 레벨을 먼저 보여준다. CLI 는 그 정보를
        -ob displ 로 받아야 하므로 툴이 대신 읽어 화면에 표시한다.
        """
        out = {}
        for raw in (log or "").splitlines():
            line = raw.rstrip()
            if ":" not in line:
                continue
            k, v = line.split(":", 1)
            k, v = k.strip().lower(), v.strip()
            if not v:
                continue
            if k in ("device name", "device id", "flash size", "chip id",
                     "rdp", "rdp level", "bootloader version", "device type"):
                out[k] = v
        return out

    def read_info(self, port: str) -> Tuple[bool, str, dict]:
        """칩 정보 + 옵션바이트를 읽는다 (장치가 BOOT0 상태여야 한다)."""
        if not _is_cli_path(self.path):
            self.path = None
            self.locate()
        if not _is_cli_path(self.path):
            return False, "STM32CubeProgrammer 를 찾을 수 없습니다.", {}
        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        args = [self.path, "-c", f"port={port}", f"br={BOOT_BAUD}", "-ob", "displ"]
        try:
            r = subprocess.run(args, capture_output=True, text=True, timeout=40,
                               errors="replace", **self.run_kwargs(), **kwargs)
        except Exception as e:
            return False, f"정보 읽기 실패: {e}", {}
        log = (r.stdout or "") + (r.stderr or "")
        out = self.parse_info(log)
        # [CHIP-KB-ONLY 2026-12-21] 부품 용량은 앱이 CFG 로 보고한다(실측 19:46:
        #  flash_kb=128). 앱 보고값이 있으면 여기서 **아무 것도 더 읽지 않는다.**
        #  19:46 실패의 원인은 6단계 진입 한 번에 CLI 를 5~6회 호출한 것이었다.
        #  호출마다 COM 을 열고 닫는 동안 부트로더가 유휴/노이즈로 상태를 잃고,
        #  결국 칩 정보가 오류로 끝난 뒤 장치가 앱으로 재부팅했다.
        #  이제 정상 경로는 CLI 호출 **1회**(-ob displ)뿐이다.
        known = int(getattr(self, "flash_kb", 0) or 0)
        if known:
            out["flash kb"] = known
            out["flash kb src"] = "앱 보고"
        else:
            kb, src = self.read_flash_kb_ex(port, allow_probe=True)
            if kb:
                out["flash kb"] = kb
                out["flash kb src"] = src
                try:
                    self.flash_kb = kb
                except Exception:
                    pass
        return r.returncode == 0, log.strip(), out

    def _fw_cli(self, port: str, extra, timeout: float):
        """CLI 를 짧게 실행하고 (rc, 출력원문) 을 돌려준다. 공통 인자 처리를 모은다."""
        if not _is_cli_path(self.path):
            self.path = self.locate()
        if not _is_cli_path(self.path):
            return 127, "STM32CubeProgrammer 를 찾을 수 없습니다."
        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        args = [self.path, "-c", f"port={port}", f"br={BOOT_BAUD}"] + list(extra)
        t0 = time.time()
        try:
            r = subprocess.run(args, capture_output=True, text=True, timeout=timeout,
                               errors="replace", **self.run_kwargs(), **kwargs)
        except Exception as e:      # noqa: BLE001
            dt = time.time() - t0
            self._trace_cli(list(extra), 126, dt)
            return 126, f"{e} 후 {dt:.1f}s"
        dt = time.time() - t0
        rc = r.returncode
        self._trace_cli(list(extra), rc, dt)
        return rc, ((r.stdout or "") + (r.stderr or "")).strip()

    def _trace_cli(self, argv, rc: int, dt: float) -> None:
        """[CLI-TRACE 2026-12-21] CLI 호출 1건의 (인자·exit·소요초)를 남긴다.

        실측 19:46: 전환은 됐는데 칩 정보가 오류로 끝나고 장치가 재부팅했다.
        6단계 진입 한 번에 CLI 를 여러 번 호출하는 구조라, 어느 호출이 오래
        걸려 장치를 놓쳤는지 시간으로 확인할 수 있어야 한다.
        """
        tr = getattr(self, "_cli_trace", None)
        if tr is None:
            tr = []
            try:
                self._cli_trace = tr
            except Exception:
                return
        op = " ".join(a for a in argv if not a.startswith("0x"))[:40]
        tr.append((op, rc, round(dt, 1)))
        if len(tr) > 40:
            del tr[:-40]

    def cli_trace_text(self) -> str:
        tr = getattr(self, "_cli_trace", []) or []
        if not tr:
            return "CLI 호출 기록 없음"
        return " · ".join(f"{o}({rc},{d}s)" for o, rc, d in tr)

    def boot_alive(self, port: str, timeout: float = 25.0) -> Tuple[bool, str]:
        """[BL-ALIVE 2026-12-21] 장치가 지금 UART 부트로더로 응답하는지 확인한다.

        앱 모드면 CLI 의 connect 자체가 실패하므로, 연결 후 옵션바이트 조회가
        성공하면 곧 "부트로더가 살아 있다" 는 뜻이다. 0227 에서 WRP 자동화를
        걷어내며 read_option_bytes 를 지웠는데 0230 이 그 이름을 그대로 불러
        `no attribute 'read_option_bytes'` 로 실패했다(실측 19:5x). 지금
        존재하는 _fw_cli 를 그대로 쓰고, 실패 사유 원문도 함께 돌려준다.
        """
        rc, log = self._fw_cli(port, ["-ob", "displ"], timeout)
        return (rc == 0), log

    @staticmethod
    def _ob_err_text(log: str) -> str:
        """CLI 로그에서 배너/구분선을 걷어내고 실제 오류 문장만 남긴다."""
        keep = []
        for ln in (log or "").splitlines():
            t = ln.strip()
            if not t or set(t) <= set("-"):
                continue
            if "STM32CubeProgrammer v" in t:
                continue
            keep.append(t)
        return (" / ".join(keep))[:500] or "(출력 없음)"

    def read_flash_kb(self, port: str) -> int:
        """Flash 크기(KB)를 장치에서 얻는다. 실패 시 0. (근거 문구는 flash kb src)"""
        kb, _src = self.read_flash_kb_ex(port)
        return kb

    def read_flash_kb_ex(self, port: str, allow_probe: bool = True) -> Tuple[int, str]:
        """(KB, 근거) — 근거는 'F_SIZE' 또는 '경계'.

        [FSIZE 2026-12-21] -ob displ 의 Flash 크기는 Device ID 추정값이라 128K
        부품에도 192K 로 찍힌다(실측). 부품 실물 값은 F_SIZE(0x1FF8007C)뿐인데,
        UART 부트로더가 시스템 메모리 읽기를 거부하면 -r / -r32 둘 다 실패한다
        (실측 18:37). 그때는 **플래시 경계 판정**으로 내려간다 — 부트로더의
        Read Memory 는 공장 기록된 실제 용량으로 범위를 검사하므로, 128K 경계
        (0x08020000)가 읽히면 192K, 안 읽히면 128K 다.
        """
        # 1) F_SIZE 직접 읽기 (-r32 는 콘솔로, -r 은 파일로)
        rc, log = self._fw_cli(port, ["-r32", f"0x{FW_FLASHSIZE_REG:08X}", "1"], 40.0)
        m = re.search(r"1FF8007C\s*:\s*(?:0x)?([0-9A-Fa-f]{1,8})", log or "", re.IGNORECASE)
        if m:
            kb = int(m.group(1), 16) & 0xFFFF
            if 32 <= kb <= 512:
                return kb, "F_SIZE"
        # 2) 파일로 받는 방식 (-r) — CLI 버전에 따라 출력 형식이 다르다
        try:
            ok, data, _msg = self.read_mem(port, FW_FLASHSIZE_REG, 4)
            if ok and len(data) >= 2:
                kb = data[0] | (data[1] << 8)
                if 32 <= kb <= 512:
                    return kb, "F_SIZE"
        except Exception:
            pass
        # 3) 플래시 경계 판정 — CLI 호출을 늘리므로 기본은 쓰지 않는다.
        if not allow_probe:
            return 0, ""
        kb = self._probe_flash_kb(port)
        return (kb, "경계") if kb else (0, "")

    def _probe_flash_kb(self, port: str) -> int:
        """플래시 경계를 읽어 용량을 판정한다. 0 = 판정 실패.

        192K 경계(0x08030000)가 읽히면 256K 이상, 128K 경계(0x08020000)가
        읽히면 192K, 둘 다 거부되면 128K. 범위를 벗어난 주소는 부트로더가
        NACK 하므로 예외/Access denied 가 곧 "그 용량이 아님" 이다.
        """
        def readable(addr: int) -> bool:
            try:
                ok, data, _m = self.read_mem(port, addr, 4)
            except Exception:
                return False
            return bool(ok) and len(data) >= 4
        if readable(0x08030000):
            return 256
        if readable(0x08020000):
            return 192
        # 128K 경계가 거부됐다 → 128K (한 번 더 확인: 마지막 4바이트는 읽혀야 한다)
        if readable(0x0801FFFC):
            return 128
        return 0

    GUI_NAME = "STM32CubeProgrammer.exe"

    def _gui_override(self) -> Optional[str]:
        p = _load_settings().get("cube_gui")
        if p and os.path.isfile(p):
            return p
        return None

    def set_gui_override(self, path: str) -> None:
        d = _load_settings()
        d["cube_gui"] = path
        _save_settings(d)

    def find_gui(self) -> Optional[str]:
        """GUI 실행 파일(STM32CubeProgrammer.exe)을 찾는다.

        [GUI-LAUNCH 2026-11-30] CLI 경로만 알고 GUI 이름을 추측하면 빗나간다.
        설치 폴더 구조가 버전마다 달라서 아래 순서로 실제 파일을 확인한다.
          1) 사용자가 직접 지정한 경로(settings.json: cube_gui)
          2) CLI 와 같은 폴더 / 한 단계 위 폴더 / 그 하위 2단계
          3) 시작 메뉴의 STM32CubeProgrammer 바로가기(.lnk)
        """
        ov = self._gui_override()
        if ov:
            return ov

        # [CUBE-GUI-FIX 2026-12-15] 시작 메뉴 바로가기(.lnk)를 exe 보다 먼저 본다.
        #  설치 프로그램이 만든 .lnk 는 작업 폴더와 실행 컨텍스트가 올바르게 설정돼 있어
        #  번들 JRE 를 정상적으로 찾는다. exe 를 직접 때리면 아래 open_gui 주석의
        #  java architecture 오류가 나는 환경이 있다.
        lnk = self._find_gui_lnk()
        if lnk:
            return lnk

        cli = self.path or self.locate()
        roots: List[str] = []
        if cli:
            d = os.path.dirname(cli)
            roots += [d, os.path.dirname(d)]
        for env in ("STM32CUBEPROGRAMMER_HOME", "STM32CUBEPROG_PATH"):
            v = os.environ.get(env)
            if v:
                roots += [v, os.path.join(v, "bin")]
        for root in list(roots):
            for sub in ("bin", "STM32CubeProgrammer", os.path.join("bin", "STM32CubeProgrammer")):
                roots.append(os.path.join(root, sub))

        want = self.GUI_NAME.lower()
        seen = set()
        for root in roots:
            if not root or root in seen or not os.path.isdir(root):
                continue
            seen.add(root)
            # (a) 정확한 이름
            for name in (self.GUI_NAME, "STM32CubeProgrammer"):
                cand = os.path.join(root, name)
                if os.path.isfile(cand):
                    return cand
            # (b) 폴더 안의 exe 중 이름에 cubeprogrammer 포함(CLI/도구 제외)
            try:
                for f in os.listdir(root):
                    low = f.lower()
                    if not low.endswith(".exe"):
                        continue
                    if "cubeprogrammer" in low and "cli" not in low and "sw" not in low:
                        return os.path.join(root, f)
            except Exception:
                pass

        # (c) 시작 메뉴 바로가기 — 위에서 먼저 시도했으므로 여기서는 재시도하지 않는다.
        return None

    def _find_gui_lnk(self):
        """시작 메뉴의 STM32CubeProgrammer 바로가기(.lnk)를 찾는다.

        [CUBE-GUI-FIX 2026-12-15] exe 직접 실행보다 .lnk 가 안전하다.
        설치 프로그램이 만든 바로가기는 작업 폴더/타깃 인자를 올바르게 갖고 있어,
        부모 프로세스의 자바 환경변수 영향을 덜 받는다.
        """
        if platform.system() != "Windows":
            return None
        bases = [
            os.path.join(os.environ.get("ProgramData", r"C:\ProgramData"),
                         "Microsoft", "Windows", "Start Menu", "Programs"),
            os.path.join(os.environ.get("APPDATA", ""),
                         "Microsoft", "Windows", "Start Menu", "Programs"),
        ]
        for base in bases:
            if not base or not os.path.isdir(base):
                continue
            for dirpath, dirnames, filenames in os.walk(base):
                if dirpath.count(os.sep) - base.count(os.sep) > 3:
                    dirnames[:] = []
                    continue
                for f in filenames:
                    low = f.lower()
                    if low.endswith(".lnk") and "cubeprogrammer" in low and "cli" not in low:
                        return os.path.join(dirpath, f)
        return None

    @staticmethod
    def _clean_gui_env(exe_dir: str) -> dict:
        """GUI 자식 프로세스용 깨끗한 환경을 만든다.

        [FROZEN-ENV 2026-12-15] PyInstaller onefile 은 _MEIPASS 를 PATH/DLL 검색 경로에
        넣고 TCL/TK 등 변수를 설정한다. 이것이 CubeProgrammer GUI 로 상속되면
        CubeProgrammer_API.dll 의존 DLL(MSVCP140 등)을 _MEI 폴더에서 잘못 읽어
        'CubeProgrammer_API or one of its dependencies is missing' 로 죽는다(exe 에서만 재현).
        """
        env = dict(os.environ)
        for k in ("JAVA_HOME", "JRE_HOME", "JDK_HOME",
                  "JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH",
                  "TCL_LIBRARY", "TK_LIBRARY", "_MEIPASS2",
                  "PYTHONHOME", "PYTHONPATH"):
            env.pop(k, None)
        for k in list(env.keys()):
            if k.upper().startswith("_PYI"):
                env.pop(k, None)

        mei = getattr(sys, "_MEIPASS", None)
        parts = [p for p in env.get("PATH", "").split(os.pathsep) if p]
        if mei:
            mei_n = os.path.normcase(os.path.abspath(mei))
            parts = [p for p in parts
                     if not os.path.normcase(os.path.abspath(p)).startswith(mei_n)]
        if exe_dir:
            parts.insert(0, exe_dir)
        env["PATH"] = os.pathsep.join(parts)
        return env

    @staticmethod
    def _reset_dll_dir():
        """[FROZEN-ENV] 부트로더가 설정한 SetDllDirectory(_MEIPASS) 를 해제한다.
        자식 프로세스는 생성 시점의 DLL 검색 경로를 상속하므로 생성 직전에 호출한다."""
        if platform.system() != "Windows" or not getattr(sys, "frozen", False):
            return None
        try:
            import ctypes
            ctypes.windll.kernel32.SetDllDirectoryW(None)
            return getattr(sys, "_MEIPASS", None)
        except Exception:
            return None

    @staticmethod
    def _restore_dll_dir(prev):
        if prev:
            try:
                import ctypes
                ctypes.windll.kernel32.SetDllDirectoryW(prev)
            except Exception:
                pass

    def open_gui(self) -> Tuple[bool, str]:
        """STM32CubeProgrammer GUI 를 실행한다(기록은 사용자가 GUI 에서 수행)."""
        exe = self.find_gui()
        if not exe:
            return False, ("STM32CubeProgrammer GUI 실행 파일을 찾지 못했습니다.\n"
                           "다음 화면에서 STM32CubeProgrammer.exe 를 직접 선택해 주십시오.\n"
                           "(보통 ...\\STMicroelectronics\\STM32Cube\\STM32CubeProgrammer\\bin\\"
                           "STM32CubeProgrammer.exe)")
        if platform.system() != "Windows":
            try:
                subprocess.Popen([exe], **self.run_kwargs())
                return True, exe
            except Exception as e:
                return False, f"GUI 실행 실패: {e}"

        is_lnk = exe.lower().endswith(".lnk")
        exe_dir = "" if is_lnk else (os.path.dirname(exe) or "")
        env = self._clean_gui_env(exe_dir)
        flags = (getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
                 | getattr(subprocess, "DETACHED_PROCESS", 0))

        prev = self._reset_dll_dir()
        try:
            if is_lnk:
                # [FROZEN-ENV] os.startfile 은 env 를 지정할 수 없다.
                # 정리된 env 로 cmd 의 start 를 거쳐 바로가기를 연다.
                subprocess.Popen(
                    ["cmd.exe", "/c", "start", "", exe],
                    env=env, close_fds=True,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                )
                return True, exe

            proc = subprocess.Popen(
                [exe], cwd=exe_dir or None, env=env,
                close_fds=True, creationflags=flags,
            )
        except Exception as e:
            return False, f"GUI 실행 실패: {e}"
        finally:
            self._restore_dll_dir(prev)

        time.sleep(1.5)
        rc = proc.poll()
        if rc is not None:
            return False, (
                f"STM32CubeProgrammer 가 즉시 종료했습니다(exit code {rc}).\n\n"
                "확인 순서:\n"
                "  1) 시작 메뉴의 STM32CubeProgrammer 바로가기로 직접 실행\n"
                "  2) JAVA_HOME / JRE_HOME / _JAVA_OPTIONS 환경변수 제거 후 재시도\n"
                "  3) Microsoft Visual C++ 2015-2022 재배포 패키지(x64) 설치/복구\n"
                "  4) 그래도 안 되면 칩 정보 읽기(CLI)는 정상이므로 CLI 로 기록"
            )
        return True, exe

# ──────────────────────────────────────────────────────────────
# 색상 / 스타일
# ──────────────────────────────────────────────────────────────
C_NAVY = "#12305c"
C_NAVY_D = "#0d2547"
C_BLUE = "#2f6fb5"
C_BG = "#f4f6fa"
C_WHITE = "#ffffff"
C_TEXT = "#1c2430"
C_MUTED = "#6b7789"
C_LINE = "#d6dde7"
C_RO   = "#eef1f5"   # [RO-GRAY] 읽기 전용 항목 바탕
C_OK = "#1e8449"
C_WARN = "#b9770e"
C_ERR = "#c0392b"
C_STEP_DONE = "#1e8449"

FONT = "Malgun Gothic" if platform.system() == "Windows" else "Noto Sans CJK KR"


def ui_font(size: int, bold: bool = False) -> Tuple[str, int, str]:
    return (FONT, size, "bold" if bold else "normal")


@dataclass
class AppState:
    port: str = ""
    config: dict = field(default_factory=dict)
    orig_config: dict = field(default_factory=dict)
    fw_path: str = ""
    step: int = 0
    entered: bool = False


# ──────────────────────────────────────────────────────────────
# 준비 화면(스플래시)
# ──────────────────────────────────────────────────────────────
class _Splash(tk.Toplevel):
    """실행 직후 표시되는 준비 화면.

    PyInstaller onefile 은 실행 직후 압축 해제에 수 초가 걸리고, Tk 위젯 생성과
    시리얼 포트 열거도 수백 ms~수 초가 걸린다. 그 동안 화면이 비어 있으면
    "실행이 안 된 것"처럼 보이므로 즉시 이 창을 띄우고 애니메이션으로
    동작 중임을 보여준다.
    """

    SPIN = "\u280b\u2819\u2839\u2838\u283c\u2834\u2826\u2827\u2807\u280f"
    W, H = 430, 216

    def __init__(self, master):
        super().__init__(master)
        self.overrideredirect(True)
        try:
            self.attributes("-topmost", True)
        except Exception:
            pass
        self.configure(bg=C_NAVY, highlightthickness=2, highlightbackground=C_BLUE)
        try:
            sw = self.winfo_screenwidth()
            sh = self.winfo_screenheight()
            self.geometry(f"{self.W}x{self.H}+{max(0,(sw-self.W)//2)}+{max(0,(sh-self.H)//3)}")
        except Exception:
            pass

        tk.Label(self, text="WL_wt", bg=C_NAVY, fg=C_WHITE,
                 font=ui_font(26, True)).pack(pady=(34, 0))
        tk.Label(self, text="현장 유지보수 도구를 준비하고 있습니다", bg=C_NAVY, fg="#9db4d4",
                 font=ui_font(10)).pack(pady=(4, 0))

        row = tk.Frame(self, bg=C_NAVY)
        row.pack(pady=(24, 0))
        self.lbl_spin = tk.Label(row, text=self.SPIN[0], bg=C_NAVY, fg="#ffd166",
                                 font=ui_font(17, True), width=2)
        self.lbl_spin.pack(side="left")
        self.lbl_step = tk.Label(row, text="시작하는 중\u2026", bg=C_NAVY, fg="#c9d8ec",
                                 font=ui_font(10))
        self.lbl_step.pack(side="left", padx=(6, 0))

        self.lbl_note = tk.Label(self, text="", bg=C_NAVY, fg="#6f8cb0", font=ui_font(8))
        self.lbl_note.pack(side="bottom", pady=12)

        self._i = 0
        self._alive = True
        self.deiconify()
        self.lift()
        self._animate()

    def _animate(self):
        if not self._alive:
            return
        self._i = (self._i + 1) % len(self.SPIN)
        try:
            self.lbl_spin.configure(text=self.SPIN[self._i])
        except Exception:
            return
        self.after(90, self._animate)

    def set_step(self, text):
        try:
            self.lbl_step.configure(text=text)
        except Exception:
            pass

    def set_note(self, text):
        try:
            self.lbl_note.configure(text=text)
        except Exception:
            pass

    def close(self):
        self._alive = False
        try:
            self.destroy()
        except Exception:
            pass


# ──────────────────────────────────────────────────────────────
# 메인 애플리케이션
# ──────────────────────────────────────────────────────────────
class FieldToolApp(tk.Tk):

    STEPS = [
        ("1", "연결 준비", "USB-시리얼 케이블과 포트를 선택합니다"),
        ("2", "장치 진입", "버튼을 누른 뒤 자석으로 리셋하면 자동으로 진입합니다"),
        ("3", "상태 확인", "현재 설정값과 배터리를 읽습니다"),
        ("4", "설정 변경", "운영 / 장치 / 정보 탭에서 값을 수정하고 변경분만 적용"),
        ("5", "공장 초기화", "필요한 경우에만 실행합니다"),
        ("6", "펌웨어 업데이트", "STM32CubeProgrammer 로 기록합니다"),
    ]

    BUSY_SPIN = "\u280b\u2819\u2839\u2838\u283c\u2834\u2826\u2827\u2807\u280f"

    def __init__(self):
        self._boot_t0 = time.time()
        super().__init__()
        self.title(f"{APP_TITLE}  v{APP_VERSION}")
        self.geometry("1180x800")
        self.minsize(1080, 720)
        self.configure(bg=C_BG)
        self.withdraw()          # 본문은 준비가 끝난 뒤에 보여준다

        self.state_ = AppState()
        self.q: "queue.Queue[tuple]" = queue.Queue()
        # [THREAD-SAFE-LOG 2026-11-30] 링크 콜백은 작업 스레드에서 호출된다.
        # Tk 위젯을 다른 스레드에서 직접 만지면 교착이 생겨 송신 루프가 멈춘다.
        # (실측: 포트 열림/대기 시작 뒤 송신이 끊기고 장치가 20초 무응답으로 종료)
        self.link = WlwtLink(self._th_log)
        self._busy = False
        self._cancel = False
        self._combo_vars: dict = {}
        self._field_widgets: dict = {}
        self._hint_labels: list = []
        self._spinner_i = 0
        self._busy_text = ""
        self._close_pending = False
        # 장치를 BOOT0 로 넘겨 포트를 닫아 둔 상태인지 (칩 정보 읽기 직후)
        self._fw_ready = False
        # [CHIP-STALE 2026-12-21] 마지막으로 성공한 칩 정보와 그 시각.
        #  장치 세션이 바뀌면(포트 열기/닫기, 진입, 업데이트 완료) 무효화한다.
        self._chip_text = ""
        self._chip_ts = ""
        self._chip_kb = 0
        # [JOB-GEN 2026-11-30] 작업 세대. 포트를 닫거나 새 작업을 시작하면 증가시켜
        # 이전 작업 스레드의 결과가 뒤늦게 도착해도 무시한다.
        self._job_gen = 0
        self.prog = None
        self.btn_close_port = None
        self.lbl_busy = None
        # [APP-UPDATE 2026-12-21] 6단계 앱 전용 갱신 상태
        self._fw_file = None
        self._fw_stage = "connect"
        self._fw_last_p = 0.0
        self._fw_eta = ""
        self._fw_ramp = {}
        self._fw_ramp_stop = None
        self._fw_pbar = None
        self._fw_log = None
        self.lbl_fwpct = None
        self.lbl_fwstage = None
        self.lbl_fwinfo = None
        self.btn_fw_auto = None
        # [FW-MUTEX 2026-12-21] 자동 업데이트 / 수동 GUI 는 서로 배타적이다.
        self._fw_auto_running = False
        self._fw_gui_active = False

        # 준비 화면을 먼저 띄우고, 무거운 초기화는 _boot_tick 이 단계별로 실행한다.
        self._splash = _Splash(self)
        # 순서 주의: _build_layout 안의 6단계 화면이 ProgrammerCli 를 참조하므로
        # 도구 탐색(_boot_programmer)을 레이아웃보다 먼저 실행해야 한다.
        self._boot_steps = [
            ("화면 구성", self._build_styles),
            ("장치 도구 확인", self._boot_programmer),
            ("메뉴 구성", self._boot_layout),
            ("단계 초기화", self._boot_first_step),
        ]
        self._boot_i = 0
        self.after(20, self._boot_tick)

    # ── 준비 단계 ────────────────────────────────────────
    def _boot_tick(self):
        if self._boot_i >= len(self._boot_steps):
            self._finish_boot()
            return
        label, fn = self._boot_steps[self._boot_i]
        self._boot_i += 1
        if self._splash is not None:
            self._splash.set_step(f"{label}\u2026")
            self._splash.set_note(f"{self._boot_i}/{len(self._boot_steps)}")
        try:
            self.update_idletasks()
        except Exception:
            pass
        try:
            fn()
        except Exception as e:                       # noqa: BLE001
            print(f"[boot] {label} 실패: {e}", file=sys.stderr)
        self.after(30, self._boot_tick)

    def _boot_layout(self):
        self._build_layout()

    def _boot_first_step(self):
        self._show_step(0)
        self.protocol("WM_DELETE_WINDOW", self._on_close)
        self.after(80, self._poll_queue)

    def _boot_programmer(self):
        # [FAST-BOOT 2026-11-30] CubeProgrammer 탐색은 실행 직후가 아니라
        # 6단계(펌웨어 업데이트)에서 필요할 때 한다. 여기서는 이미 저장된
        # 경로만 즉시 물려준다(없으면 prog.path=None 으로 두고 넘어간다).
        self.prog = ProgrammerCli()
        cached = self.prog._load_override()
        if cached:
            self.prog.path = cached
            self.prog._cache = cached

    def _finish_boot(self):
        if self._splash is not None:
            self._splash.set_step("준비 완료")
        try:
            self.update_idletasks()
        except Exception:
            pass
        _apply_window_icon(self)      # 1024px 아이콘 디코딩 - 화면 표시 뒤에 한다
        if self._splash is not None:
            self._splash.close()
            self._splash = None
        self.deiconify()
        self.lift()
        try:
            self.focus_force()
        except Exception:
            pass
        self.log(f"도구 준비 완료 ({time.time() - self._boot_t0:.1f}초)")

    # ── 작업 중 표시 ─────────────────────────────────────
    def _set_busy_ui(self, on: bool, text: str = ""):
        self._busy_text = text
        if self.lbl_busy is None:
            return
        if on:
            self._spinner_tick()
        else:
            try:
                self.lbl_busy.configure(text="")
            except Exception:
                pass

    def _spinner_tick(self):
        if not self._busy or self.lbl_busy is None:
            if self.lbl_busy is not None:
                try:
                    self.lbl_busy.configure(text="")
                except Exception:
                    pass
            return
        i = self._spinner_i % len(self.BUSY_SPIN)
        self._spinner_i += 1
        try:
            self.lbl_busy.configure(text=f"{self.BUSY_SPIN[i]}  {self._busy_text}")
        except Exception:
            return
        self.after(120, self._spinner_tick)

    # ── 스타일 ───────────────────────────────────────────
    def _build_styles(self):
        st = ttk.Style(self)
        try:
            st.theme_use("clam")
        except Exception:
            pass
        st.configure("TFrame", background=C_BG)
        st.configure("Card.TFrame", background=C_WHITE)
        st.configure("TLabel", background=C_BG, foreground=C_TEXT, font=ui_font(10))
        st.configure("Card.TLabel", background=C_WHITE, foreground=C_TEXT, font=ui_font(10))
        st.configure("H1.TLabel", background=C_WHITE, foreground=C_NAVY, font=ui_font(19, True))
        st.configure("H2.TLabel", background=C_WHITE, foreground=C_NAVY, font=ui_font(12, True))
        st.configure("Muted.TLabel", background=C_WHITE, foreground=C_MUTED, font=ui_font(9))
        st.configure("Big.TButton", font=ui_font(11, True), padding=(18, 10))
        st.configure("Accent.TButton", font=ui_font(11, True), padding=(20, 11),
                     background=C_BLUE, foreground=C_WHITE, borderwidth=0, focusthickness=0)
        st.map("Accent.TButton",
               background=[("active", "#255a94"), ("disabled", "#a9bdd6")],
               foreground=[("disabled", "#eef2f8")])
        st.configure("Treeview", font=ui_font(10), rowheight=26, fieldbackground=C_WHITE,
                     background=C_WHITE, borderwidth=0)
        st.configure("Treeview.Heading", font=ui_font(9, True), background="#e8eef7",
                     foreground=C_NAVY, relief="flat", padding=(6, 6))
        st.map("Treeview", background=[("selected", "#d6e4f7")],
               foreground=[("selected", C_TEXT)])
        st.configure("TProgressbar", background=C_BLUE, troughcolor="#e3e9f2",
                     borderwidth=0, thickness=18)
        st.configure("Nav.TButton", font=ui_font(10), padding=(10, 8), anchor="w")
        st.configure("TNotebook", background=C_BG)
        st.configure("TLabelframe", background=C_WHITE, borderwidth=1, relief="solid")
        st.configure("TLabelframe.Label", background=C_WHITE, foreground=C_NAVY, font=ui_font(10, True))

    # ── 레이아웃 ─────────────────────────────────────────
    def _build_layout(self):
        # 상단 헤더
        head = tk.Frame(self, bg=C_NAVY, height=70)
        head.pack(side="top", fill="x")
        head.pack_propagate(False)
        tk.Label(head, text="WL_wt  현장 유지보수 도구", bg=C_NAVY, fg=C_WHITE,
                 font=ui_font(16, True)).pack(side="left", padx=24, pady=16)
        tk.Label(head, text="계량기 UART 접속 · 설정 · 펌웨어 업데이트", bg=C_NAVY, fg="#9db4d4",
                 font=ui_font(9)).pack(side="left", pady=24)
        # 우측 상단: 연결 상태 + (포트가 열렸을 때만) 포트 닫기 버튼
        self.connbox = tk.Frame(head, bg=C_NAVY)
        self.connbox.pack(side="right", padx=(0, 18))
        self.lbl_conn = tk.Label(self.connbox, text="●  연결 안 됨", bg=C_NAVY, fg="#ff9a9a",
                                 font=ui_font(10, True))
        self.lbl_conn.pack(side="left", padx=(0, 10))
        self.btn_close_port = tk.Button(
            self.connbox, text="\u2715  포트 닫기", command=self._close_port,
            bg="#2f5580", fg=C_WHITE, activebackground=C_ERR, activeforeground=C_WHITE,
            font=ui_font(9, True), bd=0, cursor="hand2", padx=12, pady=5)
        # pack 은 _set_port_state(True) 에서 수행한다.
        # 포트가 닫혀 있을 때는 자리를 차지하지 않는다.

        # 작업 중 스피너 (헤더 좌측에 표시)
        self.lbl_busy = tk.Label(head, text="", bg=C_NAVY, fg="#ffd166", font=ui_font(9, True))
        self.lbl_busy.pack(side="right", padx=(0, 8))

        body = tk.Frame(self, bg=C_BG)
        body.pack(side="top", fill="both", expand=True)

        # 좌측 단계 네비게이션
        nav = tk.Frame(body, bg=C_NAVY_D, width=232)
        nav.pack(side="left", fill="y")
        nav.pack_propagate(False)
        tk.Label(nav, text="진행 순서", bg=C_NAVY_D, fg="#7f9bc0",
                 font=ui_font(9, True)).pack(anchor="w", padx=18, pady=(18, 8))
        self.nav_btns = []
        for i, (num, title, _desc) in enumerate(self.STEPS):
            b = tk.Button(nav, text=f"  {num}.  {title}", bg=C_NAVY_D, fg="#c9d8ec",
                          activebackground=C_BLUE, activeforeground=C_WHITE,
                          font=ui_font(10), bd=0, anchor="w", cursor="hand2",
                          command=lambda idx=i: self._nav_click(idx))
            b.pack(fill="x", padx=8, pady=2, ipady=7)
            self.nav_btns.append(b)

        tk.Frame(nav, bg=C_NAVY_D, height=12).pack(fill="x")
        tk.Label(nav, text="도움말", bg=C_NAVY_D, fg="#7f9bc0",
                 font=ui_font(9, True)).pack(anchor="w", padx=18, pady=(8, 4))
        for t in ("· 계량기 선은 반드시 분리", "· 케이블은 3.3V TTL 전용",
                  "· 재시도는 30초 간격 3회까지"):
            tk.Label(nav, text=t, bg=C_NAVY_D, fg="#8fa6c4",
                     font=ui_font(8)).pack(anchor="w", padx=18)

        # 우측 컨텐츠
        right = tk.Frame(body, bg=C_BG)
        right.pack(side="left", fill="both", expand=True)

        # 하단 고정 영역을 먼저 배치한다.
        # (본문을 먼저 expand 로 pack 하면 창이 작을 때 하단 버튼이 밀려 잘린다.)
        # 하단 버튼 바
        bar2 = tk.Frame(right, bg=C_BG)
        bar2.pack(side="bottom", fill="x", padx=18, pady=(8, 10))
        self.btn_prev = ttk.Button(bar2, text="← 이전", style="Big.TButton",
                                   command=self._prev_step)
        self.btn_prev.pack(side="left")
        self.btn_next = ttk.Button(bar2, text="다음 →", style="Accent.TButton",
                                   command=self._next_step)
        self.btn_next.pack(side="right")

        # 로그 패널
        logframe = tk.Frame(right, bg=C_BG)
        logframe.pack(side="bottom", fill="x", padx=18, pady=(0, 6))
        bar = tk.Frame(logframe, bg=C_BG)
        bar.pack(fill="x")
        tk.Label(bar, text="진행 로그", bg=C_BG, fg=C_MUTED,
                 font=ui_font(9, True)).pack(side="left")
        tk.Button(bar, text="지우기", bd=0, bg=C_BG, fg=C_BLUE, font=ui_font(8),
                  cursor="hand2", command=self._clear_log).pack(side="right")
        self.logbox = tk.Text(logframe, height=6, bg="#0f1723", fg="#bcd0e8",
                              insertbackground=C_WHITE, font=("Consolas", 9),
                              bd=0, wrap="word", padx=10, pady=8)
        self.logbox.pack(fill="x", pady=(4, 0))
        self.logbox.configure(state="disabled")

        # 본문은 마지막에 pack → 남은 공간만 차지한다.
        self.content_host = tk.Frame(right, bg=C_BG)
        self.content_host.pack(side="top", fill="both", expand=True, padx=18, pady=(16, 0))

        self.frames = [self._make_frame(i) for i in range(len(self.STEPS))]
        self.minsize(1120, 780)

    def _make_frame(self, idx: int) -> tk.Frame:
        f = tk.Frame(self.content_host, bg=C_WHITE, highlightbackground=C_LINE,
                     highlightthickness=1)
        builders = [
            self._build_step_connect,
            self._build_step_enter,
            self._build_step_status,
            self._build_step_edit,
            self._build_step_erase,
            self._build_step_fw,
        ]
        builders[idx](f)
        return f

    # ── 공통 위젯 ────────────────────────────────────────
    def _card_header(self, parent, step_idx: int):
        num, title, desc = self.STEPS[step_idx]
        tk.Label(parent, text=f"STEP {num}", bg=C_WHITE, fg=C_BLUE,
                 font=ui_font(9, True)).pack(anchor="w", padx=26, pady=(22, 2))
        tk.Label(parent, text=title, bg=C_WHITE, fg=C_NAVY,
                 font=ui_font(19, True)).pack(anchor="w", padx=26)
        tk.Label(parent, text=desc, bg=C_WHITE, fg=C_MUTED,
                 font=ui_font(10)).pack(anchor="w", padx=26, pady=(4, 14))
        tk.Frame(parent, bg=C_LINE, height=1).pack(fill="x", padx=26)

    def _note(self, parent, text: str, kind: str = "info"):
        colors = {"info": (C_BLUE, "#eef4fc"), "warn": (C_WARN, "#fdf6ea"),
                  "err": (C_ERR, "#fdeeec"), "ok": (C_OK, "#eef8f1")}
        bar, bg = colors.get(kind, colors["info"])
        wrap = tk.Frame(parent, bg=bg)
        wrap.pack(fill="x", padx=26, pady=(10, 0))
        tk.Frame(wrap, bg=bar, width=4).pack(side="left", fill="y")
        lbl = tk.Label(wrap, text=text, bg=bg, fg=C_TEXT, font=ui_font(9),
                       justify="left", anchor="w", wraplength=720)
        lbl.pack(side="left", padx=12, pady=10, fill="x", expand=True)
        return wrap

    # ── STEP 1 : 연결 준비 ───────────────────────────────
    def _build_step_connect(self, f):
        self._card_header(f, 0)
        self._note(f, "① 계량기 연결선을 단말기에서 분리합니다.\n"
                      "② USB-시리얼(3.3V TTL)을 아래와 같이 연결합니다.\n"
                      "     PC TX → 단말기 RX   /   PC RX → 단말기 TX   /   GND ↔ GND", "warn")

        box = tk.Frame(f, bg=C_WHITE)
        box.pack(fill="x", padx=26, pady=(16, 0))
        tk.Label(box, text="통신 포트", bg=C_WHITE, fg=C_TEXT,
                 font=ui_font(10, True)).grid(row=0, column=0, sticky="w")
        self.cmb_port = ttk.Combobox(box, width=52, state="readonly", font=ui_font(10))
        self.cmb_port.grid(row=0, column=1, padx=10, sticky="w")
        ttk.Button(box, text="새로고침", command=self._refresh_ports).grid(row=0, column=2, padx=4)

        self.lbl_serial_state = tk.Label(f, text="", bg=C_WHITE, fg=C_MUTED, font=ui_font(9))
        self.lbl_serial_state.pack(anchor="w", padx=26, pady=(10, 0))

        ttk.Button(f, text="포트 열기 (115200 8N1)", style="Accent.TButton",
                   command=self._open_port).pack(anchor="w", padx=26, pady=(16, 0))

        self._refresh_ports()

    # ── STEP 2 : 장치 진입 ───────────────────────────────
    def _build_step_enter(self, f):
        self._card_header(f, 1)

        big = tk.Frame(f, bg="#fdf6ea")
        big.pack(fill="x", padx=26, pady=(14, 0))
        tk.Label(big, text="① 아래 버튼을 누른 뒤  ② 자석을 3초 이상 대고 떼십시오",
                 bg="#fdf6ea", fg=C_WARN, font=ui_font(13, True)).pack(padx=16, pady=(14, 4))
        tk.Label(big, text="버튼을 누르면 90초 동안 장치를 기다립니다.\n"
                           "삐 소리가 나면 자동으로 진입하며, 순서를 맞출 필요가 없습니다.",
                 bg="#fdf6ea", fg=C_TEXT, font=ui_font(10), justify="center").pack(padx=16, pady=(0, 14))

        # [ONE-BUTTON 2026-11-30] "장치 진입 대기" 와 "부팅창 포착" 은 하는 일이 같다
        # (250ms 간격으로 WLWT 를 계속 보내며 응답을 기다린다). 차이는 길이(90초/20초)와
        # 진단 로그뿐이어서 버튼을 하나로 합쳤다. 진단 정보(수신 바이트/hex)는
        # 기다리는 동안과 실패 시 로그에 그대로 남는다.
        self.btn_enter = ttk.Button(f, text="장치 진입 대기 시작 (90초)", style="Accent.TButton",
                                    command=self._do_enter)
        self.btn_enter.pack(anchor="w", padx=26, pady=(18, 0))

        self.lbl_enter = tk.Label(f, text="", bg=C_WHITE, fg=C_TEXT, font=ui_font(11, True))
        self.lbl_enter.pack(anchor="w", padx=26, pady=(12, 0))

    # ── STEP 3 : 상태 확인 ───────────────────────────────
    def _build_step_status(self, f):
        self._card_header(f, 2)
        ttk.Button(f, text="설정 읽기", style="Accent.TButton",
                   command=self._do_read).pack(anchor="w", padx=26, pady=(14, 8))

        cols = ("key", "name", "value", "unit")
        self.tree = ttk.Treeview(f, columns=cols, show="headings", height=16)
        self.tree.heading("key", text="항목")
        self.tree.heading("name", text="설명")
        self.tree.heading("value", text="값")
        self.tree.heading("unit", text="단위")
        self.tree.column("key", width=170, anchor="w")
        self.tree.column("name", width=300, anchor="w")
        self.tree.column("value", width=140, anchor="e")
        self.tree.column("unit", width=80, anchor="center")
        self.tree.pack(fill="both", expand=True, padx=26, pady=(4, 16))
        self.tree.tag_configure("warn", foreground=C_ERR)

    # ── STEP 4 : 설정 변경 ───────────────────────────────
    # ── STEP 4 : 설정 변경 (운영 / 장치 / 정보) ──────────
    def _build_step_edit(self, f):
        self._card_header(f, 3)
        self._note(f, "탭에서 값을 바꾼 뒤 [변경분 적용] 을 누르면 바뀐 항목만 전송합니다.\n"
                      "단말기가 항목별로 검증해 저장하고, 저장 후 전체 값을 다시 읽어 화면에 반영합니다.",
                   "info")

        st = ttk.Style(self)
        st.configure("Cfg.TNotebook.Tab", font=ui_font(10), padding=(18, 7))
        # [RO-GRAY 2026-12-03] 읽기 전용 항목은 회색 바탕으로 구분한다.
        st.configure("Ro.TEntry", fieldbackground=C_RO, foreground=C_MUTED,
                     bordercolor=C_LINE, lightcolor=C_RO, darkcolor=C_RO,
                     padding=2)

        # [LAYOUT-FIX 2026-12-03] 하단 버튼 바를 side="bottom" 으로 먼저 예약한다.
        # 종전에는 노트북을 expand=True 로 먼저 pack 해서, 창이 작거나 항목이 많으면
        # 남은 공간을 노트북이 모두 차지해 버튼 바가 잘려 보이지 않았다.
        bar = tk.Frame(f, bg=C_WHITE)
        bar.pack(side="bottom", fill="x", padx=26, pady=(10, 14))
        ttk.Button(bar, text="변경분 적용", style="Accent.TButton",
                   command=self._do_apply).pack(side="left")
        ttk.Button(bar, text="현재 값 다시 읽기",
                   command=self._do_read).pack(side="left", padx=(8, 0))
        self.lbl_apply = tk.Label(bar, text="", bg=C_WHITE, fg=C_TEXT, font=ui_font(10, True))
        self.lbl_apply.pack(side="left", padx=(14, 0))

        self.nb_cfg = ttk.Notebook(f, style="Cfg.TNotebook")
        self.nb_cfg.pack(fill="both", expand=True, padx=26, pady=(12, 0))
        self._cfg_tabs = {}
        for gid, gname in GROUPS:
            tab = tk.Frame(self.nb_cfg, bg=C_WHITE)
            self.nb_cfg.add(tab, text=gname)
            self._cfg_tabs[gid] = tab
            # [SCROLL-ALL 2026-12-03] 정보 탭도 항목이 10개라 창이 작으면 하단이
            # 잘린다. 세 탭 모두 스크롤 영역에 넣어 어떤 창 크기에서도 접근 가능하게 한다.
            host = self._make_scroll(tab)
            self._build_field_grid(host, gid)

    def _make_scroll(self, parent) -> tk.Frame:
        """세 탭 공통 세로 스크롤.

        [SCROLL-ALL 2026-12-03] 정보 탭 10항목도 창이 작으면 하단이 잘려 접근할 수
        없었다. 내용 높이가 캔버스보다 클 때만 스크롤바를 붙이고, 창 크기가 바뀌면
        다시 판단한다.
        """
        outer = tk.Frame(parent, bg=C_WHITE)
        outer.pack(fill="both", expand=True)
        canvas = tk.Canvas(outer, bg=C_WHITE, highlightthickness=0, bd=0)
        sb = ttk.Scrollbar(outer, orient="vertical", command=canvas.yview)
        canvas.configure(yscrollcommand=sb.set)
        canvas.pack(side="left", fill="both", expand=True)
        inner = tk.Frame(canvas, bg=C_WHITE)
        win = canvas.create_window((0, 0), window=inner, anchor="nw")

        def _sync(_event=None):
            if not canvas.winfo_exists():
                return
            canvas.configure(scrollregion=canvas.bbox("all"))
            need = inner.winfo_reqheight() > canvas.winfo_height()
            mapped = bool(sb.winfo_ismapped())
            if need and not mapped:
                sb.pack(side="right", fill="y", before=canvas)
            elif not need and mapped:
                sb.pack_forget()
            width = canvas.winfo_width()
            if width > 1:
                canvas.itemconfigure(win, width=width)
                # [HINT-WRAP] 도움말이 길어지면 잘리므로 창 폭에 맞춰 줄바꿈한다.
                wrap = max(160, width - 545)
                for lbl in getattr(self, "_hint_labels", []):
                    lbl.configure(wraplength=wrap)

        inner.bind("<Configure>", _sync)
        canvas.bind("<Configure>", _sync)

        def _wheel(event):
            num = getattr(event, "num", None)
            if num == 4:
                canvas.yview_scroll(-1, "units")
            elif num == 5:
                canvas.yview_scroll(1, "units")
            else:
                canvas.yview_scroll(-1 if getattr(event, "delta", 0) > 0 else 1, "units")

        def _bind(_e):
            canvas.bind_all("<MouseWheel>", _wheel)
            canvas.bind_all("<Button-4>", _wheel)
            canvas.bind_all("<Button-5>", _wheel)

        def _unbind(_e):
            for seq in ("<MouseWheel>", "<Button-4>", "<Button-5>"):
                canvas.unbind_all(seq)

        canvas.bind("<Enter>", _bind)
        canvas.bind("<Leave>", _unbind)
        self.after(50, _sync)
        return inner

    def _build_field_grid(self, parent, gid: str):
        grid = tk.Frame(parent, bg=C_WHITE)
        grid.pack(fill="x", padx=10, pady=8, anchor="nw")
        row = 0
        for spec in [s for s in CONFIG_SPECS if s[2] == gid]:
            key, label, _g, fmt, unit, _lo, _hi, choices, hint = spec
            ro = (fmt == "ro")
            bg = C_RO if ro else C_WHITE
            cell = tk.Frame(grid, bg=bg)
            cell.grid(row=row, column=0, sticky="w", pady=4)
            tk.Label(cell, text=label, bg=bg, fg=(C_MUTED if ro else C_TEXT), width=18,
                     anchor="w", font=ui_font(10, not ro)).pack(side="left")
            var = tk.StringVar()
            if fmt == "combo":
                w = ttk.Combobox(cell, textvariable=var, values=choices or [], width=18,
                                 state="readonly", font=ui_font(10))
            elif ro:
                w = ttk.Entry(cell, textvariable=var, width=24, font=ui_font(10),
                              state="readonly", style="Ro.TEntry")
            else:
                w = ttk.Entry(cell, textvariable=var,
                              width=32 if fmt == "text" else 12, font=ui_font(10))
            w.pack(side="left", padx=(4, 6))
            self._combo_vars[key] = var
            self._field_widgets[key] = w
            if unit:
                tk.Label(cell, text=unit, bg=bg, fg=C_MUTED,
                         font=ui_font(8)).pack(side="left")
            if hint:
                lbl = tk.Label(cell, text="· " + hint, bg=bg, fg=C_MUTED,
                               font=ui_font(8), justify="left", anchor="nw")
                lbl.pack(side="left", padx=(8, 0), anchor="n")
                self._hint_labels.append(lbl)
            row += 1

    # ── STEP 5 : 공장 초기화 ─────────────────────────────
    def _build_step_erase(self, f):
        self._card_header(f, 4)
        self._note(f, "이 단계는 보통 필요하지 않습니다.\n"
                      "설정만 초기화해도 단말 번호·주기·서버 정보가 모두 사라지고 다시 시도됩니다.\n"
                      "검침 이력까지 지우려면 [전체 초기화] 를 선택하십시오.", "err")

        box = tk.Frame(f, bg=C_WHITE)
        box.pack(fill="x", padx=26, pady=(14, 0))
        self.var_scope = tk.StringVar(value="CFG")
        tk.Radiobutton(box, text="설정만 초기화 (config + 검침 옵션, 2KB)", value="CFG",
                       variable=self.var_scope, bg=C_WHITE, font=ui_font(10),
                       anchor="w", selectcolor=C_WHITE).pack(anchor="w", pady=3)
        tk.Radiobutton(box, text="전체 초기화 (설정 + 검침 이력 3KB)", value="ALL",
                       variable=self.var_scope, bg=C_WHITE, font=ui_font(10),
                       anchor="w", selectcolor=C_WHITE).pack(anchor="w", pady=3)

        ttk.Button(f, text="초기화 실행", style="Accent.TButton",
                   command=self._do_erase).pack(anchor="w", padx=26, pady=(18, 0))
        self.lbl_erase = tk.Label(f, text="", bg=C_WHITE, fg=C_TEXT, font=ui_font(10, True))
        self.lbl_erase.pack(anchor="w", padx=26, pady=(8, 0))

    # ── STEP 6 : 펌웨어 업데이트 ─────────────────────────
    # [APP-UPDATE 2026-12-21] 앱 전용 자동 갱신.
    #  부트로더(4KB @0x08000000)는 건드리지 않고 앱 슬롯(0x08001000~)만 기록한다.
    #  -e all 을 쓰지 않으므로 쓰기 도중 전원이 끊겨도 부트로더가 살아 있고,
    #  새 앱의 CRC 가 깨져도 boot_min 이 ROM 부트로더로 넘겨 UART 재시도가 된다.
    #  GUI 는 "수동" 버튼으로 남겨 둔다(CLI 미설치·SWD 복구·옵션바이트 등).
    def _build_step_fw(self, outer):
        # [FW-SCROLL 2026-12-21] 창 높이(800)에서 6단계 내용이 넘쳐 마지막에 pack 된
        # 버튼 행이 0 높이로 잘렸다(실측: CLI/GUI 경로 두 줄 추가 후 [자동 업데이트]가
        # 사라짐). 내용 전체를 캔버스에 담아 세로 스크롤이 되게 하고, 버튼 행은
        # 로그창보다 **먼저** pack 해서 어떤 창 높이에서도 항상 보이게 한다.
        canvas = tk.Canvas(outer, bg=C_WHITE, highlightthickness=0, bd=0)
        vsb = tk.Scrollbar(outer, orient="vertical", command=canvas.yview)
        canvas.configure(yscrollcommand=vsb.set)
        vsb.pack(side="right", fill="y")
        canvas.pack(side="left", fill="both", expand=True)
        f = tk.Frame(canvas, bg=C_WHITE)
        win = canvas.create_window((0, 0), window=f, anchor="nw")

        def _on_conf(_evt=None):
            try:
                canvas.configure(scrollregion=canvas.bbox("all"))
                canvas.itemconfigure(win, width=canvas.winfo_width())
            except Exception:
                pass

        f.bind("<Configure>", _on_conf)
        canvas.bind("<Configure>", _on_conf)

        def _wheel(evt):
            try:
                canvas.yview_scroll(int(-1 * (evt.delta / 120)), "units")
            except Exception:
                pass

        def _enter(_e=None):
            canvas.bind_all("<MouseWheel>", _wheel)

        def _leave(_e=None):
            canvas.unbind_all("<MouseWheel>")

        canvas.bind("<Enter>", _enter)
        canvas.bind("<Leave>", _leave)
        self._fw_canvas = canvas

        self._card_header(f, 5)

        tk.Label(f, text="앱만 갱신합니다 (부트로더 유지). 파일은 0x08001000 에서 시작하는 "
                         "앱 전용 hex 여야 하며, 부트로더를 포함한 *_combined.hex 는 거부합니다.",
                 bg=C_WHITE, fg=C_TEXT, font=ui_font(10, True),
                 wraplength=800, justify="left", anchor="w").pack(
            fill="x", padx=26, pady=(14, 6))

        # [PATHS-VIEW 2026-12-21] CLI / GUI 실행 파일 위치를 칩 정보 위에 상시 표시.
        self.lbl_paths = tk.Label(f, text="CLI  —\nGUI  —", bg=C_WHITE, fg=C_MUTED,
                                  font=("Consolas", 8), wraplength=820,
                                  justify="left", anchor="w")
        self.lbl_paths.pack(fill="x", padx=26, pady=(0, 8))
        self._gui_path = getattr(self, "_gui_path", "") or ""

        self.lbl_chip = tk.Label(f, text="칩 정보: 6단계에 들어오면 업데이트 모드 전환을 묻고 자동으로 읽습니다 (2단계 진입 상태 필요)",
                                 bg=C_WHITE, fg=C_MUTED, font=ui_font(10, True),
                                 wraplength=800, justify="left", anchor="w")
        self.lbl_chip.pack(fill="x", padx=26, pady=(0, 10))

        frow = tk.Frame(f, bg=C_WHITE)
        frow.pack(fill="x", padx=26, pady=(0, 4))
        tk.Label(frow, text="펌웨어", bg=C_WHITE, fg=C_TEXT,
                 font=ui_font(10)).pack(side="left")
        self.var_fwfile = tk.StringVar(value="")
        tk.Entry(frow, textvariable=self.var_fwfile, state="readonly",
                 readonlybackground=C_RO, fg=C_TEXT, relief="flat",
                 font=ui_font(9)).pack(side="left", fill="x", expand=True, padx=(10, 8))
        ttk.Button(frow, text="찾아보기", style="Big.TButton",
                   command=self._fw_pick_file).pack(side="left")

        self.lbl_fwinfo = tk.Label(f, text="파일을 선택하십시오.",
                                   bg=C_WHITE, fg=C_MUTED, font=ui_font(9),
                                   wraplength=800, justify="left", anchor="w")
        self.lbl_fwinfo.pack(fill="x", padx=26, pady=(0, 8))

        prow = tk.Frame(f, bg=C_WHITE)
        prow.pack(fill="x", padx=26, pady=(0, 2))
        self._fw_pbar = ttk.Progressbar(prow, mode="determinate", maximum=100.0)
        self._fw_pbar.pack(side="left", fill="x", expand=True)
        self.lbl_fwpct = tk.Label(prow, text="0%", bg=C_WHITE, fg=C_NAVY,
                                  font=ui_font(10, True), width=6, anchor="e")
        self.lbl_fwpct.pack(side="left", padx=(10, 0))

        self.lbl_fwstage = tk.Label(f, text="대기", bg=C_WHITE, fg=C_MUTED,
                                    font=ui_font(10, True), anchor="w")
        self.lbl_fwstage.pack(fill="x", padx=26, pady=(0, 8))

        btnrow = tk.Frame(f, bg=C_WHITE)
        btnrow.pack(anchor="w", padx=26, pady=(0, 8))
        self.btn_chip = None
        self.btn_fw_auto = ttk.Button(btnrow, text="자동 업데이트", style="Accent.TButton",
                                      command=self._do_fw_auto)
        self.btn_fw_auto.pack(side="left")
        self.btn_cube = ttk.Button(btnrow, text="수동 (CubeProgrammer GUI)",
                                   style="Big.TButton", command=self._do_open_cube)
        self.btn_cube.pack(side="left", padx=(10, 0))
        # [BTN-TRIM 2026-12-21] 용량 진단 / 업데이트 모드 전환 단독 버튼 제거.
        #  용량은 앱 CFG 보고(flash_kb)로 확정되고(실측 128), 모드 전환은
        #  6단계가 직접 한다. 버튼이 늘면 같은 COM 포트를 두 경로가 잡을
        #  위험만 커진다.
        # [PATHS-VIEW 2026-12-21] 경로 직접 지정·탐색 내역 버튼 제거.
        #  CLI/GUI 경로는 위에 상시 표시되고, 없을 때는 각 버튼이 직접 지정 창을 띄운다.

        self.lbl_cli = tk.Label(f, text="", bg=C_WHITE, fg=C_MUTED, font=ui_font(9),
                                wraplength=800, justify="left", anchor="w")
        self.lbl_cli.pack(fill="x", padx=26, pady=(0, 10))

        self._fw_log = tk.Text(f, height=6, bg="#0f1d33", fg="#d7e3f5",
                               font=("Consolas", 8), relief="flat",
                               insertbackground="#d7e3f5", wrap="none")
        self._fw_log.pack(fill="both", expand=True, padx=26, pady=(0, 10))

        guide = tk.Frame(f, bg="#f4f7fb", highlightthickness=1,
                         highlightbackground=C_LINE)
        guide.pack(fill="x", padx=26, pady=(0, 12))
        tk.Label(guide, text="수동 기록 절차 (CubeProgrammer GUI)", bg="#f4f7fb", fg=C_NAVY,
                 font=ui_font(10, True), anchor="w").pack(fill="x", padx=14, pady=(10, 4))
        # [GUIDE-RED 2026-12-21] 부트로더를 지우는 유일한 실수를 눈에 띄게 만든다.
        #  같은 줄에 섞여 있으면 읽고 넘어가므로 별도 줄 + 붉은 굵은 글씨로 분리.
        steps = (
            ("1. 6단계 진입 시 업데이트 모드 전환을 확인하면 장치가 부트로더로 재시작되고 COM 포트가 해제됩니다.", False),
            ("2. [수동 (CubeProgrammer GUI)] 실행 → UART 선택 → "
             "Port: COM4 / Baudrate: 115200 / Parity: Even / Data: 8 / Stop: 1", False),
            ("3. [Open file] 로 앱 전용 hex 선택  →  [Download]  →  [Verify]", False),
            ("      ⚠  [Full chip erase] 를 누르지 마십시오 — 4KB 부트로더가 지워지면 "
             "SWD 로만 복구할 수 있습니다.", True),
            ("4. 전원을 재인가하거나 자석으로 리셋한 뒤 2단계에서 다시 진입해 3단계 fw_ver 를 확인합니다.", False),
        )
        for line, warn in steps:
            tk.Label(guide, text=line, bg="#f4f7fb",
                     fg=(C_ERR if warn else C_TEXT),
                     font=ui_font(9, True) if warn else ui_font(9),
                     wraplength=770, justify="left", anchor="w").pack(
                fill="x", padx=14, pady=((4, 2) if warn else 1))
        tk.Label(guide, text="CLI 예시 (앱 전용 · 부트로더 보존)",
                 bg="#f4f7fb", fg=C_MUTED, font=ui_font(8), anchor="w").pack(
            fill="x", padx=14, pady=(8, 2))
        self.txt_cmd = tk.Text(guide, height=2, bg="#0f1d33", fg="#d7e3f5",
                               font=("Consolas", 8), relief="flat", wrap="word",
                               insertbackground="#d7e3f5")
        self.txt_cmd.pack(fill="x", padx=14, pady=(0, 12))
        self.txt_cmd.insert("1.0",
                            r'"<CubeProgrammer>\bin\STM32_Programmer_CLI.exe" -c port=COM4 br=115200 '
                            "-w bootapp192.hex 0x08001000 -v -rst")
        self.after(300, self._update_paths)

    # ── 6단계 : 앱 전용 자동 갱신 ────────────────────────
    def _fw_log_add(self, text: str):
        try:
            w = self._fw_log
            if w is None:
                return
            w.insert("end", str(text) + "\n")
            w.see("end")
        except Exception:
            pass

    def _fw_prog(self, pct, stage: str = ""):
        """진행률 갱신. [PROGRESS-SMOOTH] 뒤로 가지 않는다(단조 증가)."""
        try:
            p = max(0.0, min(100.0, float(pct)))
            if p < getattr(self, "_fw_last_p", 0.0):
                p = getattr(self, "_fw_last_p", 0.0)
            self._fw_last_p = p
            if self._fw_pbar is not None:
                self._fw_pbar["value"] = p
            if self.lbl_fwpct is not None:
                self.lbl_fwpct.configure(text=f"{int(p)}%")
            if stage and self.lbl_fwstage is not None:
                eta = getattr(self, "_fw_eta", "")
                self.lbl_fwstage.configure(
                    text=f"{stage} … {int(p)}%" + (f" · {eta}" if eta else ""), fg=C_MUTED)
        except Exception:
            pass

    # ── 칩 정보 표시 (옛값 무효화) ───────────────────────
    def _chip_ok(self, text: str):
        """[CHIP-STALE 2026-12-21] 정상 판독. 읽은 시각을 함께 남겨 옛값임을 알 수 있게 한다."""
        self._chip_text = text
        self._chip_ts = time.strftime("%H:%M:%S")
        if self.lbl_chip is not None:
            try:
                self.lbl_chip.configure(text=f"{text}   ·  읽은 시각 {self._chip_ts}", fg=C_OK)
            except Exception:
                pass

    @staticmethod
    def _flash_desc(info: dict) -> str:
        """[KB-ONLY 2026-12-21] Flash 크기는 앱이 CFG 로 보고한 flash_kb 하나만 쓴다.

        CLI(-ob displ)가 보고하는 Flash size 는 Device ID(0x447)로 추정한 패밀리
        최대값이라, 128K 부품에도 "192 KB" 로 찍힌다(실측 19:46). 그 값을 옆에
        병기하면 "192 인가 128 인가" 를 매번 다시 보게 되므로 **표시하지 않는다.**
        20:06 지적: 이전 판올 v4.2.2 에서 여전히 "CLI 표시 192 KB 추정 — 무시"
        가 붙어 나왔다(아래 분기에 잔여). 이제 문구 자체를 만들지 않는다.
        """
        kb = info.get("flash kb") or 0
        src = info.get("flash kb src") or ""
        if kb:
            tag = {"앱 보고": "앱 보고", "F_SIZE": "F_SIZE 실측"}.get(src, "플래시 경계 판정")
            return f"Flash {kb} KB ({tag})"
        return "Flash ? KB — 앱 보고(flash_kb) 대기"

    def _chip_note(self, text: str = "", fg: str = C_MUTED):
        """안내/경고 표시. 이전 판독값은 더 이상 유효하지 않으므로 지운다."""
        self._chip_text = ""
        self._chip_ts = ""
        self._chip_kb = 0
        if self.lbl_chip is not None:
            try:
                self.lbl_chip.configure(text=text, fg=fg)
            except Exception:
                pass

    def _chip_clear(self, text: str = "칩 정보: — (아직 읽지 않음)",
                    fg: str = C_MUTED):
        self._chip_note(text, fg)

    def _fw_buttons_busy(self, running: bool):
        """[FW-MUTEX 2026-12-21] 자동/수동 버튼을 함께 잠그고 함께 푼다.

        두 버튼은 같은 COM 포트를 쓰므로 동시에 살아 있으면 안 된다.
        """
        state = "disabled" if running else "normal"
        for b in (getattr(self, "btn_fw_auto", None), getattr(self, "btn_cube", None)):
            if b is None:
                continue
            try:
                b.configure(state=state)
            except Exception:
                pass

    def _gui_still_running(self) -> bool:
        """[FW-MUTEX 2026-12-21] CubeProgrammer GUI 프로세스가 살아 있는지 확인."""
        try:
            if platform.system() == "Windows":
                r = subprocess.run(
                    ["tasklist", "/FI", "IMAGENAME eq STM32CubeProgrammer.exe", "/NH"],
                    capture_output=True, text=True, timeout=8, errors="replace",
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                return "stm32cubeprogrammer" in (r.stdout or "").lower()
            r = subprocess.run(["pgrep", "-f", "STM32CubeProgrammer"],
                               capture_output=True, text=True, timeout=8)
            return r.returncode == 0 and bool((r.stdout or "").strip())
        except Exception:
            return False

    def _fw_finish(self, ok: bool, msg: str):
        self._busy = False
        self._fw_auto_running = False
        # [CHIP-STALE 2026-12-21] 업데이트가 끝나면 장치는 더 이상 부트로더에 있지
        # 않다. _fw_ready 를 남겨 두면 다음에 6단계를 눌러도 "_fw_ready == True" 로
        # 조기 반환해 칩 정보를 **다시 읽지 않고** 옛 문자열이 그대로 남았다
        # (실측: v4.1.3 에서 2회차 이후 판독값이 갱신되지 않음).
        self._fw_ready = False
        self._chip_clear("칩 정보: — (업데이트 완료 · 다음 진입 후 6단계에서 새로 읽습니다)")
        self._fw_buttons_busy(False)
        if ok:
            self._fw_prog(100, "완료")
            if self.lbl_fwstage is not None:
                self.lbl_fwstage.configure(text="완료 — " + msg, fg=C_OK)
            self.log("앱 업데이트 완료 — 장치는 부트로더(업데이트 모드)에 있습니다")
            # [NO-AUTO-ENTER 2026-12-21] 자동 재진입을 없앴다. 재인가 시점은 현장
            #  상황(계량기 선 분리, 자석 준비, 검침 일정)에 달려 있어 툴이 앞서
            #  나가면 오히려 혼란스럽다. 완료 창은 "다음에 무엇을 할지"만 알린다.
            messagebox.showinfo(
                APP_TITLE,
                msg + "\n\n"
                "기록·검증·헤더 대조를 모두 마쳤습니다.\n"
                "장치는 지금 부트로더(업데이트 모드)에 있습니다.\n\n"
                "다음 순서로 진행하십시오.\n"
                "   1) 전원을 뺐다가 다시 넣습니다 (또는 자석을 3초 이상 댑니다).\n"
                "   2) 새 앱으로 기동하며 부저가 울립니다.\n"
                "   3) [2. 장치 진입] 에서 [장치 진입 대기 시작] 을 누른 뒤\n"
                "      자석을 3초 이상 대고 떼십시오.\n"
                "   4) [3. 상태 확인] 에서 fw_ver 이 새 버전인지 확인합니다.\n\n"
                "부트로더는 그대로이므로 전원이 끊겨도 복구됩니다.",
                parent=self)
        else:
            if self.lbl_fwstage is not None:
                self.lbl_fwstage.configure(text="실패 — " + msg, fg=C_WARN)
            self.log("앱 업데이트 실패: " + msg)
            messagebox.showerror(APP_TITLE, msg, parent=self)

    def _fw_pick_file(self):
        path = filedialog.askopenfilename(
            title="앱 전용 펌웨어 hex 선택 (0x08001000 시작)",
            filetypes=[("Intel HEX", "*.hex"), ("모든 파일", "*.*")],
            parent=self)
        if not path:
            return
        info = hex_app_info(path)
        name = os.path.basename(path)
        if not info.get("ok", False):
            self._fw_file = None
            self.var_fwfile.set(name)
            self.lbl_fwinfo.configure(text=f"{name} — 사용할 수 없음: {info.get('msg','')}",
                                      fg=C_WARN)
            return
        self._fw_file = path
        self.var_fwfile.set(name)
        crc_ok = (info["stored"] == info["calc"])
        head = ("부트로더 포함(combined) — 앱 전용 갱신에 쓸 수 없습니다."
                if info["covers_boot"] else "앱 전용 확인")
        detail = (f"{head} · 0x{info['base']:08X} · {info['size']:,} B "
                  f"({info['size'] / 1024:.1f} KB) · CRC 0x{info['stored']:08X}")
        if not crc_ok:
            detail += f" · CRC 불일치(계산 0x{info['calc']:08X})"
        # [FILE-PATH 2026-12-21] 파일 이름만 보이면 어느 폴더의 산출물인지 알 수 없다.
        detail += "\n경로: " + path
        self.lbl_fwinfo.configure(
            text=detail, fg=(C_WARN if (info["covers_boot"] or not crc_ok) else C_OK))

    def _fw_port(self) -> str:
        for obj, name in ((self, "_port_name"), (self, "_port"),
                          (self.state_, "port"), (self.state_, "port_name"),
                          (self.state_, "com")):
            try:
                v = getattr(obj, name, None)
                if isinstance(v, str) and v.strip():
                    return v.strip()
            except Exception:
                continue
        return "COM4"

    def _do_fw_auto(self):
        if self._busy or getattr(self, "_fw_auto_running", False):
            return
        # [FW-MUTEX 2026-12-21] 수동 GUI 가 떠 있는 동안은 자동 기록을 막는다.
        #  같은 COM 포트를 두 프로세스가 동시에 잡으면 기록이 중간에 깨진다.
        if getattr(self, "_fw_gui_active", False) and self._gui_still_running():
            messagebox.showwarning(
                APP_TITLE,
                "STM32CubeProgrammer(GUI) 가 실행 중입니다.\n\n"
                "같은 COM 포트를 두 프로그램이 동시에 잡으면 기록이 실패합니다.\n"
                "GUI 를 닫은 뒤 [자동 업데이트] 를 다시 누르십시오.", parent=self)
            return
        self._fw_gui_active = False
        # [CLI-ENSURE 2026-12-21] CLI 가 없으면 여기서 직접 지정을 받고 이어서 진행.
        if not self._ensure_cli(interactive=True):
            return
        path = self._fw_file
        if not path:
            messagebox.showwarning(APP_TITLE, "펌웨어 파일을 먼저 선택하십시오.", parent=self)
            return
        info = hex_app_info(path)
        if not info.get("ok", False):
            messagebox.showerror(APP_TITLE, info.get("msg", "hex 를 읽을 수 없습니다."), parent=self)
            return
        if info["covers_boot"]:
            messagebox.showerror(
                APP_TITLE,
                "부트로더(0x08000000~0x08000FFF)를 포함한 hex 입니다.\n\n"
                "앱 전용 갱신에는 쓸 수 없습니다. Boot+App 구성을 빌드할 때 나오는\n"
                "앱 전용 hex(예: bootapp192.hex, app192.hex)를 선택하십시오.",
                parent=self)
            return
        if info["stored"] != info["calc"]:
            messagebox.showerror(
                APP_TITLE,
                f"hex 의 CRC 필드가 계산값과 다릅니다.\n"
                f"저장 0x{info['stored']:08X} / 계산 0x{info['calc']:08X}\n\n"
                "빌드 산출물이 손상되었거나 post_build_crc.py 가 적용되지 않았습니다.",
                parent=self)
            return
        if not self._fw_ready:
            messagebox.showinfo(
                APP_TITLE,
                "장치가 아직 업데이트 모드가 아닙니다.\n\n"
                "2단계에서 유지보수 모드로 진입한 뒤 [6. 펌웨어 업데이트] 를 눌러\n"
                "업데이트 모드로 전환하십시오.",
                parent=self)
            return

        port = self._fw_port()
        self._busy = True
        self._fw_auto_running = True
        self._cancel = False
        gen = self._job_gen = self._job_gen + 1
        self._fw_stage = "connect"
        # [PROGRESS-RESET 2026-12-21] 앞 실행에서 단조 증가 상한(_fw_last_p)이
        # 100 에 남아 있으면 새 실행의 prog(0) 이 100 으로 잘려 진행바가 100% 에서
        # 시작했다(실측 보고 15:59). 실행 시작 시 기준값을 되돌린다.
        self._fw_last_p = 0.0
        self._fw_eta = ""
        self._fw_ramp = {"stage": "connect", "lo": 0.0, "hi": 0.0,
                         "dur": 0.0, "t0": time.time(), "done": 0.0}
        try:
            if self._fw_log is not None:
                self._fw_log.delete("1.0", "end")
        except Exception:
            pass
        self._fw_prog(0, "준비 중")
        self._fw_buttons_busy(True)
        self._fw_log_add(f"포트 {port} · 앱 전용 갱신 시작")
        self._fw_log_add(f"파일 {os.path.basename(path)}")

        def worker():
            try:
                ok, msg = self._fw_update_job(path, info, port, gen)
            except Exception as e:  # noqa: BLE001
                ok, msg = False, f"내부 오류: {e}"
            self.q.put(("ui", ("fw", ("done", ok, msg)), None))

        threading.Thread(target=worker, daemon=True).start()

    # ── 진행률 보간 ──────────────────────────────────────
    def _fw_ramp_set(self, stage: str, dur: float, done: float = 0.0):
        """단계 진입: 버스트 사이를 시간으로 채울 기준을 잡는다.

        dur  = 예상 소요(초). 크기/처리량으로 계산해 넘긴다.
        done = 이 단계의 시작 오프셋(0~1). 기록 도중 진입한 경우 진행분을 반영.
        """
        lo, hi = FW_STAGE_RANGE.get(stage, (0.0, 100.0))
        self._fw_ramp = {"stage": stage, "lo": lo, "hi": hi,
                         "dur": float(dur), "t0": time.time(), "done": float(done)}

    def _fw_ramp_start(self, emit, alive):
        """보간 스레드. 실제 퍼센트가 앞서 있으면 아무것도 하지 않는다."""
        self._fw_ramp_stop = threading.Event()
        stop = self._fw_ramp_stop

        def run():
            while not stop.is_set():
                r = dict(self._fw_ramp)
                if r.get("dur", 0.0) > 0.0:
                    elapsed = time.time() - r["t0"]
                    # [PROGRESS-RAMP 2026-12-21] 상한을 96% 로 낮춘다. 예상 시간을
                    # 넘기면 98.5% 에 붙어 "멈춘 것처럼" 보이던 문제(검증 단계 실측:
                    # 예상 54s, 실제 120s)를 막는다.
                    frac = min(FW_RAMP_CAP, elapsed / r["dur"])
                    if r.get("done", 0.0) > 0.0:
                        frac = max(frac, r["done"])
                    est = r["lo"] + (r["hi"] - r["lo"]) * frac
                    left = max(0.0, r["dur"] - elapsed)
                    if alive():
                        emit(est, FW_STAGE_TEXT.get(r["stage"], "진행"), left)
                if stop.wait(FW_RAMP_TICK):
                    break

        t = threading.Thread(target=run, daemon=True)
        t.start()
        return stop

    def _fw_stream(self, args, log, prog, size_bytes: int = 0, bps: float = None,
                   initial_stage: str = "write", initial_done: float = 0.0) -> int:
        """CLI 출력을 단계/퍼센트로 매핑해 진행률을 갱신한다."""
        bps = bps or FW_BPS_DEFAULT
        total_s = (size_bytes / bps) if (size_bytes and bps > 0) else 0.0
        self._fw_stage = initial_stage
        self._fw_ramp_set(initial_stage, total_s, initial_done)
        # [PROGRESS-RAMP 2026-12-21] 기록 구간의 실측 소요를 재서 검증 예상을 맞춘다.
        # 검증은 같은 양을 되읽으므로 기록 시간에 비례한다. 고정값을 쓰면 어긋나
        # 보간이 일찍 포화되고 "Read progress 에서 멈춘" 것처럼 보인다.
        t_write0 = time.time()
        measured = {"write_s": 0.0}

        def on_line(t):
            low = t.lower()
            if "erasing" in low:
                if self._fw_stage != "erase":
                    self._fw_stage = "erase"
                    self._fw_ramp_set("erase", 3.0)
                    prog(FW_STAGE_RANGE["erase"][0], FW_STAGE_TEXT["erase"])
            elif ("download in progress" in low) or ("write progress" in low):
                if self._fw_stage != "write":
                    self._fw_stage = "write"
                    self._fw_ramp_set("write", total_s)
                    prog(FW_STAGE_RANGE["write"][0], FW_STAGE_TEXT["write"])
            elif "file download complete" in low:
                # 기록 종료 시각을 확정하고 **곧바로 검증 구간을 연다**.
                # [VERIFY-IMMEDIATE 2026-12-21] 종전에는 "Read progress" 줄이 나올
                # 때까지 기다렸는데, 자식 프로세스가 4KB 블록 버퍼링을 해서 그 줄이
                # 10초쯤 늦게 도착했다. 그 사이 진행바가 멈춰 보였다(실측 15:59 보고).
                # 검증은 기록 직후 반드시 시작되므로 여기서 보간을 켜 두면 공백이 없다.
                measured["write_s"] = max(1.0, time.time() - t_write0)
                self._fw_stage = "verify"
                vs = measured["write_s"] * FW_VERIFY_FACTOR
                self._fw_ramp_set("verify", vs)
                prog(FW_STAGE_RANGE["verify"][0], FW_STAGE_TEXT["verify"])
            elif "read progress" in low or "verif" in low:
                if self._fw_stage != "verify":
                    self._fw_stage = "verify"
                    # 실측 기록시간이 있으면 그 값 x 1.15, 없으면 크기 기반 예상
                    vs = (measured["write_s"] * FW_VERIFY_FACTOR) if measured["write_s"] > 0.0 \
                        else total_s
                    self._fw_ramp_set("verify", vs)
                    prog(FW_STAGE_RANGE["verify"][0], FW_STAGE_TEXT["verify"])
            log(t)

        def on_pct(p):
            lo, hi = FW_STAGE_RANGE.get(self._fw_stage, (10.0, 20.0))
            prog(lo + (hi - lo) * p / 100.0, FW_STAGE_TEXT.get(self._fw_stage, "진행"))

        rc, err = self.prog.stream(args, on_line=on_line, on_pct=on_pct)
        if err:
            log(err)
        return rc

    def _fw_update_job(self, path, info, port, gen):
        def alive():
            return (gen == self._job_gen) and (not self._cancel)

        def log(t):
            if alive():
                self.q.put(("ui", ("fw", ("log", t)), None))

        def prog(pct, stage, eta_left=None):
            if alive():
                self.q.put(("ui", ("fw", ("prog", float(pct), stage, eta_left)), None))

        log(f"이미지 {info['size']:,} B · CRC 0x{info['stored']:08X} (파일 자체검증 통과)")

        # [BL-ALIVE 2026-12-21] 쓰기 전에 장치가 아직 부트로더인지 확인한다.
        #  실측 19:46: 칩 정보를 읽는 사이 장치가 앱으로 재부팅해, 이어지는
        #  자동 업데이트가 이유도 없이 실패했다. 여기서 먼저 잡아 안내한다.
        prog(3, "부트로더 확인")
        ok_bl, log_bl = self.prog.boot_alive(port)
        if not ok_bl:
            return False, ("장치가 업데이트 모드에 없습니다(응답 없음).\n"
                           "칩 정보를 읽는 사이 장치가 앱으로 돌아간 것으로 보입니다.\n\n"
                           "2단계 [진입] → 6단계 [6. 펌웨어 업데이트] 를 다시 누르십시오 "
                           "(전환은 6단계가 스스로 합니다).\n"
                           f"CLI: {self.prog._ob_err_text(log_bl)[:200]}")
        log("부트로더 확인 OK")

        # 1) EEPROM 스냅샷 — 앱 전용 기록이 설정/검침이력을 지우지 않는지 대조용
        prog(4, "EEPROM 백업")
        ok_e0, eep0, msg_e0 = self.prog.read_mem(port, FW_EEPROM_ADDR, FW_EEPROM_LEN)
        if ok_e0:
            log(f"EEPROM {FW_EEPROM_LEN} B 백업 완료")
        else:
            log(f"EEPROM 백업 실패(계속 진행): {msg_e0}")

        # 2) 기록 — erase_all 을 쓰지 않는다(부트로더 보존)
        size_b = int(info.get("size", 0) or 0)
        est_s = size_b / FW_BPS_DEFAULT if size_b else 0.0
        log(f"예상 소요: 기록 {est_s:.0f}s + 검증 {est_s:.0f}s "
            f"(2,930 B/s 실측 기준)")
        prog(10, "기록 준비")
        args = self.prog.build_args(port, path, addr=APP_BASE_ADDR,
                                    erase_all=False, quiet=False, reset=False)
        log("명령: " + " ".join(args[1:]))
        prog(12, FW_STAGE_TEXT["connect"])
        self._fw_ramp_start(prog, alive)
        rc = self._fw_stream(args, log, prog, size_bytes=size_b)
        if self._fw_ramp_stop is not None:
            self._fw_ramp_stop.set()
        if rc != 0:
            return False, (f"기록 실패 (exit code {rc}).\n"
                           "부트로더는 그대로이므로 전원을 재인가한 뒤 다시 시도하십시오.")

        # 3) EEPROM 재확인
        prog(78, "EEPROM 확인")
        ok_e1, eep1, msg_e1 = self.prog.read_mem(port, FW_EEPROM_ADDR, FW_EEPROM_LEN)
        if ok_e0 and ok_e1:
            if eep0[:FW_EEPROM_LEN] == eep1[:FW_EEPROM_LEN]:
                log("EEPROM 유지 확인 (전후 동일)")
            else:
                bak = path + ".eeprom_before.bin"
                try:
                    with open(bak, "wb") as fh:
                        fh.write(eep0)
                    log(f"[경고] EEPROM 내용이 바뀌었습니다. 이전 값 저장: {bak}")
                except OSError as e:
                    log(f"[경고] EEPROM 내용이 바뀌었고 백업도 실패했습니다: {e}")
        else:
            log(f"EEPROM 재확인 실패(계속): {msg_e1}")

        # 4) 플래시에 박힌 헤더를 직접 읽어 대조
        prog(90, "헤더 확인")
        ok_h, hdr, msg_h = self.prog.read_mem(port, info["base"] + FW_HDR_OFF, 0x20)
        if ok_h and len(hdr) >= 12:
            magic, hsize, hcrc = struct.unpack_from("<III", hdr, 0)
            good = (magic == FW_HDR_MAGIC and hsize == info["size"]
                    and hcrc == info["stored"])
            log(f"플래시 헤더 magic=0x{magic:08X} size={hsize:,} crc=0x{hcrc:08X} -> "
                + ("일치" if good else "불일치"))
            if not good:
                return False, ("플래시에 기록된 헤더가 hex 와 다릅니다.\n"
                               "전원을 재인가하면 부트로더가 ROM 으로 넘겨 재기록할 수 있습니다.")
        else:
            log(f"헤더 확인 실패(계속): {msg_h}")

        # [WRP-YIELD 2026-12-21] 부트로더 쓰기 보호(WRP)는 양산 SWD 단계에서
        #  옵션바이트로 설정한다(UART 부트로더는 시스템 메모리 쓰기를 지원하지
        #  않아 -ob 기록이 불가능하다 — AN2606 표 5). 현장 툴은 WRP 를 건드리지
        #  않고, 아래 hex 범위 검사로 부트로더 구간 기록만 막는다.
        # 5) 리셋 → 새 앱 기동
        prog(96, "리셋")
        # [RESET-UART 2026-12-21] STM32CubeProgrammer 는 UART 부트로더에서 -rst 를
        # 지원하지 않는다(실측: 배너만 출력하고 exit code != 0 — 로그에 그 배너가
        # "자동 리셋 실패" 로 찍혀 오류처럼 보였다). 재시도 대신 안내만 남기고,
        # 이어지는 자동 재진입이 전원 재인가를 감지해 처리한다.
        log("기록 완료 — 장치는 부트로더에 있습니다. 전원을 재인가하면 새 앱으로 기동합니다.")

        prog(100, "완료")
        return True, "앱 업데이트 완료"

    def _check_cli(self, force: bool = False):
        """[CLI-ASYNC 2026-12-15] 탐색·검증을 작업 스레드에서 수행한다.

        종전에는 UI 스레드에서 locate()(드라이브 스캔)와 verify()(최대 15초)를
        실행해 화면이 멈췄다. 결과는 큐("ui", ("cli", ...))로 받아 _apply_cli_result 에서 표시한다.
        """
        try:
            self.lbl_cli.configure(text="STM32CubeProgrammer 확인 중\u2026", fg=C_MUTED)
        except Exception:
            pass

        def worker():
            try:
                p = self.prog.locate(force=force)
                ok, msg = self.prog.verify(p) if p else (False, "")
            except Exception as e:  # noqa: BLE001
                p, ok, msg = None, False, str(e)[:80]
            self.q.put(("ui", ("cli", p, ok, msg), None))

        threading.Thread(target=worker, daemon=True).start()

    def _update_paths(self):
        """[PATHS-VIEW 2026-12-21] CLI / GUI 실행 파일 위치를 한 곳에 표시한다."""
        try:
            prog = getattr(self, "prog", None)
            cli = getattr(prog, "path", None) or ""
            gui = getattr(self, "_gui_path", "") or ""
            if not gui and prog is not None:
                try:
                    gui = prog.find_gui() or ""
                except Exception:
                    gui = ""
                self._gui_path = gui
            txt = ("CLI  " + (cli or "(아직 없음 — [자동 업데이트] 시 직접 지정)") +
                   "\nGUI  " + (gui or "(아직 없음 — [수동 (CubeProgrammer GUI)] 시 직접 지정)"))
            self.lbl_paths.configure(text=txt, fg=(C_OK if (cli and gui) else C_MUTED))
        except Exception:
            pass

    def _ask_cli_path(self):
        """CLI 실행 파일을 사람에게 직접 받는다. 취소하면 None."""
        if platform.system() == "Windows":
            init = r"C:\Program Files\STMicroelectronics"
            if not os.path.isdir(init):
                init = os.path.expanduser("~")
            path = filedialog.askopenfilename(
                title="STM32_Programmer_CLI 실행 파일 선택", initialdir=init,
                filetypes=[("STM32_Programmer_CLI", "STM32_Programmer_CLI.exe"),
                           ("실행 파일", "*.exe"), ("모든 파일", "*.*")], parent=self)
        else:
            path = filedialog.askopenfilename(title="STM32_Programmer_CLI 실행 파일 선택",
                                              parent=self)
        if not path:
            return None
        if not os.path.isfile(path):
            messagebox.showerror(APP_TITLE, "선택한 파일이 없습니다.", parent=self)
            return None
        if not _is_cli_path(path):
            messagebox.showerror(
                APP_TITLE,
                "STM32_Programmer_CLI.exe 를 선택하십시오.\n"
                "(STM32CubeProgrammer.exe 는 GUI 이며 [수동] 버튼에서 사용됩니다)",
                parent=self)
            return None
        return path

    def _ask_gui_path(self):
        """GUI 실행 파일을 사람에게 직접 받는다. 취소하면 None."""
        path = filedialog.askopenfilename(
            title="STM32CubeProgrammer.exe 선택",
            initialdir=r"C:\Program Files\STMicroelectronics" if platform.system() == "Windows"
            else os.path.expanduser("~"),
            filetypes=[("STM32CubeProgrammer", "STM32CubeProgrammer.exe"),
                       ("바로 가기", "*.lnk"), ("실행 파일", "*.exe"),
                       ("모든 파일", "*.*")], parent=self)
        if not path:
            return None
        if not os.path.exists(path):
            messagebox.showerror(APP_TITLE, "선택한 파일이 없습니다.", parent=self)
            return None
        return path

    def _ensure_cli(self, interactive: bool = True) -> bool:
        """[CLI-ENSURE 2026-12-21] CLI 확보. 없으면 직접 지정 창을 띄우고 이어서 진행.

        종전에는 [경로 직접 지정] 버튼을 사람이 먼저 눌러야 했다. 이제 실행 버튼을
        누른 시점에 경로가 없으면 여기서 창을 띄우고, 지정이 끝나면 같은 동작을
        그대로 계속한다.
        """
        prog = getattr(self, "prog", None)
        exe = getattr(prog, "path", None)
        if _is_cli_path(exe) and os.path.isfile(exe):
            return True
        try:
            found = prog.locate(force=False) if prog is not None else None
        except Exception:
            found = None
        if _is_cli_path(found) and os.path.isfile(found):
            self._update_paths()
            return True
        if not interactive:
            return False
        messagebox.showinfo(
            APP_TITLE,
            "STM32_Programmer_CLI 실행 파일을 자동으로 찾지 못했습니다.\n\n"
            "확인 창을 닫으면 지정 창이 열립니다 — 파일을 고르면 방금 누른 작업이 "
            "그대로 이어집니다.", parent=self)
        picked = self._ask_cli_path()
        if not picked:
            self.log("CLI 경로 지정을 취소했습니다 — 자동 업데이트를 시작할 수 없습니다.")
            return False
        try:
            prog.set_override(picked)
        except Exception:
            pass
        try:
            prog.path = picked
        except Exception:
            pass
        ok, msg = prog.verify(picked)
        if not ok:
            messagebox.showerror(
                APP_TITLE,
                f"이 실행 파일로는 진행할 수 없습니다: {msg}\n\n{picked}", parent=self)
            return False
        self.log(f"CLI 경로 지정: {picked} ({msg})")
        self._update_paths()
        return True

    def _apply_cli_result(self, p, ok, msg):
        if not p:
            self.lbl_cli.configure(
                text="STM32CubeProgrammer 실행 파일을 자동으로 찾지 못했습니다.\n"
                     "설치되어 있다면 [경로 직접 지정] 으로 "
                     "STM32_Programmer_CLI.exe 를 선택해 주십시오.\n"
                     "예: C:\\Program Files\\STMicroelectronics\\STM32Cube\\"
                     "STM32CubeProgrammer\\bin\\STM32_Programmer_CLI.exe",
                fg=C_ERR)
            return
        if ok:
            self.lbl_cli.configure(text=f"STM32CubeProgrammer 확인됨 ({msg})\n{p}", fg=C_OK)
        else:
            self.lbl_cli.configure(
                text=f"파일은 찾았으나 실행 확인 실패: {msg}\n{p}\n"
                     "설치가 손상되었다면 ST 공식 사이트에서 재설치해 주십시오.",
                fg=C_ERR)
        self._update_paths()

    def _pick_cli(self):
        title = "STM32_Programmer_CLI 실행 파일 선택"
        if platform.system() == "Windows":
            init = r"C:\Program Files\STMicroelectronics"
            if not os.path.isdir(init):
                init = os.path.expanduser("~")
            path = filedialog.askopenfilename(
                title=title, initialdir=init,
                filetypes=[("STM32_Programmer_CLI", "STM32_Programmer_CLI.exe"),
                           ("실행 파일", "*.exe"), ("모든 파일", "*.*")])
        else:
            path = filedialog.askopenfilename(title=title)
        if not path:
            return
        if not os.path.isfile(path):
            messagebox.showerror(APP_TITLE, "선택한 파일이 없습니다.")
            return
        if not _is_cli_path(path):
            messagebox.showerror(
                APP_TITLE,
                "STM32_Programmer_CLI.exe 를 선택하십시오.\n"
                "(STM32CubeProgrammer.exe 는 GUI 이며 [STM32CubeProgrammer 열기] 에서 사용됩니다)")
            return
        self.prog.set_override(path)
        self._check_cli(force=True)

    def _show_cli_diag(self):
        self.prog.locate(force=True)
        lines = self.prog.last_search or ["(탐색 기록 없음)"]
        messagebox.showinfo("탐색 내역",
                            "\n".join(lines[-40:]) +
                            "\n\n설정 파일:\n" + _settings_path())

    # ── 단계 이동 ────────────────────────────────────────
    def _show_step(self, idx: int):
        idx = max(0, min(idx, len(self.STEPS) - 1))
        self.state_.step = idx
        for fr in self.frames:
            fr.pack_forget()
        self.frames[idx].pack(fill="both", expand=True)
        for i, b in enumerate(self.nav_btns):
            if i == idx:
                b.configure(bg=C_BLUE, fg=C_WHITE, font=ui_font(10, True))
            elif i < idx:
                b.configure(bg=C_NAVY_D, fg=C_STEP_DONE, font=ui_font(10))
            else:
                b.configure(bg=C_NAVY_D, fg="#c9d8ec", font=ui_font(10))
        self.btn_prev.configure(state="normal" if idx > 0 else "disabled")
        self.btn_next.configure(text="다음 →" if idx < len(self.STEPS) - 1 else "완료")
        if idx == 5:
            # [AUTO-CHIP 2026-12-15] 전환 확인 → CLI 확인 + 칩 정보 자동 읽기
            self.after(200, self._auto_fw_prepare)
        # [AUTO-READ 2026-12-02] 장치 진입 직후 상태 확인 단계로 자동 전환되면
        # 설정 읽기를 자동 실행한다(사용자가 [설정 읽기]를 누를 필요 없음).
        if idx == 2:
            self.after(300, self._auto_read_after_enter)

    # ── 단계 이동 가드 ───────────────────────────────────
    NEEDS_DEVICE = {2: "상태 확인", 3: "설정 변경", 4: "공장 초기화", 5: "펌웨어 업데이트"}

    def _confirm_step_move(self, idx: int) -> bool:
        """[STEP-GUARD 2026-12-21] 단계를 건너뛰거나, 장치 없이 3~6단계로 갈 때 경고.

        - 두 단계 이상 뛰어넘으면 건너뛴 단계 목록을 보여 주고 확인을 받는다.
        - 3단계 이후는 장치가 진입된 상태에서만 의미가 있으므로 별도로 알린다.
        """
        cur = int(getattr(self.state_, "step", 0))
        if idx == cur:
            return True
        if idx > cur + 1:
            skipped = "\n".join(f"   · {self.STEPS[i][1]}" for i in range(cur + 1, idx))
            if not messagebox.askyesno(
                    APP_TITLE,
                    f"{idx + 1}단계로 바로 이동합니다 — 다음 단계를 건너뜁니다.\n\n"
                    f"{skipped}\n\n"
                    "건너뛴 단계의 작업(설정 읽기·대조 등)은 수행되지 않습니다.\n"
                    "그래도 이동하시겠습니까?",
                    icon="warning", default="no", parent=self):
                return False
        if idx in self.NEEDS_DEVICE:
            entered = bool(getattr(self.state_, "entered", False))
            try:
                opened = bool(self.link.is_open)
            except Exception:
                opened = False
            if not (entered and opened):
                if not messagebox.askyesno(
                        APP_TITLE,
                        f"{idx + 1}단계({self.NEEDS_DEVICE[idx]})는 장치에 접속된 상태에서만 "
                        "동작합니다.\n\n"
                        "지금은 장치가 진입되지 않았습니다 — 1단계 연결 준비와 2단계 장치 진입을 "
                        "먼저 하십시오.\n\n"
                        "이동하면 화면만 볼 수 있고 버튼은 동작하지 않습니다.\n"
                        "그래도 이동하시겠습니까?",
                        icon="warning", default="no", parent=self):
                    return False
        return True

    def _nav_click(self, idx: int):
        if self._confirm_step_move(idx):
            self._show_step(idx)

    def _next_step(self):
        if self.state_.step < len(self.STEPS) - 1:
            nxt = self.state_.step + 1
            if self._confirm_step_move(nxt):
                self._show_step(nxt)
        else:
            messagebox.showinfo(APP_TITLE, "모든 단계를 마쳤습니다.\n"
                                           "케이블을 분리하고 자석으로 리셋하면 정상 동작합니다.")

    def _prev_step(self):
        if self.state_.step > 0:
            self._show_step(self.state_.step - 1)   # 뒤로 가기는 묻지 않는다

    # ── 로그 ─────────────────────────────────────────────
    def log(self, msg: str):
        ts = time.strftime("%H:%M:%S")
        self.logbox.configure(state="normal")
        self.logbox.insert("end", f"[{ts}] {msg}\n")
        self.logbox.see("end")
        self.logbox.configure(state="disabled")

    def _clear_log(self):
        self.logbox.configure(state="normal")
        self.logbox.delete("1.0", "end")
        self.logbox.configure(state="disabled")

    # ── 비동기 실행 ──────────────────────────────────────
    def _run_async(self, fn, done: Optional[Callable] = None,
                   label: str = "장치 응답 대기 중", watchdog_sec: float = 45.0):
        if self._busy:
            messagebox.showwarning(APP_TITLE, "이전 작업이 진행 중입니다.")
            return
        self._busy = True
        self._job_gen += 1
        gen = self._job_gen
        self.config(cursor="watch")
        self._set_busy_ui(True, label)

        def worker():
            # [JOB-ALWAYS-REPORT] 어떤 경우에도 큐에 결과를 넣는다.
            # 종전에는 fn() 안에서 예외가 나면 아무 통보도 없이 스레드가 죽고
            # _busy 가 영원히 True 로 남아 "부팅창 포착 중" 표시가 계속 떠 있었다.
            try:
                res = fn()
                self.q.put(("ok", res, done, gen))
            except BaseException as e:  # noqa: BLE001
                self.q.put(("err", e, done, gen))

        threading.Thread(target=worker, daemon=True).start()

        def watchdog():
            if self._busy and (self._job_gen == gen):
                self._job_gen += 1
                self._busy = False
                try:
                    self.config(cursor="")
                except Exception:
                    pass
                self._set_busy_ui(False)
                self.log(f"작업 응답 없음 — {watchdog_sec:.0f}초 후 강제 해제했습니다.")
        if watchdog_sec and watchdog_sec > 0:
            self.after(int(watchdog_sec * 1000), watchdog)

    def _th_log(self, msg: str):
        """작업 스레드 → UI 스레드 로그 전달. Tk 를 직접 건드리지 않는다."""
        try:
            self.q.put(("ui", ("log", str(msg)), None))
        except Exception:
            pass

    def _handle_ui_event(self, payload):
        """작업 스레드가 보낸 UI 갱신 이벤트(진행률 등)를 처리한다."""
        if not isinstance(payload, tuple) or len(payload) < 1:
            return
        if payload[0] == "log":
            self.log(str(payload[1]))
            return
        if payload[0] == "fw":
            ev = payload[1]
            if ev[0] == "log":
                self._fw_log_add(ev[1])
            elif ev[0] == "prog":
                eta = None
                if len(ev) > 3 and ev[3] is not None:
                    sec = max(0, int(ev[3]))
                    eta = f"남은 약 {sec // 60}분 {sec % 60:02d}초" if sec >= 60 \
                        else f"남은 약 {sec}초"
                self._fw_eta = eta or ""
                self._fw_prog(ev[1], ev[2] if len(ev) > 2 else "")
            elif ev[0] == "done":
                self._fw_finish(ev[1], ev[2])
            return
        if payload[0] == "enter":
            _tag, text = payload
            try:
                self.lbl_enter.configure(text=text, fg=C_MUTED)
            except Exception:
                pass
            return
        if payload[0] == "erase":
            _tag, text = payload
            try:
                self.lbl_erase.configure(text=text, fg=C_MUTED)
            except Exception:
                pass
            return
        if payload[0] == "ports":
            _tag, ports = payload
            self._apply_ports(ports)
            return
        if payload[0] == "cli":
            _tag, p, ok, msg = payload
            try:
                self._apply_cli_result(p, ok, msg)
            except Exception:
                pass
            return
    def _poll_queue(self):
        # [POLL-ROBUST 2026-11-30] 항목 하나에서 예외가 나도 큐 감시를 멈추지 않는다.
        # 종전에는 done() 이 예외를 던지면 after 재등록에 도달하지 못해, 그 뒤로는
        # 어떤 작업 결과도 화면에 반영되지 않았다(증상: 다음 단계로 넘어가지 않음).
        try:
            while True:
                try:
                    item = self.q.get_nowait()
                except queue.Empty:
                    break
                try:
                    self._dispatch_queue_item(item)
                except Exception as e:  # noqa: BLE001
                    self.log(f"내부 처리 오류: {e}")
        finally:
            self.after(80, self._poll_queue)

    def _dispatch_queue_item(self, item):
        # [QUEUE-SHAPE 2026-11-30] 큐에는 길이 2/3/4 항목이 섞여 들어온다.
        # 종전에는 길이 2 항목(진입 대기 진행 표시)을 4개로 풀려다 ValueError 가 났고,
        # 그 예외가 _poll_queue 밖으로 튀어 after() 재등록에 도달하지 못했다.
        # 결과: 매직을 보내는 순간 큐 감시가 죽어, 장치가 응답해도 화면이 전혀
        # 갱신되지 않고 다음 단계로 넘어가지 않았다(실측 17:03:55 화면 정지).
        item = tuple(item)
        if len(item) == 4:
            kind, payload, done, gen = item
        elif len(item) == 3:
            kind, payload, done = item
            gen = self._job_gen
        else:
            kind, payload = item[0], item[1]
            done, gen = None, self._job_gen

        if kind == "ui":
            self._handle_ui_event(payload)
            return                # UI 이벤트는 busy 상태를 건드리지 않는다
        if gen != self._job_gen:
            return                # 무효화된 작업의 늦은 결과
        self._busy = False
        self.config(cursor="")
        self._set_busy_ui(False)
        if kind == "ok":
            if done:
                done(payload)
        elif isinstance(payload, Cancelled):
            # 사용자가 스스로 중지한 경우 — 오류 대화상자를 띄우지 않는다.
            self.log("작업을 중지했습니다.")
        else:
            self.log(f"오류: {payload}")
            messagebox.showerror(APP_TITLE, str(payload))
            if done:
                try:
                    done(None)
                except Exception:
                    pass

    # ── STEP1 동작 ───────────────────────────────────────
    def _refresh_ports(self):
        if not WlwtLink.serial_available():
            self.lbl_serial_state.configure(
                text="pyserial 이 설치되어 있지 않습니다.  pip install pyserial", fg=C_ERR)
            return
        # 포트 열거는 Windows 에서 수 초가 걸릴 수 있다(블루투스 COM 등).
        # UI 를 멈추지 않도록 스레드에서 하고, 결과는 큐로 받는다.
        self.lbl_serial_state.configure(text="포트를 검색하는 중\u2026", fg=C_MUTED)

        def worker():
            try:
                ports = WlwtLink.list_ports()
            except Exception:
                ports = []
            self.q.put(("ui", ("ports", ports), None))

        threading.Thread(target=worker, daemon=True).start()

    def _apply_ports(self, ports):
        try:
            items = [f"{dev}  —  {desc}" for dev, desc in ports]
            self.cmb_port["values"] = items
            if items and not self.cmb_port.get():
                self.cmb_port.current(0)
            self.lbl_serial_state.configure(
                text=f"{len(items)}개 포트 발견" if items
                     else "포트를 찾지 못했습니다. 케이블을 확인하십시오.",
                fg=C_MUTED if items else C_WARN)
        except Exception:
            pass

    def _selected_port(self) -> str:
        raw = self.cmb_port.get()
        if not raw:
            raise LinkError("통신 포트를 선택하십시오.")
        return raw.split("  —  ")[0].strip()

    def _set_port_state(self, is_open: bool, text: str = "", fg: str = "#8ce99a"):
        """헤더의 연결 상태와 '포트 닫기' 버튼 표시를 한 곳에서 관리한다."""
        try:
            if is_open:
                # 새 연결 = 다른 계량기일 수 있다. 이전 판독값을 즉시 지운다.
                self._chip_clear("칩 정보: — (새 연결 · 6단계에서 새로 읽습니다)")
                self.lbl_conn.configure(text=text or "\u25cf  연결됨", fg=fg)
                if self.btn_close_port is not None and self.btn_close_port.winfo_manager() == "":
                    self.btn_close_port.pack(side="left")
            else:
                self._chip_clear("칩 정보: — (포트 닫힘 · 다시 읽어야 합니다)")
                self.lbl_conn.configure(text="\u25cf  연결 안 됨", fg="#ff9a9a")
                if self.btn_close_port is not None and self.btn_close_port.winfo_manager() != "":
                    self.btn_close_port.pack_forget()
        except Exception:
            pass

    def _close_port(self):
        """포트 닫기. 진행 중인 대기(장치 진입 90초 등)가 있으면 먼저 취소하고 닫는다.

        종전에는 _busy 이면 경고만 띄우고 닫지 못했다. 그런데 "장치 진입 대기" 는
        최대 90초 동안 _busy 를 잡고 있어서, 정작 포트를 넘겨야 할 상황
        (Tera Term / CubeProgrammer 로 전환)에서 버튼이 무용지물이었다(실측 16:03).
        """
        if self._busy:
            self._close_pending = True
            ev = getattr(self, "_enter_cancel", None)
            if ev is not None:
                ev.set()
            self.log("진행 중인 작업을 중지하고 포트를 닫습니다…")
            self._wait_then_close(0)
            return
        self._do_close_port()

    def _wait_then_close(self, tries: int):
        # 취소는 최대 50ms 안에 반영된다. 넉넉히 3초까지 기다린 뒤 강제로 닫는다.
        if self._busy and tries < 30:
            self.after(100, lambda: self._wait_then_close(tries + 1))
            return
        self._close_pending = False
        self._do_close_port()

    def _do_close_port(self):
        # [BUSY-CLEAR 2026-11-30] 어떤 경로로 들어와도 "장치 응답 대기 중" 표시가
        # 남지 않도록 여기서 무조건 해제한다. 종전에는 취소 이벤트가 반영되지 않는
        # 경우(작업 스레드가 이미 예외로 끝난 뒤 등) 스피너 텍스트가 계속 남았다.
        self._job_gen += 1        # 진행 중 작업의 결과를 무효화
        self._busy = False
        self._set_busy_ui(False)
        try:
            self.config(cursor="")
        except Exception:
            pass
        port = self.state_.port or (self.link.port or "")
        try:
            self.link.exit_session()
        except Exception:
            pass
        try:
            self.link.close()
        except Exception:
            pass
        self.state_.port = ""
        self._set_port_state(False)
        self.log(f"포트를 닫았습니다: {port}" if port else "포트를 닫았습니다.")

    def _release_port_for_cube(self) -> bool:
        """COM 포트를 완전히 놓아준다 (CubeProgrammer 가 쓸 수 있게).

        [PORT-EXCLUSIVE 2026-11-30] Windows 의 COM 포트는 한 프로세스만 열 수 있다.
        이 툴이 COM4 를 잡고 있으면 STM32CubeProgrammer 는 접속 단계에서
        "Unable to open port" / "No STM32 device" 로 실패한다.
        그래서 GUI 를 띄우거나 부트로더로 넘기기 전에 반드시 닫고, 헤더 표시도
        실제 상태(닫힘)로 바꾼다. 종전에는 실제로는 닫혔는데 화면에
        "COM4 연결됨" 이 남아 포트가 살아 있는 것으로 오해할 수 있었다.
        """
        if not self.link.is_open:
            self._set_port_state(False)
            return True
        try:
            self.link.stop_keepalive()
            self.link.close()
        except Exception:
            pass
        self._set_port_state(False)
        self.log("포트를 놓았습니다 — STM32CubeProgrammer 가 COM 포트를 사용할 수 있습니다.")
        return True

    def _open_port(self):
        try:
            port = self._selected_port()
        except LinkError as e:
            messagebox.showwarning(APP_TITLE, str(e))
            return
        try:
            self.link.open(port, CLI_BAUD, "N")
            self.state_.port = port
            self._set_port_state(True, f"\u25cf  {port} 열림 (대기)", "#ffd166")
            self._fw_ready = False
            self.log("포트를 열었습니다. 다음 단계에서 자석으로 장치를 진입시키십시오.")
            self._show_step(1)
        except LinkError as e:
            messagebox.showerror(APP_TITLE, str(e))

    # ── STEP2 동작 ───────────────────────────────────────
    def _do_enter(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        # [BUSY-STALE 2026-11-30] 앞선 작업(부팅 시 파이썬 확인 등)이 _busy 를 잡은 채
        # 남아 있으면 _run_async 가 경고만 띄우고 즉시 반환한다. 그러면 버튼 문구만
        # "대기 중지" 로 바뀌고 실제 대기는 시작되지 않아 영원히 다음 단계로 넘어가지
        # 않는다(실측 17:03:55: 대기 표시가 90초 초기 문구에서 한 번도 갱신되지 않음).
        if self._busy:
            self._job_gen += 1
            self._busy = False
            try:
                self.config(cursor="")
                self._set_busy_ui(False)
            except Exception:
                pass
            self.log("앞서 남아 있던 작업 표시를 정리했습니다.")
        self._enter_last_log = -1
        # [CHIP-STALE] 진입은 새 세션의 시작이다. 앞선 판독값은 이 장치의 것이 아니다.
        self._chip_clear("칩 정보: — (장치 진입 대기 중 · 진입 후 6단계에서 읽습니다)")
        self.state_.entered = False
        self._auto_read_started = False   # [AUTO-READ] 재진입 시 자동 읽기 재실행
        self._enter_cancel = threading.Event()
        self.btn_enter.configure(text="대기 중지", command=self._cancel_enter)
        self.lbl_enter.configure(
            text=f"장치 대기 중 ({ENTER_WAIT_SEC:.0f}초) — 지금 자석으로 리셋하십시오",
            fg=C_MUTED)

        def job():
            def prog(elapsed, last):
                self.q.put(("ui", ("enter", f"대기 {elapsed:.0f}s — 자석으로 리셋하십시오  "
                                            f"[수신 {self.link.rx_bytes}B] "
                                            f"{last or '매직 미수신'}")))
                # 5초마다 로그에 남겨, 대기가 실제로 돌고 있는지 화면에서 바로 보이게 한다.
                slot = int(elapsed) // 5
                if slot != getattr(self, "_enter_last_log", -1):
                    self._enter_last_log = slot
                    rx = int(getattr(self.link, "rx_bytes", 0) or 0)
                    if last:
                        tail = f", 마지막: {last}"
                    elif rx:
                        # [RX-CLASSIFY 2026-12-21] 바이트가 오는데 매직이 아니면 앱 로그/노이즈.
                        # "장치 무응답" 으로 뭉뚱그리면 통신이 죽은 것처럼 읽힌다.
                        tail = " (수신 있음 · 매직 아님 — 앱 로그/노이즈로 보임)"
                    else:
                        tail = " (수신 없음)"
                    self._th_log(f"진입 대기 {elapsed:.0f}s — 수신 {rx}B" + tail)
            self.link.wait_magic(ENTER_WAIT_SEC, prog, self._enter_cancel)
            return True

        def done(res):
            if not res:
                # 취소/타임아웃 — 성공으로 표시하지 않는다.
                self.state_.entered = False
                self.btn_enter.configure(text="장치 진입 대기 시작", command=self._do_enter)
                self.lbl_enter.configure(text="대기 종료 — 장치가 응답하지 않았습니다", fg=C_WARN)
                return
            self.state_.entered = True
            self._fw_ready = False      # [AUTO-CHIP] 재진입 → 앱(유지보수) 모드
            self.link.start_keepalive(self._th_log)
            self.btn_enter.configure(text="장치 진입 대기 시작", command=self._do_enter)
            self.lbl_enter.configure(text="✓ 장치 진입 성공 — 유지보수 모드", fg=C_OK)
            self._set_port_state(True, f"\u25cf  {self.state_.port} 연결됨", "#8ce99a")
            self._show_step(2)

        # [WATCHDOG-VS-WAIT 2026-11-30] 기본 워치독은 45초인데 대기는 90초다.
        # 45초에 워치독이 _job_gen 을 올려버리면, 60초에 장치가 응답해도 결과가
        # "무효화된 작업" 으로 버려져 다음 단계로 넘어가지 않는다.
        self._run_async(job, done, watchdog_sec=ENTER_WAIT_SEC + 30.0)

    def _cancel_enter(self):
        if getattr(self, "_enter_cancel", None) is not None:
            self._enter_cancel.set()
        self.btn_enter.configure(text="장치 진입 대기 시작", command=self._do_enter)

    # ── STEP3 동작 ───────────────────────────────────────
    def _auto_read_after_enter(self):
        """[AUTO-READ 2026-12-02] 장치 진입 성공 → 상태 확인 단계 자동 전환 시 설정을 자동 조회한다.

        수동 [설정 읽기]와 다른 점:
          - 실패해도 팝업을 띄우지 않고 로그만 남긴다(부팅 직후 UART 준비 지연 대비).
            사용자는 [설정 읽기] 버튼으로 언제든 재시도할 수 있다.
          - 진입 1회당 1번만 실행한다(_auto_read_started). 단계 이동을 오가도 반복하지 않는다.
        """
        if getattr(self, "_auto_read_started", False):
            return
        if not (self.state_.entered and self.link.is_open):
            return
        self._auto_read_started = True
        self.log("장치 진입 확인 — 설정을 자동으로 읽습니다…")

        def job():
            try:
                return self.link.get_config()
            except BaseException as e:          # noqa: BLE001 - 자동 경로는 팝업 없이 로그만
                return {"__error__": str(e)}

        def done(res):
            if isinstance(res, dict) and "__error__" in res:
                self.log(f"자동 설정 읽기 실패: {res['__error__']}")
                self.log("  → [설정 읽기] 버튼으로 다시 시도하십시오.")
                return
            if not res:
                self.log("자동 설정 읽기: 응답 없음 — [설정 읽기] 버튼으로 다시 시도하십시오.")
                return
            self.state_.config = dict(res)
            self.state_.orig_config = dict(res)
            self._fill_tree(res)
            self._fill_editors(res)
            self.log(f"설정 {len(res)}항목을 읽었습니다. (자동)")

        self._run_async(job, done, label="설정 읽는 중")

    def _do_read(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        self.log("설정을 읽는 중…")

        def job():
            return self.link.get_config()

        def done(cfg):
            if not cfg:
                return
            self.state_.config = dict(cfg)
            self.state_.orig_config = dict(cfg)
            self._fill_tree(cfg)
            self._fill_editors(cfg)
            self.log(f"설정 {len(cfg)}항목을 읽었습니다.")

        self._run_async(job, done)

    def _fill_tree(self, cfg: dict):
        for i in self.tree.get_children():
            self.tree.delete(i)
        for spec in CONFIG_SPECS:
            key = spec[0]
            val = cfg.get(key, "—")
            tag = ()
            if key == "batt_mv":
                try:
                    if float(val) < BATT_LOW_MV:
                        tag = ("warn",)
                except Exception:
                    pass
            self.tree.insert("", "end", values=(key, spec[1], val, spec[4]), tags=tag)

    def _fill_editors(self, cfg: dict):
        for key, var in self._combo_vars.items():
            spec = SPEC_BY_KEY[key]
            if key in cfg:
                val = cfg[key]
                if key == "buzzer":
                    nb = norm_buzzer(val)
                    if not nb and str(val).strip():
                        # 표기를 모르면 임의로 off 표시하지 않는다(오적용 방지).
                        self.log(f"부저 원시값 '{val}' — on/off 로 해석하지 못했습니다. "
                                 f"바꾸려면 직접 on 또는 off 를 선택하십시오.")
                    var.set(nb)
                else:
                    var.set(val)
            elif spec[3] == "ro":
                pass                     # 값이 없으면 그대로 "—" 표시 유지

        # [PLATFORM-ENV 2026-12-09] platform_domain/port 실값을 개발기/상용기로 환산.
        #  두 값이 어느 쪽과도 맞지 않으면 선택을 비워 두고 사용자가 고르게 한다.
        dom = str(cfg.get("platform_domain", "") or "").strip().lower()
        prt = str(cfg.get("platform_port", "") or "").strip()
        env_label = ""
        for _lab, (_d, _p) in PLATFORM_ENVS.items():
            if _d.lower() == dom and _p == prt:
                env_label = _lab
                break
        if "platform_env" in self._combo_vars:
            self._combo_vars["platform_env"].set(env_label)

    # ── STEP4 동작 ───────────────────────────────────────
    def _do_apply(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        if not self.state_.config:
            messagebox.showwarning(APP_TITLE, "먼저 설정을 읽으십시오.")
            return

        changed, errors = [], []
        for key, var in self._combo_vars.items():
            if SPEC_BY_KEY[key][3] == "ro":
                continue
            if key == "platform_env":
                continue                 # [PLATFORM-ENV] 아래에서 domain/port 2건으로 확장
            # [UNTOUCHED-SKIP 2026-12-09] 손대지 않은 항목은 검사도 전송도 하지 않는다.
            #  장치가 일련번호 미주입("") 상태면 예전에는 1~6자리 검사에서 걸려
            #  무관한 항목(플랫폼 서버 등) 변경까지 통째로 막혔다.
            old = (self.state_.config.get(key, "") or "").strip()
            wv = (var.get() or "").strip()
            if wv == old:
                continue
            # [BUZZER-NORM] 부저는 표기가 달라도(on/1/true) 같은 뜻이면 변경 아님.
            if key == "buzzer" and norm_buzzer(wv) == norm_buzzer(old):
                continue
            new, err = check_value(key, var.get())
            if err:
                errors.append(f"· {KEY_LABEL[key]}: {err}")
                continue
            if new != old:
                changed.append((key, old, new))

        # [PLATFORM-ENV 2026-12-09] 선택값을 실제 전송 키 2개로 확장한다.
        pvar = self._combo_vars.get("platform_env")
        if pvar is not None:
            sel = (pvar.get() or "").strip()
            pair = PLATFORM_ENVS.get(sel)
            if pair is None:
                errors.append("· " + KEY_LABEL.get("platform_env", "platform_env")
                              + ": 개발기 또는 상용기를 선택하십시오.")
            else:
                for _wk, _wv in zip(PLATFORM_WIRE_KEYS, pair):
                    _old = (self.state_.config.get(_wk, "") or "").strip()
                    if _wv != _old:
                        changed.append((_wk, _old, _wv))

        # 교차 검증: 극약전계는 약전계 이하(더 음수)
        merged = dict(self.state_.config)
        for key, _o, new in changed:
            merged[key] = new
        try:
            if int(merged.get("rsrp_xweak", -999)) > int(merged.get("rsrp_weak", -999)):
                errors.append("· 극약전계 RSRP 는 약전계 RSRP 이하(더 음수)여야 합니다.")
        except (TypeError, ValueError):
            pass

        if errors:
            messagebox.showerror(APP_TITLE, "입력값을 확인하십시오.\n\n" + "\n".join(errors))
            return
        if not changed:
            self.lbl_apply.configure(text="변경된 항목이 없습니다.", fg=C_MUTED)
            return

        summary = "\n".join(f"  · {KEY_LABEL.get(k, k)} : {old or '(없음)'} → {new}"
                            for k, old, new in changed)
        msg = f"다음 {len(changed)}개 항목만 전송합니다.\n\n{summary}\n\n계속하시겠습니까?"
        if any(k in RISKY_KEYS for k, _o, _n in changed):
            msg += ("\n\n주의: 서버 주소 / 포트 / 검침기 번호를 바꿉니다.\n"
                    "값이 틀리면 단말기가 서버와 통신하지 못할 수 있습니다.")
        if not messagebox.askyesno(APP_TITLE, msg):
            return

        self.lbl_apply.configure(text="저장 중…", fg=C_MUTED)
        payload = [(k, n) for k, _o, n in changed]

        def job():
            applied = []
            for k, v in payload:
                try:
                    self.link.set_config(k, v)
                except ProtocolError as e:
                    return applied, k, str(e), None
                applied.append(k)
            try:
                cfg = self.link.get_config()
            except BaseException as e:      # noqa: BLE001 - 재확인 실패는 로그만
                cfg = {"__error__": str(e)}
            return applied, None, "", cfg

        def done(res):
            applied, failed, err, cfg = res
            if failed:
                self.lbl_apply.configure(
                    text=f"중단: {KEY_LABEL.get(failed, failed)} 저장 실패", fg=C_ERR)
                self.log(f"설정 변경 실패 — {KEY_LABEL.get(failed, failed)}: {err}")
                if applied:
                    self.log("  먼저 저장된 항목: "
                             + ", ".join(KEY_LABEL.get(k, k) for k in applied))
            else:
                self.lbl_apply.configure(
                    text=f"✓ {len(applied)}개 항목 저장 · 재확인 완료", fg=C_OK)
                self.log("저장 완료: " + ", ".join(f"{k}={v}" for k, v in payload))
            if isinstance(cfg, dict) and "__error__" in cfg:
                self.log(f"설정 재확인 실패: {cfg['__error__']}")
                if not failed:
                    self.lbl_apply.configure(text="저장됨 · 재확인 실패", fg=C_WARN)
                return
            if cfg:
                self.state_.config = dict(cfg)
                self.state_.orig_config = dict(cfg)
                self._fill_tree(cfg)
                self._fill_editors(cfg)
                self.log(f"설정을 다시 읽었습니다 ({len(cfg)}항목).")

        self._run_async(job, done)

    # ── STEP5 동작 ───────────────────────────────────────
    def _do_erase(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        scope = self.var_scope.get()
        label = "설정만 초기화" if scope == "CFG" else "전체 초기화(검침 이력 포함)"
        if not messagebox.askyesno(APP_TITLE,
                                   f"[{label}] 를 실행합니다.\n\n"
                                   "이 작업은 되돌릴 수 없습니다. 계속하시겠습니까?"):
            return
        self.lbl_erase.configure(text="초기화 중…", fg=C_MUTED)
        self.log(f"초기화 요청: {scope}")

        def job():
            def prog(elapsed):
                self.q.put(("ui", ("erase", f"초기화 중… {elapsed:.0f}초 "
                                            f"(장치가 플래시를 소거하는 중)")))
                slot = int(elapsed) // 5
                if slot != getattr(self, "_erase_last_log", -1):
                    self._erase_last_log = slot
                    self._th_log(f"소거 진행 {elapsed:.0f}초 — 장치 응답 대기 중")
            self._erase_last_log = -1
            self.link.erase(scope, progress=prog)
            return True

        def done(_):
            self.lbl_erase.configure(text=f"✓ {label} 완료", fg=C_OK)
            self.log(f"{label} 완료. 전원을 재인가하거나 자석으로 리셋하십시오.")

        # 소거는 CFG 14초, ALL 은 그 이상 걸린다. 기본 워치독(45초)은 너무 짧다.
        self._run_async(job, done, watchdog_sec=240.0)

    # ── STEP6 동작 ───────────────────────────────────────
    def _do_open_cube(self):
        # [FW-MUTEX 2026-12-21] 자동 업데이트가 도는 동안 GUI 를 띄우지 않는다.
        if self._busy or getattr(self, "_fw_auto_running", False):
            messagebox.showwarning(
                APP_TITLE,
                "자동 업데이트가 진행 중입니다.\n\n"
                "끝난 뒤에 [수동 (CubeProgrammer GUI)] 을 사용하십시오.\n"
                "지금 GUI 로 COM 포트를 열면 기록이 중단됩니다.", parent=self)
            return
        # [BOOT-GUARD 2026-12-15] 부트로더 상태가 아니면 GUI Connect 가
        # 'Timeout ... waiting for acknowledgement' 로 실패한다.
        if not self._fw_ready:
            if not messagebox.askyesno(
                    APP_TITLE,
                    "장치가 아직 업데이트 모드(BOOT0)가 아닙니다.\n"
                    "이대로 GUI 에서 Connect 하면 응답 시간 초과로 실패합니다.\n\n"
                    "2단계에서 장치를 진입시킨 뒤 [6. 펌웨어 업데이트] 를 누르면\n"
                    "업데이트 모드 전환을 묻고 자동으로 전환합니다.\n\n"
                    "그래도 GUI 를 여시겠습니까? (수동으로 BOOT0 진입한 경우)"):
                return
        # GUI 가 COM4 를 열 수 있도록 먼저 포트를 놓는다.
        if self.link.is_open:
            self._release_port_for_cube()
        # [GUI-ENSURE 2026-12-21] GUI 를 못 찾으면 안내 후 지정 창을 띄우고,
        # 지정 즉시 이어서 실행한다(버튼을 두 번 누를 필요 없음).
        if not (getattr(self, "_gui_path", "") or self.prog.find_gui()):
            messagebox.showinfo(
                APP_TITLE,
                "STM32CubeProgrammer.exe 를 자동으로 찾지 못했습니다.\n\n"
                "확인 창을 닫으면 지정 창이 열립니다 — 파일을 고르면 GUI 가 바로 실행됩니다.",
                parent=self)
        if not (getattr(self, "_gui_path", "") or self.prog.find_gui()):
            path = self._ask_gui_path()
            if not path:
                return
            self.prog.set_gui_override(path)
            self._gui_path = path
            self.log(f"GUI 경로 지정: {path}")
            self._update_paths()
        ok, msg = self.prog.open_gui()
        if ok:
            self._fw_gui_active = True
            self.log(f"STM32CubeProgrammer 를 실행했습니다: {msg}")
            self.log("이 툴은 COM4 를 놓았습니다. GUI 작업이 끝나면 1단계에서 포트를 다시 열고 "
                     "2단계에서 자석으로 재진입하십시오.")
            self.log("GUI 에서 UART / COM4 / 115200 / Parity Even 으로 접속한 뒤 "
                     "Open file → Download → Verify 순으로 진행하십시오.")
        else:
            messagebox.showwarning(APP_TITLE, msg)

    def _auto_fw_prepare(self, tries: int = 0):
        """[AUTO-CHIP 2026-12-15] 6단계 진입 시 처리.

        - 유지보수 모드(2단계 진입)면: 전환 확인 → 부트로더 전환 → 칩 정보 표시.
        - 이미 부트로더 상태(_fw_ready)면: FW 명령을 다시 보낼 수 없으므로 CLI 확인만.
        - 진입 전이면: 안내만 표시(팝업 없음). 진입 후 6단계를 다시 누르면 재시도.
        """
        if self.state_.step != 5:
            return
        if self._busy:
            # 설정 읽기 등 앞 작업이 끝날 때까지 잠시 기다린다(최대 약 6초).
            if tries < 20:
                self.after(300, lambda: self._auto_fw_prepare(tries + 1))
            else:
                self._check_cli()
            return
        if self._fw_ready:
            # 장치는 지금 부트로더(업데이트 모드)다. FW 명령을 다시 보낼 수 없으므로
            # 판독은 하지 않되, 저장된 값이 있으면 시각과 함께 그대로 보여 준다.
            self._check_cli()
            if self._chip_text:
                self._chip_ok(self._chip_text)
            else:
                self._chip_note("칩 정보: 업데이트 모드(기록 대기) — 아직 읽지 않았습니다", C_MUTED)
            return
        if not (self.link.is_open and self.state_.entered):
            # 여기서 조용히 돌아가면 "칩 정보를 읽지 못했습니다" 만 남아 원인을
            # 알 수 없었다(실측 19:3x). 상태를 그대로 알린다.
            self._chip_note(
                text=("칩 정보: 2단계 진입 상태가 아닙니다 "
                      f"(포트 {'열림' if self.link.is_open else '닫힘'} · "
                      f"진입 {'완료' if self.state_.entered else '안 됨'}). "
                      "1단계 포트 열기 → 2단계 진입 후 다시 시도하십시오."),
                fg=C_WARN)
            self._check_cli()
            self._chip_note(
                text="칩 정보: 장치가 유지보수 모드가 아닙니다 — "
                     "2단계에서 진입한 뒤 [6. 펌웨어 업데이트] 를 다시 누르십시오.",
                fg=C_WARN)
            return
        self._confirm_fw_mode()

    def _confirm_fw_mode(self):
        """[FW-CONFIRM 2026-12-15] 실수로 6단계에 들어온 경우를 막는다.

        확인 시에만 부트로더(업데이트 모드)로 전환한다. 취소하면 장치는
        유지보수 모드 그대로이며 포트도 열린 채 유지된다(3~5단계 작업 계속 가능).
        """
        if getattr(self, "_fw_ask_open", False):
            return                          # 이미 확인 창이 떠 있음
        self._fw_ask_open = True
        try:
            ok = messagebox.askokcancel(
                APP_TITLE,
                "장치를 업데이트 모드로 전환할까요?\n\n"
                "· 장치가 부트로더(BOOT0)로 재시작되고 COM 포트가 해제됩니다.\n"
                "· 전환 후 설정 변경(3~5단계)을 하려면 2단계에서 다시 진입해야 합니다.\n\n"
                "[확인] 업데이트 모드로 전환하고 칩 정보를 읽습니다.\n"
                "[취소] 전환하지 않습니다.",
                icon="warning", default="cancel", parent=self)
        finally:
            self._fw_ask_open = False

        if not ok:
            self.log("업데이트 모드 전환을 취소했습니다 — 장치는 유지보수 모드 그대로입니다.")
            self._chip_note(
                text="칩 정보: 업데이트 모드 전환 취소됨 — "
                     "[6. 펌웨어 업데이트] 를 다시 누르면 다시 묻습니다.",
                fg=C_MUTED)
            self._check_cli()               # CLI 확인은 장치에 영향이 없으므로 수행
            return

        # 창을 띄운 사이 상태가 바뀌었을 수 있으므로 다시 확인한다.
        if self.state_.step != 5 or self._busy or self._fw_ready \
                or not (self.link.is_open and self.state_.entered):
            self.log("업데이트 모드 전환을 진행할 수 없는 상태입니다 — 6단계를 다시 누르십시오.")
            return
        self.log("업데이트 모드로 전환합니다…")
        self._do_chip_info()

    def _do_chip_info(self):
        """[AUTO-CHIP 2026-12-15] CLI 확인 → 부트로더 전환 → 칩 정보 읽기.

        버튼 없이 자동 실행되므로 실패해도 팝업 없이 화면/로그로만 알린다.
        CLI 를 확인하지 못하면 장치를 부트로더로 넘기지 않는다.
        """
        port = self.state_.port
        self._chip_note(text="칩 정보를 읽는 중\u2026 (장치를 업데이트 모드로 전환합니다)",
                                fg=C_MUTED)
        try:
            self.lbl_cli.configure(text="STM32CubeProgrammer 확인 중\u2026", fg=C_MUTED)
        except Exception:
            pass
        # keepalive 가 FW 명령 사이에 끼어들지 않도록 먼저 멈춘다.
        try:
            self.link.stop_keepalive()
        except Exception:
            pass

        def job():
            p = self.prog.locate()
            ok_cli, msg_cli = self.prog.verify(p) if p else (False, "")
            self.q.put(("ui", ("cli", p, ok_cli, msg_cli), None))
            if not (p and ok_cli):
                return ("nocli", msg_cli)
            # [APP-CHIP-KB 2026-12-21] 부품 Flash 크기는 **앱 모드에서만** 정확히
            #  얻을 수 있다(부트로더는 시스템 메모리 raw read 를 거부). 부트로더로
            #  넘기기 전에 CFG 응답의 flash_kb 를 읽어 둔다.
            app_kb = 0
            try:
                cfg = self.link.get_config() or {}
                app_kb = int(str(cfg.get("flash_kb", "0")).strip() or 0)
                self.q.put(("ui", ("fw", ("log", f"앱 보고 flash_kb={app_kb or '없음'} "
                                                  f"(항목 {len(cfg)}개)")), None))
            except Exception as e:      # noqa: BLE001
                app_kb = 0
                self.q.put(("ui", ("fw", ("log", f"앱 정보 읽기 실패(계속): {e}")), None))
            if not (32 <= app_kb <= 512):
                app_kb = 0
            try:
                self.prog.flash_kb = app_kb     # 기록 전 용량 검사에 즉시 사용
            except Exception:
                pass
            try:
                ack = self.link.enter_fw_mode(
                    attempts=3,
                    on_line=lambda t: self.q.put(("ui", ("fw", ("log", f"  장치: {t}")), None)))
                self.q.put(("ui", ("fw", ("log", f"업데이트 모드 전환 확인: {ack}")), None))
            except Exception as e:      # noqa: BLE001 - 자동 경로는 팝업 없이 표시
                return ("fwfail", str(e))
            try:
                self.link.close()
            except Exception:
                pass
            self._fw_ready = True       # 부트로더 상태 · 포트 닫힘
            time.sleep(1.6)
            info_res = self.prog.read_info(port)
            return ("ok", (info_res, app_kb))

        def done(res):
            if self._fw_ready:
                self.state_.entered = False
                self._set_port_state(False)
            if not res:
                self._chip_note(text="칩 정보를 읽지 못했습니다", fg=C_WARN)
                return
            kind, val = res
            if kind == "nocli":
                self._chip_note(
                    text="칩 정보: STM32CubeProgrammer CLI 를 확인하지 못해 전환하지 않았습니다 — "
                         "[경로 직접 지정] 후 [6. 펌웨어 업데이트] 를 다시 누르십시오.",
                    fg=C_WARN)
                if self.link.is_open and self.state_.entered:
                    try:
                        self.link.start_keepalive(self._th_log)
                    except Exception:
                        pass
                return
            if kind == "fwfail":
                self._chip_note(
                    text=f"칩 정보: 업데이트 모드 전환 실패 — {val}\n"
                         "2단계에서 다시 진입한 뒤 [6. 펌웨어 업데이트] 를 다시 누르십시오.",
                    fg=C_WARN)
                self.log(f"업데이트 모드 전환 실패: {val}")
                if self.link.is_open and self.state_.entered:
                    try:
                        self.link.start_keepalive(self._th_log)
                    except Exception:
                        pass
                return

            self.log("포트를 놓았습니다 — 이제 STM32CubeProgrammer 가 COM 포트를 사용할 수 있습니다.")
            (ok, log, info), app_kb = val
            if not ok and not info:
                self._chip_note(
                    text=f"칩 정보를 읽지 못했습니다 — {log[:160]}\n"
                         "(장치는 업데이트 모드입니다. GUI 에서 Connect 를 시도해 보십시오)",
                    fg=C_WARN)
                return
            name = info.get("device name") or info.get("device type") or "?"
            rdp = info.get("rdp level") or info.get("rdp") or "?"
            desc = self._flash_desc(info)
            self._chip_ok(f"칩 정보: {name} · {desc} · RDP level {rdp}")
            self._chip_kb = info.get("flash kb") or 0
            self.log(f"칩 정보: {name} / {desc} / RDP {rdp} "
                     f"(chip id {info.get('chip id', '?')})")
            try:
                self.log("CLI 호출: " + self.prog.cli_trace_text())
            except Exception:
                pass
            if self._chip_kb:
                self.log(f"부품 Flash {self._chip_kb} KB (앱 보고 flash_kb) — 이 용량을 "
                         f"넘는 이미지는 기록 전에 거부됩니다.")
            else:
                self.log("부품 Flash 용량 미확정 — 앱이 CFG 로 flash_kb 를 보고하지 "
                         "않았습니다(구버전 앱). 기록 전 용량 검사는 생략됩니다.")
            if str(rdp).strip() in ("1", "0x1", "0x01"):
                self.log("주의: RDP level 1 — 읽기 보호가 걸려 있습니다. "
                         "STM32CubeProgrammer GUI 에서 [Full chip erase] 로 해제하십시오.")
            # [APP-CHIP-KB] 앱이 보고한 값을 최우선 근거로 쓴다.
            if app_kb:
                info["flash kb"] = app_kb
                info["flash kb src"] = "앱 보고"
            # [AUTO-UPDATE 2026-12-21] GUI 안내를 없애고 자동 업데이트로 유도한다.
            self.log("이제 [자동 업데이트] 를 누르십시오 — 기록·검증·리셋·버전 확인까지 "
                     "자동으로 진행됩니다(부트로더 유지, 약 2분).")

        self._run_async(job, done, label="칩 정보 읽는 중", watchdog_sec=120.0)

    # ── 종료 ─────────────────────────────────────────────
    def _on_close(self):
        try:
            self.link.exit_session()
            self.link.close()
        except Exception:
            pass
        self.destroy()

    # ── UI 갱신 큐 처리 확장 ─────────────────────────────
    def _poll_queue_ext(self):
        pass


def main():
    if platform.system() == "Windows":
        try:
            import ctypes
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except Exception:
            pass
    app = FieldToolApp()

    def _close_pyi_splash():
        """PyInstaller --onefile --splash 로 빌드한 경우, 자체 스플래시가 뜬 뒤 닫는다."""
        try:
            import pyi_splash  # type: ignore
            pyi_splash.close()
        except Exception:
            pass

    app.after(250, _close_pyi_splash)
    app.mainloop()


if __name__ == "__main__":
    main()
