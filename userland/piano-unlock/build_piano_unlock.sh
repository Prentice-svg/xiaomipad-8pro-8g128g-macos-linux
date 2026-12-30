#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Native Apple Silicon (M4) build, ASan+UBSan test, 4 KiB rcodesign signing & staging packager
# for Xiaomi Pad 8 Pro (piano / SM8750) EldenUnlock lock-screen plugin + updated piano-osk.
#
# Usage:
#   bash userland/piano-unlock/build_piano_unlock.sh [--out <dir>] [--skip-tests]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUT_DIR="${PIANO_UNLOCK_OUT:-$HOME/piano-macos-native/out/piano-unlock}"
BIN_DIR="${PIANO_NATIVE_BIN:-$HOME/piano-macos-native/bin}"
RCODESIGN="$BIN_DIR/rcodesign"
SKIP_TESTS=0

while [ $# -gt 0 ]; do
  case "$1" in
    --out) OUT_DIR="$2"; shift 2 ;;
    --skip-tests) SKIP_TESTS=1; shift ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done

[ -x "$RCODESIGN" ] || { echo "FAIL: missing 4 KiB signer at $RCODESIGN" >&2; exit 1; }

unset SDKROOT
if [ -d "/Applications/Xcode.app/Contents/Developer" ]; then
  export DEVELOPER_DIR="/Applications/Xcode.app/Contents/Developer"
fi
SDK="$(xcrun --sdk macosx --show-sdk-path)"
CC="$(xcrun --find clang)"
LD="$(xcrun --find ld)"
TOOLCHAIN="/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain"
PLATFORM_PLUGINS="$(cd "$(dirname "$SDK")/../usr/lib/swift/host/plugins" 2>/dev/null && pwd || true)"
PLUGIN_ARGS=()
if [ -n "$PLATFORM_PLUGINS" ] && [ -d "$PLATFORM_PLUGINS" ] && [ -x "$TOOLCHAIN/usr/bin/swift-plugin-server" ]; then
  PLUGIN_ARGS=(-external-plugin-path "$PLATFORM_PLUGINS#$TOOLCHAIN/usr/bin/swift-plugin-server")
fi

mkdir -p "$OUT_DIR"
BUNDLE="$OUT_DIR/EldenUnlockPlugin.bundle"
rm -rf "$BUNDLE" "$OUT_DIR/stage" "$OUT_DIR/osk-build"
mkdir -p "$BUNDLE/Contents/MacOS" "$BUNDLE/Contents/Resources"

if [ "$SKIP_TESTS" -eq 0 ]; then
  echo "==> [0/4] Running host ASan+UBSan unit tests (EldenUnlockCore + EldenAudioSpinGuard)..."
  clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -Wall -Wextra -Werror \
    -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/tests/test_elden_unlock_core.cpp" \
    -o "$OUT_DIR/test_elden_unlock_core"
  "$OUT_DIR/test_elden_unlock_core"
fi

echo "==> [1/4] Compiling arm64 elden-unlock-ctl, elden-unlockd & EldenUnlockPlugin..."
clang++ -arch arm64 -mmacosx-version-min=26.0 -isysroot "$SDK" \
  -std=c++17 -fobjc-arc -O2 -Wall -Wextra -Werror \
  -I"$SCRIPT_DIR" \
  "$SCRIPT_DIR/elden-unlock-ctl.mm" \
  -framework Foundation -framework ApplicationServices -framework OpenDirectory -framework Security -framework IOKit \
  -o "$OUT_DIR/elden-unlock-ctl"

clang++ -arch arm64 -mmacosx-version-min=26.0 -isysroot "$SDK" \
  -std=c++17 -fobjc-arc -O2 -Wall -Wextra -Werror \
  -I"$SCRIPT_DIR" \
  "$SCRIPT_DIR/elden-unlockd.mm" \
  -framework Foundation -framework OpenDirectory -framework Security -framework IOKit -framework SystemConfiguration \
  -o "$OUT_DIR/elden-unlockd"

clang++ -arch arm64 -mmacosx-version-min=26.0 -isysroot "$SDK" \
  -std=c++17 -fobjc-arc -O2 -Wall -Wextra -Werror \
  -I"$SCRIPT_DIR" -I"$SCRIPT_DIR/Plugin" \
  -c "$SCRIPT_DIR/Plugin/EldenUnlockMechanism.mm" \
  -o "$OUT_DIR/EldenUnlockMechanism.o"

swiftc -parse-as-library -whole-module-optimization -target arm64-apple-macos26.0 -sdk "$SDK" "${PLUGIN_ARGS[@]}" -O \
  -module-name EldenUnlockPlugin \
  -emit-object \
  "$SCRIPT_DIR/Plugin/EldenPatternGridView.swift" \
  "$SCRIPT_DIR/Plugin/EldenPinPadView.swift" \
  -o "$OUT_DIR/EldenUnlockSwiftUI.o"

swiftc -target arm64-apple-macos26.0 -sdk "$SDK" \
  -Xlinker -bundle \
  "$OUT_DIR/EldenUnlockMechanism.o" "$OUT_DIR/EldenUnlockSwiftUI.o" \
  -framework Cocoa -framework SwiftUI -framework Combine -framework ImageIO \
  -framework Security -framework IOKit -framework CoreFoundation \
  -Xlinker -lc++ \
  -o "$BUNDLE/Contents/MacOS/EldenUnlockPlugin"

cat > "$BUNDLE/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>zh_CN</string>
    <key>CFBundleExecutable</key>
    <string>EldenUnlockPlugin</string>
    <key>CFBundleIdentifier</key>
    <string>org.elden.EldenUnlockPlugin</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>EldenUnlockPlugin</string>
    <key>CFBundlePackageType</key>
    <string>BNDL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>26.0</string>
</dict>
</plist>
PLIST

echo "==> [2/4] Rebuilding arm64e piano-osk (yields lock screen to EldenUnlock when active)..."
SDK="$SDK" CC="$CC" LD="$LD" SIGNER="$RCODESIGN" \
  python3 "$REPO_ROOT/userland/osk/build.py" "$OUT_DIR/osk-build"

echo "==> [3/4] 4 KiB signing with rcodesign and verifying page hashes + CDHashes..."
"$RCODESIGN" sign --config-file /dev/null --binary-identifier org.elden.unlock-ctl "$OUT_DIR/elden-unlock-ctl"
"$RCODESIGN" sign --config-file /dev/null --binary-identifier org.elden.unlockd "$OUT_DIR/elden-unlockd"
"$RCODESIGN" sign --config-file /dev/null --binary-identifier org.elden.EldenUnlockPlugin "$BUNDLE/Contents/MacOS/EldenUnlockPlugin"

python3 - "$OUT_DIR/elden-unlock-ctl" \
          "$OUT_DIR/elden-unlockd" \
          "$BUNDLE/Contents/MacOS/EldenUnlockPlugin" \
          "$OUT_DIR/osk-build/install/usr/local/libexec/piano-osk" <<'PY'
import hashlib, pathlib, struct, sys

def verify_and_cdhash(path_str):
    p = pathlib.Path(path_str)
    data = p.read_bytes()
    off = 32
    ncmds, = struct.unpack_from('<I', data, 16)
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
                    bad = sum(
                        1 for pg in range(nc)
                        if hashlib.sha256(data[pg*pgsz:min(cl, (pg+1)*pgsz)]).digest()[:hs]
                        != sig[boff+ho+pg*hs:boff+ho+(pg+1)*hs]
                    )
                    if pgsz != 4096 or bad != 0:
                        raise SystemExit(f"FAIL 4K sig: {p} pageSize={pgsz} bad={bad}")
                    cdh = hashlib.sha256(sig[boff:boff+bsz]).digest()[:20].hex()
                    sha = hashlib.sha256(data).hexdigest()
                    print(f"OK 4K: {p.name:20s} pages={nc:3d} cdhash={cdh} sha256={sha[:16]}...")
                    return cdh
        off += sz
    raise SystemExit(f"FAIL missing CodeDirectory: {p}")

out = []
for arg in sys.argv[1:]:
    cdh = verify_and_cdhash(arg)
    out.append(f"{cdh}  {pathlib.Path(arg).name}\n")
pathlib.Path(sys.argv[1]).parent.joinpath("CDHASHES.txt").write_text("".join(out))
PY

echo "==> [4/4] Creating deployment archive..."
STAGE="$OUT_DIR/stage"
mkdir -p "$STAGE"
cp -R "$BUNDLE" "$STAGE/"
cp "$OUT_DIR/elden-unlock-ctl" "$OUT_DIR/elden-unlockd" "$STAGE/"
cp "$SCRIPT_DIR/org.elden.unlockd.plist" "$SCRIPT_DIR/restore_authdb.sh" "$STAGE/"
cp "$OUT_DIR/osk-build/install/usr/local/libexec/piano-osk" "$STAGE/"
COPYFILE_DISABLE=1 tar -czf "$OUT_DIR/piano-unlock-stage.tar.gz" -C "$STAGE" .
echo "PASS: $OUT_DIR/piano-unlock-stage.tar.gz ($(du -h "$OUT_DIR/piano-unlock-stage.tar.gz" | awk '{print $1}'))"
echo "CDHashes:"
cat "$OUT_DIR/CDHASHES.txt"
