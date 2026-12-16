#!/usr/bin/env bash
#
# apply.sh — 把 READER 的 8 处 SDK 补丁打到 Beken Armino AVDK SMP v3.0.1 上
#
# 用法：
#   ./patches/apply.sh /path/to/bk_avdk_smp-release-v3.0.1
#   ./patches/apply.sh /path/to/bk_avdk_smp-release-v3.0.1 --check   # 只预检不落盘
#
# 前置：从 Beken 官方获取未经修改的 SDK 并解压。
#   https://www.bekencorp.com/
#
# 为什么要打补丁：本项目不公开整个 SDK（其中 ap/components/bk_trustengine/ 含
# Arm Technology 专有声明代码，不在 Apache-2.0 范围内），因此只发布 projects/reader/，
# SDK 由使用者自行获取，本脚本负责把本项目对 SDK 的 8 处修改还原上去。

set -euo pipefail

SDK_DIR="${1:-}"
MODE="${2:-apply}"

if [[ -z "$SDK_DIR" ]]; then
  echo "用法: $0 <SDK 根目录> [--check]" >&2
  exit 2
fi
if [[ ! -d "$SDK_DIR" ]]; then
  echo "错误: 目录不存在: $SDK_DIR" >&2
  exit 2
fi
if [[ ! -f "$SDK_DIR/LICENSE" ]] || [[ ! -d "$SDK_DIR/ap/middleware/soc/bk7258_ap" ]]; then
  echo "错误: $SDK_DIR 不像 bk_avdk_smp-release-v3.0.1 的根目录" >&2
  echo "      应包含 LICENSE 与 ap/middleware/soc/bk7258_ap/" >&2
  exit 2
fi

PATCH_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SDK_DIR"

# 补丁按依赖顺序排列（无相互依赖，仅为可读）
PATCHES=(
  0001-ffconf_h.patch
  0002-tp_driver.patch
  0003-tp_ft6336.patch
  0004-sd_card_driver.patch
  0005-sdio_host_driver.patch
  0006-bk7258_ap_bsp_ld.patch
  0007-ef_env_index.patch
  0008-sd_card_rw_state.patch
)

# 这些文件被本项目修改过；已打过补丁的副本不应重复应用
GUARD_FILES=(
  ap/components/fatfs/ffconf.h
  ap/middleware/driver/tp/tp_driver.c
  ap/components/bk_peripheral/src/tp/tp_ft6336.c
  ap/middleware/driver/sd_card/sd_card_driver.c
  ap/middleware/driver/sdio_host/sdio_host_driver.c
  ap/middleware/soc/bk7258_ap/bk7258_ap_bsp.ld
  ap/components/easy_flash/easy_flash_V4.X/src/ef_env.c
)

for f in "${GUARD_FILES[@]}"; do
  if [[ ! -f "$f" ]]; then
    echo "错误: 缺少目标文件 $f" >&2
    echo "      请确认 SDK 版本为 v3.0.1 且未经修改" >&2
    exit 1
  fi
done

# 幂等保护：任一文件已含本项目的修改声明就视为已打过补丁
already=0
for f in "${GUARD_FILES[@]}"; do
  if grep -q "MODIFIED BY READER PROJECT" "$f" 2>/dev/null; then
    echo "已打过补丁: $f"
    already=1
  fi
done
if [[ $already -eq 1 ]]; then
  echo
  echo "检测到 SDK 已包含本项目的修改声明，未做任何改动。"
  echo "若要重新应用，请先从官方重新解压一份干净的 SDK。"
  exit 0
fi

if ! command -v patch >/dev/null 2>&1; then
  echo "错误: 未找到 patch 命令，请先安装（Debian/Ubuntu: apt install patch）" >&2
  exit 3
fi

if [[ "$MODE" == "--check" ]]; then
  echo "预检模式（不修改文件）"
  fail=0
  for p in "${PATCHES[@]}"; do
    if patch -p1 --dry-run -s < "$PATCH_DIR/$p"; then
      echo "  OK   $p"
    else
      echo "  FAIL $p" >&2
      fail=1
    fi
  done
  exit $fail
fi

echo "应用补丁到 $SDK_DIR"
for p in "${PATCHES[@]}"; do
  patch -p1 --no-backup-if-mismatch -s < "$PATCH_DIR/$p"
  echo "  applied $p"
done

# 安装本项目
SRC_READER="$(cd "$PATCH_DIR/.." && pwd)"
if [[ "$SRC_READER" != "$(pwd)/projects/reader" ]]; then
  mkdir -p projects
  cp -r "$SRC_READER" projects/reader
  echo "  已复制 projects/reader/"
fi

cat <<'EOF'

补丁应用完成。接下来：

  export PATH=/opt/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
  export TOOLCHAIN_DIR=/opt/gcc-arm-none-eabi-10.3-2021.10
  make bk7258 PROJECT=reader

产物：
  build/bk7258/reader/package/all-app.bin     # 整片烧录 @ 0x00000000
  build/bk7258/reader/package/app_pack.rbl    # OTA 包

宿主机单元测试：
  ./projects/reader/tests/run_host_tests.sh
EOF
