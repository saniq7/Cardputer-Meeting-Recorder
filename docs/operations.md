# Cardputer ADV Hermes Recorder Operations

## What the system does

The recorder writes 16 kHz, mono, signed 16-bit PCM to microSD. A meeting is
split every 4,800,000 samples, exactly five minutes, without stopping capture
between segments. Each full segment is about 9.6 MB plus its 44-byte WAV header,
below the receiver's 25 MiB request ceiling.

During capture, owned files use names such as
`/H0123456789ABCDEF_00001.PART`. A session has a durable `.OPEN` marker before
capture starts. On a normal stop, usable parts become `.WAV` files and a `.DONE`
marker records completion. Upload runs only after recording, saving, and
playback are idle. A successful save opens a 15-second review screen, then allows automatic
background delivery. All completed DONE sessions are eligible unless HOLD,
RDEL, RGONE or completed STT blocks upload. Local Only writes durable HOLD;
Send explicitly clears HOLD. Boot, recovery, known-Wi-Fi availability and USB
SYNC resume eligible work. Network retries are delayed by at most 60 seconds.

Loki accepts authenticated uploads at `https://YOUR_RECEIVER_HOST:8443`, verifies the
TLS certificate in `server/receiver-leaf.pem` (signed by your CA), validates every segment hash and
size, and requires an exact completion manifest. Nexara is queued only after
that complete manifest is committed. The transcript then follows the existing
Hermes delivery path.

## Build a release

Run from the repository root:

```sh
cd firmware
pio test -e native-tests
pio run -e cardputer-adv-recorder
bash scripts/package-release.sh hermes-1.4.0
```

Expected outputs:

- `.pio/build/cardputer-adv-recorder/bootloader.bin`
- `.pio/build/cardputer-adv-recorder/partitions.bin`
- `.pio/build/cardputer-adv-recorder/firmware.bin`
- `dist/cardputer-adv-recorder-hermes-1.4.0.bin` — merged flash image
- `dist/SHA256SUMS.txt`

The package script accepts optional build and output directories:

```sh
bash scripts/package-release.sh VERSION [BUILD_DIR] [OUTPUT_DIR]
```

Before flashing, tests and the firmware build must both pass. The preserved
files in `artifacts/baseline/` are comparison images and must not be presented
as the completed Hermes build.

## Fresh install or configured update

Leave the microSD card in place. Flashing internal ESP32-S3 storage does not
require formatting the card. Connect the Cardputer by a USB data cable; the
expected port is `/dev/cu.usbmodem101`.

For a fresh installation, erase internal flash and flash the merged image at
`0x0`:

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodem101 erase-flash
esptool --chip esp32s3 --port /dev/cu.usbmodem101 --baud 460800 write-flash \
  0x0 firmware/dist/cardputer-adv-recorder-hermes-1.4.0.bin
```

This removes the previous firmware and NVS configuration, including Wi-Fi and
the recorder token, but still does not touch the removable card. Provision the
device again afterward.

For an already configured recorder, update only the application partition at
`0x10000`:

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodem101 --baud 460800 write-flash \
  0x10000 firmware/.pio/build/cardputer-adv-recorder/firmware.bin
```

Do not run `erase-flash` and do not flash the merged `0x0` image during this
update path. The application-only write preserves the existing partition table
and NVS credentials. Neither flash path requires erasing or reformatting the
microSD card.

Read card metadata without changing it:

```sh
python3 tools/device.py sd-info
```

The tool returns mount state, card type, capacity, usage, sector count, and
sector size when the firmware can read them. An unmounted result can mean a
missing card, bad contact, unsupported/corrupt filesystem, or failing media; it
does not by itself authorize formatting.

Formatting is a separate destructive capability and is never run by flash,
provisioning, status, or sync. The helper refuses it unless the exact explicit
flag is present:

```sh
python3 tools/device.py format-sd --confirm-erase-card
```

Run that command only after the card's existing contents are known to be
disposable or safely backed up. It asks the firmware to format an unreadable FAT
volume and can permanently erase everything on the removable card.

## Configure Wi-Fi

Press `W` from the meeting list to start an asynchronous Wi-Fi scan. The header
shows `Saved: <SSID>` when credentials already exist; the saved password is
never read back or displayed. Results contain at most 12 unique networks,
ordered by strongest signal. Four rows are visible at once, with signal bars, a
lock for protected networks, and `SAVED` beside the configured SSID.

If the screen saver is active, the first key is intentionally consumed to wake
the display. Wait for the screen to wake, then press `W` again. The same rule
applies to USB `KEY W`; this is not a failed Wi-Fi action.

- `UP` / `DOWN` moves cyclically through scan results.
- `ENTER` selects a network. Protected networks open a masked password field;
  an open network connects immediately.
- `S` repeats the scan, `M` opens manual entry, and `ESC` cancels without
  changing saved credentials.
- During scanning, `M` can go directly to manual entry.

For manual setup, type the SSID and press `ENTER`, then type the password and
press `ENTER` again. An empty password selects an open network. Connection is
asynchronous with a 15-second timeout. On error, `ENTER` retries the same
connection, `S` scans again, `M` returns to manual entry, and `ESC` cancels.

Credentials are committed to NVS only after the device reaches
`WL_CONNECTED`. Canceling, a failed scan, or a failed connection preserves the
previous pair. After success, the device starts secure clock setup and turns
the Wi-Fi radio off until sync needs it. Password text stays masked throughout.

USB setup is available when typing on the device is inconvenient:

```sh
python3 tools/device.py wifi
```

The helper prompts for the SSID and uses a hidden `getpass` prompt for the
password. It never queries macOS Keychain and offers no password command-line
option. An empty password is allowed only for an open network; otherwise use
8–63 UTF-8 bytes. SSIDs are limited to 32 UTF-8 bytes.

## Meeting list and titles

Version 1.4 opens on a 2 x 2 home screen with exact tiles `Записать`, `Встречи`,
`Wi-Fi`, and `Настройки`. `LEFT` / `RIGHT` changes the column, `UP` / `DOWN`
changes the row with wrapping, and `ENTER` activates the selected tile.

The main screen groups managed segments into meetings. Each meeting occupies
one row with its local title, total duration, and delivery status. The fallback
title is `Meeting #<sequence>`; legacy `REC*.WAV` files appear as local legacy
entries. If the bounded catalog cannot show every card entry, the screen says
`LIST LIMITED: <N> file(s) omitted` rather than silently presenting the list as
complete. The page header is `MEETINGS`.

Status labels are:

- `LOCAL` — a completed meeting exists only on the card.
- `PARTIAL` with acknowledgement counts — some segments reached the server,
  but the full meeting has not been committed.
- `SERVER` with `Nexara pending` — the full meeting reached Loki and awaits
  transcription.
- `HERMES` — transcription delivery completed.
- `PARTIAL` — the session is open or contains recoverable partial audio.
- `RECOVERY` — a recovered meeting is still local and awaits server acceptance.
- `RECOVERED` — a separate red badge remains visible after the main status
  advances to `SERVER` or `HERMES`.
- `LOCAL/LEGACY` — a pre-Hermes standalone WAV.

Use `UP` / `DOWN` to select a row and `ENTER` to open its details. The `ESC`
path is deterministic: meetings -> home, detail -> meetings, actions -> detail.
In the detail view, `LEFT` / `RIGHT` selects an audio part. `ENTER` opens the
actions menu: `Слушать`, `Название`, `Отправить`, `Удалить с Cardputer`, `Назад`. Select an action with
`UP` / `DOWN` and activate it with `ENTER`. Physical shortcuts remain `P` for
listen, `N` for title, and `U` to authorize the selected meeting for upload.

Listening starts at the selected part and continues through all remaining
parts. The player shows the meeting title and `Часть X/Y`. Within the player,
`LEFT` / `RIGHT` seeks inside the current part, `UP` / `DOWN` changes volume,
`ENTER` pauses or resumes, and `ESC` stops playback.

Titles are local metadata, limited to 48 printable characters; `ENTER` saves
and `ESC` cancels. `M` returns to the meeting list from another screen only
through USB `KEY M`; use physical `ESC` to return on the device. Physical `M`
remains text input so manual SSIDs, passwords, and titles can contain it.

## Visual verification over USB

Capture the current LCD while the recorder, saving, playback, and sync are all
idle:

```sh
python3 tools/device.py screenshot --output cardputer-screen.ppm
```

The firmware returns a complete 240 x 135 P6 PPM frame. The helper validates
the declared dimensions and byte count, requires all 97,215 bytes plus the
final `OK SCREENSHOT`, and writes the received payload byte-for-byte with an
atomic local replacement. A truncated or oversized frame is rejected. The
screenshot protocol refuses busy states, and Wi-Fi passwords are masked by the
firmware before pixels are captured.

PPM needs no Python image dependency. If a PNG is useful and ffmpeg is already
available, convert it separately:

```sh
ffmpeg -i cardputer-screen.ppm cardputer-screen.png
```

The USB `key` command is restricted to visual navigation:

```sh
python3 tools/device.py key W
python3 tools/device.py key LEFT
python3 tools/device.py key RIGHT
python3 tools/device.py key UP
python3 tools/device.py key DOWN
python3 tools/device.py key ENTER
python3 tools/device.py key ESC
python3 tools/device.py key M
python3 tools/device.py key N
```

It cannot send arbitrary text or direct record/delete/format/sync shortcut
keys. Enter still activates the currently selected UI action or confirmation;
inspect the screen before operating it. Firmware rejects every USB key while recording, saving,
or actively syncing. During playback it accepts only `LEFT`, `RIGHT`, `UP`,
`DOWN`, `ENTER`, and `ESC`; `W`, `M`, and `N` remain blocked. Use the physical
keyboard for `S` rescan, title/SSID/password text, `P` playback, `R` recording,
and `U` sync.

Use only one USB process at a time. Overlapping serial clients can consume each
other's acknowledgements and create a false timeout even when the UI action was
applied. Never automatically repeat a key after a timeout: first close the old
client, read `status` or take a screenshot, and decide from the current screen.

## Provision your server securely

The public TLS certificate (CA) must be placed at `tools/ca-cert.pem`; the
bearer token is not stored in this repository. Provision endpoint, certificate,
and the already existing dedicated recorder token with:

```sh
python3 tools/device.py provision-loki \
  --endpoint https://YOUR_RECEIVER_HOST:8443 \
  --ca-pem tools/ca-cert.pem \
  --ssh-host user@YOUR_SERVER_HOST
```

Required arguments (no defaults — you must provide your own values):

- `--endpoint` — HTTPS URL of your recorder receiver (e.g., `https://recorder.example.com:8443`)
- `--ca-pem` — Path to your CA certificate PEM file (e.g., `tools/ca-cert.pem`)
- `--ssh-host` — SSH host to fetch token from (e.g., `user@your-server`)

Optional overrides:

- `--remote-env` — Remote env file path (default: `/etc/recorder-receiver/env`)
- `--token-name` — Token variable name (default: `RECORDER_TOKEN`)
- `--port` — USB serial port (default: `/dev/cu.usbmodem101`)

The tool sends its remote parser to `python3 -` over SSH stdin. Loki reads the
env file locally and returns only the selected value. The token is held in
memory until it is written to USB; it is never included in a process argument,
local file, or printed output. SSH uses batch mode and a bounded connection
timeout. Do not copy the token into a shell command or add it to this repository.

### TLS certificate model

You need two certificates:

1. **CA certificate** (`tools/ca-cert.pem`) — The public CA that signed your leaf certificate.
   This is embedded in the firmware (via `firmware/include/recorder/network/default_ca.h`)
   and used by the Cardputer to verify the receiver's TLS certificate.
   The CA private key must stay on your server — NEVER commit it.

2. **Leaf certificate** (`server/receiver-leaf.pem`) — The server's TLS certificate, signed by your CA.
   Must include your server's IP address and/or hostname in the Subject Alternative Name (SAN).
   The private key for this goes on your server at `/etc/recorder-receiver/key.pem`.

The CA certificate (`tools/ca-cert.pem`) is public and can be committed. The leaf certificate
(`server/receiver-leaf.pem`) is also public. The private keys (CA key and leaf key) must NEVER
be committed to any repository.

Generate your own CA and leaf certificates:

```sh
# Generate CA (keep ca-key.pem SECURE!)
openssl req -x509 -newkey ec:<(openssl ecparam -name prime256v1) -keyout ca-key.pem -out ca-cert.pem -days 3650 -nodes -subj "/CN=recorder-ca"

# Generate leaf CSR
openssl req -newkey ec:<(openssl ecparam -name prime256v1) -keyout leaf-key.pem -out leaf-csr.pem -nodes -subj "/CN=your-receiver-host"

# Sign leaf with CA (replace YOUR_SERVER_IP with your server's IP)
openssl x509 -req -in leaf-csr.pem -CA ca-cert.pem -CAkey ca-key.pem -CAcreateserial -out leaf-cert.pem -days 825 -sha256 -extfile <(echo "subjectAltName=IP:YOUR_SERVER_IP,DNS:your-receiver-host")

# Install on server
sudo cp leaf-cert.pem /etc/recorder-receiver/cert.pem
sudo cp leaf-key.pem /etc/recorder-receiver/key.pem
sudo cp ca-cert.pem /etc/recorder-receiver/ca.pem

# For firmware: copy ca-cert.pem to tools/ca-cert.pem and update default_ca.h
cp ca-cert.pem tools/ca-cert.pem
# Then edit firmware/include/recorder/network/default_ca.h with the CA cert content
```

## Record and deliver a meeting

1. Verify that the display reports the SD card ready.
2. Press `R` to start. The display should show recording and elapsed time.
3. Press `R` again to stop. Wait until saving/finalization finishes.
4. After saving, automatic delivery can start after a 15-second review grace.
   Choose Local Only to opt out, Send to start immediately, or Later/ESC to leave
   the eligible meeting queued. Upload never runs during capture, saving,
   playback, Wi-Fi setup, rename or delete confirmation.
5. Check status until the session reaches `complete`:

```sh
python3 tools/device.py status
```

USB control follows the same state guards:

```sh
python3 tools/device.py record start
python3 tools/device.py record stop
python3 tools/device.py sync
```

Physical `U` in a selected meeting is explicit authorization for that meeting.
USB `sync` processes eligible DONE sessions, queued remote deletions and the
remote metadata index. HOLD/RDEL/RGONE prevent automatic re-upload. `SYNC` returns once work is scheduled, so use
`status` to observe progress. Recovered DONE recordings are also queued automatically unless held.

Normal serial commands have a two-second deadline. Formatting can take longer,
so `format-sd` uses a 60-second deadline unless `--timeout` is explicitly set.

## Status meanings

Device sync states:

- `unconfigured` — endpoint, certificate, token, or Wi-Fi is missing.
- `idle` / `waiting` — no active transfer, or sync is waiting for the recorder
  and playback to become idle.
- `connecting`, `scanning`, `hashing`, `uploading`, `completing` — local delivery
  phases. A segment ACK is written only after a validated server response.
- `nexara` — Loki committed the whole meeting. Server states `queued`,
  `processing`, and `retry` are checked with a read-only GET every 60 seconds;
  the Cardputer does not submit audio to Nexara itself.
- `complete` — the server reports successful transcription and Hermes output.
- `canceled` — local sync was canceled; retained data can be synced again.
- `error` — a transient transport operation failed. Automatic retries use
  15, 30, then 60-second delays; later failures continue at the
  60-second ceiling.
- `attention` — automatic work stopped because retrying could corrupt identity,
  repeat a paid Nexara request, or hide a permanent data/configuration problem.
  Inspect the safe `detail` and the saved server state before manual action.

Server processing states returned inside status:

- `uploading` — the session manifest has not been committed yet.
- `queued` / `processing` — Nexara work is pending or active.
- `retry` — a known-safe provider operation will be retried by Loki.
- `uncertain` — Nexara may have accepted a paid submission, but confirmation was
  lost. The worker deliberately does not submit it again; the Cardputer enters
  `attention`. Inspect the saved job and provider state on Loki before any
  manual retry.
- `complete` — transcript delivery finished.
- `failed` — a terminal provider or processing error was preserved for review;
  the Cardputer enters `attention` and does not retry automatically.

`pending` in the UI means the server has accepted the meeting but Nexara or
Hermes has not completed it. It is not evidence of data loss. `uncertain` needs
operator review and must never be cleared by blindly pressing sync repeatedly.

When the server reports `complete`, the recorder durably writes
`/H<session-id>.STT` containing `complete`. Future boot, recovery, and manual
sync scans skip that completed session. WAV, ACK, manifest acknowledgement, and
STT history remain on the card; automatic sync does not delete them.

## Recovery behavior and limits

After reset or power loss, the firmware scans only recorder-owned `.PART` files.
For a structurally recoverable file it derives audio length from bytes actually
present, truncates any incomplete final sample, repairs the WAV header, and
finalizes the segment. The session completion marker records that recovery was
used. Unrecoverable originals are preserved rather than deleted.

Retries use the same device, session, and segment identity. An identical upload
is accepted as a duplicate; different bytes at an existing identity return
HTTP 409. Local audio is retained, and an ACK appears only after the receiver
confirms the expected content. A completion request is also idempotent when its
manifest is unchanged.

Recovery cannot recreate microphone samples that never reached the card, repair
a physically failing card, or reconstruct arbitrary filesystem corruption.
If the card itself is unhealthy, power the recorder down, make a byte-for-byte
backup on another computer, and preserve all `.PART`, `.WAV`, marker, and ACK
files before attempting filesystem repair. Do not format the card as a recovery
step.

After recovery or boot, sync scans eligible completed/committed sessions. Transient
upload failures follow bounded backoff. A manual Send does not override
`attention` safeguards for Nexara `uncertain` or `failed` state.

Battery life, pickup distance, and multi-speaker intelligibility depend on the
actual device and room. Treat them as unmeasured until a one-hour recording and
a real table-meeting transcription have been checked end to end.

## MacBook speaker microphone test

`tools/play_builtin_speaker.swift` is a bounded macOS test player. It enumerates
CoreAudio devices and accepts only an output whose transport type is `BuiltIn`.
AirPods, Bluetooth, USB, HDMI, and virtual outputs are excluded. If no built-in
output exists, or several candidates cannot be reduced to one speaker device,
the helper exits without playing.

The selected device is assigned to this process's AVAudioEngine output AudioUnit
with `kAudioOutputUnitProperty_CurrentDevice`. The helper never writes the
system default-output property, never opens an input node, and never changes
system volume. Its main mixer gain is fixed at 0.35, and playback is limited to
files no longer than five minutes.

For the known Russian hardware-test fixture:

1. Place the MacBook where its built-in speakers can be heard by the Cardputer.
2. Start recording on the Cardputer and confirm that the timer is advancing.
3. Run exactly one playback process:

```sh
artifacts/tools/play_builtin_speaker \
  artifacts/smoke/cardputer-russian-test.wav
```

4. Wait for the helper to exit, then stop and save the Cardputer recording.

The fixture is 16 kHz mono PCM and lasts about 9.03 seconds. The executable
routes only itself to the MacBook speakers, so AirPods can remain the system
default. The current system output volume still affects the physical speaker;
the helper deliberately does not raise it. Do not run `afplay` for this test,
because it follows the system default output.

Rebuild the arm64 helper without installing dependencies:

```sh
mkdir -p artifacts/tools
xcrun swiftc -O -module-cache-path /tmp/cardputer-swift-module-cache \
  tools/play_builtin_speaker.swift \
  -o artifacts/tools/play_builtin_speaker \
  -framework AVFoundation -framework AudioToolbox -framework CoreAudio
```

## USB protocol reference

The helper uses ASCII command lines terminated by LF; CRLF is accepted. Maximum
line length is 8192 bytes. Values are base64-encoded and are never echoed:

```text
STATUS
REC START
REC STOP
SYNC
SCREENSHOT
KEY UP
KEY DOWN
KEY LEFT
KEY RIGHT
KEY ENTER
KEY ESC
KEY W
KEY M
KEY N
SD INFO
SD FORMAT CONFIRM_ERASE_CARD
CONFIG WIFI_SSID <base64-utf8>
CONFIG WIFI_PASSWORD <base64-utf8-or-dash-for-empty>
CONFIG ENDPOINT <base64-utf8>
CONFIG TOKEN <base64-utf8>
CONFIG CA_PEM <base64-pem>
```

Successful configuration returns `OK CONFIG <FIELD>`. Controls return
`OK REC START`, `OK REC STOP`, or `OK SYNC`. Status returns one sanitized
`STATUS {json}` line followed by `OK STATUS`. Errors return `ERR <CODE>` to the
helper; device-provided details are deliberately omitted from terminal output.
`SD INFO` is read-only. The formatting command is intentionally long and is
exposed by the helper only behind `--confirm-erase-card`.

`SCREENSHOT` succeeds only while idle. Its response is
`SCREENSHOT PPM 240 135 97215`, followed by exactly 97,215 bytes containing the
complete P6 PPM, then a newline and `OK SCREENSHOT`. Safe key requests return
`OK KEY <name>`.

The helper sends command lines in 16-byte USB chunks with a short pause between
chunks. It also continues after a partial serial write and fails if the driver
makes no progress. This pacing matters for the base64 certificate command,
which is larger than common USB CDC receive buffers; do not replace it with one
unverified bulk write when adapting the tool.

If a USB process is interrupted in the middle of a command, clear the partial
line before sending anything else:

```sh
python3 tools/device.py serial-resync
```

This sends an intentionally overlong line containing no command words. The
firmware discards it and returns `ERR LINE_TOO_LONG`; it cannot complete or
execute the interrupted command fragment.

Meeting timestamps are displayed in Moscow time (UTC+3, labelled MSK). Stored timestamps stay in UTC; recordings without a synchronized clock retain their sequence or NO DATE label.

## Version 1.3: local deletion and server audio retention

Local Delete opens a separate confirmation with Cancel selected by default.
It removes only the selected managed meeting and its known sidecars. The
helper durably writes `.DTMP`, atomically publishes it as `.DELETE`, removes `.SEND` before audio,
and removes the tombstone last. Interrupted deletion resumes before recording
recovery, catalog scanning, or sync; unresolved deletion blocks unsafe SD work.
Legacy standalone recordings are not supported by this managed deletion API.
No remote transcript is deleted by this action.

On Loki, the worker writes both Markdown and JSON output, verifies their bytes,
and commits `publication.json` before marking the job complete and purging WAVs.
The receipt binds the exact manifest and output hashes. Interrupted cleanup
resumes; receipt-backed GET, duplicate PUT, and repeat completion work without
raw WAVs and do not create another Nexara task. Small receipts, manifest, jobs,
and transcript text remain.

Existing successful jobs migrate only when both published outputs exactly
match their completed job data. Failed, uncertain, uncommitted, and legacy
orphan recordings are retained for reconciliation. This policy governs Loki;
it does not assert a retention policy for the external Nexara service.

The idle saver uses an original animated recorder robot. Recording uses 28
DC-centered RMS history bars with raw PCM peaks, clipping indication, and a
bounded snapshot. This is an amplitude history, not a frequency FFT. Host
previews run the production renderer against a small raster stub under
`firmware/tools/visual-preview`; they are not captured LCD frames.

## Version 1.4: remembered Wi-Fi and remote history

Up to six SSIDs and passwords are stored in one versioned CRC-checked NVS blob.
The former single pair migrates without being erased. Joining a remembered
network from the picker reuses its password; P explicitly edits the password.
Security changes require explicit confirmation. Background selection uses the
strongest compatible known visible network, then remaining saved hidden
networks within a 50-second join budget. Scan is asynchronous and cancellation
is polled every 50 ms; this is not a measured whole-operation cancel latency.
Radio may turn off when work is complete to save power.

The authenticated sessions-index endpoint returns only safe IDs, timestamps,
PCM lengths and statuses. The device reads up to four pages of 16 records and
caches bounded `.REMOTE` metadata, so meetings remain manageable after local
audio deletion. A capped view persists `/HERMES.LIMIT`; only a full successful
refresh can clear it. Failed/partial refreshes preserve older cached entries.

Delete from Hermes is a separate exact-target confirmation. `.RDEL` containing
`delete\n` is a durable outbox that survives local audio deletion. Mere marker
existence blocks automatic uploads, but only exact validated contents authorize
a destructive HTTP DELETE. A server tombstone permanently blocks stale PUT and
complete with 410; after confirmed deletion `.RGONE` prevents local replay.
Locally retained audio remains listenable. There is no implicit paid restore.

The asynchronous DELETE first returns 202/deleting, then root worker cleanup
returns 200/deleted. Already begun provider work may finish, but deleted results
cannot be published or recreated. Unrelated Hermes notes or conversations are
outside this operation; it removes the original Cardputer transcript and its
receiver/worker artifacts.
