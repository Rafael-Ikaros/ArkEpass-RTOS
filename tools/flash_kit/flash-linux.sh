#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

XFEL="${XFEL:-$(command -v xfel || true)}"
if [[ -z "$XFEL" && -x "$SCRIPT_DIR/xfel" ]]; then
    XFEL="$SCRIPT_DIR/xfel"
fi
if [[ -z "$XFEL" ]]; then
    echo "[错误] 在系统 PATH 或 $SCRIPT_DIR 中未找到 xfel。"
    echo "请先安装官方 xfel：https://github.com/xboot/xfel"
    exit 1
fi

MODE="${1:-}"
if [[ -z "$MODE" ]]; then
    echo "============================================================"
    echo "  ArkEPass FreeRTOS Next - SPI-NAND 首次烧录脚本"
    echo "============================================================"
    echo "  1) 首次全新烧录（清空旧配置与数据区，开机进入硬件校准向导）"
    echo "  2) 保留数据升级（仅更新 SPL A/B + 中文 Bootloader + Slot A）"
    echo "  3) 仅探测 FEL 主控芯片与 SPI-NAND 型号"
    read -r -p "请选择 [1/2/3]: " CHOICE
    case "$CHOICE" in
        1) MODE="--factory-clean" ;;
        2) MODE="--upgrade" ;;
        3) "$XFEL" version; "$XFEL" spinand; exit 0 ;;
        *) echo "已取消。"; exit 1 ;;
    esac
fi

EXTRA=()
if [[ "$MODE" == "--factory-clean" ]]; then
    EXTRA+=(--factory-clean)
fi

exec python3 "$SCRIPT_DIR/flash_universal.py" \
    --xfel "$XFEL" \
    --epu "$SCRIPT_DIR/epass-universal.epu" \
    "${EXTRA[@]}"
