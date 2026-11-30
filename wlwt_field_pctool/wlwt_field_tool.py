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


# 창/작업표시줄 아이콘 (64x64 PNG, base64)
# exe 파일 아이콘은 빌드 시 wlwt.ico 로 지정한다(build_exe.bat / make_release.bat 참조).
_ICON_PNG_B64 = (
    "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"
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
APP_VERSION = "1.3.2"

# ──────────────────────────────────────────────────────────────
# 통신 규격 (펌웨어와 합의된 값)
# ──────────────────────────────────────────────────────────────
CLI_BAUD = 115200           # 앱 유지보수 모드 (8N1 고정)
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

CONFIG_KEYS: List[Tuple[str, str, str, bool, Optional[List[str]]]] = [
    ("fw_ver",      "펌웨어 버전",        "",       False, None),
    ("dev_serial",  "단말 시리얼",        "",       False, None),
    ("imei",        "IMEI",               "",       False, None),
    ("imsi",        "IMSI",               "",       False, None),
    ("iccid",       "ICCID",              "",       False, None),
    ("metering_h",  "검침 주기",          "시간",   True,  ["0","1","2","3","4","6","12"]),
    ("reporting_h", "보고 주기",          "시간",   True,  ["0","1","2","3","4","6","12"]),
    ("spread_h",    "분산 간격",          "시간",   True,  ["0","1","2","3","4","6"]),
    ("ack_wait",    "ACK 대기",           "",       True,  ["0","1"]),
    ("ack_timeout_s", "ACK 타임아웃",     "초",     True,  None),
    ("ack_poll_100ms", "ACK 폴링",        "x100ms", True,  None),
    ("delete_after_send", "전송 후 삭제", "",       True,  ["0","1"]),
    ("night_only",  "야간 전용 전송",     "",       True,  ["0","1"]),
    ("night_start", "야간 시작",          "시",     True,  [str(i) for i in range(24)]),
    ("night_end",   "야간 종료",          "시",     True,  [str(i) for i in range(24)]),
    ("rsrp",        "RSRP",               "dBm",    False, None),
    ("batt_mv",     "배터리 전압",        "mV",     False, None),
    ("rec_count",   "저장 레코드",        "개",     False, None),
    ("log_level",   "로그 레벨",          "",       True,  ["0","1","2","3"]),
    ("reset_enable", "NFC 리셋 허용",     "",       True,  ["0","1"]),
]
EDITABLE_KEYS = {k for k, _, _, e, _ in CONFIG_KEYS if e}
KEY_LABEL = {k: n for k, n, _, _, _ in CONFIG_KEYS}
KEY_UNIT = {k: u for k, _, u, _, _ in CONFIG_KEYS}
KEY_CHOICES = {k: c for k, _, _, _, c in CONFIG_KEYS}


# ──────────────────────────────────────────────────────────────
# 예외
# ──────────────────────────────────────────────────────────────
class LinkError(Exception):
    pass


class ProtocolError(Exception):
    pass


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
                timeout=0.2,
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

    def _readline(self, timeout: float) -> Optional[str]:
        """개행까지 읽는다. 타임아웃이면 None."""
        if not self.is_open:
            raise LinkError("포트가 열려 있지 않습니다.")
        deadline = time.time() + timeout
        buf = bytearray()
        while time.time() < deadline:
            chunk = self.ser.read(1)
            if not chunk:
                continue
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
            return buf.decode("ascii", errors="replace").strip()
        except Exception:
            return None

    def drain(self) -> None:
        """수신 버퍼 비우기 (이전 세션 잔여 데이터 제거)."""
        if not self.is_open:
            return
        try:
            self.ser.reset_input_buffer()
        except Exception:
            pass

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

        while (time.time() - t0) < deadline_sec:
            if cancel is not None and cancel.is_set():
                raise LinkError("사용자가 진입 대기를 중지했습니다.")

            # 대기 중에도 계속 읽는다(응답을 놓치지 않기 위함).
            line = self._readline(0.05)
            if line is not None:
                last = line
                if MAGIC_ACK in line:
                    self.ready_seen = True
                    self._log(f"장치 응답 확인: {line}")
                    return
                if n <= 6:
                    self._log(f"수신(매직 아님): {line}")

            now = time.time()
            if now < next_tx:
                continue

            self.drain()
            self._write(MAGIC_FRAME)
            n += 1
            next_tx = now + RETRY_INTERVAL

            # [TX-HEARTBEAT] 송신이 살아 있음을 주기적으로 남긴다.
            # "PC 는 계속 보내는데 장치 무응답" 과 "PC 송신이 죽었다" 를 구분하기 위함.
            if (n % 4) == 0:
                self._log(f"프레임 {n}회 전송 ({time.time() - t0:.1f}s) — "
                          f"마지막 수신: {last or '없음'}")
                if progress is not None:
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
            f"  · 마지막 수신: {last or '없음'}")

    def handshake(self, attempts: int = 3) -> None:
        """짧은 1회성 핸드셰이크 (하위 호환용)."""
        self.wait_magic(max(1.0, attempts * 0.5))

    def command(self, cmd: str, timeout: float = 3.0) -> Tuple[str, List[str]]:
        """명령 전송 후 (상태, 본문줄들) 반환. 상태는 OK/ERR/기타."""
        self.drain()
        self._write((cmd + "\r\n").encode("ascii"))
        first = self._readline(timeout)
        if first is None:
            raise ProtocolError(f"응답 없음 (명령: {cmd})")

        lines: List[str] = []
        if first.startswith("OK"):
            rest = first[2:].strip()
            if rest:
                lines.append(rest)
                # 다중 라인 응답은 '.' 또는 빈 종결까지
                while True:
                    ln = self._readline(timeout)
                    if ln is None or ln == ".":
                        break
                    lines.append(ln)
            return "OK", lines
        if first.startswith("ERR"):
            return "ERR", [first]
        return "OTHER", [first]

    # ── 편의 명령 ────────────────────────────────────────
    def get_config(self) -> dict:
        st, lines = self.command("CFG", timeout=5.0)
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

    def erase(self, scope: str) -> str:
        """2단계 확인. scope = CFG | ALL. 확인 토큰을 반환한다."""
        st, lines = self.command(f"ERASE {scope}", timeout=5.0)
        if st == "OK":
            return ""  # 토큰 없는 구현(이미 완료)
        if lines and lines[0].startswith("CONFIRM"):
            parts = lines[0].split()
            token = parts[1] if len(parts) > 1 else scope
            st2, lines2 = self.command(f"CONFIRM {token}", timeout=30.0)
            if st2 != "OK":
                raise ProtocolError(f"초기화 실패: {lines2}")
            return token
        raise ProtocolError(f"초기화 요청 거부됨: {lines or '응답 없음'}")

    def enter_fw_mode(self) -> None:
        """장치를 BOOT0 상태로 리셋시킨다."""
        self.drain()
        self._write(b"FW\r\n")
        t0 = time.time()
        got = False
        while time.time() - t0 < 3.0:
            ln = self._readline(0.5)
            if ln and FW_BYE in ln:
                got = True
                break
        if not got:
            raise ProtocolError("장치가 펌웨어 모드 진입을 확인하지 않았습니다.")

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
        p = _load_settings().get("programmer_cli")
        if p and os.path.isfile(p):
            return p
        return None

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
                                out.append(v)
                                d = os.path.dirname(os.path.dirname(v))
                                add_dir(d)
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
        if not force and self._cache and os.path.isfile(self._cache):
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
                if os.path.isfile(c):
                    self.last_search.append(f"  발견: {c}")
                    self._cache, self.path = c, c
                    return c
        self._cache = None
        self.path = None
        return None

    def verify(self, path: Optional[str] = None) -> Tuple[bool, str]:
        """찾은 실행 파일이 실제로 동작하는지 확인한다."""
        exe = path or self.path or self.locate()
        if not exe:
            return False, "경로 없음"
        try:
            r = subprocess.run([exe, "--version"], capture_output=True, text=True,
                               timeout=15, cwd=os.path.dirname(exe) or None)
            out = (r.stdout or "") + (r.stderr or "")
            line = next((l.strip() for l in out.splitlines() if l.strip()), "")
            if r.returncode == 0:
                return True, line[:80] or "정상"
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

    def build_args(self, port: str, filename: str, addr: str = "0x08000000") -> List[str]:
        return [
            self.path or "STM32_Programmer_CLI",
            "-c", f"port={port}", f"br={BOOT_BAUD}", "parity=even",
            "-e", "all",
            "-w", filename, addr,
            "-v",
            "-rst",
            "-q",
        ]

    def flash(self,
              port: str,
              filename: str,
              on_step: Callable[[str, int], None],
              should_cancel: Callable[[], bool],
              ) -> Tuple[bool, str]:
        """플래싱 실행. on_step(단계문구, 진행률%)."""
        if not self.path:
            self.locate()
        if not self.path:
            return False, "STM32CubeProgrammer 를 찾을 수 없습니다."

        args = self.build_args(port, filename)
        on_step(self.STEP_CONNECT, 5)

        kwargs = {}
        if platform.system() == "Windows":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)

        try:
            proc = subprocess.Popen(
                args,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                bufsize=1,
                universal_newlines=True,
                errors="replace",
                **kwargs,
            )
        except Exception as e:
            return False, f"CLI 실행 실패: {e}"

        stage = self.STEP_CONNECT
        pct = 5
        tail: List[str] = []

        def pump():
            nonlocal stage, pct
            assert proc.stdout is not None
            for raw in proc.stdout:
                line = raw.rstrip()
                if not line:
                    continue
                tail.append(line)
                if len(tail) > 40:
                    tail.pop(0)
                low = line.lower()

                if "erasing" in low:
                    stage, pct = self.STEP_ERASE, max(pct, 15)
                elif "download in progress" in low or "writing" in low:
                    stage, pct = self.STEP_WRITE, max(pct, 35)
                elif "file download complete" in low:
                    stage, pct = self.STEP_VERIFY, 90
                elif "verified" in low or "verification" in low:
                    stage, pct = self.STEP_VERIFY, 95
                elif "error" in low or "fail" in low:
                    stage = "오류"

                m = re.search(r"(\d{1,3})\s*%", line)
                if m:
                    v = int(m.group(1))
                    if 0 <= v <= 100:
                        # 기록 구간을 35~90% 로 매핑
                        pct = max(pct, 35 + int(v * 0.55))

                on_step(stage, pct)

        t = threading.Thread(target=pump, daemon=True)
        t.start()

        # 진행률이 안 올라와도 시간 기반으로 조금씩 채운다(90% 상한)
        t0 = time.time()
        while proc.poll() is None:
            if should_cancel():
                try:
                    proc.kill()
                except Exception:
                    pass
                return False, "사용자 취소"
            el = time.time() - t0
            if pct < 90:
                est = 5 + int(min(el, 40.0) / 40.0 * 85)
                if est > pct:
                    pct = est
                    on_step(stage, pct)
            time.sleep(0.3)

        t.join(timeout=2.0)
        rc = proc.returncode
        log = "\n".join(tail)

        if rc == 0 and ("file download complete" in log.lower() or "download complete" in log.lower()
                        or "verified" in log.lower()):
            on_step(self.STEP_DONE, 100)
            return True, log
        if rc == 0:
            # 완료 문구를 못 봤지만 종료코드 0 → 조건부 성공으로 보고 재확인을 안내
            on_step(self.STEP_DONE, 100)
            return True, log + "\n(완료 문구 미검출 — 버전 확인으로 최종 판정)"
        on_step("오류", pct)
        return False, log or f"종료코드 {rc}"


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
        ("4", "설정 변경", "검침·보고 주기 등을 수정합니다"),
        ("5", "공장 초기화", "필요한 경우에만 실행합니다"),
        ("6", "펌웨어 업데이트", "새 펌웨어를 기록합니다"),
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
        self._spinner_i = 0
        self._busy_text = ""
        self.prog = None
        self.btn_close_port = None
        self.lbl_busy = None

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
        self.prog = ProgrammerCli()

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

        self.btn_enter = ttk.Button(f, text="장치 진입 대기 시작", style="Accent.TButton",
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
    def _build_step_edit(self, f):
        self._card_header(f, 3)
        self._note(f, "값을 바꾼 뒤 [적용] 을 누르면 단말기가 검증 후 저장하고 재확인합니다.\n"
                      "검증에 실패하면 저장되지 않고 사유가 표시됩니다.", "info")

        grid = tk.Frame(f, bg=C_WHITE)
        grid.pack(fill="x", padx=26, pady=(14, 0))
        editable = [(k, n, u, c) for k, n, u, e, c in CONFIG_KEYS if e]
        for i, (k, name, unit, choices) in enumerate(editable):
            col = 0 if i % 2 == 0 else 1
            row = i // 2
            cell = tk.Frame(grid, bg=C_WHITE)
            cell.grid(row=row, column=col, sticky="w", padx=(0, 40), pady=5)
            tk.Label(cell, text=name, bg=C_WHITE, fg=C_TEXT, width=14,
                     anchor="w", font=ui_font(10)).pack(side="left")
            if choices:
                var = tk.StringVar()
                cb = ttk.Combobox(cell, textvariable=var, values=choices, width=10,
                                  state="readonly", font=ui_font(10))
                cb.pack(side="left")
                self._combo_vars[k] = var
            else:
                var = tk.StringVar()
                ent = ttk.Entry(cell, textvariable=var, width=12, font=ui_font(10))
                ent.pack(side="left")
                self._combo_vars[k] = var
            if unit:
                tk.Label(cell, text=unit, bg=C_WHITE, fg=C_MUTED,
                         font=ui_font(9)).pack(side="left", padx=(6, 0))

        ttk.Button(f, text="적용", style="Accent.TButton",
                   command=self._do_apply).pack(anchor="w", padx=26, pady=(18, 0))
        self.lbl_apply = tk.Label(f, text="", bg=C_WHITE, fg=C_TEXT, font=ui_font(10, True))
        self.lbl_apply.pack(anchor="w", padx=26, pady=(8, 0))

    # ── STEP 5 : 공장 초기화 ─────────────────────────────
    def _build_step_erase(self, f):
        self._card_header(f, 4)
        self._note(f, "이 단계는 보통 필요하지 않습니다.\n"
                      "설정만 초기화해도 단말 번호·주기·서버 정보가 모두 사라지고 다시 시드됩니다.\n"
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
    def _build_step_fw(self, f):
        self._card_header(f, 5)

        row = tk.Frame(f, bg=C_WHITE)
        row.pack(fill="x", padx=26, pady=(14, 0))
        tk.Label(row, text="펌웨어 파일", bg=C_WHITE, fg=C_TEXT,
                 font=ui_font(10, True)).pack(side="left")
        self.lbl_fwfile = tk.Label(row, text="선택 안 됨", bg=C_WHITE, fg=C_MUTED,
                                   font=ui_font(9))
        self.lbl_fwfile.pack(side="left", padx=12)
        ttk.Button(row, text="찾아보기", style="Big.TButton",
                   command=self._pick_fw).pack(side="right")

        clirow = tk.Frame(f, bg=C_WHITE)
        clirow.pack(fill="x", padx=26, pady=(10, 0))
        ttk.Button(clirow, text="다시 찾기", style="Big.TButton",
                   command=lambda: self._check_cli(force=True)).pack(side="left")
        ttk.Button(clirow, text="경로 직접 지정", style="Big.TButton",
                   command=self._pick_cli).pack(side="left", padx=8)
        ttk.Button(clirow, text="탐색 내역", style="Big.TButton",
                   command=self._show_cli_diag).pack(side="left")

        self.lbl_cli = tk.Label(f, text="", bg=C_WHITE, fg=C_MUTED, font=ui_font(9),
                                wraplength=760, justify="left", anchor="w")
        self.lbl_cli.pack(fill="x", padx=26, pady=(8, 0))

        tk.Frame(f, bg=C_LINE, height=1).pack(fill="x", padx=26, pady=(16, 0))

        self.lbl_fwstep = tk.Label(f, text="대기 — 파일을 선택하고 시작을 누르십시오",
                                   bg=C_WHITE, fg=C_NAVY, font=ui_font(12, True))
        self.lbl_fwstep.pack(anchor="w", padx=26, pady=(14, 6))
        self.pb = ttk.Progressbar(f, mode="determinate", maximum=100)
        self.pb.pack(fill="x", padx=26, pady=(2, 14))

        self.btn_flash = ttk.Button(f, text="펌웨어 업데이트 시작", style="Accent.TButton",
                                    command=self._do_flash)
        self.btn_flash.pack(anchor="w", padx=26, pady=(0, 16))

        self._check_cli()

    def _check_cli(self, force: bool = False):
        p = self.prog.locate(force=force)
        if not p:
            self.lbl_cli.configure(
                text="STM32CubeProgrammer 실행 파일을 자동으로 찾지 못했습니다.\n"
                     "설치되어 있다면 [경로 직접 지정] 으로 "
                     "STM32_Programmer_CLI.exe 를 선택해 주십시오.\n"
                     "예: C:\\Program Files\\STMicroelectronics\\STM32Cube\\"
                     "STM32CubeProgrammer\\bin\\STM32_Programmer_CLI.exe",
                fg=C_ERR)
            return
        ok, msg = self.prog.verify(p)
        if ok:
            self.lbl_cli.configure(text=f"STM32CubeProgrammer 확인됨 ({msg})\n{p}", fg=C_OK)
        else:
            self.lbl_cli.configure(
                text=f"파일은 찾았으나 실행 확인 실패: {msg}\n{p}\n"
                     "설치가 손상되었다면 ST 공식 사이트에서 재설치해 주십시오.",
                fg=C_ERR)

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
            self._check_cli()

    def _nav_click(self, idx: int):
        # 앞 단계로는 자유롭게, 뒤로는 한 단계씩만
        if idx <= self.state_.step or idx == self.state_.step + 1:
            self._show_step(idx)

    def _next_step(self):
        if self.state_.step < len(self.STEPS) - 1:
            self._show_step(self.state_.step + 1)
        else:
            messagebox.showinfo(APP_TITLE, "모든 단계를 마쳤습니다.\n"
                                           "케이블을 분리하고 자석으로 리셋하면 정상 동작합니다.")

    def _prev_step(self):
        if self.state_.step > 0:
            self._show_step(self.state_.step - 1)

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
    def _run_async(self, fn, done: Optional[Callable] = None, label: str = "장치 응답 대기 중"):
        if self._busy:
            messagebox.showwarning(APP_TITLE, "이전 작업이 진행 중입니다.")
            return
        self._busy = True
        self.config(cursor="watch")
        self._set_busy_ui(True, label)

        def worker():
            try:
                res = fn()
                self.q.put(("ok", res, done))
            except Exception as e:  # noqa: BLE001
                self.q.put(("err", e, done))

        threading.Thread(target=worker, daemon=True).start()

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
        if payload[0] == "enter":
            _tag, text = payload
            try:
                self.lbl_enter.configure(text=text, fg=C_MUTED)
            except Exception:
                pass
            return
        if payload[0] == "ports":
            _tag, ports = payload
            self._apply_ports(ports)
            return
        if payload[0] == "fwstep":
            _tag, stage, pct = payload
            self.pb.configure(value=pct)
            self.lbl_fwstep.configure(text=f"{stage}  {pct}%", fg=C_NAVY)
            if pct >= 100:
                self.lbl_fwstep.configure(fg=C_OK)

    def _poll_queue(self):
        try:
            while True:
                kind, payload, done = self.q.get_nowait()
                if kind == "ui":
                    self._handle_ui_event(payload)
                    continue          # UI 이벤트는 busy 상태를 건드리지 않는다
                self._busy = False
                self.config(cursor="")
                self._set_busy_ui(False)
                if kind == "ok":
                    if done:
                        done(payload)
                else:
                    self.log(f"오류: {payload}")
                    messagebox.showerror(APP_TITLE, str(payload))
                    if done:
                        try:
                            done(None)
                        except Exception:
                            pass
        except queue.Empty:
            pass
        self.after(80, self._poll_queue)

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
                self.lbl_conn.configure(text=text or "\u25cf  연결됨", fg=fg)
                if self.btn_close_port is not None and self.btn_close_port.winfo_manager() == "":
                    self.btn_close_port.pack(side="left")
            else:
                self.lbl_conn.configure(text="\u25cf  연결 안 됨", fg="#ff9a9a")
                if self.btn_close_port is not None and self.btn_close_port.winfo_manager() != "":
                    self.btn_close_port.pack_forget()
        except Exception:
            pass

    def _close_port(self):
        if self._busy:
            messagebox.showwarning(APP_TITLE, "진행 중인 작업이 끝난 뒤에 닫으십시오.")
            return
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
            self.log("포트를 열었습니다. 다음 단계에서 자석으로 장치를 진입시키십시오.")
            self._show_step(1)
        except LinkError as e:
            messagebox.showerror(APP_TITLE, str(e))

    # ── STEP2 동작 ───────────────────────────────────────
    def _do_enter(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        self.state_.entered = False
        self._enter_cancel = threading.Event()
        self.btn_enter.configure(text="대기 중지", command=self._cancel_enter)
        self.lbl_enter.configure(
            text=f"장치 대기 중 ({ENTER_WAIT_SEC:.0f}초) — 지금 자석으로 리셋하십시오",
            fg=C_MUTED)

        def job():
            def prog(elapsed, last):
                self.q.put(("ui", ("enter", f"대기 {elapsed:.0f}s — "
                                            f"자석으로 리셋하십시오 "
                                            f"(마지막 수신: {last or '없음'})")))
            self.link.wait_magic(ENTER_WAIT_SEC, prog, self._enter_cancel)
            return True

        def done(_):
            self.state_.entered = True
            self.btn_enter.configure(text="장치 진입 대기 시작", command=self._do_enter)
            self.lbl_enter.configure(text="✓ 장치 진입 성공 — 유지보수 모드", fg=C_OK)
            self._set_port_state(True, f"\u25cf  {self.state_.port} 연결됨", "#8ce99a")
            self._show_step(2)

        self._run_async(job, done)

    def _cancel_enter(self):
        if getattr(self, "_enter_cancel", None) is not None:
            self._enter_cancel.set()
        self.btn_enter.configure(text="장치 진입 대기 시작", command=self._do_enter)

    # ── STEP3 동작 ───────────────────────────────────────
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
        for key, name, unit, _ed, _ch in CONFIG_KEYS:
            val = cfg.get(key, "—")
            tag = ()
            if key == "batt_mv":
                try:
                    if float(val) < BATT_LOW_MV:
                        tag = ("warn",)
                except Exception:
                    pass
            self.tree.insert("", "end", values=(key, name, val, unit), tags=tag)

    def _fill_editors(self, cfg: dict):
        for k, var in self._combo_vars.items():
            if k in cfg:
                var.set(cfg[k])

    # ── STEP4 동작 ───────────────────────────────────────
    def _do_apply(self):
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        changed = []
        for k, var in self._combo_vars.items():
            new = var.get().strip()
            old = self.state_.config.get(k, "")
            if new and new != old:
                changed.append((k, new))
        if not changed:
            self.lbl_apply.configure(text="변경된 항목이 없습니다.", fg=C_MUTED)
            return

        summary = "\n".join(f"  · {KEY_LABEL.get(k, k)} : {self.state_.config.get(k, '')} → {v}"
                            for k, v in changed)
        if not messagebox.askyesno(APP_TITLE, f"다음 항목을 변경합니다.\n\n{summary}\n\n계속하시겠습니까?"):
            return

        self.lbl_apply.configure(text="저장 중…", fg=C_MUTED)

        def job():
            for k, v in changed:
                self.link.set_config(k, v)
            return self.link.get_config()

        def done(cfg):
            if not cfg:
                self.lbl_apply.configure(text="저장 실패", fg=C_ERR)
                return
            self.state_.config = dict(cfg)
            self.state_.orig_config = dict(cfg)
            self._fill_tree(cfg)
            self._fill_editors(cfg)
            self.lbl_apply.configure(text=f"✓ {len(changed)}개 항목 저장 · 재확인 완료", fg=C_OK)
            self.log("설정을 저장하고 재확인했습니다.")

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
            self.link.erase(scope)
            return True

        def done(_):
            self.lbl_erase.configure(text=f"✓ {label} 완료", fg=C_OK)
            self.log(f"{label} 완료. 전원을 재인가하거나 자석으로 리셋하십시오.")

        self._run_async(job, done)

    # ── STEP6 동작 ───────────────────────────────────────
    def _pick_fw(self):
        p = filedialog.askopenfilename(
            title="펌웨어 파일 선택",
            filetypes=[("펌웨어", "*.bin *.hex"), ("모든 파일", "*.*")])
        if p:
            self.state_.fw_path = p
            size = os.path.getsize(p)
            self.lbl_fwfile.configure(text=f"{os.path.basename(p)}  ({size:,} bytes)", fg=C_TEXT)
            self.log(f"펌웨어 파일 선택: {p}")

    def _fw_step(self, stage: str, pct: int):
        self.q.put(("ui", ("fwstep", stage, pct), None))

    def _do_flash(self):
        if not self.state_.fw_path:
            messagebox.showwarning(APP_TITLE, "펌웨어 파일을 먼저 선택하십시오.")
            return
        if not self.link.is_open:
            messagebox.showwarning(APP_TITLE, "먼저 1단계에서 포트를 여십시오.")
            return
        if not self.prog.locate():
            messagebox.showerror(APP_TITLE,
                                 "STM32CubeProgrammer 를 찾을 수 없습니다.\n"
                                 "ST 공식 사이트에서 설치한 뒤 다시 시도하십시오.")
            return

        batt = self.state_.config.get("batt_mv")
        if batt:
            try:
                if float(batt) < BATT_LOW_MV:
                    if not messagebox.askyesno(APP_TITLE,
                                               f"배터리 전압이 {float(batt) / 1000.0:.2f} V 로 낮습니다.\n"
                                               "업데이트 도중 전원이 끊기면 위험합니다.\n\n"
                                               "그래도 진행하시겠습니까?"):
                        return
            except Exception:
                pass

        if not messagebox.askyesno(APP_TITLE,
                                   "단말기를 BOOT0 상태로 리셋하고 펌웨어를 기록합니다.\n"
                                   "약 1분 소요됩니다. 케이블을 분리하지 마십시오.\n\n"
                                   "시작하시겠습니까?"):
            return

        port = self.state_.port

        def job():
            # 1) 장치를 펌웨어 모드로
            self._fw_step("장치 재시작 중 (BOOT0)", 2)
            self.link.enter_fw_mode()
            self.link.close()
            time.sleep(1.6)   # C6 홀드 구간 → 부트로더 대기

            # 2) CLI 로 기록
            ok, log = self.prog.flash(
                port=port,
                filename=self.state_.fw_path,
                on_step=self._fw_step,
                should_cancel=lambda: self._cancel,
            )
            if not ok:
                raise LinkError(f"펌웨어 기록 실패\n\n{log[-800:]}")
            return True

        def done(_):
            self.lbl_fwstep.configure(text="✓ 기록 완료 — 버전 확인 중", fg=C_OK)
            self.log("펌웨어 기록 완료. 장치가 재부팅되면 버전을 확인합니다.")
            self.after(2500, self._verify_after_flash)

        self._run_async(job, done)

    def _verify_after_flash(self):
        try:
            self.link.open(self.state_.port, CLI_BAUD, "N")
            self._set_port_state(True, f"\u25cf  {self.state_.port} 열림 (버전 확인)", "#ffd166")
        except Exception as e:
            self._set_port_state(False)
            self.lbl_fwstep.configure(
                text="기록은 완료됐으나 자동 확인 실패 — 자석으로 다시 진입해 3단계에서 확인하십시오.",
                fg=C_WARN)
            self.log(f"재접속 실패: {e}")
            return

        def job():
            self.link.handshake(attempts=2)
            return self.link.get_config()

        def done(cfg):
            if not cfg:
                return
            ver = cfg.get("fw_ver", "?")
            self.lbl_fwstep.configure(text=f"✓ 업데이트 완료 — 현재 버전 {ver}", fg=C_OK)
            self.log(f"버전 확인: {ver}")
            self.state_.config = dict(cfg)
            self._fill_tree(cfg)
            messagebox.showinfo(APP_TITLE, f"업데이트가 완료되었습니다.\n현재 버전: {ver}\n\n"
                                           "케이블을 분리하고 자석으로 리셋하십시오.")

        self._run_async(job, done)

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
