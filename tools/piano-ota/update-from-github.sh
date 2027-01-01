#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Lossless ESP BOOT.BIN updater for Xiaomi Pad 8 Pro (piano, SM8750, 8 GB / 128 GB).
# - NEVER runs fastboot flash on boot_a/boot_b.
# - NEVER modifies disk2s2 (macOS Data volume).
# - Always backs up the current EFI/DARWIN/BOOT.BIN to EFI/DARWIN/BOOT.PREV.BIN before swapping.
# - Supports either a local BOOT.BIN + SHA-256 or fetching a verified GitHub Release asset.
set -euo pipefail

REPO="${PIANO_OTA_REPO:-Prentice-svg/xiaomipad-8pro-8g128g-macos-linux}"
SERIAL="${PIANO_SERIAL:-}"
INSTALLER_IMG="${PIANO_INSTALLER_IMG:-}"
ESP_DEV="${PIANO_ESP_DEV:-/dev/sda35}"
ESP_DISK="${PIANO_ESP_DISK:-/dev/sda}"
BOOT_BIN=""
EXPECTED_SHA=""
UPDATE_PREV=0

usage() {
  cat <<'EOF'
Usage:
  update-from-github.sh --installer <installer.img> [--boot-bin <BOOT.BIN> --sha256 <hex>] [--update-prev] [--serial <id>]
  update-from-github.sh --check-only [--repo <owner/repo>]

Options:
  --installer <path>   Path to RAM-bootable installer.img (always booted via `fastboot boot`, never flashed)
  --boot-bin <path>    Local BOOT.BIN to deploy (skip GitHub download)
  --sha256 <hex>       Required SHA-256 digest when using --boot-bin
  --serial <id>        Optional adb/fastboot serial number
  --repo <owner/repo>  GitHub repo (default: Prentice-svg/xiaomipad-8pro-8g128g-macos-linux)
  --check-only         Query latest GitHub Release metadata and exit without touching the device
EOF
}

CHECK_ONLY=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --installer) INSTALLER_IMG="$2"; shift 2 ;;
    --boot-bin) BOOT_BIN="$2"; shift 2 ;;
    --sha256) EXPECTED_SHA="$2"; shift 2 ;;
    --serial) SERIAL="$2"; shift 2 ;;
    --repo) REPO="$2"; shift 2 ;;
    --update-prev) UPDATE_PREV=1; shift ;;
    --check-only) CHECK_ONLY=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; usage; exit 2 ;;
  esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/piano-ota.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

if [[ -z "$BOOT_BIN" ]]; then
  echo "Checking latest release of $REPO ..."
  RELEASE_JSON="$WORK_DIR/release.json"
  curl -fsSL -H "Accept: application/vnd.github+json" \
    "https://api.github.com/repos/$REPO/releases/latest" -o "$RELEASE_JSON"
  python3 - "$RELEASE_JSON" "$CHECK_ONLY" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
print(f"Latest release: {data.get('tag_name')} ({data.get('published_at')})")
for a in data.get("assets", []):
    print(f"  - {a.get('name')} ({a.get('size')} bytes)")
PY
  if [[ "$CHECK_ONLY" -eq 1 ]]; then
    exit 0
  fi
  URL_SHA=$(python3 - "$RELEASE_JSON" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
boot = next((a for a in data.get("assets", []) if a.get("name") == "BOOT.BIN"), None)
if not boot:
    raise SystemExit("Latest release has no BOOT.BIN asset (pass --boot-bin and --sha256 for local builds)")
digest = (boot.get("digest") or "").removeprefix("sha256:")
print(boot["browser_download_url"])
print(digest)
PY
  )
  BOOT_URL="$(printf '%s\n' "$URL_SHA" | sed -n '1p')"
  EXPECTED_SHA="$(printf '%s\n' "$URL_SHA" | sed -n '2p')"
  BOOT_BIN="$WORK_DIR/BOOT.BIN"
  echo "Downloading $BOOT_URL ..."
  curl -fSL "$BOOT_URL" -o "$BOOT_BIN"
  if [[ -z "$EXPECTED_SHA" ]]; then
    echo "Refusing unverified release asset without SHA-256 digest." >&2
    exit 1
  fi
fi

if [[ -z "$EXPECTED_SHA" ]]; then
  echo "--sha256 is required with --boot-bin" >&2
  exit 2
fi
ACTUAL_SHA="$(shasum -a 256 "$BOOT_BIN" | awk '{print $1}')"
if [[ "$ACTUAL_SHA" != "$EXPECTED_SHA" ]]; then
  echo "SHA-256 mismatch: got $ACTUAL_SHA, expected $EXPECTED_SHA" >&2
  exit 1
fi
echo "Verified BOOT.BIN SHA-256: $ACTUAL_SHA"

if [[ -z "$INSTALLER_IMG" || ! -f "$INSTALLER_IMG" ]]; then
  echo "Missing --installer <installer.img>" >&2
  exit 2
fi

FB_ARGS=()
[[ -n "$SERIAL" ]] && FB_ARGS=(-s "$SERIAL")

if ! fastboot "${FB_ARGS[@]}" devices 2>/dev/null | grep -q fastboot; then
  echo "Device not in fastboot. Enter fastboot and re-run." >&2
  exit 1
fi

echo "RAM-booting installer.img (no boot_a/boot_b flash) ..."
fastboot "${FB_ARGS[@]}" boot "$INSTALLER_IMG"

MODEM=""
for _ in $(seq 1 40); do
  for cand in /dev/cu.usbmodem*; do
    if [[ -e "$cand" ]]; then
      MODEM="$cand"
      break 2
    fi
  done
  sleep 1
done
if [[ -z "$MODEM" ]]; then
  echo "Timed out waiting for installer USB serial device." >&2
  exit 1
fi
echo "Installer serial ready: $MODEM"

PYTHONPATH="$ROOT_DIR/tools/installer" python3 - "$MODEM" "$ESP_DEV" "$ESP_DISK" "$BOOT_BIN" "$ACTUAL_SHA" "$UPDATE_PREV" <<'PY'
import sys
from pathlib import Path
from transport import Serial
from esp import Esp

modem, dev, disk, boot_file, want_sha, update_prev_arg = sys.argv[1:7]
update_prev = (update_prev_arg == '1')
ch = Serial(modem)

# Verify target ESP partition is actually esp_piano (never blindly overwrite an unknown partition)
part_label = ch.run(f'blkid -s PARTLABEL -o value {dev} 2>/dev/null || true').strip()
if part_label and part_label != 'esp_piano':
    raise SystemExit(f'Refusing {dev}: expected PARTLABEL=esp_piano, got {part_label!r}')

esp = Esp(ch, dev, disk)
ch.upload(Path(boot_file), '/run/BOOT.BIN.NEW')
if esp._checksum('/run/BOOT.BIN.NEW') != want_sha:
    raise SystemExit('Staged upload SHA-256 mismatch')

with esp.mount_rw():
    old_sha = esp._checksum('/run/esp/EFI/DARWIN/BOOT.BIN')
    prev_exists = ch.run('[ -s /run/esp/EFI/DARWIN/BOOT.PREV.BIN ] && echo yes || echo no').strip() == 'yes'
    if not prev_exists or update_prev:
        ch.run('cp /run/esp/EFI/DARWIN/BOOT.BIN /run/esp/EFI/DARWIN/BOOT.PREV.BIN && sync')
        if esp._checksum('/run/esp/EFI/DARWIN/BOOT.PREV.BIN') != old_sha:
            raise SystemExit('Backup BOOT.PREV.BIN readback mismatch')
        # Sync BOOT.PREV.ID from VERSION's root_code_sha256 so DarwinPrevCompat auto-fallback matches
        ch.run(
            "if [ -f /run/esp/EFI/DARWIN/VERSION ]; then "
            "rc=$(awk -F= '/^root_code_sha256=/{print $2; exit}' /run/esp/EFI/DARWIN/VERSION); "
            "[ -n \"$rc\" ] && printf '%s\n' \"$rc\" > /run/esp/EFI/DARWIN/BOOT.PREV.ID; fi; sync"
        )
    else:
        print('Preserving existing BOOT.PREV.BIN / BOOT.PREV.ID (pass --update-prev to overwrite)')
    ch.run('cp /run/BOOT.BIN.NEW /run/esp/EFI/DARWIN/BOOT.BIN.NEW && sync')
    if esp._checksum('/run/esp/EFI/DARWIN/BOOT.BIN.NEW') != want_sha:
        raise SystemExit('ESP temp file readback mismatch')
    ch.run('mv /run/esp/EFI/DARWIN/BOOT.BIN.NEW /run/esp/EFI/DARWIN/BOOT.BIN && sync')
    if esp._checksum('/run/esp/EFI/DARWIN/BOOT.BIN') != want_sha:
        raise SystemExit('Live BOOT.BIN readback mismatch')
    print(f'Upgraded EFI/DARWIN/BOOT.BIN: {old_sha} -> {want_sha}')

ch.run('rm -f /run/BOOT.BIN.NEW')
try:
    ch.run('sync && reboot -f')
except Exception:
    pass
print('Reboot requested.')
PY
