# Recorder 1.4: offline delivery, saved networks, Hermes deletion

User asks for a separate action to delete a meeting from Hermes, automatic
upload of recordings made without a network when Wi-Fi returns, and remembering
home/office credentials. Existing 1.3 stores only one network and requires Send.

## Behavior

- Completed meetings join the delivery queue; known Wi-Fi is selected
  automatically while the recorder is idle. No extra Send is required after
  returning from an offline recording. Explicit local-only choice remains.
- Post-save review remains usable; a short grace period permits renaming or
  choosing local-only before background work. Leaving the saved screen untouched
  must not block offline delivery forever.
- Remember up to six distinct SSIDs atomically; preserve and migrate the current
  saved pair. A saved network reuses its password. Try another available known
  network if the selected one cannot connect; do not downgrade secured profiles.
- Delete from Hermes is distinct from Delete from Cardputer and confirms the
  exact frozen meeting ID with Cancel selected by default. Local audio stays.
- Remote deletion queues durably on SD when offline, survives restart and local
  audio deletion, and only reports success after the server finishes cleanup.
- A small server tombstone prevents stale upload retries from recreating the
  deleted meeting. Local RGONE prevents automatic re-upload. This release does
  not silently restore a remotely deleted meeting or create another paid job.
- Delete removes the original Cardputer transcript and its receiver/worker
  artifacts, not unrelated Hermes notes or conversations derived from it.

## Boundaries and evidence

- Single owner per file group: server; Wi-Fi profile module/setup; sync service;
  app/UI/catalog. Root owns deployment and the USB device.
- Regression tests: multiple profiles and migration; strongest-known selection
  and fallback; DONE/HOLD/RDEL/RGONE precedence; queued delete with local audio
  gone; exact target confirmations; authenticated server deletion, restart and
  provider/publication races; no cross-meeting deletion or resurrection.
- Existing three Cardputer meetings and their transcripts are preserved.
  Live deletion uses only a purpose-created test meeting.
- Full build + app-only flash preserves NVS. Verify current profile migration,
  saved-network reuse, real automatic upload without pressing Send, and separate
  remote deletion while the local recording remains playable/listed.
- Home/office switching across two physical locations requires those networks
  to be entered by the user; deterministic tests cover multiple profiles here.
