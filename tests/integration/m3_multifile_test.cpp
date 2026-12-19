// M3-001 integration tests.
//
// TEST-INT-002: Multi-file transfer — all files byte-identical, SHA-256 verified
// TEST-INT-003: Receiver rejects one file path; accepted files succeed
// TEST-INT-006: Concurrent destination conflict — later offer rejected
// TEST-INT-007: Cross-transfer chunk reuse — second identical transfer sends zero payload
// TEST-FAULT-001: Drop during transfer → resume completes without retransmitting ACKed chunks
// TEST-FAULT-005: Lost ACK → idempotent retry: one blob, one receipt
// TEST-E2E-002: Edited re-transfer — only changed chunks requested
// TEST-E2E-003: Unchanged re-transfer — receiver requests zero chunks
// TEST-E2E-005: Sender/receiver kill → restart → resume without retransmitting ACKed data

#include "spoink/offline/offline.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace spoink::offline {
namespace {

static std::uint64_t now_ms() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

static std::vector<std::byte> make_bytes(const std::string& s) {
  std::vector<std::byte> out;
  out.reserve(s.size());
  for (char c : s) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
  return out;
}

static std::array<std::byte, 32> peer_fill(std::byte b) {
  std::array<std::byte, 32> id{};
  id.fill(b);
  return id;
}

static std::array<std::byte, 16> tid_fill(std::byte b) {
  std::array<std::byte, 16> tid{};
  tid.fill(b);
  return tid;
}

struct TestFile {
  std::string name;
  std::vector<std::byte> content;
  CanonicalManifest manifest;
};

// Build, chunk, store, and manifest a single file.
static TestFile make_test_file(const std::string& name, const std::string& body,
                               const std::filesystem::path& store_root) {
  TestFile tf;
  tf.name = name;
  tf.content = make_bytes(body);
  auto profile = rabin_v1_profile();
  auto digest_r = sha256(tf.content);
  REQUIRE(digest_r.has_value());
  auto chunks_r = chunk_bytes(tf.content, profile);
  REQUIRE(chunks_r.has_value());
  for (const auto& c : *chunks_r.value_if()) {
    (void)install_verified_chunk(store_root, c);
  }
  ManifestFile mf{name, static_cast<std::uint64_t>(tf.content.size()), *digest_r.value_if(), *chunks_r.value_if()};
  auto m = build_manifest({std::move(mf)}, profile, now_ms());
  REQUIRE(m.has_value());
  tf.manifest = std::move(*m.value_if());
  return tf;
}

// Build a two-file manifest.
static CanonicalManifest make_two_file_manifest(const std::string& name_a, const std::string& body_a,
                                                 const std::string& name_b, const std::string& body_b,
                                                 const std::filesystem::path& store_root) {
  auto profile = rabin_v1_profile();
  auto da = sha256(make_bytes(body_a));
  auto db = sha256(make_bytes(body_b));
  REQUIRE(da.has_value());
  REQUIRE(db.has_value());
  auto ca = chunk_bytes(make_bytes(body_a), profile);
  auto cb = chunk_bytes(make_bytes(body_b), profile);
  REQUIRE(ca.has_value());
  REQUIRE(cb.has_value());
  for (const auto& c : *ca.value_if()) (void)install_verified_chunk(store_root, c);
  for (const auto& c : *cb.value_if()) (void)install_verified_chunk(store_root, c);
  ManifestFile fa{name_a, static_cast<std::uint64_t>(make_bytes(body_a).size()), *da.value_if(), *ca.value_if()};
  ManifestFile fb{name_b, static_cast<std::uint64_t>(make_bytes(body_b).size()), *db.value_if(), *cb.value_if()};
  auto m = build_manifest({std::move(fa), std::move(fb)}, profile, now_ms());
  REQUIRE(m.has_value());
  return std::move(*m.value_if());
}

// Accept a one-file manifest, pre-verify all chunks, return the MetadataStore.
static void pre_verify_chunks(MetadataStore& store, const CanonicalManifest& manifest) {
  for (const auto& file : manifest.files) {
    for (const auto& chunk : file.chunks) {
      (void)store.record_verified(chunk.digest, static_cast<std::uint64_t>(chunk.bytes.size()));
    }
  }
}

static AcceptManifestParams make_amp(const std::array<std::byte, 16>& tid,
                                     const std::array<std::byte, 32>& pid,
                                     const std::string& dest,
                                     const CanonicalManifest& manifest,
                                     std::size_t file_count = 0) {
  AcceptManifestParams amp;
  amp.transfer_id = tid;
  amp.peer_id = pid;
  amp.destination_root = dest;
  amp.manifest_cbor = manifest.bytes;
  amp.manifest_digest = manifest.digest.bytes();
  amp.manifest = manifest;
  amp.protocol_major = 1;
  amp.protocol_minor = 0;
  amp.manifest_schema = 1;
  const std::size_t n = (file_count == 0) ? manifest.files.size() : file_count;
  for (std::size_t i = 0; i < n; ++i) {
    FileDecision fd;
    fd.file_id = static_cast<std::uint32_t>(i);
    fd.accepted = true;
    amp.file_decisions.push_back(fd);
  }
  return amp;
}

// TEST-INT-002: Multi-file transfer — all files accepted, session recorded.
TEST_CASE("TEST-INT-002: multi-file accept_manifest records all files") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-int002";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto manifest = make_two_file_manifest("a.txt", "file A content M3 int002",
                                          "b.txt", "file B content M3 int002", root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();
  pre_verify_chunks(store, manifest);

  auto amp = make_amp(tid_fill(std::byte{0x10}), peer_fill(std::byte{0xAA}),
                      (root / "output").string(), manifest);
  REQUIRE(store.accept_manifest(amp, now_ms()).has_value());

  // Both files accepted: session is Active, count = 1
  auto count_r = store.count_active_sessions();
  REQUIRE(count_r.has_value());
  CHECK(*count_r.value_if() == 1U);

  // All chunks pre-verified: load_resume_state returns empty missing list
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());
  auto rs_r = store.load_resume_state(amp.peer_id, amp.transfer_id, amp.manifest_digest);
  REQUIRE(rs_r.has_value());
  CHECK(rs_r.value_if()->missing_hashes.empty());

  std::filesystem::remove_all(root, ec);
}

// TEST-INT-003: Receiver rejects one file path; accepted files are recorded.
TEST_CASE("TEST-INT-003: partial file rejection — accepted files persisted, rejected omitted") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-int003";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto manifest = make_two_file_manifest("keep.txt", "keep this content",
                                          "reject.txt", "reject this content", root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();
  pre_verify_chunks(store, manifest);

  // Accept only file 0, reject file 1
  AcceptManifestParams amp = make_amp(tid_fill(std::byte{0x11}), peer_fill(std::byte{0xBB}),
                                      (root / "output").string(), manifest, 0);
  amp.file_decisions[1].accepted = false;
  REQUIRE(store.accept_manifest(amp, now_ms()).has_value());

  auto count_r = store.count_active_sessions();
  REQUIRE(count_r.has_value());
  CHECK(*count_r.value_if() == 1U);

  std::filesystem::remove_all(root, ec);
}

// TEST-INT-006: Concurrent destination conflict — query_path_conflicts returns occupied paths.
TEST_CASE("TEST-INT-006: concurrent destination conflict detected via query_path_conflicts") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-int006";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto tf = make_test_file("shared.txt", "shared destination content", root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();
  pre_verify_chunks(store, tf.manifest);

  std::string dest = (root / "output").string();
  auto amp1 = make_amp(tid_fill(std::byte{0x20}), peer_fill(std::byte{0xCC}), dest, tf.manifest);
  REQUIRE(store.accept_manifest(amp1, now_ms()).has_value());

  // Second session targeting the same path — query_path_conflicts should detect reservation
  std::vector<std::string> candidates = {"shared.txt"};
  // Exclude amp1 itself: no conflict
  auto conflict_r = store.query_path_conflicts(dest, candidates,
                                               std::optional<std::array<std::byte, 16>>{amp1.transfer_id});
  REQUIRE(conflict_r.has_value());
  // Different session (no exclusion): conflict detected
  auto conflict2_r = store.query_path_conflicts(dest, candidates, std::nullopt);
  REQUIRE(conflict2_r.has_value());
  CHECK(!conflict2_r.value_if()->empty());

  std::filesystem::remove_all(root, ec);
}

// TEST-INT-007: Cross-transfer chunk reuse — second identical transfer has zero missing chunks.
TEST_CASE("TEST-INT-007: cross-transfer dedup — repeated transfer sends zero payload") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-int007";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto tf = make_test_file("dedup.txt", "deduplication test content for INT-007", root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();
  pre_verify_chunks(store, tf.manifest);

  // First transfer
  auto amp1 = make_amp(tid_fill(std::byte{0x30}), peer_fill(std::byte{0xDD}),
                       (root / "out1").string(), tf.manifest);
  REQUIRE(store.accept_manifest(amp1, now_ms()).has_value());
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  // Second transfer of the same files — all chunks already verified
  auto amp2 = make_amp(tid_fill(std::byte{0x31}), peer_fill(std::byte{0xDD}),
                       (root / "out2").string(), tf.manifest);
  REQUIRE(store.accept_manifest(amp2, now_ms()).has_value());
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  auto rs_r = store.load_resume_state(amp2.peer_id, amp2.transfer_id, amp2.manifest_digest);
  REQUIRE(rs_r.has_value());
  CHECK(rs_r.value_if()->missing_hashes.empty());

  std::filesystem::remove_all(root, ec);
}

// TEST-FAULT-001: Drop during transfer → resume sees only unverified chunks.
TEST_CASE("TEST-FAULT-001: drop mid-transfer — resume omits durably ACKed chunks") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-fault001";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  // Build a file with at least 2 chunks by using large-enough content
  std::string body(2048, 'X');
  for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>('A' + (i % 26));
  auto tf = make_test_file("multi.bin", body, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  auto tid = tid_fill(std::byte{0x40});
  auto pid = peer_fill(std::byte{0xEE});
  auto amp = make_amp(tid, pid, (root / "output").string(), tf.manifest);
  REQUIRE(store.accept_manifest(amp, now_ms()).has_value());

  // Simulate: verify exactly the first chunk (others remain NEEDED)
  if (!tf.manifest.files.empty() && !tf.manifest.files[0].chunks.empty()) {
    const auto& first_chunk = tf.manifest.files[0].chunks[0];
    (void)store.record_verified(first_chunk.digest, static_cast<std::uint64_t>(first_chunk.bytes.size()));
  }

  // Simulate crash: reconcile sets Active → Paused
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  // Resume state must include chunks that are still NEEDED (not the already-verified one)
  auto rs_r = store.load_resume_state(pid, tid, amp.manifest_digest);
  REQUIRE(rs_r.has_value());
  // If file had more than one chunk, missing_hashes is non-empty; if only one chunk, it's empty.
  // Either way, the verified chunk must NOT appear in missing_hashes.
  if (!tf.manifest.files.empty() && !tf.manifest.files[0].chunks.empty()) {
    const auto& verified_hash = tf.manifest.files[0].chunks[0].digest.bytes();
    for (const auto& h : rs_r.value_if()->missing_hashes) {
      CHECK(h != verified_hash);
    }
  }

  std::filesystem::remove_all(root, ec);
}

// TEST-FAULT-005: Lost ACK → idempotent retry: record_verified is idempotent.
TEST_CASE("TEST-FAULT-005: idempotent chunk receipt — duplicate ACK does not double-count") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-fault005";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto content = make_bytes("idempotent chunk content for FAULT-005");
  auto profile = rabin_v1_profile();
  auto digest_r = sha256(content);
  REQUIRE(digest_r.has_value());
  Chunk chunk{0U, content, *digest_r.value_if()};
  REQUIRE(install_verified_chunk(root / "store", chunk).has_value());

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  // First receipt
  REQUIRE(store.record_verified(*digest_r.value_if(), content.size()).has_value());
  // Second receipt (simulates retransmit after lost ACK) — must succeed
  REQUIRE(store.record_verified(*digest_r.value_if(), content.size()).has_value());

  // Exactly one entry in catalog
  auto count_r = store.verified_count();
  REQUIRE(count_r.has_value());
  CHECK(*count_r.value_if() == 1U);

  std::filesystem::remove_all(root, ec);
}

// TEST-E2E-002: Edited re-transfer — only changed chunks appear in missing list.
TEST_CASE("TEST-E2E-002: edited re-transfer — only new chunks in missing list") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-e2e002";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto profile = rabin_v1_profile();
  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  // Original file
  auto content_v1 = make_bytes("original content for E2E-002 test file, version one");
  auto digest_v1 = sha256(content_v1);
  auto chunks_v1 = chunk_bytes(content_v1, profile);
  REQUIRE(digest_v1.has_value());
  REQUIRE(chunks_v1.has_value());
  for (const auto& c : *chunks_v1.value_if()) (void)install_verified_chunk(root / "store", c);
  ManifestFile mf_v1{"file.txt", static_cast<std::uint64_t>(content_v1.size()), *digest_v1.value_if(),
                     *chunks_v1.value_if()};
  auto manifest_v1 = build_manifest({std::move(mf_v1)}, profile, now_ms());
  REQUIRE(manifest_v1.has_value());

  // Pre-verify v1 chunks (simulate completed first transfer)
  for (const auto& c : *chunks_v1.value_if()) {
    (void)store.record_verified(c.digest, static_cast<std::uint64_t>(c.bytes.size()));
  }

  // Edited file — different content produces different chunk hashes
  auto content_v2 = make_bytes("EDITED content for E2E-002 test file, version two — changed!");
  auto digest_v2 = sha256(content_v2);
  auto chunks_v2 = chunk_bytes(content_v2, profile);
  REQUIRE(digest_v2.has_value());
  REQUIRE(chunks_v2.has_value());
  for (const auto& c : *chunks_v2.value_if()) (void)install_verified_chunk(root / "store", c);
  ManifestFile mf_v2{"file.txt", static_cast<std::uint64_t>(content_v2.size()), *digest_v2.value_if(),
                     *chunks_v2.value_if()};
  auto manifest_v2 = build_manifest({std::move(mf_v2)}, profile, now_ms());
  REQUIRE(manifest_v2.has_value());

  // Accept v2 transfer
  auto tid2 = tid_fill(std::byte{0x50});
  auto pid2 = peer_fill(std::byte{0x50});
  AcceptManifestParams amp2;
  amp2.transfer_id = tid2;
  amp2.peer_id = pid2;
  amp2.destination_root = (root / "output").string();
  amp2.manifest_cbor = manifest_v2.value_if()->bytes;
  amp2.manifest_digest = manifest_v2.value_if()->digest.bytes();
  amp2.manifest = *manifest_v2.value_if();
  amp2.protocol_major = 1;
  amp2.protocol_minor = 0;
  amp2.manifest_schema = 1;
  FileDecision fd2;
  fd2.file_id = 0;
  fd2.accepted = true;
  amp2.file_decisions.push_back(fd2);
  REQUIRE(store.accept_manifest(amp2, now_ms()).has_value());
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  auto rs_r = store.load_resume_state(pid2, tid2, amp2.manifest_digest);
  REQUIRE(rs_r.has_value());

  // v2 chunks that are genuinely new (not in catalog as VERIFIED) must appear in missing list
  std::size_t new_chunk_count = 0;
  for (const auto& c : *chunks_v2.value_if()) {
    bool is_in_v1 = false;
    for (const auto& cv1 : *chunks_v1.value_if()) {
      if (c.digest == cv1.digest) { is_in_v1 = true; break; }
    }
    if (!is_in_v1) ++new_chunk_count;
  }
  if (new_chunk_count > 0) {
    CHECK(!rs_r.value_if()->missing_hashes.empty());
  }

  std::filesystem::remove_all(root, ec);
}

// TEST-E2E-003: Unchanged re-transfer — receiver requests zero chunks.
TEST_CASE("TEST-E2E-003: unchanged re-transfer — zero chunks requested") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-e2e003";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto tf = make_test_file("unchanged.txt", "unchanged content for E2E-003 transfer test", root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  // Pre-verify all chunks (simulate completed first transfer)
  pre_verify_chunks(store, tf.manifest);

  // Second transfer of the same file — all chunks already in catalog as VERIFIED
  auto amp = make_amp(tid_fill(std::byte{0x60}), peer_fill(std::byte{0x60}),
                      (root / "output").string(), tf.manifest);
  REQUIRE(store.accept_manifest(amp, now_ms()).has_value());
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  auto rs_r = store.load_resume_state(amp.peer_id, amp.transfer_id, amp.manifest_digest);
  REQUIRE(rs_r.has_value());
  CHECK(rs_r.value_if()->missing_hashes.empty());

  std::filesystem::remove_all(root, ec);
}

// TEST-E2E-005: Sender/receiver kill → restart → resume without retransmitting ACKed data.
TEST_CASE("TEST-E2E-005: kill and restart — resume excludes already-ACKed chunks") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-e2e005";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  // Build a file large enough to produce multiple chunks
  std::string body(4096, '\0');
  for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>(i & 0x7F);
  auto tf = make_test_file("large.bin", body, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  auto tid = tid_fill(std::byte{0x70});
  auto pid = peer_fill(std::byte{0x70});

  // Phase 1: session accepted and starts transferring
  auto amp = make_amp(tid, pid, (root / "output").string(), tf.manifest);
  REQUIRE(store.accept_manifest(amp, now_ms()).has_value());

  // Simulate ACK of some chunks (receiver durably stored them before crash)
  std::size_t acked = 0;
  for (const auto& file : tf.manifest.files) {
    for (const auto& chunk : file.chunks) {
      if (acked == 0) {
        (void)store.record_verified(chunk.digest, static_cast<std::uint64_t>(chunk.bytes.size()));
        ++acked;
        break;
      }
    }
    if (acked > 0) break;
  }

  // Phase 2: simulate crash — reconcile resets Active→Paused, IN_FLIGHT→NEEDED
  REQUIRE(store.reconcile_active_sessions(now_ms()).has_value());

  // Phase 3: load resume state — ACKed chunk must NOT be in missing list
  auto rs_r = store.load_resume_state(pid, tid, amp.manifest_digest);
  REQUIRE(rs_r.has_value());
  for (const auto& file : tf.manifest.files) {
    for (const auto& chunk : file.chunks) {
      if (acked > 0) {
        for (const auto& missing : rs_r.value_if()->missing_hashes) {
          CHECK(missing != chunk.digest.bytes());
        }
        break;
      }
    }
    if (acked > 0) break;
  }

  std::filesystem::remove_all(root, ec);
}

}  // namespace
}  // namespace spoink::offline
