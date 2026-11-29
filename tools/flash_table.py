#!/usr/bin/env python3
"""根据构建产物生成烧录地址表，并校验每个分区里放得下对应的 bin。

用法:
    python3 projects/sdio_test/tools/flash_table.py [PROJECT] [SOC]
默认 PROJECT=sdio_test SOC=bk7258
"""
import os
import re
import sys

SDK = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
PROJECT = sys.argv[1] if len(sys.argv) > 1 else "reader"
SOC = sys.argv[2] if len(sys.argv) > 2 else "bk7258"

PKG = os.path.join(SDK, "build", SOC, PROJECT, "package")
PARTS = os.path.join("projects", PROJECT, "partitions", SOC, "auto_partitions.csv")

# 分区名 -> 打包出来的 bin
BIN_OF_PART = {
    "primary_bootloader": os.path.join(PKG, "tmp", "bootloader.bin"),
    "primary_cp_app":     os.path.join(PKG, "tmp", "app.bin"),
    "primary_ap_app":     os.path.join(PKG, "tmp", "app1.bin"),
}

UNIT = {"k": 1024, "K": 1024, "m": 1024 * 1024, "M": 1024 * 1024, "": 1}


def parse_size(s):
    s = s.strip()
    m = re.match(r"^(\d+)\s*([kKmM]?)$", s)
    if not m:
        return None
    return int(m.group(1)) * UNIT[m.group(2)]


def main():
    csv_path = os.path.join(SDK, PARTS)
    if not os.path.exists(csv_path):
        sys.exit("找不到分区表: %s (先编译一次)" % csv_path)
    if not os.path.isdir(PKG):
        sys.exit("找不到构建产物目录: %s (先 make bk7258 PROJECT=%s)" % (PKG, PROJECT))

    rows, offset = [], 0
    for line in open(csv_path, encoding="utf-8", errors="ignore"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        f = [x.strip() for x in line.split(",")]
        if f[0].lower() == "name":          # 表头
            continue
        if len(f) < 3:
            continue
        name, off, size = f[0], f[1], parse_size(f[2])
        if size is None:
            continue
        if off in ("", None):
            off = offset
        else:
            off = int(off, 16)
        rows.append({"name": name, "addr": off, "size": size})
        offset = off + size

    print("=" * 78)
    print("%-22s %-12s %-12s %-12s %s" % ("分区", "起始地址", "大小", "bin 实际大小", "结果"))
    print("=" * 78)
    bad = 0
    for r in rows:
        binpath = BIN_OF_PART.get(r["name"])
        if binpath and os.path.exists(binpath):
            bsz = os.path.getsize(binpath)
            ok = bsz <= r["size"]
            bad += 0 if ok else 1
            print("%-22s 0x%08X   %-12s %-12d %s" % (
                r["name"], r["addr"], "%dK" % (r["size"] // 1024), bsz,
                "OK" if ok else "!!! 超出 %d 字节" % (bsz - r["size"])))
        else:
            print("%-22s 0x%08X   %-12s %-12s %s" % (
                r["name"], r["addr"], "%dK" % (r["size"] // 1024), "-", "(数据区/无 bin)"))
    print("=" * 78)
    print("整片烧录(推荐):  %s  ->  0x00000000" % os.path.join(PKG, "all-app.bin"))
    print("OTA 升级包:      %s" % os.path.join(PKG, "app_pack.rbl"))
    print()
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
