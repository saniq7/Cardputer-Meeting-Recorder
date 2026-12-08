# Current contract: version 1.4

Completed recordings upload automatically when a known Wi-Fi network is available,
after a 15-second post-save review grace. HOLD explicitly opts a meeting out;
RDEL/RGONE block upload and survive local audio deletion. Six saved Wi-Fi profiles
are stored atomically with the previous single pair migrated. A metadata-only
REMOTE cache keeps remote-only meetings visible. Local and remote deletion are
separate, confirmed exact-target operations. Remote deletion is asynchronous;
a durable server tombstone permanently prevents resurrection, while a root worker
removes only canonical transcript/queue/session artifacts using anchored file
descriptors. The older 1.3 Send-only description below is historical.

---

# Meeting Recorder for Cardputer-Adv

Approved task: deliver source, build, flash the connected Cardputer, and integrate your HTTPS receiver with the Nexara transcription path (default). User permits erasing the device firmware. SD content must be preserved.

## Recording

Use the upstream MIT Cardputer ADV Recorder, Arduino/C++ and its existing M5 libraries. Keep capture and SD writing in separate tasks. PCM is 16 kHz mono signed 16-bit. Split at exactly 4,800,000 samples (five minutes); do not stop I2S during rotation.

Managed names are `/H<16 uppercase hex session>_<5 digit segment>.PART`, becoming `.WAV` only after close and validation. Segment numbering starts at 00001. An `.OPEN` marker is durable before capture; `.DONE` is written only once all salvageable audio is finalized. Marker content records normal/recovered completion. Upload never runs during recording, saving or playback. Nonempty audio is never deleted on capture/storage errors. Recover owned PART files on mount using actual byte length; preserve unrecoverable originals.

## Delivery contract

Deploy your own HTTPS receiver (see `server/DEPLOYMENT.md`). Device ID is a stable identifier derived from ESP MAC. Authenticate HTTPS requests with a recorder-specific bearer token, kept out of source, logs and shared artifacts. Verify TLS certificates using your pinned CA. Device configuration lives in NVS, provisioned through USB and/or an on-device configuration screen.

`PUT /v1/segments/{device_id}/{session_id}/{seg_id}` accepts raw WAV under the existing 25 MiB ceiling. Successful response remains `{"committed":true}`; existing different content at the same identity returns 409. Device retains audio and writes an ACK only after validated server acknowledgement. Retry interrupted uploads with the same identity.

After every segment of a DONE session is acknowledged, send `POST /v1/sessions/{device_id}/{session_id}/complete` with `{"segments":[{"id":"00001","sha256":"...","bytes":9600044}],"recovered":false}`. Server validates exact segment membership, hashes and sizes, persists the manifest and creates one whole-session transcription job. Completion returns `{"committed":true}`. Authenticated `GET /v1/sessions/{device_id}/{session_id}` provides processing status.

## Transcription boundary (default: Nexara)

Transcription starts only after explicit session completion and verification of all WAV segments. Process the five-minute parts separately, then assemble their text into one meeting. This preserves the receiver/API size boundary without lossy re-encoding. The default configuration uses `https://api.nexara.ru/v1` with model `whisper-1`; configure your provider via the worker's Hermes root config. Use existing server credentials without printing or replacing them. Persist processing state, retries and remote job identity where supported; do not resubmit an ambiguous paid request blindly. Deliver transcripts as `cardputer_<device>_<session>.md` under the configured wiki raw/calls directory. Keep input and error state until successful durable publication; then remove
server WAVs while retaining delivery receipts, jobs and transcript text. Failed,
uncertain and uncommitted audio stays available for reconciliation.

## Verification

Native regression tests cover WAV recovery and segment boundaries. Receiver tests cover auth, duplicate/conflicting PUT, incomplete manifests, deterministic assembly and one-job completion. Build before flash; USB identification confirmed ESP32-S3 with 8 MB flash at /dev/cu.usbmodem101. Flash and inspect serial startup, SD and audio diagnostics. Complete one real audio-to-transcription test; report any physical/user-dependent steps explicitly. No claim of multi-hour battery or acoustic performance without measurement.

## User controls in 1.3

DONE seals audio; SEND containing `send\n` authorizes delivery. The post-record
screen binds every action to that exact session ID. Previously committed SYNC
sessions may continue polling; ACK alone is not approval. Local deletion uses
a durable DELETE tombstone and confirmation, targets one exact managed meeting,
and never removes remote transcripts. Pending deletion is recovered before any
ordinary SD recovery/catalog/sync work.
