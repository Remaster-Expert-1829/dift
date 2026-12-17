# Architecture Plan

- Task ID: M3-001
- Status: READY_FOR_BUILD
- Branch assessed: main (work branch: feature/m3-001-multi-file-resume)
- Baseline inspected: f2a93a6 (M3 task preparation on main; parent c21ee48 merged M2-001)

## Task interpretation

M3-001 delivers "Multi-file delta, deduplication, and resume" — the core product value milestone. It extends M2's single-file secure transfer to multi-file batches, adds delta intelligence (receiver computes exact missing-chunk set from its verified store), cross-transfer deduplication (chunks shared across sessions occupy one blob), and persistent-state resume after sender or receiver interruption.

M3 scope includes: batch offers with subset selection, paged manifest and transfer plan, local cross-transfer deduplication, partial result semantics (per-file completion independent of batch), resume handshake with new capability and reconciled receipts, concurrent session coordination with path reservation, and idempotent retry with connection restart.

M3 does NOT include: compression beyond raw (M4), parallel data connections (M4), adaptive scheduling (M4), retention defaults (M5, TBD-OPS-RETENTION), LAN discovery, NAT traversal, relay, or GUI.

## Verified current state

- agent/active-task.md points to agent/tasks/M3-001.md with status READY_FOR_ARCHITECT_ASSESSMENT.
- main is at f2a93a6. Working tree is clean except for unrelated untracked files (build/, garbled filename).
- M2-001 is merged at c21ee48 (PR #5). All 8 CI jobs pass. Reviewer Iteration 3 APPROVED.
- M2 delivered: Ed25519 device identity (TBD-SEC-KEY-001 resolved), self-signed certs with 0600 key permissions, TLS 1.3-only mTLS, SPKI pin verification, SAS pairing, wire protocol framing (32-byte fixed prefix, CBOR headers), protocol state machine (HELLO through SESSION_RESULT), durable CHUNK_ACK, single-file transfer with CLI send/receive. TBD-LIMITS-001 M2 subset resolved (kMaxHeaderBytes=8192, kMaxPayloadBytes=131072, kMaxManifestBytes=16MiB, kMaxPathBytes=4096, kMaxFilesPerSession=10000 with M2 runtime enforcement of 1, kMaxConcurrentSessions=4).
- M1 delivered: Rabin CDC rabin-v1 frozen (EXP-CDC-001), SHA-256, canonical schema-1 CBOR manifests, versioned SQLite MetadataStore with WAL/FK, durable content-addressed blob store, byte-identical reconstruction, reconcile-after-failure, reference-counted GC.
- Pinned dependencies: OpenSSL 3.6.0, SQLite 3.51.2, Catch2 3.11.0, utf8proc 2.11.3, vcpkg baseline 74e6536215718009aae747d86d84b78376bf9e09.
- Schema 1 (schema/001_initial.sql) includes: schema_migrations, trusted_peers (DB-001), transfer_sessions (DB-002), transfer_files (DB-003), chunk_catalog (DB-004), file_chunk_refs (DB-005), session_chunks (DB-006), chunk_leases (DB-007).
- No new TBD blocks M3. M4 experiments (EXP-COMP-001, EXP-SCHED-001–006) and M5 retention defaults (TBD-OPS-RETENTION) remain at their documented gates.
- The M2 Architect plan was in this file. This plan replaces it.

## Schema migration analysis

**Decision: No schema migration required for M3.**

The existing schema version 1 already supports all M3 requirements:

1. **Multi-file sessions:** `transfer_files` (DB-003) supports multiple rows per transfer_id with per-file state, staging_path, final_path, and terminal_error_code. `file_chunk_refs` (DB-005) records ordered chunk references per file.

2. **Resume state persistence:** `transfer_sessions` (DB-002) has `state TEXT NOT NULL` without a restrictive CHECK constraint — the domain model's `Paused` state is representable. `session_chunks` (DB-006) is explicitly "the authoritative resume progress view" per the data docs, with per-chunk state (NEEDED/IN_FLIGHT/VERIFIED/FAILED). `manifest_cbor` preserves the immutable manifest bytes for resume validation.

3. **Delta/dedup:** `chunk_catalog` (DB-004) tracks global verified chunk state. `session_chunks` deduplicates within a session. Cross-transfer dedup is implicit: a chunk already VERIFIED in chunk_catalog from a prior transfer is never re-requested.

4. **Path reservation:** Enforceable at application level by querying `transfer_files` across active sessions for conflicting `(destination_root, relative_path)` pairs within the `accept_manifest` transaction. No structural change needed — with kMaxConcurrentSessions=4 and kMaxFilesPerSession=10000, a scan of active sessions is bounded and efficient.

5. **Per-file partial results:** `transfer_files.state` and `transfer_files.completed_at_ms` already support independent per-file completion.

6. **Retry budget:** `session_chunks.attempt_count` already exists.

**Performance indexes the Builder MAY add within schema version 1** (indexes are additive and don't require migration version bumps):
- `transfer_files(final_path)` filtered to active file states, for path reservation queries.
- `transfer_sessions(state)` for active session counting.

These are implementation-level choices within the Builder's discretion.

## Proposed architecture and ownership table

| Boundary | M3 owner | Component(s) | Key change from M2 | Depends on |
|---|---|---|---|---|
| Metadata repository | src/offline (MetadataStore) | IC-009 | Multi-file accept_manifest, load_resume, path conflict query, session pause/resume transitions, active session counting | Schema 1 (unchanged) |
| Protocol codec | src/protocol | IC-006 | Add RESUME_REQUEST/ACCEPT/REJECT encode/decode | M2 codec (extend) |
| Session state machine | src/session | IC-007 | Lift single-file enforcement, add resume transitions, per-file tracking, concurrent session rejection | M2 state machine (extend) |
| Delta/dedup engine | src/session + src/offline | IC-004/IC-008/IC-009 | Compute missing chunk set from verified store; cross-transfer and within-session dedup | M1 store, M2 session |
| Receiver orchestration | src/cli (receive) | ARCH-02/07/10 | Batch offer validation, per-file reconstruction loop, partial results, resume accept | M2 receiver (extend) |
| Sender orchestration | src/cli (send) | ARCH-02/03/10 | Multi-file selection/manifest, resume initiation | M2 sender (extend) |
| Concurrent coordination | src/session + src/cli | ARCH-02 | Session count enforcement, path reservation, conflict rejection | MetadataStore |
| Transport | src/transport | ARCH-06 | Unchanged — M3 uses the same single control + single data connection model | M2 transport (unchanged) |
| Identity and pairing | src/identity, src/pairing | ARCH-01 | Unchanged | M2 identity (unchanged) |

### Dependency direction (unchanged from M2)

```text
CLI / transport adapters
         ↓
session orchestration (send/receive)
         ↓
protocol state machine (IC-007, pure/deterministic)
         ↓
protocol codec (IC-006, framing/CBOR)
         ↓
identity / pairing / trust (IC-001, API-001)
         ↓
M1 offline engine (selection, chunking, manifest, store, reconstruct)
         ↓
support (Result, types, checked_math, clock, RAII)
```

## Delta and deduplication query strategy

### Missing-chunk computation

After the receiver accepts a manifest and persists the session graph (session, files, chunk references) in one transaction, it computes the exact missing-chunk set:

1. **Session-chunk population:** Insert unique chunk hashes from accepted `file_chunk_refs` into `session_chunks` with initial state derived from `chunk_catalog`:
   - If `chunk_catalog.state = 'VERIFIED'` for this hash → `session_chunks.state = 'VERIFIED'`
   - Otherwise → `session_chunks.state = 'NEEDED'`
   This runs within the same `accept_manifest` transaction, ensuring atomicity.

2. **Missing set query:** `SELECT chunk_hash FROM session_chunks WHERE transfer_id = ? AND state = 'NEEDED'`.

3. **TRANSFER_PLAN generation:** Page the missing hashes into one or more TRANSFER_PLAN messages. The first part carries the session_capability (32-byte CSPRNG, memory-only). `plan_final = true` on the last part.

### Cross-transfer deduplication

The `chunk_catalog` is global across all sessions. A chunk verified by session A is VERIFIED in the catalog. When session B's manifest references the same hash, `accept_manifest` finds it verified and marks the session_chunk as VERIFIED. Result: zero-payload transfer for unchanged content.

### Within-session deduplication

Multiple files in the same manifest may reference the same chunk hash. `session_chunks` has PRIMARY KEY `(transfer_id, chunk_hash)`, so a hash appears once per session regardless of how many files reference it. The chunk is transferred once; all file references resolve to the same verified blob.

### Verification flow

When a chunk is received and verified:
1. Install blob in content store (M1 `install_verified_chunk`)
2. Upsert chunk_catalog to VERIFIED
3. Update session_chunks state to VERIFIED
4. Send CHUNK_ACK

When all chunks for a file are VERIFIED (all file_chunk_refs resolve to VERIFIED session_chunks), the file is eligible for reconstruction.

### Resume missing-set recomputation

On resume, chunks in states `NEEDED`, `IN_FLIGHT`, or `FAILED` are re-categorized:
- `IN_FLIGHT` → check chunk_catalog: if VERIFIED, mark VERIFIED in session_chunks (crash after blob install but before session_chunk update); otherwise mark NEEDED
- `FAILED` → mark NEEDED (retry within budget; attempt_count preserved)
- `NEEDED` → remains NEEDED

The reconciled missing set is `SELECT chunk_hash FROM session_chunks WHERE transfer_id = ? AND state = 'NEEDED'`.

## Batch session lifecycle

### Offer validation (receiver)

When SESSION_OFFER arrives with multiple files:
1. Validate file_count ≤ negotiated kMaxFilesPerSession (M3 widens from M2's runtime 1 to full negotiated limit, up to absolute ceiling 10000)
2. Validate logical_bytes against available storage (bounded check)
3. Validate each file path: normalized, contained below destination root, no duplicates within the offer
4. Check path reservation conflicts: query active (non-terminal) sessions' accepted files for the same (destination_root, relative_path) — reject conflicting files
5. Check existing destination: without overwrite_requested, reject files that already exist at the final path
6. Present remaining valid files for operator approval

### Subset acceptance

The receiver MAY accept a subset of offered files. `SESSION_ACCEPT.accepted_file_ids` lists exactly the accepted files. Rejected files:
- Are marked `REJECTED` in transfer_files but retained for result reporting
- Do not acquire chunk references or trigger payload requests
- Produce per-file rejection reasons in the eventual result

### Per-file state tracking

Each file in transfer_files progresses independently through: `Pending → Transferring → Reconstructing → Verifying → Completed` (or to `Paused`, `Failed`, `Cancelled`).

A file becomes eligible for reconstruction when every chunk referenced by its file_chunk_refs resolves to a VERIFIED session_chunk. Files complete independently — a fast small file completes before a large file.

### Partial result semantics

- FILE_RESULT is sent per-file as each completes (or fails)
- Completed files are NEVER rolled back because another file fails
- SESSION_RESULT aggregates: overall state, per-state file counts, bytes transferred/reused
- Overall "Completed" requires ALL accepted files completed; otherwise "Partial" or "Failed"
- Exit status distinguishes completed, partial, paused/resumable, failed, and cancelled

## Resume protocol design

### State machine transitions

```text
                    ┌─── RESUME_REQUEST(transfer_id, manifest_digest) ───┐
                    │                                                     ↓
Sender:  kReady ────┤                                            Receiver: kReady
                    │                                                     │
                    │    ┌─────────────── verify ────────────────┐        │
                    │    │  peer_id match?                       │        │
                    │    │  transfer_id exists?                  │        │
                    │    │  manifest_digest match?               │        │
                    │    │  session state = PAUSED?              │        │
                    │    │  protocol compatible?                 │        │
                    │    └────────────────┬─────────────────────┘        │
                    │               pass / fail                          │
                    │              ↙         ↘                           │
                    │  RESUME_ACCEPT    RESUME_REJECT                    │
                    │  (new_cap,        (reason)                         │
                    │   missing_hashes)                                   │
                    ↓                                                     │
Sender:  kTransferring ◄───────────────────────────────────────────────┘
(continue from missing set)
```

### New state machine inputs and effects

**Inputs:**
- `ResumeRequest` — sender initiates resume after re-connecting
- `ResumeAccepted` — receiver response with new capability and missing set
- `ResumeRejected` — receiver response with reason

**Effects:**
- `EffResumeReceived` — notify application of resume request for processing
- `EffResumeResult` — resume accepted or rejected

**State transitions:**
- Sender: `kReady` → (send RESUME_REQUEST) → `kResumePending` → (receive RESUME_ACCEPT) → `kTransferring`
- Sender: `kResumePending` → (receive RESUME_REJECT) → `kError` or `kReady` (may start new session)
- Receiver: `kReady` → (receive RESUME_REQUEST) → `kResumePending` → (local decision) → send RESUME_ACCEPT/REJECT → `kTransferring` or `kReady`

### Capability rotation

- On resume, the receiver generates a NEW 32-byte CSPRNG session_capability
- The old capability is invalidated (memory-only; never persisted)
- RESUME_ACCEPT carries the new capability
- All subsequent DATA_BIND must use the new capability
- Constant-time comparison applies

### Resume rejection reasons

From API-009: `SESSION_NOT_FOUND`, `PEER_MISMATCH`, `MANIFEST_MISMATCH`, `SESSION_EXPIRED`, `SESSION_TERMINAL`, `PROTOCOL_INCOMPATIBLE`. Each is stable, non-sensitive, and actionable.

### Persistence for resume

No new persistence is required. The existing schema supports:
- `transfer_sessions.state = 'PAUSED'` with manifest_cbor preserved
- `session_chunks` tracks per-chunk verified/needed state
- `transfer_files` tracks per-file completion state
- Startup reconciliation (M1) transitions active sessions to PAUSED and reconciles chunk states

## Concurrent session coordination

### Session limit enforcement

- kMaxConcurrentSessions = 4 (absolute ceiling from TBD-LIMITS-001)
- Enforced at offer acceptance: count non-terminal sessions before accepting
- Exceeding the limit → SESSION_REJECT with reason `RECEIVER_BUSY`

### Path reservation mechanism

- Path reservation is established at offer acceptance time, within the `accept_manifest` transaction
- Before accepting files, the receiver queries all non-terminal sessions' `transfer_files` for conflicting `(destination_root, relative_path)` pairs
- If a conflict exists, the conflicting file is rejected with reason `DEST_RESERVED` — not the entire session
- Reservation is released when the file reaches a terminal state (Completed, Failed, Cancelled)
- v1 policy: later conflicting offer is rejected (no waiting/queuing)

### Fair bounded operation

- Concurrent sessions share the single TLS listener and store
- SQLite WAL mode permits concurrent reads; short write transactions minimize contention
- Chunk store blob operations are keyed by content hash; concurrent identical installs resolve via atomic rename (existing behavior from M1)

## Format, protocol, and data-flow boundaries

1. **Wire protocol is unchanged.** All M3-relevant messages (SESSION_OFFER, SESSION_ACCEPT, SESSION_REJECT, MANIFEST_BEGIN/PART/END, TRANSFER_PLAN, CHUNK_PUT, CHUNK_ACK, CHUNK_NACK, FILE_RESULT, SESSION_RESULT, RESUME_REQUEST, RESUME_ACCEPT, RESUME_REJECT, CANCEL) are defined in the approved protocol-major-1 contract (docs/06_contracts/06_01_wire_protocol.md). The plan interprets and constrains; it does not redesign the protocol.

2. **Manifest format is unchanged.** Schema-1 canonical CBOR with file_id ordering, path sorting, chunk ordinals. Multi-file manifests are the natural case.

3. **Resume requires same manifest.** RESUME_REQUEST carries transfer_id and manifest_digest. The receiver matches both against the PAUSED session. Any mismatch → RESUME_REJECT.

4. **Session capability rotation on resume.** The old capability is invalidated; the new one is delivered in RESUME_ACCEPT. No persistence of capabilities.

5. **kMaxFilesPerSession operational default raised from 1 to 10000.** The absolute ceiling (10000) is unchanged. M2 enforced 1 at runtime; M3 widens to the full negotiated limit. The limit is intersected via HELLO negotiation as established in M2.

6. **One control connection + one data connection.** M3 does not add parallel data connections (M4). The bounded pool size remains 1.

7. **Raw codec only.** M3 does not add compression (M4). The codec field in CHUNK_PUT remains "raw".

## Reviewable implementation slices and exact sequence

Each slice leaves CMake/CI and all prior tests passing, adds focused tests, and is independently inspectable.

### Slice 1 — Metadata store M3 operations

Extend MetadataStore (IC-009) with M3-specific domain operations:

- `accept_manifest(peer, destination, manifest, file_decisions)` — multi-file variant: insert session, all accepted files, file_chunk_refs, and populate session_chunks with initial state (VERIFIED for chunks already in catalog, NEEDED otherwise) in one transaction. Rejected files are recorded but acquire no chunk references.
- `load_resume_state(peer_id, transfer_id, manifest_digest)` — load session state, reconcile session_chunks (IN_FLIGHT→re-check catalog; FAILED→NEEDED within budget), return current missing hashes and per-file states.
- `query_path_conflicts(destination_root, candidate_paths, exclude_transfer_id)` — return conflicting paths from active sessions.
- `count_active_sessions()` — count non-terminal sessions for limit enforcement.
- `transition_session(id, expected_state, new_state, reason)` — CAS state transition.
- `mark_file_complete(transfer_id, file_id, state)` — per-file terminal state.

**Files:** `include/spoink/offline/offline.h` (extend MetadataStore), `src/offline/offline.cpp`, tests.
**Gate:** Multi-file acceptance round-trips correctly. Resume state load returns accurate missing set after simulated chunk receipts. Path conflict detection catches cross-session overlaps. Session counting is accurate. CAS transitions reject stale expected state.

### Slice 2 — Protocol codec — resume messages

Add encode/decode functions for the three resume messages:

- `encode_resume_request(ResumeRequestMsg)` / `decode_resume_request(bytes)`
- `encode_resume_accept(ResumeAcceptMsg)` / `decode_resume_accept(bytes)`
- `encode_resume_reject(ResumeRejectMsg)` / `decode_resume_reject(bytes)`

Message structs:
```cpp
struct ResumeRequestMsg {
  std::array<std::byte, 16> transfer_id{};
  std::array<std::byte, 32> manifest_digest{};
  std::array<std::byte, 32> sender_peer_id{};
};

struct ResumeAcceptMsg {
  std::array<std::byte, 16> transfer_id{};
  std::array<std::byte, 32> session_capability{};
  std::vector<std::uint32_t> accepted_file_states;  // per-file current state
  std::uint32_t plan_part{0};
  bool plan_final{true};
  std::vector<std::array<std::byte, 32>> missing_chunk_hashes;
};

struct ResumeRejectMsg {
  std::array<std::byte, 16> transfer_id{};
  std::string reason;  // SESSION_NOT_FOUND, PEER_MISMATCH, etc.
};
```

**Depends on:** M2 codec (extends).
**Files:** `include/spoink/protocol/codec.h`, `src/protocol/codec.cpp`, tests, fuzz corpus additions.
**Gate:** Round-trip encode/decode for all resume messages. Fuzz targets cover resume message decoders. Malformed resume messages rejected cleanly.

### Slice 3 — State machine — multi-file and resume extensions

Extend SessionStateMachine (IC-007):

- **Lift single-file enforcement:** Remove M2 runtime check that rejects file_count > 1 in SESSION_OFFER handling. The negotiated kMaxFilesPerSession limit is enforced instead.
- **Per-file tracking:** Add file completion counter. FILE_RESULT messages update per-file state. Reconstruct eligibility is determined by application layer, not the state machine.
- **Resume states:** Add `kResumePending` state. New transitions:
  - Sender: `kReady` → StartResume input → `kResumePending` (sends RESUME_REQUEST)
  - Sender: `kResumePending` → RESUME_ACCEPT received → `kTransferring` (emits EffResumeAccepted with new plan)
  - Sender: `kResumePending` → RESUME_REJECT received → `kError` (emits EffResumeRejected)
  - Receiver: `kReady` → RESUME_REQUEST received → `kResumePending` (emits EffResumeReceived)
  - Receiver: `kResumePending` → LocalResumeAccept input → sends RESUME_ACCEPT → `kTransferring`
  - Receiver: `kResumePending` → LocalResumeReject input → sends RESUME_REJECT → `kReady`
- **Concurrent session rejection:** When the application determines concurrent limit is reached, the state machine handles LocalReject with appropriate error.

New inputs:
```cpp
struct StartResume {
  support::PeerId peer_id;
  protocol::ResumeRequestMsg request;
};
struct LocalResumeAccept {
  protocol::ResumeAcceptMsg accept;
};
struct LocalResumeReject {
  protocol::ResumeRejectMsg reject;
};
```

New effects:
```cpp
struct EffResumeReceived {
  protocol::ResumeRequestMsg request;
};
struct EffResumeAccepted {
  protocol::ResumeAcceptMsg accept;
};
struct EffResumeRejected {
  protocol::ResumeRejectMsg reject;
};
```

**Depends on:** Slice 2 (resume message types).
**Files:** `include/spoink/session/state_machine.h`, `src/session/state_machine.cpp`, tests.
**Gate:** All M2 state transitions still pass. Multi-file SESSION_OFFER accepted with file_count > 1. Resume happy path: request → accept → transferring. Resume rejection: request → reject → error. Illegal resume sequence (e.g., resume in kTransferring) produces PROTOCOL_STATE. Deterministic for same input sequence.

### Slice 4 — Delta/dedup engine and receiver batch orchestration

Implement the receiver's multi-file transfer lifecycle:

- **Delta computation:** After accept_manifest, build TRANSFER_PLAN from session_chunks with state=NEEDED. Deduplicate: same hash across files produces one TRANSFER_PLAN entry. Cross-transfer dedup: chunks already VERIFIED in chunk_catalog are never requested.
- **Paged TRANSFER_PLAN:** If missing set exceeds a reasonable page size (e.g., negotiated limits), page into multiple TRANSFER_PLAN messages with plan_part/plan_final.
- **Multi-file offer validation:** Validate all file paths, check path reservations, check existing destinations, enforce kMaxFilesPerSession.
- **Per-file reconstruction:** As chunks arrive, track per-file completion. When all chunks for a file are verified, reconstruct and finalize that file. Send FILE_RESULT immediately.
- **Partial result semantics:** Completed files are never rolled back. If a file fails reconstruction, other files continue.
- **Path reservation:** Within accept_manifest transaction, query active sessions for conflicting paths. Reject conflicting files.
- **Active session counting:** Reject offers when kMaxConcurrentSessions is reached.

**Depends on:** Slices 1, 2, 3, M1 offline engine.
**Files:** `src/cli/main.cpp` (receiver path, significantly refactored), potentially extract receiver logic to `src/receive/receiver.h`/`.cpp`.
**Gate:** TEST-INT-002 (multi-file transfer), TEST-INT-003 (receiver rejects one path while others succeed), TEST-INT-007 (cross-transfer chunk reuse), TEST-E2E-003 (unchanged re-transfer sends zero payload; edited re-transfer sends exact missing).

### Slice 5 — Multi-file sender and resume initiation

Extend the sender for multi-file and resume:

- **Multi-file CLI:** `spoink send <receiver-address> <file-or-directory>...` accepts multiple paths. Directories are recursively enumerated (M1 `select_files`). Normalized relative paths form the manifest.
- **Multi-file manifest:** Build canonical manifest with multiple files sorted by path. Chunk and hash each file. Install chunks to local store for retrieval during send.
- **Resume detection and initiation:** If the sender has a record of a prior PAUSED session for the same peer and manifest_digest, offer to resume. Send RESUME_REQUEST instead of SESSION_OFFER.
- **Resume handling:** On RESUME_ACCEPT, receive new capability and missing chunk list. Continue sending only missing chunks. On RESUME_REJECT, fall back to new SESSION_OFFER.
- **Progress display:** Show per-file and overall progress for multi-file transfers.

**Depends on:** Slices 1–4, M1 offline engine.
**Files:** `src/cli/main.cpp` (sender path, refactored), potentially extract to `src/send/sender.h`/`.cpp`.
**Gate:** Multi-file send E2E (3+ files, mixed sizes). Resume handshake: connect → RESUME_REQUEST → RESUME_ACCEPT → continue. Resume rejection: connect → RESUME_REQUEST → RESUME_REJECT → new session. Directory recursive send.

### Slice 6 — Fault tolerance, resume recovery, and idempotent retry

Harden the resume and multi-file paths with fault injection:

- **Startup reconciliation extension:** Mark active sessions PAUSED on startup (extend M1 reconciliation). Reconcile session_chunks: IN_FLIGHT → re-check catalog → NEEDED or VERIFIED.
- **Resume after sender kill:** Sender crashes during transfer → restart → connect → RESUME_REQUEST → receiver loads PAUSED session, reconciles chunks → RESUME_ACCEPT with current missing set → transfer completes.
- **Resume after receiver kill:** Receiver crashes during transfer → reconcile on restart → sender reconnects → RESUME_REQUEST → reconcile → RESUME_ACCEPT → transfer completes.
- **Capability rotation verification:** Old capability rejected after resume; new capability works.
- **Idempotent chunk resubmission:** Duplicate CHUNK_PUT for already-verified hash returns ALREADY_PRESENT. Lost ACK → resubmit → one blob/one receipt.
- **Connection drop at multiple points:** Drop control/data connection at each transfer phase. Only unacknowledged work retries. Retry budgets count across reconnections.
- **Partial multi-file failure:** Kill during multi-file transfer. Completed files survive. Resume completes remaining files.

**Depends on:** Slices 1–5.
**Files:** Fault injection tests, resume integration tests.
**Gate:** TEST-FAULT-001 (connection drop + resume), TEST-FAULT-005 (lost ACK → idempotent retry), TEST-E2E-005 (kill sender/receiver → resume to identical outputs).

### Slice 7 — Integration, E2E, and M3 closure

Bring everything together for acceptance:

- **Multi-file E2E:** Transfer 3+ files of mixed sizes. All SHA-256 verified. Directory recursive transfer.
- **Unchanged re-transfer:** Send same files again. Receiver requests zero chunks. Zero payload bytes transferred.
- **Edited re-transfer:** Modify one file, resend. Receiver requests only changed chunks. Unchanged file chunks reused.
- **Concurrent destination conflict:** Two sessions target the same path. Second is rejected deterministically.
- **Partial batch failure:** Inject file-level failure (e.g., staging write error). Completed files survive. Per-file status accurate.
- **Resume after sender kill:** TEST-E2E-005.
- **Resume after receiver kill:** TEST-E2E-005.
- **Concurrent session limit:** Attempt session when kMaxConcurrentSessions reached. Rejected with RECEIVER_BUSY.
- **Golden fixtures:** Extend protocol-major-1 golden frames with RESUME_REQUEST, RESUME_ACCEPT, RESUME_REJECT. Verify cross-build.
- **Documentation updates:** Trace actual error codes/state transitions, schema/query/index evidence, CLI multi-file/resume examples.
- **Update traceability, risks, readiness, and consistency review docs.**
- **M3 Builder report in agent/builder/implementation-report.md.**

**Depends on:** Slices 1–6.
**Files:** E2E tests, integration tests, documentation, golden fixtures, builder report.
**Gate:** All M3 acceptance evidence items 1–7 from agent/tasks/M3-001.md. Required tests: TEST-INT-002, TEST-INT-003, TEST-INT-006, TEST-INT-007, TEST-FAULT-001, TEST-FAULT-005, TEST-E2E-002, TEST-E2E-003, TEST-E2E-005. Independent Reviewer PASS required for item 8.

## Files expected to change

- **Source (extend):** `include/spoink/offline/offline.h` and `src/offline/offline.cpp` (MetadataStore M3 operations), `include/spoink/protocol/codec.h` and `src/protocol/codec.cpp` (resume messages), `include/spoink/session/state_machine.h` and `src/session/state_machine.cpp` (multi-file, resume, concurrent), `src/cli/main.cpp` (multi-file CLI, resume orchestration).
- **Source (new, optional):** Builder MAY extract sender/receiver orchestration to `include/spoink/send/sender.h`, `src/send/sender.cpp`, `include/spoink/receive/receiver.h`, `src/receive/receiver.cpp` for maintainability. This is an implementation choice within boundaries.
- **Build:** `CMakeLists.txt` (new targets if sender/receiver extracted, new test targets).
- **Schema:** No migration. Builder MAY add indexes within schema 1.
- **Tests (new):** `tests/unit/` (metadata M3 operations, resume codec, state machine resume/batch), `tests/integration/` (multi-file, dedup, resume, concurrent), `tests/e2e/` (full multi-file, resume, partial failure), `tests/fault/` (resume boundaries, idempotent retry), `tests/fuzz/` (resume message decoders).
- **Tests (extend):** `tests/fixtures/` (golden resume frames).
- **Documentation:** `docs/24_consistency_review.md`, `docs/25_implementation_readiness_review.md`.
- **Handoff:** `agent/builder/implementation-report.md` (M3-001), `agent/active-task.md`.

## Compatibility, migration, security, and failure considerations

### Compatibility

- Protocol major 1 and all M2-established frame/parser ceilings remain unchanged. M3 adds no new message types — RESUME_REQUEST (0x27), RESUME_ACCEPT (0x28), RESUME_REJECT (0x29) are already registered in the protocol-major-1 message registry.
- Schema version 1 is unchanged. No migration, no rollback concerns.
- kMaxFilesPerSession operational default changes from 1 (M2) to 10000 (M3). The absolute ceiling is unchanged. This is a configuration change, not a protocol change.
- Golden frame fixtures extended with resume messages.

### Security

- Resume requires the SAME pinned peer identity. Peer mismatch → RESUME_REJECT with PEER_MISMATCH. No state leakage to wrong peer.
- Capability rotation on resume: old capability invalidated, new 32-byte CSPRNG generated. Constant-time comparison.
- Path reservation prevents cross-session finalization conflicts (defense against confused-deputy with concurrent sessions from the same peer).
- Resume never trusts sender-reported progress. Receiver reconciles from its own durable state.
- Multi-file path validation: all paths normalized, contained below destination root, no duplicates, no traversal.

### Failure

- Sender or receiver crash → startup reconciliation → sessions marked PAUSED → resume available.
- Completed files in a batch are never rolled back.
- Partial failure leaves accurate per-file status.
- Resume budget: attempt_count in session_chunks tracks retries across reconnections. Persistent retry exhaustion → FILE/SESSION_RESULT with error.
- Connection drop during resume handshake → sender retries resume from scratch (new RESUME_REQUEST).
- Corrupt/missing chunks after crash → reconciliation quarantines/invalidates → resume re-requests affected chunks.

### What M3 does NOT do

- No compression beyond raw (M4)
- No parallel data connections (M4) — one data connection per session
- No adaptive scheduling (M4) — static single-connection pipeline
- No retention defaults or GC policy changes (M5, TBD-OPS-RETENTION)
- No telemetry dashboard, benchmark claims, or packaging (M5)
- No LAN discovery, NAT traversal, relay, or GUI

## Acceptance and verification required

The Reviewer must independently verify M3 task acceptance against the actual branch diff, tests, docs, and CI. At minimum, these evidence items from agent/tasks/M3-001.md:

1. Multi-file and directory transfers complete with all files byte-identical and SHA-256 verified.
2. Unchanged re-transfer sends zero chunk payload (receiver requests nothing already verified).
3. Edited re-transfer sends exact missing hashes only (chunks modified/added since last transfer).
4. Sender kill during transfer → restart → resume completes without retransmitting durably ACKed chunks.
5. Receiver kill during transfer → restart → resume completes without retransmitting durably ACKed chunks.
6. Concurrent destination conflict is deterministic (later offer rejected).
7. Partial batch failure leaves completed files intact; per-file status is accurate.

Required tests: TEST-INT-002, TEST-INT-003, TEST-INT-006, TEST-INT-007, TEST-FAULT-001, TEST-FAULT-005, TEST-E2E-002, TEST-E2E-003, TEST-E2E-005, plus compatibility/migration fixtures.

Additionally verify:
- M0, M1, and M2 tests remain green (no regression).
- ASan/UBSan clean on all new code.
- clang-tidy clean on all new code.
- Resume golden frames frozen and cross-build verified.
- No schema migration (verify schema version still 1).
- kMaxFilesPerSession widened correctly and negotiated via HELLO.

## Explicit assumptions

- A1, verified authority: agent/tasks/M3-001.md and the approved docs are authoritative. The external roadmap is only input evidence.
- A2, schema sufficiency: Schema version 1 as delivered by M1 supports all M3 requirements. If the Builder discovers a structural limitation, stop and present evidence with options, marked HUMAN_DECISION_REQUIRED.
- A3, one data connection: M3 uses exactly one control connection and one data connection per session, same as M2. Connection pooling (>1 data connection) belongs to M4.
- A4, raw codec only: M3 sends chunks as raw uncompressed bytes, same as M2. Compression negotiation belongs to M4.
- A5, resume within retention: Resume is available while the session remains in PAUSED state within retention policy. Expired sessions are not resumable. Retention defaults are TBD-OPS-RETENTION (M5).
- A6, single-process receiver: M3 assumes a single receiver process (single-instance lock via StateRootLock). Multi-process receivers are not in scope.
- A7, test isolation: M3 tests use loopback TLS connections on ephemeral ports. No external network access is required.
- A8, filesystem: M3 targets the documented Linux local-filesystem semantics, same as M1/M2.

## Instructions and boundaries for the Builder

Implement the 7 slices in order, with focused verification and reviewable checkpoints. Select routine library APIs, private class layout, test harness form, and implementation choices within these boundaries:

1. **No schema migration.** Schema version 1 is sufficient. You MAY add indexes within schema 1 for query performance. If you discover the schema is insufficient, stop and escalate with evidence.

2. **Reuse M1/M2 interfaces.** Selection (IC-002), chunking (IC-003), manifest (IC-004), store (IC-008), metadata (IC-009), reconstruction (IC-011), identity (IC-001), pairing (API-001), framing (IC-006), transport (ARCH-06) are consumed through their existing interfaces. Extend MetadataStore; do not fork or duplicate.

3. **Protocol state machine remains pure.** IC-007 must remain testable without sockets or filesystems. Resume transitions follow the same effect/command pattern as M2. Add new inputs and effects as specified.

4. **Resume never trusts sender.** The receiver is authoritative. Resume loads receiver durable state, reconciles from chunk_catalog and session_chunks, and computes the missing set independently. No sender-reported progress is trusted.

5. **Capability rotation is mandatory on resume.** Generate a new 32-byte CSPRNG session_capability on every RESUME_ACCEPT. The old capability is invalidated. Constant-time comparison.

6. **Path reservation within accept_manifest transaction.** Path conflict checks and file acceptance happen in the same SQLite transaction as session/file/reference insertion. No TOCTOU gap.

7. **kMaxFilesPerSession raised to negotiated limit.** Remove M2's runtime enforcement of 1. The negotiated limit (up to absolute ceiling 10000) applies. Validate in SESSION_OFFER handling.

8. **Partial results are the correct behavior.** Completed files are never rolled back. Per-file FILE_RESULT is mandatory. SESSION_RESULT accurately reflects per-state file counts.

9. **Raw codec only.** The codec field in CHUNK_PUT is always "raw" in M3. Do not implement compression negotiation or encode/decode.

10. **One data connection.** M3 uses exactly one data connection per session. Do not implement connection pooling or multi-connection scheduling.

11. **Fuzz all new parsers.** Resume message decoders require fuzz targets with sanitizers. Extend existing fuzz corpus.

12. **Golden resume frames.** Freeze representative RESUME_REQUEST, RESUME_ACCEPT, RESUME_REJECT frames and verify cross-build.

13. **Preserve M0/M1/M2 audit history.** Do not alter agent/task.md, agent/tasks/M1-001.md, agent/tasks/M2-001.md, agent/builder/implementation-report.md (M2 content), or agent/reviewer/review.md (M2 content). Write the M3-001 Builder report in agent/builder/implementation-report.md by replacing the M2 content.

14. **Escalate conflicts.** If you discover a conflict between this plan and an accepted ADR, product requirement, or wire contract, stop and present evidence to the Owner with exact options and trade-offs, marked HUMAN_DECISION_REQUIRED.
