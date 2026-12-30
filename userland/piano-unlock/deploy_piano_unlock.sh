#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Safe deploy script for Xiaomi Pad 8 Pro (piano) EldenUnlock + updated piano-osk.
# Does NOT touch boot_a/boot_b and does NOT enable authdb until a PIN or Pattern is enrolled.
set -euo pipefail

HOST="${1:?usage: deploy_piano_unlock.sh <user@tablet-ip>}"
OUT_DIR="${PIANO_UNLOCK_OUT:-$HOME/piano-macos-native/out/piano-unlock}"
TARBALL="$OUT_DIR/piano-unlock-stage.tar.gz"
BOOT_BIN="${PIANO_BOOT_BIN:-$HOME/piano-macos/BOOT-v216-unlock.BIN}"

[ -f "$TARBALL" ] || { echo "FAIL: missing $TARBALL (run build_piano_unlock.sh first)" >&2; exit 1; }
[ -f "$BOOT_BIN" ] || { echo "FAIL: missing $BOOT_BIN" >&2; exit 1; }

echo "==> [1/4] Uploading $TARBALL to $HOST..."
scp "$TARBALL" "$HOST:/tmp/piano-unlock-stage.tar.gz"

echo "==> [2/4] Staging binaries, LaunchDaemon & backing up stock AuthDB on tablet..."
ssh -t "$HOST" 'sudo bash -euo pipefail -c "
  rm -rf /tmp/piano_unlock_stage && mkdir -p /tmp/piano_unlock_stage
  tar -xzf /tmp/piano-unlock-stage.tar.gz -C /tmp/piano_unlock_stage

  mkdir -p \"/Library/Application Support/org.elden.EldenUnlock\" /usr/local/bin /Library/Security/SecurityAgentPlugins /opt/piano/libexec
  chmod 0700 \"/Library/Application Support/org.elden.EldenUnlock\"
  chown root:wheel \"/Library/Application Support/org.elden.EldenUnlock\"

  rm -rf /Library/Security/SecurityAgentPlugins/EldenUnlockPlugin.bundle
  cp -R /tmp/piano_unlock_stage/EldenUnlockPlugin.bundle /Library/Security/SecurityAgentPlugins/
  chown -R root:wheel /Library/Security/SecurityAgentPlugins/EldenUnlockPlugin.bundle
  chmod -R 755 /Library/Security/SecurityAgentPlugins/EldenUnlockPlugin.bundle

  install -o root -g wheel -m 0755 /tmp/piano_unlock_stage/elden-unlock-ctl /usr/local/bin/elden-unlock-ctl
  install -o root -g wheel -m 0700 /tmp/piano_unlock_stage/restore_authdb.sh \"/Library/Application Support/org.elden.EldenUnlock/restore_authdb.sh\"
  install -o root -g wheel -m 0700 /tmp/piano_unlock_stage/elden-unlockd \"/Library/Application Support/org.elden.EldenUnlock/elden-unlockd.new\"
  mv -f \"/Library/Application Support/org.elden.EldenUnlock/elden-unlockd.new\" \"/Library/Application Support/org.elden.EldenUnlock/elden-unlockd\"
  install -o root -g wheel -m 0644 /tmp/piano_unlock_stage/org.elden.unlockd.plist /Library/LaunchDaemons/org.elden.unlockd.plist

  if [ -f /opt/piano/libexec/piano-osk ] && [ ! -f /opt/piano/libexec/piano-osk.pre-unlock ]; then
    cp -p /opt/piano/libexec/piano-osk /opt/piano/libexec/piano-osk.pre-unlock
  fi
  install -o root -g wheel -m 0755 /tmp/piano_unlock_stage/piano-osk /opt/piano/libexec/piano-osk.new
  mv -f /opt/piano/libexec/piano-osk.new /opt/piano/libexec/piano-osk

  echo \"--- system.login.screensaver ---\"
  security authorizationdb read system.login.screensaver | grep -A4 -B1 -E \"mechanisms|use-login-window\" || true

  rm -rf /tmp/piano_unlock_stage /tmp/piano-unlock-stage.tar.gz
"'

echo "==> [3/4] Uploading BOOT-v216-unlock.BIN (trustcache updated; KC/ADT/seed/cmd byte-identical)..."
scp "$BOOT_BIN" "$HOST:/tmp/BOOT-v216-unlock.BIN"

echo "==> [4/4] Next step after installing BOOT-v216-unlock.BIN onto EFI/DARWIN/BOOT.BIN and rebooting:"
echo "    1. Copy /tmp/BOOT-v216-unlock.BIN -> <ESP>/EFI/DARWIN/BOOT.BIN (keep old BOOT.BIN as BOOT-v215-final.BIN)"
echo "    2. Reboot into BOOT-v216-unlock.BIN (loads new CDHashes for all 4 binaries)"
echo "    3. sudo launchctl bootstrap system /Library/LaunchDaemons/org.elden.unlockd.plist"
echo "    4. sudo /usr/local/bin/elden-unlock-ctl backup-authdb"
echo "    5. sudo /usr/local/bin/elden-unlock-ctl setup-pin --user admin <4-8位PIN>   (or setup-pattern)"
echo "    6. sudo /usr/local/bin/elden-unlock-ctl enable-authdb"
echo "    (Emergency rollback: sudo bash '/Library/Application Support/org.elden.EldenUnlock/restore_authdb.sh')"
