# Cardputer ADV Meeting Recorder

This project turns an M5Stack Cardputer ADV into a meeting recorder that keeps
recoverable WAV files on microSD, automatically queues completed meetings for upload to your
HTTPS receiver, which then hands the verified session to a transcription service
(configured for Nexara by default) for transcription and delivery.

The boundary is deliberate: the Cardputer records and delivers audio; your receiver
validates and persists it; the transcription service starts only after the receiver has accepted
the complete session manifest. Uploading a segment alone never starts paid
transcription. After verified transcript publication, the receiver removes the raw WAVs
and retains small delivery receipts. Local recordings remain until user deletion.

## Repository layout

- `firmware/` — Cardputer ADV Arduino/PlatformIO firmware.
- `server/` — the receiver extension, transcription worker, service files, and certificate templates.
  Deployment and rollback are documented in [`server/DEPLOYMENT.md`](server/DEPLOYMENT.md).
- `tools/device.py` — safe USB status, recording, sync, Wi-Fi, and provisioning helper.
- `tools/play_builtin_speaker.swift` — macOS acoustic-test player routed only
  to the built-in output without changing the system default.
- `tools/config.example.json` — example configuration for device provisioning.
- `tools/ca-cert.pem` — **template** for your CA certificate (replace with your own).
- `server/receiver-leaf.pem` — **template** for your server leaf certificate (replace with your own).
- `server/.env.example` — example server environment variables.
- `docs/design.md` — storage and delivery contract.
- `docs/operations.md` — build, flash, daily use, status, and recovery guide.
- `docs/quick-start-ru.md` — Russian quick start guide.

## Build and test

The repository uses the installed PlatformIO toolchain and its pinned firmware
dependencies. From the repository root:

```sh
cd firmware
pio test -e native-tests
pio run -e cardputer-adv-recorder
bash scripts/package-release.sh YOUR_VERSION
```

The package command creates a merged image at
`firmware/dist/cardputer-adv-recorder-YOUR_VERSION.bin` and records hashes in
`firmware/dist/SHA256SUMS.txt`. Files under `artifacts/baseline/` are preserved
upstream baselines, not the finished firmware.

## Fresh install, update, and provision

**Prerequisites**: You must have your own HTTPS receiver deployed with TLS certificates.
See [`server/DEPLOYMENT.md`](server/DEPLOYMENT.md) for server deployment instructions.

The expected USB port is `/dev/cu.usbmodem101`. For a fresh installation, erase
internal flash and write the merged package at address `0x0`:

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodem101 erase-flash
esptool --chip esp32s3 --port /dev/cu.usbmodem101 --baud 460800 write-flash \
  0x0 firmware/dist/cardputer-adv-recorder-YOUR_VERSION.bin
```

This clears device NVS, including Wi-Fi and the recorder token, so a fresh
installation must be provisioned again. It does not format or modify the
removable microSD card.

To update an already configured recorder, write only the application image at
`0x10000`. Do not erase flash and do not use the merged image for this path:

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodem101 --baud 460800 write-flash \
  0x10000 firmware/.pio/build/cardputer-adv-recorder/firmware.bin
```

The application-only update preserves the existing partition table and NVS
configuration. Keep the card inserted for recording, and do not reformat it as
part of an update.

### Generate your certificates

Before provisioning, create your own CA and leaf certificates:

```sh
# Generate CA (keep ca-key.pem SECURE!)
openssl req -x509 -newkey ec:<(openssl ecparam -name prime256v1) -keyout ca-key.pem -out ca-cert.pem -days 3650 -nodes -subj "/CN=recorder-ca"

# Generate leaf CSR
openssl req -newkey ec:<(openssl ecparam -name prime256v1) -keyout leaf-key.pem -out leaf-csr.pem -nodes -subj "/CN=your-receiver-host"

# Sign leaf with CA (replace YOUR_SERVER_IP with your server's IP)
openssl x509 -req -in leaf-csr.pem -CA ca-cert.pem -CAkey ca-key.pem -CAcreateserial -out leaf-cert.pem -days 825 -sha256 -extfile <(echo "subjectAltName=IP:YOUR_SERVER_IP,DNS:your-receiver-host")

# Copy for firmware provisioning
cp ca-cert.pem tools/ca-cert.pem
# Then edit firmware/include/recorder/network/default_ca.h with the CA cert content
```

### Configure Wi-Fi

Either with `W` on the Cardputer or interactively over USB (password hidden, never reads from macOS Keychain):

```sh
python3 tools/device.py wifi
```

### Provision the device

You must provide your receiver's HTTPS endpoint, CA certificate, and fetch the recorder token from your server:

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

The helper runs a small parser on your server over SSH and receives only
the `RECORDER_TOKEN` from `/etc/recorder-receiver/env`. The token remains in process
memory, is not placed in arguments or a local file, and is never printed.

Provisioning does not start a recording or upload. Confirm configuration with:

```sh
python3 tools/device.py status
```

Inspecting the card is read-only:

```sh
python3 tools/device.py sd-info
```

The helper never formats a card during flash or provisioning. Its separate
`format-sd` action refuses to run without `--confirm-erase-card`; that flag
means all files on the card may be permanently erased.

For visual verification, save the current idle LCD exactly as a binary PPM:

```sh
python3 tools/device.py screenshot --output cardputer-screen.ppm
```

Safe USB navigation is limited to `W`, `LEFT`, `RIGHT`, `UP`, `DOWN`, `ENTER`,
`ESC`, `M`, and `N`. These keys follow the visible UI: Enter can activate
a selected action, including its confirmation screen. They are not an
arbitrary-text or formatting interface.

When the screen saver is active, the first physical or USB key only wakes the
display. Wait for its acknowledgement, then press `W` again to open Wi-Fi. Run
USB commands sequentially; concurrent processes must not share the serial port.

## Daily controls

- Home has four tiles: `Записать`, `Встречи`, `Wi-Fi`, and `Настройки`.
  `LEFT`/`RIGHT` changes the column, `UP`/`DOWN` changes the row with wrapping,
  and `ENTER` opens the selected tile.
- `R` starts recording; press `R` again to stop and finalize the meeting. A
  successful save opens review actions. After 15 seconds, background delivery
  can begin; Local Only opts this meeting out across reboot.
- `W` opens on-device Wi-Fi setup.
- `UP`/`DOWN` select a meeting, `ENTER` opens its details, and `N` edits its
  local title. `ESC` returns on the physical keyboard; USB `KEY M` provides a
  direct return for visual checks.
- `U` requests delivery of the selected local meeting. USB `sync` processes the
  eligible queue and refreshes the metadata-only history.
- USB equivalents are `record start`, `record stop`, `sync`, and `status`:

```sh
python3 tools/device.py record start
python3 tools/device.py record stop
python3 tools/device.py sync
python3 tools/device.py status
```

`SYNC` only schedules work. Transient transport errors retry after 15, 30, 60,
120, then 300 seconds. While the transcription service reports `queued`,
`processing`, or `retry`, the recorder polls status every 60 seconds.
`uncertain` and `failed` enter `attention` and never retry automatically.
Poll `status` to follow the flow. Full operating and recovery details are in
[`docs/operations.md`](docs/operations.md).

## Data flow

```text
Cardputer microphone
  -> recoverable 5-minute WAV segments on microSD
  -> automatic delivery queue (unless Local Only)
  -> authenticated HTTPS receiver on your server (:8443)
  -> exact session manifest validation
  -> Nexara transcription (or your configured provider)
  -> meeting record delivery
```

Audio and acknowledgements remain on the card for recovery. Do not remove the
card, power off, or start playback while the display reports saving or active
sync. Once delivery is confirmed, the recorder writes a `.STT` marker;
completed history is then skipped by future automatic scans.

For a controlled microphone fixture, start recording on the Cardputer and then
run:

```sh
artifacts/tools/play_builtin_speaker \
  artifacts/smoke/cardputer-russian-test.wav
```

The helper uses fixed process gain 0.35 and leaves AirPods, the system default,
system volume, and all input devices unchanged.

Meeting timestamps are displayed in Moscow time (UTC+3, labelled MSK). Stored timestamps stay in UTC; recordings without a synchronized clock retain their sequence or NO DATE label.

Version 1.4 remembers six Wi-Fi networks and provides separate local and remote
delete actions. Remote-only meetings remain manageable through a bounded
metadata index; no audio/transcript body is downloaded for this list. See
[Russian quick start](docs/quick-start-ru.md).

## Security notes

- **Never commit private keys** (`ca-key.pem`, `leaf-key.pem`, server keys)
- **Never commit tokens** (`RECORDER_TOKEN`, Nexara API keys)
- The templates in `tools/ca-cert.pem` and `server/receiver-leaf.pem` are **placeholders** — replace with your own certificates
- The firmware pins your CA certificate; changing the CA requires re-flashing the device
- The leaf certificate can be rotated under the same CA without device changes