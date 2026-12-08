# Meetings and Wi-Fi picker — implementation plan

User request: show what was recorded and whether each meeting reached Hermes; choose Wi-Fi from discovered networks instead of typing every SSID.

## Product behavior

- Main list groups all five-minute segments into one meeting. Show title, duration and a persistent delivery stage. `LOCAL`/`PARTIAL` means audio is still on the device or only partly acknowledged; `SERVER` means a complete session was accepted; `HERMES` requires the terminal transcription acknowledgement. Show live Nexara progress only when it belongs to the selected session.
- Enter opens meeting details with duration, segment and acknowledged counts. A local title edit changes metadata only. Playback uses existing segment playback. No new deletion or automatic formatting behavior.
- New sessions get a stable sequence and timestamp only if the clock is known. Old unknown recording dates remain unknown. Metadata writes are best effort and cannot invalidate audio.
- W opens an asynchronous scan of nearby networks with signal and security indication. Select with arrows and Enter, then enter a masked password. S rescans; M supports hidden SSIDs. Opening or canceling setup preserves saved credentials. Connect and show success/failure before saving a new pair. Setup works even when SD is unavailable.
- Cached meeting data can remain visible while sync owns SD. Avoid reads and metadata writes concurrently with recording, playback or upload.

## Ownership

- meeting_catalog agent: model, SD metadata/catalog, native regressions, optional metadata hook in RecordingSession::begin.
- wifi_picker agent: standalone scanner, selection/password/connect controller and pure list tests.
- ui_integration agent: app state/header, screens, navigation/playback integration, native source filters, read-only screenshot/navigation USB commands.
- tools_docs agent: framed screenshot/navigation host tools and operating instructions.
- Root: integration review, build evidence, physical UI checks, app-only flash, final artifacts.

## Verification and release

- Native tests for grouping/duration, partial/server/Hermes distinction, bad markers, title validation and Wi-Fi dedup/sort.
- Firmware build and review of network exclusivity, stable selected meeting, secret masking and metadata safety.
- Real USB screenshots of the meeting empty state and discovered Wi-Fi list; compare readability and clipping against the intended 240×135 layout.
- Update application binary at `0x10000` with unchanged partition table. Do not write the merged image at `0x0` for this update: that would overwrite provisioned NVS settings.
- Existing device is configured; preserve Wi-Fi, endpoint, CA and token. SD remains invalid FAT and formatting is not authorized.
