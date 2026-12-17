#!/usr/bin/env python3
"""
make_combined.py - 부트로더 + 앱 hex 병합 (SWD 퓨징용)

  python make_combined.py --boot ../Bootloader/bootloader.hex \
                          --app  app192.hex -o bootapp192.hex

원칙:
  1) 앱 hex 는 반드시 post_build_crc.py 를 이미 통과한 상태여야 한다.
     여기서 CRC 를 다시 계산하지 않는다(재계산하면 반드시 틀린다).
     대신 CRC 를 검증해서, 안 들어간 hex 를 잘못 굽는 사고를 막는다.
  2) 부트로더 영역과 앱 영역이 겹치면 실패한다.
  3) 주소를 사람이 입력하지 않으므로(bin 대신 hex) 시작 주소 실수가 원천 차단된다.
"""
import argparse, struct, sys

MAGIC = 0xDEADC0DE
CRC_POLY = 0x04C11DB7


def crc32_mpeg2(data: bytes) -> int:
    crc = 0xFFFFFFFF
    for b in data:
        crc ^= (b << 24)
        for _ in range(8):
            crc = ((crc << 1) ^ CRC_POLY) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc


def parse_hex(path):
    mem, upper = {}, 0
    with open(path, 'r') as f:
        for line in f:
            line = line.strip()
            if not line.startswith(':'):
                continue
            raw = bytes.fromhex(line[1:])
            n, addr, rt = raw[0], (raw[1] << 8) | raw[2], raw[3]
            data = raw[4:4 + n]
            if (256 - (sum(raw[:-1]) & 0xFF)) & 0xFF != raw[4 + n]:
                raise ValueError("HEX checksum error: %s" % line)
            if rt == 0x04:
                upper = ((data[0] << 8) | data[1]) << 16
            elif rt == 0x00:
                for i, b in enumerate(data):
                    mem[upper + addr + i] = b
            elif rt == 0x01:
                break
    if not mem:
        raise ValueError("empty hex: %s" % path)
    return mem


def hex_ck(n, a, rt, data):
    t = n + ((a >> 8) & 0xFF) + (a & 0xFF) + rt + sum(data)
    return (256 - (t & 0xFF)) & 0xFF


def dump_hex(mem, path):
    addrs, out, cur = sorted(mem), [], -1
    i = 0
    while i < len(addrs):
        a = addrs[i]
        up = (a >> 16) & 0xFFFF
        if up != cur:
            cur = up
            d = struct.pack('>H', up)
            out.append(":02000004%04X%02X" % (up, hex_ck(2, 0, 0x04, d)))
        base, chunk = a, bytearray()
        while (len(chunk) < 16 and i < len(addrs) and addrs[i] == base + len(chunk)
               and ((addrs[i] >> 16) & 0xFFFF) == cur):
            chunk.append(mem[addrs[i]]); i += 1
        out.append(":%02X%04X00%s%02X" % (len(chunk), base & 0xFFFF, chunk.hex().upper(),
                                          hex_ck(len(chunk), base & 0xFFFF, 0x00, chunk)))
    out.append(":00000001FF")
    open(path, 'w').write("\n".join(out) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--boot', required=True)
    ap.add_argument('--app', required=True)
    ap.add_argument('-o', '--out', required=True)
    ap.add_argument('--app-base', type=lambda x: int(x, 0), default=0x08001000)
    args = ap.parse_args()

    boot = parse_hex(args.boot)
    app = parse_hex(args.app)
    b_lo, b_hi = min(boot), max(boot)
    a_lo, a_hi = min(app), max(app)

    print("[BOOT] 0x%08X ~ 0x%08X  (%d bytes)" % (b_lo, b_hi, len(boot)))
    print("[APP ] 0x%08X ~ 0x%08X  (%d bytes)" % (a_lo, a_hi, len(app)))

    if a_lo != args.app_base:
        print("[ERROR] 앱 시작 주소가 0x%08X 입니다(기대 0x%08X)." % (a_lo, args.app_base))
        print("        post_build_crc.py --base 를 확인하거나, 부트로더가 포함된 hex 를 넣지 않았는지 확인하세요.")
        return 2
    if b_lo < 0x08000000 or b_hi >= args.app_base:
        print("[ERROR] 부트로더가 앱 영역(>=0x%08X)을 침범했습니다: 0x%08X ~ 0x%08X"
              % (args.app_base, b_lo, b_hi))
        return 2
    if a_hi > 0x08030000:
        print("[ERROR] 앱이 192KB 플래시 끝(0x08030000)을 넘습니다: 0x%08X" % a_hi)
        return 2

    # 헤더 검증 (post_build_crc.py 미실행 hex 차단)
    h_ofs = None
    for o in range(0x40, 0x200, 4):
        if struct.unpack('<I', bytes(app.get(args.app_base + o + k, 0xFF) for k in range(4)))[0] == MAGIC:
            h_ofs = o; break
    if h_ofs is None:
        print("[ERROR] 앱 hex 에 이미지 헤더 매직(0x%08X)이 없습니다." % MAGIC)
        print("        post_build_crc.py 를 실행했는지, --base 가 0x%08X 인지 확인하세요." % args.app_base)
        return 2
    h = args.app_base + h_ofs
    fw_size, fw_crc = struct.unpack('<II', bytes(app.get(h + 4 + k, 0xFF) for k in range(8)))
    print("[HDR ] offset=0x%03X size=%d (%.1fKB) crc=0x%08X" % (h_ofs, fw_size, fw_size / 1024, fw_crc))

    if fw_size < h_ofs + 32 or fw_size > (0x08030000 - args.app_base):
        print("[ERROR] firmwareSize=%d 가 범위를 벗어났습니다." % fw_size)
        return 2

    img = bytearray()
    for k in range(fw_size):
        img.append(app.get(args.app_base + k, 0xFF))
    struct.pack_into('<I', img, h_ofs + 8, 0)
    calc = crc32_mpeg2(bytes(img))
    if calc != fw_crc:
        print("[ERROR] 앱 CRC 불일치: hex=0x%08X calc=0x%08X" % (fw_crc, calc))
        print("        CRC 미주입 hex 이거나 --base 가 틀렸습니다. 병합 중 CRC 재계산은 금지입니다.")
        return 2
    print("[CHK ] CRC 일치 0x%08X" % calc)

    merged = dict(boot)
    overlap = [a for a in app if a in merged]
    if overlap:
        print("[ERROR] 부트로더/앱 주소 충돌 %d 건 (첫 주소 0x%08X)" % (len(overlap), overlap[0]))
        return 2
    merged.update(app)
    dump_hex(merged, args.out)
    print("[OUT ] %s  0x%08X ~ 0x%08X  (%d bytes)" % (args.out, min(merged), max(merged), len(merged)))
    print("       기록: STM32_Programmer_CLI -c port=SWD mode=UR -e all -w %s 0x08000000 -v" % args.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())

