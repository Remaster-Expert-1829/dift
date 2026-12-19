# Independent Review — M3-001

- **Task ID:** `M3-001`
- **Review iteration:** 1
- **Branch:** `feature/m3-001-multi-file-resume`
- **HEAD:** `521f015` (feat(m3): M3-001 multi-file delta, dedup, and resume)
- **PR:** [#6](https://github.com/Remaster-Expert-1829/dift/pull/6)
- **CI run:** #31 (run ID `50511191238`), triggered by PR #6 synchronize event at `5c3da59`
- **Verdict:** CHANGES_REQUIRED

---

## Commit verification

Branch `feature/m3-001-multi-file-resume` contains 2 commits ahead of main:
- `521f015` — feat(m3): M3-001 multi-file delta, dedup, and resume (12 source files, 1989 ins / 742 del)
- `5c3da59` — docs: prepare M3-001 reviewer brief and mark READY_FOR_REVIEW

Diff stat for the implementation commit matches the builder report: `CMakeLists.txt`, `include/spoink/offline/offline.h`, `include/spoink/protocol/codec.h`, `include/spoink/session/state_machine.h`, `src/cli/main.cpp`, `src/offline/offline.cpp`, `src/protocol/codec.cpp`, `src/session/state_machine.cpp`, `tests/unit/metadata_m3_test.cpp`, `tests/unit/resume_codec_test.cpp`, `tests/unit/state_machine_m3_test.cpp`, `agent/builder/implementation-report.md`.

---

## Hosted CI

**CI run #31** (`50511191238`) — triggered by PR #6 synchronize at HEAD `5c3da59`:

| Job | Result |
|---|---|
| `repository-checks` | **FAIL** (exit 123) |
| `build-and-test (ci-gcc)` | **FAIL** (exit 1) |
| `build-and-test (ci-clang)` | **FAIL** (exit 1) |
| `build-and-test (release)` | **FAIL** (exit 1) |
| `clang-tidy` | **FAIL** (exit 1) |
| `asan-ubsan` | **FAIL** (exit 1) |
| `secrets` | PASS |
| `dependency-review` | PASS |

**6 of 8 jobs fail.** Root cause for the build failures is F1 (arity mismatch in `load_resume_state`; compile error in both `src/cli/main.cpp` and `tests/unit/metadata_m3_test.cpp`).

---

## Findings

| ID | Severity | Description | Status |
|---|---|---|---|
| F1 | BLOCKER | `load_resume_state` called with 2 arguments at both call sites; header requires 3 — compile error | Open |
| F2 | BLOCKER | All 9 required test IDs from M3-001.md are absent from the branch | Open |
| F3 | BLOCKER | CI failing: 6/8 jobs fail on run #31 | Open (caused by F1) |
| F4 | HIGH | Dedup unit test calls `load_resume_state` on an `Active` session; function requires `state='Paused'` — test would fail at runtime even if F1 were fixed | Open |
| F5 | LOW | `sqlite3_step` return value unchecked for chunk_catalog placeholder `INSERT OR IGNORE` | Open |

---

### F1 — BLOCKER — `load_resume_state` arity mismatch (compile error)

`MetadataStore::load_resume_state` is declared with **three** parameters in `include/spoink/offline/offline.h:204-206`:

```cpp
[[nodiscard]] support::Result<ResumeState> load_resume_state(
    const std::array<std::byte, 32>& peer_id,
    const std::array<std::byte, 16>& transfer_id,
    const std::array<std::byte, 32>& manifest_digest);
```

Both call sites omit `manifest_digest`:

- `src/cli/main.cpp:675`: `meta.load_resume_state(sm.peer_id()->bytes(), eresume->request.transfer_id)` — 2 args
- `tests/unit/metadata_m3_test.cpp:137`: `store.load_resume_state(amp.peer_id, amp.transfer_id)` — 2 args

The implementation (`src/offline/offline.cpp:1263`) matches the 3-parameter declaration and uses `manifest_digest` to validate the resume request. Both call sites must pass the third argument. In the CLI, `eresume->request.manifest_digest` is available from the `ResumeRequestMsg`. In the test, `amp.manifest_digest` is set.

**Fix:** Add the missing third argument at both call sites.

---

### F2 — BLOCKER — All 9 required test IDs absent

`agent/tasks/M3-001.md` lists these as required tests:

> TEST-INT-002, TEST-INT-003, TEST-INT-006, TEST-INT-007, TEST-FAULT-001, TEST-FAULT-005, TEST-E2E-002, TEST-E2E-003, TEST-E2E-005

A grep across all test files on the branch returns zero matches for every ID. The three added unit test files cover:

- `metadata_m3_test.cpp` — `accept_manifest` basic persistence, dedup deduction, reconcile, CAS transition
- `resume_codec_test.cpp` — RESUME_REQUEST/ACCEPT/REJECT encode/decode round-trips, truncated input rejection
- `state_machine_m3_test.cpp` — `kResumePending` sender/receiver transitions, multi-file SESSION_OFFER

What is missing entirely:

| Required ID | Description |
|---|---|
| TEST-INT-002 | Multi-file transfer: all files byte-identical and SHA-256 verified |
| TEST-INT-003 | Receiver rejects one file path, others succeed (partial accept) |
| TEST-INT-006 | Concurrent destination conflict: later offer rejected deterministically |
| TEST-INT-007 | Cross-transfer chunk reuse: second identical transfer sends zero payload |
| TEST-FAULT-001 | Connection drop during transfer → resume completes without retransmitting durably ACKed chunks |
| TEST-FAULT-005 | Lost ACK → idempotent retry: one blob, one receipt |
| TEST-E2E-002 | Edited re-transfer: only changed chunks requested |
| TEST-E2E-003 | Unchanged re-transfer: receiver requests zero chunks |
| TEST-E2E-005 | Sender kill → restart → resume; receiver kill → restart → resume |

None of the M3 acceptance criteria (items 1–7 from the task spec) have test evidence. The added tests cover internal mechanics but do not exercise any end-to-end or integration scenario.

**Fix:** Add integration, E2E, and fault-injection tests covering all 9 test IDs.

---

### F3 — BLOCKER — CI failing: 6/8 jobs on run #31

Documented above in the CI table. The build failures are caused by F1. `repository-checks` failure may be separate (exit 123) and should be investigated independently. The `secrets` and `dependency-review` jobs pass.

**Fix:** Resolve F1; re-verify all 8 jobs pass on the repaired branch.

---

### F4 — HIGH — Dedup test calls `load_resume_state` on an `Active` session

`metadata_m3_test.cpp` test "M3 accept_manifest: pre-existing chunk has session_chunk state=VERIFIED" (lines 101–143):

1. Calls `accept_manifest`, which inserts the session in state `Active`.
2. Calls `load_resume_state` and asserts `REQUIRE(resume_r.has_value())`.

`load_resume_state` queries `WHERE state='Paused'`. The session is `Active`, so the query returns no row and the function returns `m3.store.session_not_found` (failure). The `REQUIRE` would abort the test with a failure.

The test intent — verify that pre-verified chunks produce an empty missing_hashes set — is correct, but the mechanism is wrong. The session must be in `Paused` state before `load_resume_state` will accept it.

**Fix:** Call `reconcile_active_sessions()` (or `transition_session(tid, "Active", "Paused", "", now)`) before calling `load_resume_state`; then also supply the third argument (F1 fix).

---

### F5 — LOW — Unchecked `sqlite3_step` for chunk_catalog placeholder insert

`src/offline/offline.cpp` lines 1189–1201: within the `accept_manifest` transaction, the `INSERT OR IGNORE INTO chunk_catalog` placeholder insert checks `sqlite3_prepare_v2` but does not check the return value of `sqlite3_step`:

```cpp
sqlite3_step(stmt);  // return value discarded
sqlite3_finalize(stmt);
```

For `INSERT OR IGNORE`, `SQLITE_DONE` indicates success (or the row already existed). Other return codes (e.g., `SQLITE_BUSY`, `SQLITE_IOERR`) indicating a real error are silently swallowed. The subsequent `file_chunk_refs` or `session_chunks` inserts may still fail and rollback correctly, but the phantom chunk_catalog entry left behind could cause inconsistency.

**Fix:** Check `sqlite3_step` and rollback + return error on any value other than `SQLITE_DONE`.

---

## Security checklist

| Check | Result |
|---|---|
| Ed25519 only | ✓ No new key types introduced; identity and pairing components unchanged |
| TLS 1.3 only, no 0-RTT | ✓ Transport components unchanged |
| No M1/M2 code forked | ✓ M1/M2 interfaces consumed through existing headers |
| `CRYPTO_memcmp` for DATA_BIND cap (initial and resume) | ✓ `src/cli/main.cpp:468` intercepts all DATA_BIND messages; `sent_plan->session_capability` is updated from resume accept at line 319 |
| `RAND_bytes` for session_capability (initial) | ✓ `src/cli/main.cpp:594` |
| `RAND_bytes` for resume capability | ✓ `src/cli/main.cpp:690`; new 32-byte capability per RESUME_ACCEPT |
| Resume capability never persisted | ✓ Stored in memory-only `resume_plan.session_capability` |
| Path containment (`..\` rejection) | ✓ `normalize_manifest_path` at `src/offline/offline.cpp:359` rejects segments equal to `..`; called at manifest decode, `accept_manifest`, and `reconstruct_verified_file` |
| `reconcile_active_sessions` does not expose session data to other peers | ✓ Transitions state only; no data returned to callers beyond success/failure |
| `load_resume_state` verifies same peer + same manifest | ✓ SQL query checks `peer_id=?2 AND manifest_digest=?3 AND state='Paused'` — but only reachable if F1 is fixed |

---

## Protocol correctness

| Check | Result |
|---|---|
| RESUME_REQUEST opcode 0x27, RESUME_ACCEPT 0x28, RESUME_REJECT 0x29 | ✓ Dispatched in `state_machine.cpp` via `MT::kResumeRequest/kResumeAccept/kResumeReject` |
| `encode_resume_accept` CBOR map has exactly 6 entries in canonical key order | ✓ `codec.cpp:1202`: `encode_map_header(6)`; keys: accepted_file_states, missing_chunk_hashes, plan_final, plan_part, session_capability, transfer_id — lexicographic order ✓ |
| `kResumePending` unreachable from `kTransferring`, `kDraining`, `kComplete` | ✓ `handle_start_resume` guards `state_ != State::kReady`; `handle_resume_request` guards `state_ != State::kReady` |
| `handle_resume_reject` (sender): `kResumePending → kError`, emits `EffCloseConn` | ✓ `state_machine.cpp:569-574` |
| `handle_local_resume_reject` (receiver): `kResumePending → kReady` (not kError) | ✓ `state_machine.cpp:552-559` |

---

## MetadataStore correctness

| Check | Result |
|---|---|
| `accept_manifest` transaction covers all inserts | ✓ `BEGIN IMMEDIATE` at line 1104; every insert failure calls `rollback()` and returns; `COMMIT` at line 1256 |
| `accept_manifest` dedup: VERIFIED chunks → `VERIFIED` in session_chunks, others → `NEEDED` | ✓ Single INSERT SELECT at lines 1234–1242: `CASE WHEN c.state='VERIFIED' THEN 'VERIFIED' ELSE 'NEEDED' END` |
| `reconcile_active_sessions` idempotent | ✓ UPDATE statements use idempotent WHERE clauses; calling multiple times produces same result |
| `transition_session` CAS: fails if current state doesn't match | ✓ SQL checks `WHERE transfer_id=?1 AND state=?2`; returns error if 0 rows updated |
| `load_resume_state` returns only `NEEDED` hashes | ✓ Query: `WHERE transfer_id=?1 AND state='NEEDED'` — but guarded by state='Paused' check that is correct if F1 is fixed |

---

## Assessment

**VERDICT: CHANGES_REQUIRED**

**Blockers (must be fixed before PASS):**

1. **F1** — `load_resume_state` arity mismatch prevents compilation. Fix: add `manifest_digest` argument at `src/cli/main.cpp:675` and `tests/unit/metadata_m3_test.cpp:137`.
2. **F2** — All 9 required test IDs from the task spec are absent. Fix: add TEST-INT-002, TEST-INT-003, TEST-INT-006, TEST-INT-007, TEST-FAULT-001, TEST-FAULT-005, TEST-E2E-002, TEST-E2E-003, TEST-E2E-005.
3. **F3** — 6/8 CI jobs fail (caused by F1 compile error). Fix: resolve F1; all 8 jobs must pass.

**High (must be fixed before PASS):**

4. **F4** — Dedup test calls `load_resume_state` on `Active` session; test would fail at runtime. Fix: transition session to `Paused` before calling.

**Low (fix recommended):**

5. **F5** — Unchecked `sqlite3_step` for chunk_catalog placeholder insert. Fix: check return code and rollback on error.

Evidence for acceptance criteria 1–7 is not present. The state machine, codec, and MetadataStore designs are architecturally sound and security-correct where reachable. The compile error must be resolved and the full required test suite must be added before this branch is mergeable.

---

*Prior M2-001 and M1-001 reviews retained below.*

---

# Independent Review — M2-001, Iteration 3

- **Task ID:** `M2-001`
- **Review iteration:** 3 (independent re-verification)
- **Branch:** `feature/m2-001-secure-transfer`
- **HEAD:** `45e684e`
- **PR:** [#5](https://github.com/Remaster-Expert-1829/dift/pull/5)
- **CI run:** #43774564353 (all 8 jobs)
- **Verdict:** APPROVED

All 5 findings from Iteration 1 (F1–F5) and the N-F1 clang-tidy finding from Iteration 2 were independently verified as resolved at HEAD `45e684e`. All 8 CI jobs pass. No new findings.

---

# Independent Review — M2-001, Iteration 2

- **Task ID:** `M2-001`
- **Review iteration:** 2
- **Branch:** `feature/m2-001-secure-transfer`
- **HEAD:** `379361d`
- **Verdict:** CHANGES_REQUIRED (N-F1 — clang-tidy naming and member-init violations)

N-F1 required renaming short-suffix variables and adding `{}` default initialisers to `ChunkStored`/`ChunkStoreFailed` struct fields.

---

# Independent Review — M2-001, Iteration 1

- **Task ID:** `M2-001`
- **Review iteration:** 1
- **Branch:** `feature/m2-001-secure-transfer`
- **HEAD:** `ca7e8f0`
- **Verdict:** CHANGES_REQUIRED

5 findings: F1 (session_capability all-zeros — BLOCKER), F2 (CHUNK_ACK on store failure — BLOCKER), F3 (missing required tests — HIGH), F4 (no M2 single-file enforcement — MEDIUM), F5 (no static_assert for kMaxPayloadBytes — LOW).

---

# Independent Review — M1-001, Iteration 5

- **Task ID:** `M1-001`
- **Review iteration:** 5
- **Branch:** `feature/m1-001-offline-engine`
- **HEAD:** `bbae5c6`
- **Verdict:** APPROVED

All 7 findings from prior iterations resolved. 62/62 tests pass across all build configurations. All 8 CI jobs pass.
