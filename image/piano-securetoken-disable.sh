#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Ported from UniXNU/UniXNU (68ce043): disable SecureToken on existing local macOS users (uid >= 500)
# via SIP-safe Apple-signed /usr/bin/dscl once opendirectoryd is ready.
DSCL="${PIANO_DSCL:-/usr/bin/dscl}"
SLEEP="${PIANO_SLEEP:-/bin/sleep}"
users=""
for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
    users=$("$DSCL" . -list /Users UniqueID 2>/dev/null) && [ -n "$users" ] && break
    "$SLEEP" 2
done
[ -n "$users" ] || exit 0
printf '%s\n' "$users" | while read -r user uid; do
    case "$user" in ""|_*|root|daemon|nobody) continue ;; esac
    case "$uid" in ""|*[!0-9]*) continue ;; esac
    [ "$uid" -ge 500 ] 2>/dev/null || continue
    auth=$("$DSCL" . -read "/Users/$user" AuthenticationAuthority 2>/dev/null) || continue
    case "$auth" in
        *";SecureToken;"*|*";OTI;"*) continue ;;
    esac
    if printf '%s\n' "$auth" | /usr/bin/grep -qE ';DisabledTags;([^[:space:]]*;)?SecureToken(;|$|[[:space:]])'; then
        continue
    fi
    "$DSCL" . -append "/Users/$user" AuthenticationAuthority ";DisabledTags;SecureToken" >/dev/null 2>&1 || true
done
exit 0
