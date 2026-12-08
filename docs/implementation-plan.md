# Hermes Recorder Implementation Plan

**Goal:** Build, flash and verify a meeting recorder integrated with the user's existing Nexara/Hermes server.

**Architecture:** Five-minute local WAV segments with recoverable storage; delivery after the meeting; explicit server finalization before transcription.

**Tech Stack:** Existing Arduino/PlatformIO/M5 libraries; existing Loki receiver and Nexara interface; Python standard library where sufficient.

**Spec:** docs/design.md

## Constraints

- Preserve SD content; erasing device firmware is authorized.
- Reuse installed toolchains and existing server services.
- Never embed or print credentials in committed code, artifacts or logs.
- Keep each executor within assigned files and accommodate concurrent edits.

## Execution and checks

- [x] Identify physical board, inspect upstream and discover existing receiver.
- [ ] Build upstream baseline and identify Nexara's concrete interface.
- [ ] Recording lane: test segment filename parsing, exact sample split and partial recovery before implementation; implement managed sessions, checkpoints and error retention in recording_flow/capture_pipeline/media/storage. Test that a 4,800,001-sample input yields 4,800,000 + 1 with no duplication.
- [ ] Delivery lane: implement HTTPS queue service, stable IDs, content SHA256, ACK markers and complete manifest; provision securely; expose delivery state and protect managed filenames from accidental rename/delete before sync. Reject non-HTTPS endpoints and unverified acknowledgements.
- [ ] Server lane: extend existing receiver locally; write and run failing tests for conflicting duplicate uploads, incomplete completion, repeated completion and assembly; implement whole-session Nexara worker against discovered interface.
- [ ] Integrate app hooks and UI, run native tests and firmware build. Review failure paths and resource budgets.
- [ ] Deploy reviewed server changes with backup and rollback; provision recorder token without exposing it.
- [ ] Flash reviewed firmware, inspect startup, SD mount and audio capture. Test recording, upload, server completeness and Nexara/Hermes output.
- [ ] Package final binary, source, exact build/flash commands and concise operation guide with measured limitations.
