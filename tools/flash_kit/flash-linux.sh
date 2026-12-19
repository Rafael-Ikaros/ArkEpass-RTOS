#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

XFEL="${XFEL:-$(command -v xfel || true)}"
if [[ -z "$XFEL" && -x "$SCRIPT_DIR/xfel" ]]; then
    XFEL="$SCRIPT_DIR/xfel"
fi
if [[ -z "$XFEL" ]]; then
    echo "[ERROR] xfel not found in PATH or $SCRIPT_DIR."
    echo "Install from https://github.com/xboot/xfel"
    exit 1
fi

MODE="${1:-}"
if [[ -z "$MODE" ]]; then
    echo "============================================================"
    echo "  ArkEPass FreeRTOS Next - SPI-NAND First-Time Flasher"
    echo "============================================================"
    echo "  1) First-time Clean Flash (wipe bootctrl & data header -> First-Boot Wizard)"
    echo "  2) Upgrade Flash (keep NAND data volume, update SPL A/B + Bootloader + Slot A)"
    echo "  3) Probe FEL SoC & SPI-NAND only"
    read -r -p "Select [1/2/3]: " CHOICE
    case "$CHOICE" in
        1) MODE="--factory-clean" ;;
        2) MODE="--upgrade" ;;
        3) "$XFEL" version; "$XFEL" spinand; exit 0 ;;
        *) echo "Cancelled."; exit 1 ;;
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
