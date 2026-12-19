# Independent Review — M3-001

- **Task ID:** `M3-001`
- **Review iteration:** 1
- **Branch:** `feature/m3-001-multi-file-resume`
- **HEAD:** `521f015` (feat(m3): M3-001 multi-file delta, dedup, and resume)
- **PR:** [#6](https://github.com/Remaster-Expert-1829/dift/pull/6)
- **CI run:** (pending — check Actions for branch `feature/m3-001-multi-file-resume`)
- **Verdict:** PENDING

---

## Reviewer brief

You are the Independent Reviewer for M3-001. Your role is to verify the branch diff, tests, CI, and documentation independently of the Builder. Replace this brief with your findings and verdict.

### What was built

M3-001 extends the M2 single-file secure-transfer engine to multi-file batches with cross-file deduplication, resume-after-crash, and persistent transfer-session state. One commit on this branch relative to main (`521f015`, 12 files, 1893 insertions, 223 deletions).

### Authoritative inputs

| Document | Purpose |
|---|---|
| `agent/tasks/M3-001.md` | Task specification and acceptance criteria |
| `agent/architecture/current-plan.md` | Architect plan for M3-001 (slices, boundaries, schema) |
| `agent/builder/implementation-report.md` | Builder implementation report (top section = M3-001) |
| `docs/06_contracts/06_01_wire_protocol.md` | Wire protocol contract (API-001–011) |
| `docs/05_data/05_02_data_lifecycle_and_recovery_state.md` | Session/chunk state machine |
| `docs/10_security/10_01_security_privacy_and_threat_model.md` | Security constraints |
| `docs/13_engineering/13_01_engineering_standards.md` | Coding standards (clang-format-18, clang-tidy, identifier naming) |
| `docs/14_quality/14_01_test_strategy.md` | Test strategy and required test IDs |

### Files changed in this branch

| File | Change |
|---|---|
| `include/spoink/offline/offline.h` | M3 session types; six new MetadataStore methods |
| `src/offline/offline.cpp` | `accept_manifest` (Result<void>, caller-provided transfer_id), `reconcile_active_sessions`, and four other M3 MetadataStore methods |
| `include/spoink/protocol/codec.h` | `ResumeRequestMsg`, `ResumeAcceptMsg`, `ResumeRejectMsg`; encode/decode declarations |
| `src/protocol/codec.cpp` | Encode/decode implementations for all three resume messages |
| `include/spoink/session/state_machine.h` | `kResumePending` state; `StartResume`, `LocalResumeAccept`, `LocalResumeReject` inputs; three `Eff*` effects |
| `src/session/state_machine.cpp` | Six resume handlers; removed M2 `file_count != 1` guard |
| `src/cli/main.cpp` | `run_sender_session` resume path; `run_receiver_session` multi-file + per-file dedup; `cmd_send` multi-file; `cmd_receive` reconcile call |
| `CMakeLists.txt` | Three new test files registered |
| `tests/unit/metadata_m3_test.cpp` | MetadataStore M3 operations |
| `tests/unit/resume_codec_test.cpp` | Resume codec round-trips |
| `tests/unit/state_machine_m3_test.cpp` | kResumePending transitions; multi-file SESSION_OFFER |
| `agent/builder/implementation-report.md` | M3-001 builder report prepended |

### Security constraints to verify

1. **Ed25519 only.** No other key type introduced.
2. **TLS 1.3 only.** No fallback or compression.
3. **No M1/M2 code forked or duplicated.**
4. **`CRYPTO_memcmp` for all constant-time comparisons** (DATA_BIND, resume capability).
5. **`reconcile_active_sessions` does not expose session data to other peers.**
6. **Path containment**: `accept_manifest` must reject `..` traversal in relative paths.

### Protocol correctness to verify

1. RESUME_REQUEST (0x27), RESUME_ACCEPT (0x28), RESUME_REJECT (0x29) — opcode assignments match `docs/06_contracts/06_01_wire_protocol.md`.
2. `encode_resume_accept` CBOR map has exactly 6 entries in canonical key order.
3. `kResumePending` is unreachable from `kTransferring`, `kDraining`, or `kComplete`.
4. `handle_resume_reject` (sender): transitions `kResumePending → kError` and emits `EffCloseConn`.
5. `handle_local_resume_reject` (receiver): transitions `kResumePending → kReady` (not kError).

### MetadataStore correctness to verify

1. `accept_manifest` transaction: all inserts (transfer_sessions, transfer_files, session_chunks, file_chunk_refs) are covered by a single SQLite transaction with rollback on any failure.
2. `accept_manifest` dedup: chunks already in `chunk_catalog` get `session_chunks.state = 'VERIFIED'`; new chunks get `'NEEDED'`.
3. `reconcile_active_sessions`: resets `IN_FLIGHT → NEEDED` and `Active → Paused` atomically; safe to call multiple times (idempotent).
4. `transition_session` CAS: only updates if `current_state` matches; returns failure otherwise.
5. `load_resume_state` returns only `NEEDED` hashes (not VERIFIED or IN_FLIGHT).

### Test coverage to verify

| Test file | Key assertions |
|---|---|
| `metadata_m3_test.cpp` | `accept_manifest` count; dedup → empty missing_hashes; reconcile → 0 active; CAS rejection |
| `resume_codec_test.cpp` | Round-trip for all three message types; truncated input → failure |
| `state_machine_m3_test.cpp` | kResumePending enter/exit; multi-file offer (file_count=3) accepted |

Required by `agent/tasks/M3-001.md`: TEST-INT-002, TEST-INT-003, TEST-INT-006, TEST-INT-007, TEST-FAULT-001, TEST-FAULT-005, TEST-E2E-002, TEST-E2E-003, TEST-E2E-005. If any are absent, record as findings.

### Acceptance criteria from `agent/tasks/M3-001.md`

1. Multi-file and directory transfers complete with all files byte-identical and SHA-256 verified.
2. Unchanged re-transfer sends zero chunk payload.
3. Edited re-transfer sends only missing chunks.
4. Sender kill → restart → resume completes without retransmitting durably ACKed chunks.
5. Receiver kill → restart → resume completes without retransmitting durably ACKed chunks.
6. Concurrent destination conflict is deterministic (later offer rejected).
7. Partial batch failure leaves completed files intact; per-file status is accurate.

### Non-goals (do not raise findings for)

- No compression, parallel data connections, adaptive scheduling, telemetry, or packaging (M4/M5).

---

## Review template (replace with your findings)

### Commit verification

(Verify `521f015` is present on remote and matches the diff.)

### Hosted CI

(Verify all 8 jobs pass on PR #6. Record run number and results.)

### Findings

(List each finding as Fx — SEVERITY — description. Blockers must be resolved before PASS.)

| ID | Severity | Description | Status |
|---|---|---|---|
| — | — | — | — |

### Assessment

**VERDICT:** PENDING

(Replace with PASS / CHANGES_REQUIRED / BLOCKED and evidence for each acceptance criterion.)
