# Receiver and transcription worker deployment

This documents the generic deployment process for the recorder receiver and Nexara worker.
Replace all `YOUR_*` placeholders with your actual values.

## Contract

All routes except `GET /healthz` require `Authorization: Bearer <RECORDER_TOKEN>`.

- `PUT /v1/segments/{device_id}/{session_id}/{seg_id}`: raw 16 kHz, 16-bit, mono PCM WAV; `Content-Length`, `Content-Type: audio/wav`, recommended `X-SHA256` lowercase64hex. Maximum 25MiB, seg_id 1..999. Response 200 `{"committed":true}`, identical retry includes `"dedup":true`; different hash/length 409. Body validation rejects malformed/truncated/trailing-byte WAV.
- `GET /v1/segments/{device_id}/{session_id}`: legacy response `{"segments":[{"file":"seg_001.wav","size":N}]}`.
- `POST /v1/sessions/{device_id}/{session_id}/complete`: JSON `{"segments":[{"id":"00001","sha256":"64lowerhex","bytes":N}],"recovered":false}`. Must list every uploaded segment exactly once, in order, consecutive from 00001. Response 200 `{"committed":true}` only after durable manifest and whole-session job. Exact repeat is safe; conflicts 409. Completed sessions reject new segments.
- `GET /v1/sessions/{device_id}/{session_id}`: `committed`, `status`, `recovered`, `segments[{id,sha256,bytes}]`. Status is uploading/queued/processing/retry/uncertain/complete/failed. `committed` means server accepted the complete meeting; `complete` means transcript was written to Hermes. After successful publication, segment listings describe delivery receipts, not necessarily files still present on disk.
- `DELETE /v1/sessions/{device_id}/{session_id}`: queues deletion, returns 202/deleting; root worker deletes canonical transcript, job files, and session storage, then returns 200/deleted on repeats.
- `GET /v1/devices/{device_id}/sessions-index`: authenticated metadata index for remote history, text/plain, max 16 rows.

## TLS certificates

You need:

1. **CA certificate** (`ca-cert.pem`) — Self-signed root CA. Public, goes in:
   - Firmware: `firmware/include/recorder/network/default_ca.h` as `kDefaultHermesReceiverCa`
   - Tools: `tools/ca-cert.pem` (for provisioning)
   - Server: `/etc/recorder-receiver/ca.pem`

2. **Leaf certificate** (`leaf-cert.pem`, `leaf-key.pem`) — Server TLS cert signed by CA.
   - Must include your server IP/hostname in SAN
   - Public cert: `/etc/recorder-receiver/cert.pem`
   - Private key: `/etc/recorder-receiver/key.pem` (KEEP SECURE!)

Generate:
```sh
# CA (keep ca-key.pem SECURE!)
openssl req -x509 -newkey ec:<(openssl ecparam -name prime256v1) -keyout ca-key.pem -out ca-cert.pem -days 3650 -nodes -subj "/CN=recorder-ca"

# Leaf CSR
openssl req -newkey ec:<(openssl ecparam -name prime256v1) -keyout leaf-key.pem -out leaf-csr.pem -nodes -subj "/CN=your-receiver-host"

# Sign leaf (replace YOUR_SERVER_IP)
openssl x509 -req -in leaf-csr.pem -CA ca-cert.pem -CAkey ca-key.pem -CAcreateserial -out leaf-cert.pem -days 825 -sha256 -extfile <(echo "subjectAltName=IP:YOUR_SERVER_IP,DNS:your-receiver-host")

# Install on server
sudo cp leaf-cert.pem /etc/recorder-receiver/cert.pem
sudo cp leaf-key.pem /etc/recorder-receiver/key.pem
sudo cp ca-cert.pem /etc/recorder-receiver/ca.pem
```

## Runtimes and credentials

- **Receiver**: `/opt/recorder-receiver/venv/bin/uvicorn receiver:app`
  - User: `recorder`
  - WorkingDirectory: `/opt/recorder-receiver`
  - TLS: `--ssl-certfile /etc/recorder-receiver/cert.pem --ssl-keyfile /etc/recorder-receiver/key.pem --port 8443`
  - EnvironmentFile: `/etc/recorder-receiver/env` (required: `RECORDER_TOKEN`, optional: `RECORDER_DATA_DIR` default `/var/lib/recorder`)

- **Worker**: `/usr/local/lib/hermes-agent/venv/bin/python -m server.worker`
  - User: `root` (required for Hermes root config and wiki destination)
  - Environment: `HERMES_HOME=/root/.hermes`, optional `RECORDER_DATA_DIR`, `RECORDER_WIKI_DIR`
  - Uses Hermes root STT config (must be enabled and use openai/Nexara)
  - Requires `httpx` (no new SDK)

## Deployment steps

1. **Review code**: Check `receiver.py`, `store.py`, `worker.py`, `nexara.py` against safe baseline.

2. **Run tests**:
   ```sh
   cd /tmp/staging
   cp -r /path/to/repo/server .
   /usr/local/lib/hermes-agent/venv/bin/python -m unittest discover -s server/tests -v
   ```

3. **Prepare directories** (as `recorder` user):
   ```sh
   sudo -u recorder mkdir -p /var/lib/recorder/{incoming,locks,session_jobs}
   sudo chown -R recorder:recorder /var/lib/recorder
   ```

4. **Install receiver code** to `/opt/recorder-receiver/`:
   - Copy `receiver.py`, `store.py`, `nexara.py`, `worker.py`
   - Preserve existing systemd unit, env, certs, keys, and audio storage

5. **Install worker service** (after root review):
   - Copy `recorder-stt.service` to `/etc/systemd/system/`
   - `systemctl daemon-reload && systemctl restart recorder-receiver && systemctl enable --now recorder-stt`

6. **Verify**:
   ```sh
   # Health check
   curl --cacert ca-cert.pem https://YOUR_RECEIVER_HOST:8443/healthz
   
   # Authorized test (with token from /etc/recorder-receiver/env)
   TOKEN=$(sudo cat /etc/recorder-receiver/env | grep RECORDER_TOKEN | cut -d= -f2)
   curl --cacert ca-cert.pem -H "Authorization: Bearer $TOKEN" \
        -X PUT --data-binary @test.wav \
        https://YOUR_RECEIVER_HOST:8443/v1/segments/test-device/test-session/00001
   ```

## Rollback

Stop worker first. After a receipt-aware store deployment, do not roll back to pre-receipt code:
old code requires WAVs for status and deduplication. Keep the receipt-aware store during
rollback, or restore verified matching audio before using older code. Preserve manifests,
publication.json, session_jobs, pending_stt and remaining WAV files. Do not run a legacy
per-segment worker against these sessions: it could submit duplicates.

## Version 1.4 deletion and metadata index

- DELETE `/v1/sessions/{device}/{session}` uses the existing bearer token.
  Durably queues a small tombstone and returns 202/deleting; the root worker
  deletes the canonical original transcript MD/JSON, job/.bad/atomic temporaries
  and exact session storage, then returns 200/deleted on repeats.
- GET status for deleted sessions reports committed=false and no segments.
  PUT/complete returns 410 forever for that identity. A minimal tombstone
  remains in `session_deletions`; it contains no transcript.
- GET `/v1/devices/{device}/sessions-index?after=` returns text/plain, at most
  16 rows: `CARDPUTER1\t<next-id-or->\n`, then
  `<16HEX-id>\t<UTC-epoch>\t<PCM-bytes>\t<status>\n`. Only committed managed
  sessions belonging to that device are indexed; deleted entries are excluded.
- The receiver never traverses `/root` outputs. Root cleanup anchors directories
  with O_NOFOLLOW file descriptors and uses relative unlink/rmdir plus inode
  checks, so an unprivileged path swap cannot redirect deletion.
- A durable submitting intent marks an already begun Nexara operation; DELETE
  is asynchronous, so in-flight work may finish before cleanup. Before POST the
  worker rechecks deletion, and no result publishes after the tombstone. Final
  deleted is written only after cleanup, preventing subsequent resurrection.
- On rollout, create session_deletions with the same recorder ownership as
  session_jobs. Do not restore pre-1.4 code after deleting data: it does not
  understand tombstones and could accept stale uploads. Preserve deletion
  markers during any repair or rollback.