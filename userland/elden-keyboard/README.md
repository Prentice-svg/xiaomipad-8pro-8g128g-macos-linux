# EldenKeyboard (`v3.5` for Xiaomi Pad 8 Pro)

On-screen floating touch keyboard for macOS 27.3 on Xiaomi Pad 8 Pro (`piano`), ported from the Y700/OPPO Pad Mini EldenKeyboard layout with native `IOHIDUserDevice` virtual HID injection.

## Key Features
- **True Hardware Modifier & `Fn`/Globe HID Injection** (`src/VirtualHidBridge.c`):
  - Report ID 1: Standard 8-byte HID Keyboard (`0x01:0x06`), supporting real `flagsChanged` events for `⌥`/`⌘`/`⌃`/`⇧` when held (`>= 0.30s`) or double-tapped.
  - Report ID 3: Dedicated Consumer Control (`0x0C:0x029D` `kHIDUsage_Csmr_ACKeyboardLayoutSelect`), emitting macOS `kCGEventFlagMaskSecondaryFn` (`0x800000`) for IME voice-input shortcuts (e.g. Doubao voice input on `🎤` key or long-pressing `🌐`).
- **Built-in Pinyin & Focus Handoff**: `Lexicon.swift` + `Pinyin.txt`, `FocusPolicy.swift`, `FocusProbe.swift`.

## Build (on macOS with Apple SDK / Swift)
```bash
swiftc -O -parse-as-library \
  -import-objc-header src/VirtualHidBridge.h \
  src/VirtualHidBridge.c src/*.swift \
  -framework AppKit -framework IOKit -framework ApplicationServices -framework Carbon \
  -o EldenKeyboard
```
When staging into a custom macOS bundle on Xiaomi Pad 8 Pro, sign with `codesign` and include the resulting CDHash in the custom trustcache.
