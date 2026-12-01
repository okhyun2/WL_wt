#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
WL_wt MAINT-CLI 테스트 콘솔 (개발/검증용)
==========================================
계량기 UART 로 붙어 펌웨어의 현장 유지보수 CLI 를 직접 검증한다.
현장 배포용 GUI 앱과 달리 **콘솔**에서 동작하며, 진입창을 놓치지 않도록
매직 프레임을 계속 재전송한다.

사용:
    python wlwt_cli_test.py                    # 포트 자동 탐색 + 자동 점검
    python wlwt_cli_test.py --port COM5        # 포트 지정
    python wlwt_cli_test.py --port COM5 -i     # 대화형(수동 명령)
    python wlwt_cli_test.py --list             # 포트 목록만

주의:
    * 계량기 신호선을 **분리**한 상태에서 실행할 것.
      진입창 밖에서는 UART 가 1200bps 라 매직 재전송이 계량기 버스에
      잡음으로 들어간다.
    * 자석으로 리셋 → 삐 소리 → 3초 안에 진입. 매직을 계속 보내므로
      타이밍을 맞출 필요는 없다.
"""

import argparse
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    print("pyserial 이 필요합니다:  pip install pyserial")
    sys.exit(2)

BAUD = 115200
MAGIC = b"WLWT\x01\x00\r\n"
READY = "WLWT-READY"

# 펌웨어 kMcliKeys 순서와 동일 (GET 자동 점검용)
EXPECTED_KEYS = [
    "fw_ver", "imei", "imsi", "dev_serial",
    "metering_h", "reporting_h", "spread_h",
    "ack_wait", "ack_timeout_s", "ack_poll_100ms",
    "night_only", "night_start", "night_end",
    "svc_ack_wait", "svc_ack_timeout_s", "svc_ack_poll_100ms",
    "dev_serial20", "rsrp_cached", "batt_mv", "rec_count",
    "iccid", "rsrp",
]


def pick_port():
    cands = [p.device for p in list_ports.comports()]
    if not cands:
        return None
    for c in cands:
        low = c.lower()
        if any(t in low for t in ("usb", "acm", "ch340", "cp210", "ftdi", "silicon")):
            return c
    return cands[0]


def show_ports():
    ports = list(list_ports.comports())
    if not ports:
        print("  (포트 없음)")
        return
    for p in ports:
        print(f"  {p.device:16s} {p.description}")


class Link:
    def __init__(self, port: str, timeout: float = 0.2):
        self.ser = serial.Serial(port, BAUD, bytesize=8, parity="N",
                                 stopbits=1, timeout=timeout, write_timeout=1.0)
        self.ser.reset_input_buffer()
        self.buf = b""

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    def send(self, text):
        if isinstance(text, str):
            text = text.encode("ascii", "replace")
        self.ser.write(text)
        self.ser.flush()

    def read_line(self, timeout=1.0):
        """\\r\\n 까지 한 줄 읽기. 타임아웃이면 None."""
        end = time.time() + timeout
        while time.time() < end:
            nl = self.buf.find(b"\r\n")
            if nl >= 0:
                line = self.buf[:nl]
                self.buf = self.buf[nl + 2:]
                return line.decode("ascii", "replace")
            chunk = self.ser.read(128)
            if chunk:
                self.buf += chunk
        return None

    def drain(self, sec=0.3):
        end = time.time() + sec
        while time.time() < end:
            chunk = self.ser.read(256)
            if chunk:
                self.buf += chunk
        self.buf = b""


def enter_session(link: Link, wait_sec: float = 90.0, verbose=True):
    """매직을 계속 보내며 진입창을 잡는다."""
    start = time.time()
    last = 0.0
    while (time.time() - start) < wait_sec:
        link.drain(0.0)
        link.send(MAGIC)
        end = time.time() + 0.25
        while time.time() < end:
            line = link.read_line(0.05)
            if line is None:
                continue
            if verbose and line.strip():
                print(f"    <- {line}")
            if line.startswith(READY):
                return True
        if verbose and (time.time() - last) > 5.0:
            last = time.time()
            print(f"    ... 대기 {time.time() - start:.0f}s "
                  f"(자석 리셋 후 삐 소리 나면 자동 진입)")
    return False


def cmd_cfg(link: Link, verbose=True):
    link.drain(0.2)
    link.send("CFG\r\n")
    vals = {}
    first = link.read_line(2.0)
    if first is None:
        return None, "응답 없음"
    if not first.startswith("OK"):
        return None, first
    while True:
        line = link.read_line(2.0)
        if line is None:
            return vals, "종료자(.) 미수신"
        if line == ".":
            break
        if verbose:
            print(f"    <- {line}")
        if "=" in line:
            k, v = line.split("=", 1)
            vals[k.strip()] = v.strip()
    return vals, None


def cmd_get(link: Link, key: str, timeout=1.5):
    link.drain(0.1)
    link.send(f"GET {key}\r\n")
    line = link.read_line(timeout)
    return line


def run_selftest(link: Link):
    print("\n[1/3] CFG 전체 조회")
    vals, err = cmd_cfg(link)
    if vals is None:
        print(f"  FAIL: {err}")
        return 1
    if err:
        print(f"  WARN: {err}")
    missing = [k for k in EXPECTED_KEYS if k not in vals]
    print(f"  수신 키 {len(vals)}개 / 기대 {len(EXPECTED_KEYS)}개")
    if missing:
        print(f"  누락: {', '.join(missing)}")
    else:
        print("  누락 없음")

    print("\n[2/3] GET 개별 조회 (전 키)")
    bad = []
    for k in EXPECTED_KEYS:
        line = cmd_get(link, k)
        ok = line is not None and line.startswith("OK")
        val = line[3:].strip() if ok else (line or "응답 없음")
        mark = "OK  " if ok else "FAIL"
        print(f"  {mark} GET {k:18s} -> {val}")
        if not ok:
            bad.append(k)
        # CFG 값과 교차 확인 (n/a, 0 은 제외)
        if ok and k in vals and vals[k] not in ("n/a", "0", ""):
            if line[3:].strip() != vals[k]:
                print(f"       WARN: CFG({vals[k]}) 와 불일치")
                bad.append(k + "(mismatch)")

    print("\n[3/3] 오류 처리 확인")
    line = cmd_get(link, "no_such_key")
    print(f"  GET no_such_key -> {line}")
    err_ok = line is not None and line.startswith("ERR 1")
    print(f"  {'OK  ' if err_ok else 'FAIL'} unknown_key 오류 응답")

    print("\n=== 결과 ===")
    if not bad and not missing and err_ok:
        print("  PASS — CFG/GET/오류 모두 정상")
        return 0
    if missing or bad:
        print(f"  실패 항목: {', '.join(bad or missing)}")
    return 1


def interactive(link: Link):
    print("\n대화형 모드. 명령: CFG / GET <key> / SET <key> <val> / "
          "ERASE CFG|ALL / CONFIRM <tok> / FW / EXIT / quit")
    while True:
        try:
            cmd = input("> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            break
        if not cmd:
            continue
        if cmd.lower() in ("quit", "q"):
            break
        link.drain(0.1)
        link.send(cmd + "\r\n")
        if cmd.upper() == "CFG":
            first = link.read_line(2.0)
            print(f"    <- {first}")
            if first and first.startswith("OK"):
                while True:
                    line = link.read_line(2.0)
                    if line is None or line == ".":
                        print("    <- .")
                        break
                    print(f"    <- {line}")
        else:
            end = time.time() + 3.0
            while time.time() < end:
                line = link.read_line(0.2)
                if line is None:
                    continue
                print(f"    <- {line}")
                if line.startswith(("OK", "ERR", "BYE", "WLWT-FW", "CONFIRM")):
                    break
        if cmd.upper() in ("EXIT", "FW"):
            print("장치가 리셋됩니다. 세션 종료.")
            break


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", help="예: COM5, /dev/ttyUSB0")
    ap.add_argument("--list", action="store_true", help="포트 목록")
    ap.add_argument("-i", "--interactive", action="store_true")
    ap.add_argument("--wait", type=float, default=90.0, help="진입 대기(초)")
    args = ap.parse_args()

    if args.list:
        print("시리얼 포트:")
        show_ports()
        return 0

    port = args.port or pick_port()
    if not port:
        print("시리얼 포트를 찾지 못했습니다. --port 로 지정하십시오.")
        show_ports()
        return 2

    print(f"포트 {port} @ {BAUD} 8N1")
    print("계량기 신호선이 분리되어 있는지 확인하십시오.")
    try:
        link = Link(port)
    except Exception as e:
        print(f"포트 열기 실패: {e}")
        return 2

    try:
        print(f"\n진입 대기 (최대 {args.wait:.0f}s)")
        print("  → 자석을 3초 대고 떼십시오. 삐 소리 후 자동 진입합니다.")
        if not enter_session(link, args.wait):
            print("\n진입 실패: 매직에 응답이 없습니다.")
            print("  점검: ① 계량기 신호선 분리 ② 포트 번호 ③ 펌웨어 배너에")
            print("        'MAINT-CLI : ON' 표시 여부 ④ 창이 열리는 시점(삐 소리 직후)")
            return 1

        print("\n>>> 진입 성공 (WLWT-READY)")

        if args.interactive:
            interactive(link)
            return 0

        rc = run_selftest(link)
        print("\n세션 종료(EXIT) — 장치 리셋")
        link.drain(0.1)
        link.send("EXIT\r\n")
        line = link.read_line(2.0)
        print(f"  <- {line}")
        return rc
    finally:
        link.close()


if __name__ == "__main__":
    sys.exit(main())
