// SPDX-License-Identifier: BSD-2-Clause-Patent
// Called only for devices advertising a keyboard HID collection.
func isExternalKeyboard(transport: String, product: String, vendor: Int, device: Int) -> Bool {
    // The touch injector itself advertises a USB keyboard.
    if (vendor == 0x1af4 && device == 0x4b42) || product == "Elden Virtual Keyboard" { return false }
    if vendor == 0x22d9 && device == 0x3869 { return true } // detachable cover
    let bus = transport.lowercased()
    return bus.hasPrefix("bluetooth") || bus == "usb" || bus == "ble"
}

// Auto-opened windows follow focus. A manually opened keyboard stays pinned,
// and a dismissed one stays down until focus moves to a different control.
struct FocusPolicy<Element: Equatable> {
    enum Action { case show, hide, none }
    private var current: Element?
    private var dismissed: Element?
    private var automatic = false
    private var missed = 0
    private var timeouts = 0

    // A fallback shown before permission is granted must never become pinned.
    // Manual mode (!auto) and explicit --show still open even with an external keyboard.
    mutating func launch(auto: Bool, trusted: Bool, arguments: [String], external: Bool = false) -> Action {
        if arguments.contains("--background") { return .none }
        if !auto || arguments.contains("--show") { return .show }
        if trusted || external { return .none }
        automatic = true
        return .show
    }

    mutating func manualHide() {
        dismissed = current
        automatic = false
    }
    mutating func suspendAutomatic() -> Action {
        let close = automatic
        automatic = false
        missed = 0
        timeouts = 0
        return close ? .hide : .none
    }
    mutating func reset() -> Action {
        let close = automatic
        self = Self()
        return close ? .hide : .none
    }
    // A slow app is not evidence that the user left a dismissed editor.
    mutating func unavailable() -> Action {
        timeouts += 1
        guard timeouts >= 4, automatic else { return .none }
        automatic = false
        return .hide
    }
    mutating func update(_ field: Element?, visible: Bool) -> Action {
        timeouts = 0
        guard let field else {
            // Debounce closing a visible panel, not re-entering a dismissed field.
            dismissed = nil
            current = nil
            missed += 1
            return missed >= 2 ? reset() : .none
        }
        missed = 0
        if current != field { dismissed = nil }
        current = field
        guard !visible, dismissed != field else { return .none }
        automatic = true
        return .show
    }
}

// Track lock-screen auto-open separately from manual lock-pill opens so
// connecting an external keyboard while locked hides only the automatic panel.
struct LockPanelPolicy {
    private(set) var openedForLock = false
    private(set) var autoOpened = false

    mutating func lock(external: Bool, visible: Bool) -> Bool {
        guard !external && !visible else { return false }
        openedForLock = true
        autoOpened = true
        return true
    }

    mutating func manualTap() {
        openedForLock = true
        autoOpened = false
    }

    mutating func hide() {
        autoOpened = false
    }

    mutating func externalConnected(locked: Bool) -> Bool {
        guard locked && autoOpened else { return false }
        autoOpened = false
        return true
    }

    mutating func unlock() -> Bool {
        let close = openedForLock
        openedForLock = false
        autoOpened = false
        return close
    }
}

/// Tracks virtual and system Caps Lock transitions cleanly (adapted from iDroid #5458):
/// drops repeated downs while Caps Lock is held, synchronizes external/system Caps Lock LED state,
/// and avoids double-inserting Shift when OS Caps Lock is already active.
struct CapsLockTracker: Equatable {
    private(set) var virtualOn = false
    private(set) var systemOn = false
    private(set) var keyHeld = false

    var effectiveOn: Bool { virtualOn || systemOn }

    /// Handle a Caps Lock key press. Drops repeats while held; returns true if state changed.
    @discardableResult
    mutating func pressDown(isRepeat: Bool = false) -> Bool {
        guard !isRepeat && !keyHeld else { return false }
        keyHeld = true
        virtualOn.toggle()
        return true
    }

    mutating func release() {
        keyHeld = false
    }

    mutating func resetVirtual() {
        virtualOn = false
        keyHeld = false
    }

    /// Synchronize observed OS alphaShift state (e.g. from a physical keyboard).
    /// Returns true if effective display state changed.
    @discardableResult
    mutating func syncSystemCapsLock(_ active: Bool) -> Bool {
        let before = effectiveOn
        if systemOn && !active {
            // Physical keyboard turned OS Caps Lock off: clear virtual latch too so LED turns off cleanly.
            virtualOn = false
        }
        systemOn = active
        return effectiveOn != before
    }

    /// Whether the virtual keyboard should add `.maskShift` to an alphabetic key tap.
    /// Never double-shift when OS Caps Lock is already active or when a shortcut modifier is held.
    func shouldInsertShiftForLetter(explicitShift: Bool, hasShortcutModifier: Bool) -> Bool {
        virtualOn && !systemOn && !explicitShift && !hasShortcutModifier
    }
}

/// Splits committed Unicode text into safe CGEvent UTF-16 chunks (<= 16 code units, strictly
/// under macOS's 20-UniChar CGEventKeyboardSetUnicodeString buffer cap), normalizing CRLF
/// so Return is never emitted twice and never splitting UTF-16 surrogate pairs (iDroid #2850/#5291).
enum UnicodeTextChunker {
    static let defaultMaxUTF16Units = 16

    static func chunks(of text: String, maxUnits: Int = defaultMaxUTF16Units) -> [[UInt16]] {
        let normalized = text.replacingOccurrences(of: "\r\n", with: "\n")
        let units = Array(normalized.utf16)
        guard !units.isEmpty else { return [] }
        let limit = max(2, maxUnits) // need at least 2 units to keep a surrogate pair intact
        var out: [[UInt16]] = []
        var i = 0
        while i < units.count {
            var end = min(i + limit, units.count)
            if end < units.count {
                let last = units[end - 1]
                // High surrogate (0xD800...0xDBFF) must stay paired with its trailing low surrogate.
                if last >= 0xD800 && last <= 0xDBFF {
                    end -= 1
                }
            }
            if end == i {
                // Edge case: degenerate limit; take 2 units if available.
                end = min(i + 2, units.count)
            }
            out.append(Array(units[i..<end]))
            i = end
        }
        return out
    }
}
