# Verified release 1.4 — 2026-09-14

- Native firmware **87/87 passed**, full PlatformIO build passed with no warnings/errors (`artifacts/native-v1.4.log`, `build-v1.4.log`). Server **53/53 passed** on Linux staging including root/recorder UID, deletion races, poisoned queues, symlink substitutions, index isolation and pagination (`server-tests-v1.4.log`). Independent firmware/server reviews approved with no open P1/P2. Actual LCD visual verdict **96/pass**, `.omx/state/recorder-v1.4-ui/ralph-progress.json`.
- Application 1,485,920 bytes, flashed only at `0x10000`, esptool hash verified (`artifacts/flash-v1.4.log`). App SHA256 `14a7993ff949b52d60881565fe9991f30ed3086d1eb4e8a2bffa86044200c958`. Merged fresh-install SHA256 `b264101a8eb484ea10d61e537b7cfae348b2c080036d8a5c9fcbb229838c05c6`. Partition hash unchanged `1d9cca96de0fe07ad7fc0648b9878ddecd9ce565e38b589ad20fea698ed4c80c`.
- New user evidence supersedes 1.3 local-retention notes: the user manually deleted all prior local recordings and confirmed this. SD was mounted with only 32 KiB used before update. No old audio was restored. Boot 1.4 automatically fetched four remote-only meetings from Hermes.
- Existing single Wi-Fi pair migrated to one of six available profile slots; configured remained true. Live picker marked the profile SAVED. Selecting it connected without entering any password, then refreshed the remote index. Multiple-profile ranking, security compatibility, alias-safe updates and corrupt NVS blob behavior are regression-tested; two physical home/office networks were not available for a roaming test.
- The automatic approval reviewer initially rejected deleting existing test `E8FCEEFDE83E390A` because it lacked explicit target consent. Only the confirmation preview and cancellation were performed before asking. The user then explicitly authorized that exact meeting; the UI test cancelled once and confirmed once. Hermes MD/JSON, job and session directory were actually removed; repeat DELETE returned 200 and stale PUT returned 410. All three original meeting transcript hashes plus the unrelated SMOKE output remained unchanged (`artifacts/smoke/delete-hermes-v1.4-proof.json`).
- New test `4C9A5E0202DFE74F`: short real microphone capture of the existing Mac built-in-speaker fixture. After STOP, no Send, SYNC or navigation was issued. The saved-screen grace expired by itself, the meeting uploaded, Nexara completed and both Hermes transcript outputs were verified; server WAV was purged (`artifacts/smoke/auto-upload-v1.4-proof.json`). Local playback was started and stopped successfully afterward. This new test remains on SD and in Hermes for the user.
- Final list IDs: 4C9A5E0202DFE74F, CE32B78ECDEE1BFB, B076C8B59D202CD4, BA026CB21AF5C523. The three older rows are remote-only; the approved E8F... deletion no longer appears. Final device left at home, configured, mounted, one saved Wi-Fi profile.
- Server deployed from `/tmp/cardputer-v14-tests.D4tsUO`; source backup `/opt/recorder-receiver/backups/20260914-v1.4-delete`. Both services active. Live index wire validated without exposing transcript content.

Remaining limits: only one physical known Wi-Fi network was available; true movement between home/office and a physical AP outage/reappearance were not exercised. Firmware policy/retry/profile tests cover these branches, and automatic delivery on the real available network passed. No multi-hour endurance or destructive power-cut hardware test. Remote history displays a bounded 64-meeting cache with a persistent limit warning. No implicit restore/retranscription after server deletion; unrelated Hermes notes are not deleted.

---

# Verified release 1.3 — 2026-09-14

- Full PlatformIO native suite: **64/64** (`artifacts/native-v1.3.log`). Firmware build successful, no compiler warnings/errors; RAM 132,740/327,680, app flash 1,454,661/3,342,336 (`artifacts/build-v1.3.log`). Host USB suite **21/21**. Server staging **37/37**, including cross-user receiver/worker operation.
- Independent firmware and server reviews approved after correcting exact meeting identity, deletion-first remount recovery, retry navigation, saved-screen idle behavior, and atomic deletion-intent publication.
- Final app 1,455,024 bytes, SHA256 `8a44c92c27c4e2a61b6e108ad12326caeed38306c69a5b31d59c492fa8a92090`; app-only flash at `0x10000` hash verified. Partition SHA unchanged `1d9cca96de0fe07ad7fc0648b9878ddecd9ce565e38b589ad20fea698ed4c80c`. Wi-Fi/server credentials and mounted SD preserved.
- Final merged fresh-install image SHA256 `bf838599bbd530c2c95ccc94fe0ad29e00a8a746f8512a6e6a2793843fe4a047`. Do not use merged image for a configured-device update.
- Real device test `E8FCEEFDE83E390A`: short microphone recording from the existing Mac built-in speaker fixture; Saved screen, local rename with N, Later. Manual SYNC and a hardware reset both left server `committed=false`, zero segments. Explicit Send then reached complete through Nexara/Hermes and its server WAV was purged.
- Delete confirmation initially selected Cancel; Enter cancellation preserved the test meeting. Reopening and explicitly confirming Delete removed only this test meeting. Both Hermes transcript hashes stayed unchanged. Exact remaining IDs verified: BA026CB21AF5C523, B076C8B59D202CD4, CE32B78ECDEE1BFB. Final device is configured, SD mounted, at home (`artifacts/smoke/final-device-v1.3.json`).
- Final actual-LCD visual verdict **94/pass** (`.omx/state/recorder-v1.3-ui/ralph-progress.json`). Actual idle LCD frames differ by 859 pixels, proving animation; first M only woke the screen and did not navigate. Actual screenshots: `artifacts/ui/saved-v1.3.png`, `renamed-saved-v1.3.png`, `delete-confirm-v1.3.png`, `idle-mascot-v1.3.png`, `meetings-after-delete-v1.3.png`.
- Histogram uses real PCM amplitude history; its algorithm tests and production renderer host preview passed. No USB screenshot was attempted during active capture, because a synchronous full-frame transfer would interfere with microphone servicing. Host previews are explicitly not LCD captures.
- Loki retention deployed from `/tmp/cardputer-v13-tests.suNNHW`; source backup `/opt/recorder-receiver/backups/20260914-v1.3-retention`. Four pre-existing completed jobs purged only after matching both published outputs; all original transcript hashes unchanged (`artifacts/retention-before-v1.3.json`, `retention-after-v1.3.json`). Live GET complete, repeat complete, duplicate PUT dedup, conflicting PUT 409 passed. Seven July orphan WAVs were not touched. A subsequent new test also completed and purged successfully.
- One local HTTP check initially hit Python 3.14's stricter legacy-CA extension validation. The test used an explicit TLS client context with CERT_REQUIRED, hostname checks and the same pinned CA; no insecure TLS or firmware/server certificate changes were made.

Remaining physical limits: no multi-hour battery/meeting endurance measurement, forced power-loss destructive hardware test, or multipart physical playback test in this release. Fault recovery is regression-tested. Names are local to Cardputer; local deletion does not delete server transcripts. Retention failures/uncertain and orphan audio require reconciliation before deletion.

---

# Verification — 14 September 2026

## Firmware and host tools

- Board identified over USB: ESP32-S3 revision 0.2, embedded 8 MB flash, USB-Serial/JTAG, `/dev/cu.usbmodem101`.
- Old firmware erased with explicit user authorization. Baseline and then reviewed Hermes firmware flashed; esptool verified flash hashes.
- Firmware build succeeds: static RAM 132,356 / 327,680 bytes (40.4%); application flash about 1.18 MB.
- PlatformIO native tests: 18/18 passed (WAV, real POSIX recovery, exact segment boundary, retry timing).
- Independent firmware review: no remaining P1/P2 findings. The FAT rename path was verified against the actual IDF 4.4.7 implementation; normal mount never enables formatting.
- Host USB tools: 16/16 tests passed. A real 831-byte certificate command exposed receive-buffer loss; paced writes and safe parser resynchronization fixed it. Real provisioning returned `OK CONFIG ENDPOINT`, `OK CONFIG CA_PEM`, and `OK CONFIG TOKEN` without displaying credentials.
- Release image: `firmware/dist/cardputer-adv-recorder-hermes-1.0.0.bin`, flash offset `0x0`.
- Release image SHA256: `e5b3f51ee28af3e720b94f54758da8827d5ba2c08ba6e781f2833c6029ef22f0`.

## Server

- All 26 server tests passed in an isolated directory on Loki using its existing Hermes Python, FastAPI 0.133.1 and httpx 0.28.1. Tests include real receiver/root UID separation.
- Independent server review: no remaining P1/P2 findings.
- Deployed selected code files into the existing `/opt/recorder-receiver`, preserving env, certificates, private keys and stored recordings.
- Backup: `/opt/recorder-receiver/backups/20260914T103531Z`.
- Existing `recorder-receiver.service` and new `recorder-stt.service` both active.
- Initial live upload correctly returned HTTP 507: only 216 MB free. Stock uv cache pruning and apt/pip download-cache cleanup increased free space to about 1.42 GB. The original 1 GiB safety reserve remains enabled. This leaves limited capacity for new retained recordings; persistent operation needs more disk space.

## Real Nexara smoke test

- Generated a non-sensitive synthetic spoken fixture locally, converted to 16 kHz mono PCM16 WAV: 5.2925625 seconds, 169,440 bytes.
- File SHA256: `be0db02d657e9c0a7185e352dfbd606cba9f6f7e2dcdd03a3023cc60f0fe259f`.
- Session: `SMOKE / NEXARA_20260914_1036`.
- PUT returned 200 committed. Before the complete request, status was `uploading` with `committed=false`: no transcription was queued prematurely.
- Explicit complete returned 200; the worker submitted one Nexara async job and reached `complete`.
- Transcript accurately reproduced the test sentence and exists at `/root/.hermes/shared/wiki/raw/calls/cardputer_SMOKE_NEXARA_20260914_1036.md` with a JSON companion.
- Repeating the same PUT returned `dedup=true`; repeating complete preserved the completed job and did not enqueue another transcription.

## Hardware work still requiring completion

- Inserted microSD reports `FR_NO_FILESYSTEM (13)`; no valid FAT volume. Card contents have not been erased. Explicit permission to format this card is pending; permission to erase firmware did not include the card.
- Wi-Fi credentials must be entered on the Cardputer or through the hidden USB prompt.
- Final USB status identifies device `CPF083E9020F3C`, `sd_mounted=false`, `configured=false`, detail `Wi-Fi required`. Endpoint, certificate and dedicated token are provisioned; only Wi-Fi credentials are missing.
- A real microphone recording, direct Cardputer Wi-Fi/TLS upload, five-minute hardware rotation, and physical power-loss recovery have not yet been verified. The successful Nexara smoke test used a host-generated fixture, not the Cardputer microphone.

## Version 1.1 — meetings and Wi-Fi picker

- Added grouped meeting catalog, local title editing, duration/date/segment counts, and separate PARTIAL / SERVER / NEXARA / HERMES states. SERVER requires full-session acknowledgement, not merely one uploaded segment. Displayed dates use MSK (UTC+3); unknown dates stay unknown.
- Metadata title replacement uses a recoverable META/MBAK/MTMP transaction suitable for FAT. The catalog has explicit memory limits and a visible truncation notice. The old unbounded raw-WAV index was replaced with one playback target.
- Native suite: **38/38 passed**. Host tool suite: **21/21 passed**. Independent reviews of the model, Wi-Fi and UI integration passed after fixes.
- Application build: RAM 132,516 / 327,680 bytes; flash 1,430,573 / 3,342,336 bytes. Application-only update was written to `0x10000`, preserving NVS. Esptool verified the written hash.
- App image: `firmware/dist/cardputer-adv-recorder-hermes-1.1.0-app.bin`, 1,430,944 bytes, SHA256 `bc443e026961dbeade72e8ae931613d6fbd3138b37fafadd2ddcc3e398df6bb9`.
- Fresh-install merged image: `firmware/dist/cardputer-adv-recorder-hermes-1.1.0.bin`, SHA256 `8a38119b21d1e5bd14f989c7884dda11992b02503cc674e34426d70a9fbd059a`. Do not use this at offset0 for an update that must retain settings.
- Actual device Wi-Fi scanning showed three nearby networks, signal bars and lock icons. A 150 ms nonblocking radio-settle phase fixed an immediate scan failure in the installed Arduino Wi-Fi lifecycle; one bounded retry remains for failures.
- Hardware input checks verified visible `M` in manual SSID entry and exactly one masked character after one `M` in the password field. This caught and fixed Arduino String's unsigned-byte numeric overload. Canceling preserved `configured=true`.
- The first key after the screen saver wakes the screen; press W again to open Wi-Fi. Screenshots of the final picker, manual input and masked password are under `artifacts/ui/`.
- The device was left at the network-selection screen. No test Wi-Fi credentials were saved. The microSD still cannot mount as FAT, so populated meeting lists, actual recording/playback and direct device-to-server audio remain hardware test gaps; no formatting was performed.

## Version 1.2 — formatted SD, graphical home and physical delivery

- User explicitly authorized formatting the inserted card. `SD FORMAT` succeeded; actual capacity 15,931,539,456 bytes (16 GB), 512-byte sectors, mounted and writable. No repeated formatting was performed after recordings were created.
- Graphical home has four Russian-labelled colored tiles and arrow/Enter navigation. The meeting details expose a separate action menu; internal filenames/IDs are hidden. Listening now advances through a meeting's segments automatically, while manual stop/errors cancel the sequence.
- Final native suite: 45/45 passed. Host utility suite: 21/21 passed. Independent reviews approved home/actions, playlist lifecycle and safe TLS cancellation. Actual screenshot review passed 94/100; JSON is in `.omx/state/home-ui/ralph-progress.json`.
- Real microphone sessions `BA026CB21AF5C523` and `B076C8B59D202CD4` each contain 12.288 seconds of PCM audio (393,260-byte WAV), were received by the server, processed by Nexara and marked complete. The second contains intelligible Russian speech. Transcripts are intentionally not reproduced in this report.
- The first acoustic probe's playback was routed to AirPods, so its nearly silent result is not evidence of speech quality. A per-process CoreAudio helper was created for the second probe to select built-in speakers without changing system defaults; this was a short microphone/delivery check, not a controlled room-acoustics benchmark.
- Physical upload initially exposed two problems absent from host-only tests: Mbed TLS 2.28.7 does not match IP SAN, and a one-second TLS handshake budget was too short. Both were fixed with strict verification preserved.
- Server now presents a distinct CA-signed leaf with both DNS and IP SAN for `YOUR_SERVER_IP`, valid through 2028-09-13. The existing CA remains the device pin. Public leaf is `server/receiver-leaf.pem`; the CA private key remains on your server only. TLS backup: `/etc/recorder-receiver/tls-backup-20260914T124015Z`.
- Transport policy is TCP 4 s, TLS 8 s, socket I/O 3 s. Cancellation uses an atomic request plus public Wi-Fi disconnect without erasing credentials; the network task remains the sole owner of all TLS cleanup. The proposed shared-fd cancellation was rejected and removed during review.
- Actual device menus were navigated through Home → Meetings → Details → Actions → Home using arrows/Enter/Esc. The two real recordings show HERMES in the list, and details show accepted-server and Hermes states. Final images are under `artifacts/ui/*-v1.2.png`.
- Short KEY acknowledgements use `Serial.println`, matching the pinned HWCDC's multi-write behavior; a first KEY on a fresh serial connection was measured at 2 ms after the correction.
- Remaining measurement gaps: multi-hour endurance, real five-minute segment rotation/power-cut recovery, multi-part playback on hardware, and worst-case cancellation latency during stalled TLS. Their state logic is covered by native tests and review; these measurements are not claimed as completed.
