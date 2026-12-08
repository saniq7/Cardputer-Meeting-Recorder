# Wi-Fi entry fix — 2026-11-26

The reported intermittent opening is reproduced on the connected Cardputer
(`/dev/cu.usbmodem1101`): during a natural background connection attempt,
USB KEY W returns ERR BUSY and leaves the home screen; once idle, W opens Wi-Fi.
No SYNC, recording, upload, deletion or credential command was used to reproduce.

Code evidence: physical W and Home Wi-Fi Enter both call openWifiSetup, which
returns immediately when SyncService is active. Home does not display message_,
so the refusal has no visible explanation. USB separately rejects all keys
while sync owns the radio. Screensaver first-key-only-wake is intentional and
remains separate from the bug.

Fix scope: show the Wi-Fi screen immediately, cancel an active background task,
wait without blocking the UI, and scan only after that worker relinquishes the
radio. Cancel while waiting must not touch scan buffers or start a late scan.
Preserve pending/background sync intent and resume only work interrupted by
opening settings. USB may preempt sync only for routed Wi-Fi entry and waiting
screen Escape; other busy guards remain. Keep the November 11 list-Del changes,
NVS endpoint/credentials, SD recordings and server implementation unchanged.

Verification: transition regressions, current full native suite, ESP32-S3 build,
app-only update if device remains idle, then repeated W and Wi-Fi-tile entry
during natural background retry; waiting Escape; no credential selection.

## Result

- Version 1.4.1 built and installed application-only at 0x10000; esptool verified
  the flash hash. App SHA256: 39db91fd4fa742245eb34a31b18272975f888955e5b0de18b065a28e4534c2bc.
- Full native suite 94/94 passed, including six new handoff and guarded-USB
  regressions. ESP32-S3 build passed with no compiler warnings; RAM 132836/327680,
  flash 1487233/3342336. Existing partition table hash unchanged. Independent
  review approved ownership, cancellation, resumption and wake behavior.
- On the real device: six successful openings, five during natural background
  attempts; both W and Home Wi-Fi Enter worked. Immediate Escape cancellation
  returned home without reopening the wizard; interrupted background work
  resumed. Final screen shows nearby networks, credentials still configured
  and one profile retained. No network was selected and no password was entered.
- Existing November 11 Del implementation was checked against that source
  snapshot before editing and retained. No server code was modified.
- Build environment workaround: Homebrew PlatformIO's Python lacked intelhex;
  used a temporary PYTHONPATH link to intelhex already installed in Homebrew
  esptool 5.4.0. No new package or firmware dependency was added.

Changed code: src/recorder_app.cpp; src/network/wifi_setup.cpp;
include/recorder/network/wifi_setup.h; new wifi_setup_handoff.h and test_wifi_entry;
version constant in include/recorder/app/app_shared.h. Removed silent rejection
and eager duplicate radio reset; the picker now takes ownership only after the
worker finishes.

Limits: the first key while the screensaver is active still only wakes it, by
design. Live tests covered background discovery/connection attempts, not a
stalled TLS upload; ownership/late-release transitions are covered by tests.
Association with a new access point and audio delivery were not exercised.
