#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Native Apple Silicon (arm64 macOS) userland builder & 4 KiB signer for Xiaomi Pad 8 Pro.
# Uses Xcode clang/ld + native arm64 rcodesign 0.29.0 (NOT /usr/bin/codesign, which defaults to 16 KiB pages).
# Does NOT modify any Linux container build outputs or the working ubuntu-x86 pipeline.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
OUT_DIR="${PIANO_NATIVE_OUT:-$HOME/piano-macos-native/out}"
BIN_DIR="${PIANO_NATIVE_BIN:-$HOME/piano-macos-native/bin}"
RCODESIGN="$BIN_DIR/rcodesign"
SDK="${PIANO_MACOS_SDK:-$(xcrun --sdk macosx --show-sdk-path)}"
CC="$(xcrun --find clang)"
LD="$(xcrun --find ld)"

if [[ ! -x "$RCODESIGN" ]]; then
  echo "Installing pinned native arm64 rcodesign 0.29.0 into $BIN_DIR ..."
  mkdir -p "$BIN_DIR"
  TMP_TGZ="$(mktemp "${TMPDIR:-/tmp}/rcodesign.XXXXXX.tar.gz")"
  curl -sSfL "https://github.com/indygreg/apple-platform-rs/releases/download/apple-codesign%2F0.29.0/apple-codesign-0.29.0-aarch64-apple-darwin.tar.gz" -o "$TMP_TGZ"
  tar -xzf "$TMP_TGZ" --strip-components=1 -C "$BIN_DIR" '*/rcodesign'
  chmod 755 "$RCODESIGN"
  rm -f "$TMP_TGZ"
fi

if [[ ! -x "$BIN_DIR/macho-inventory" ]]; then
  mkdir -p "$BIN_DIR"
  "$CC" -O2 -Wall "$ROOT_DIR/image/macho_inventory.c" -o "$BIN_DIR/macho-inventory"
fi

verify_4k_sig() {
  python3 - "$1" <<'PY'
import hashlib, pathlib, struct, sys
p = pathlib.Path(sys.argv[1])
data = p.read_bytes()
off = 32
ncmds, = struct.unpack_from('<I', data, 16)
found = False
for _ in range(ncmds):
    cmd, sz = struct.unpack_from('<II', data, off)
    if cmd == 0x1d:
        ds, dl = struct.unpack_from('<II', data, off + 8)
        sig = data[ds:ds+dl]
        _, _, cnt = struct.unpack_from('>III', sig)
        for i in range(cnt):
            _, boff = struct.unpack_from('>II', sig, 12 + i*8)
            kind, bsz = struct.unpack_from('>II', sig, boff)
            if kind == 0xfade0c02:
                _, _, ho, _, _, nc, cl, hs, ht, _, ps, _ = struct.unpack_from('>IIIIIIIBBBBI', sig, boff+8)
                pgsz = 1 << ps
                bad = sum(1 for pg in range(nc) if hashlib.sha256(data[pg*pgsz:min(cl,(pg+1)*pgsz)]).digest()[:hs] != sig[boff+ho+pg*hs:boff+ho+(pg+1)*hs])
                if pgsz != 4096 or bad != 0:
                    raise SystemExit(f"Signature check FAILED for {p}: pageSize={pgsz} bad={bad}")
                print(f"OK 4K sig: {p.name} ({nc}/{nc} pages, SHA-256={hashlib.sha256(data).hexdigest()[:16]}...)")
                found = True
    off += sz
if not found:
    raise SystemExit(f"Missing CodeDirectory in {p}")
PY
}

mkdir -p "$OUT_DIR"
T0=$(python3 -c 'import time; print(time.time())')

SDK="$SDK" CC="$CC" LD="$LD" SIGNER="$RCODESIGN" \
  python3 "$ROOT_DIR/userland/menubar/build.py" "$OUT_DIR/utilities"
SDK="$SDK" CC="$CC" LD="$LD" SIGNER="$RCODESIGN" \
  python3 "$ROOT_DIR/userland/osk/build.py" "$OUT_DIR/utilities"

if [[ "${1:-}" == "--all" ]]; then
  echo "Building optional M4 userland kits (wallpaper-sync, piano-unlock) ..."
  "$CC" -arch arm64e -isysroot "$SDK" -O2 -fobjc-arc -framework Foundation -framework AppKit \
    "$ROOT_DIR/userland/wallpaper/piano-wallpaper-sync.m" -o "$OUT_DIR/piano-wallpaper-sync"
  "$RCODESIGN" sign --config-file /dev/null "$OUT_DIR/piano-wallpaper-sync"
  verify_4k_sig "$OUT_DIR/piano-wallpaper-sync"
fi

T1=$(python3 -c 'import time; print(time.time())')
verify_4k_sig "$OUT_DIR/utilities/install/Applications/PianoStatus.app/Contents/MacOS/PianoStatus"
verify_4k_sig "$OUT_DIR/utilities/install/usr/local/libexec/piano-osk"
python3 - "$T0" "$T1" <<'PY'
import sys; t0, t1 = map(float, sys.argv[1:3]); print(f"Native M4 userland build+4K sign total: {t1-t0:.2f}s")
PY
