#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Reversible macOS Software Update & System Settings red-badge control for Xiaomi Pad 8 Pro.
set -euo pipefail

HOSTS_FILE="/etc/hosts"
BLOCK_BEGIN="# BEGIN PIANO-OTA-BLOCK"
BLOCK_END="# END PIANO-OTA-BLOCK"
SU_PLIST="/Library/Preferences/com.apple.SoftwareUpdate"

OTA_HOSTS=(
  "swscan.apple.com"
  "swcdn.apple.com"
  "swdist.apple.com"
  "swdownload.apple.com"
  "gdmf.apple.com"
  "updates-http.cdn-apple.com"
  "updates.cdn-apple.com"
)

console_user() {
  local u
  u="$(stat -f '%Su' /dev/console 2>/dev/null || true)"
  if [[ -z "$u" || "$u" == "root" || "$u" == "loginwindow" ]]; then
    u="admin"
  fi
  printf '%s' "$u"
}

require_root() {
  if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    exec sudo "$0" "$@"
  fi
}

hosts_blocked() {
  grep -qF "$BLOCK_BEGIN" "$HOSTS_FILE" 2>/dev/null
}

remove_hosts_block() {
  if hosts_blocked; then
    /usr/bin/perl -i -ne 'BEGIN { $skip = 0 } if (/^# BEGIN PIANO-OTA-BLOCK$/) { $skip = 1; next } if (/^# END PIANO-OTA-BLOCK$/) { $skip = 0; next } print unless $skip' "$HOSTS_FILE"
  fi
}

add_hosts_block() {
  remove_hosts_block
  {
    printf '\n%s\n' "$BLOCK_BEGIN"
    for h in "${OTA_HOSTS[@]}"; do
      printf '0.0.0.0 %s\n' "$h"
    done
    printf '%s\n' "$BLOCK_END"
  } >> "$HOSTS_FILE"
}

clear_badge() {
  require_root clear-badge
  local user home_dir
  user="$(console_user)"
  home_dir="/Users/$user"

  if [[ -d "$home_dir" ]]; then
    sudo -u "$user" defaults write com.apple.systempreferences AttentionPrefBundleIDs -dict 2>/dev/null || true
    sudo -u "$user" defaults delete com.apple.preferences.softwareupdate ProductKeysLastSeenByUser 2>/dev/null || true
    if [[ -d "$home_dir/Library/CoreFollowUp" ]]; then
      if [[ ! -d /var/tmp/followup-backup ]]; then
        mkdir -p /var/tmp/followup-backup
        cp -R "$home_dir/Library/CoreFollowUp" /var/tmp/followup-backup/ 2>/dev/null || true
      fi
      rm -rf "$home_dir/Library/CoreFollowUp/"* 2>/dev/null || true
    fi
  fi

  defaults delete "$SU_PLIST" RecommendedUpdates 2>/dev/null || true
  defaults delete "$SU_PLIST" FirstOfferDateDictionary 2>/dev/null || true
  defaults delete "$SU_PLIST" LastRecommendedUpdatesAvailable 2>/dev/null || true

  killall cfprefsd followupd Dock 2>/dev/null || true
  dscacheutil -flushcache 2>/dev/null || true
  echo "Cleared System Settings / Dock update badge for user '$user'."
}

disable_ota() {
  require_root disable
  add_hosts_block
  defaults write "$SU_PLIST" AutomaticCheckEnabled -bool false
  defaults write "$SU_PLIST" AutomaticDownload -bool false
  defaults write "$SU_PLIST" AutomaticallyInstallMacOSUpdates -bool false
  defaults write "$SU_PLIST" CriticalUpdateInstall -bool false
  defaults write "$SU_PLIST" ConfigDataInstall -bool false
  launchctl disable system/com.apple.softwareupdated 2>/dev/null || true
  launchctl bootout system/com.apple.softwareupdated 2>/dev/null || true
  clear_badge
  echo "Software Update: DISABLED (hosts block + softwareupdated disabled + badge cleared)."
}

enable_ota() {
  require_root enable
  remove_hosts_block
  defaults write "$SU_PLIST" AutomaticCheckEnabled -bool true
  defaults write "$SU_PLIST" AutomaticDownload -bool false
  launchctl enable system/com.apple.softwareupdated 2>/dev/null || true
  launchctl kickstart -k system/com.apple.softwareupdated 2>/dev/null || true
  dscacheutil -flushcache 2>/dev/null || true
  echo "Software Update: ENABLED (hosts block removed + softwareupdated re-enabled)."
}

show_status() {
  local user badge su_disabled
  user="$(console_user)"
  badge="$(sudo -u "$user" defaults read com.apple.systempreferences AttentionPrefBundleIDs 2>/dev/null | tr -d '[:space:]' || echo '{}')"
  su_disabled="$(launchctl print-disabled system 2>/dev/null | grep 'com.apple.softwareupdated' || echo 'unknown')"
  if hosts_blocked; then
    echo "OTA Hosts Block : DISABLED (active in $HOSTS_FILE)"
  else
    echo "OTA Hosts Block : ENABLED (not blocked)"
  fi
  echo "softwareupdated : $su_disabled"
  echo "AttentionBadge  : $badge (user: $user)"
}

interactive_menu() {
  echo "=============================================="
  echo "  Xiaomi Pad 8 Pro macOS 软件更新与小红点控制"
  echo "=============================================="
  show_status
  echo "----------------------------------------------"
  echo "  1) 禁用系统软件更新并清除小红点 (推荐)"
  echo "  2) 仅清除设置/程序坞小红点"
  echo "  3) 恢复开启系统软件更新"
  echo "  4) 查看当前状态"
  echo "  0) 退出"
  echo "----------------------------------------------"
  read -r -p "请选择 [1/2/3/4/0]: " choice
  case "$choice" in
    1) disable_ota ;;
    2) clear_badge ;;
    3) enable_ota ;;
    4) show_status ;;
    0) exit 0 ;;
    *) echo "无效选择"; exit 1 ;;
  esac
}

case "${1:-}" in
  disable) disable_ota ;;
  enable) enable_ota ;;
  clear-badge) clear_badge ;;
  status) show_status ;;
  "") interactive_menu ;;
  *)
    echo "Usage: $0 [disable|enable|clear-badge|status]"
    exit 2
    ;;
esac
