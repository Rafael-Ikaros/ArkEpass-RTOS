#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RULES_SRC="${SCRIPT_DIR}/99-arkepass.rules"
RULES_DST="/etc/udev/rules.d/99-arkepass.rules"

if [[ ! -f "${RULES_SRC}" ]]; then
  echo "ERROR: 99-arkepass.rules not found at ${RULES_SRC}" >&2
  exit 1
fi

if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  echo "Elevating with sudo to install ${RULES_DST}..."
  exec sudo bash "$0" "$@"
fi

install -m 0644 "${RULES_SRC}" "${RULES_DST}"
udevadm control --reload-rules
udevadm trigger

echo "OK: Installed ${RULES_DST} and reloaded udev rules."
echo "Please unplug and replug your ArkEPass USB cable if already connected."
