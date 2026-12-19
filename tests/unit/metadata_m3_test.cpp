// TEST-M3-META-001: MetadataStore M3 operations.

#include "spoink/offline/offline.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace spoink::offline {
namespace {

static std::uint64_t now_ms_test() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// Build a minimal CanonicalManifest with one file and one chunk.
CanonicalManifest make_manifest_one_file(const std::string& filename, const std::vector<std::byte>& content,
                                         const std::filesystem::path& srk) {
  auto profile = rabin_v1_profile();
  auto digest_r = sha256(content);
  REQUIRE(digest_r.has_value());
  auto chunks_r = chunk_bytes(content, profile);
  REQUIRE(chunks_r.has_value());
  for (const auto& c : *chunks_r.value_if()) {
    (void)install_verified_chunk(srk, c);
  }
  ManifestFile mf{filename, static_cast<std::uint64_t>(content.size()), *digest_r.value_if(), *chunks_r.value_if()};
  auto manifest_r = build_manifest({std::move(mf)}, profile, now_ms_test());
  REQUIRE(manifest_r.has_value());
  return std::move(*manifest_r.value_if());
}

std::array<std::byte, 32> peer_id_fill(std::byte fill) {
  std::array<std::byte, 32> id{};
  id.fill(fill);
  return id;
}

std::array<std::byte, 16> tid_fill(std::byte fill) {
  std::array<std::byte, 16> tid{};
  tid.fill(fill);
  return tid;
}

std::vector<std::byte> make_bytes(const std::string& s) {
  std::vector<std::byte> out;
  for (char c : s) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
  return out;
}

TEST_CASE("M3 accept_manifest persists session and session_chunks") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-accept-manifest-test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto content = make_bytes("hello world from M3 accept_manifest test");
  auto manifest = make_manifest_one_file("hello.txt", content, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  // Record the chunk as VERIFIED first (simulates sender already having it)
  REQUIRE(store.record_verified(manifest.files[0].chunks[0].digest,
                                static_cast<std::uint64_t>(content.size()))
              .has_value());

  AcceptManifestParams amp;
  amp.transfer_id = tid_fill(std::byte{0x01});
  amp.peer_id = peer_id_fill(std::byte{0xAA});
  amp.destination_root = (root / "output").string();
  amp.manifest_cbor = manifest.bytes;
  amp.manifest_digest = manifest.digest.bytes();
  amp.manifest = manifest;
  amp.protocol_major = 1;
  amp.protocol_minor = 0;
  amp.manifest_schema = 1;
  FileDecision fd;
  fd.file_id = 0;
  fd.accepted = true;
  amp.file_decisions.push_back(fd);

  REQUIRE(store.accept_manifest(amp, now_ms_test()).has_value());

  // Session count should be 1 Active
  auto count_r = store.count_active_sessions();
  REQUIRE(count_r.has_value());
  CHECK(*count_r.value_if() == 1U);

  std::filesystem::remove_all(root, ec);
}

TEST_CASE("M3 accept_manifest: pre-existing chunk has session_chunk state=VERIFIED") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-accept-dedup-test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto content = make_bytes("deduplicated chunk content for M3");
  auto manifest = make_manifest_one_file("dedup.txt", content, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  // Pre-verify the chunk
  for (const auto& chunk : manifest.files[0].chunks) {
    REQUIRE(store.record_verified(chunk.digest, static_cast<std::uint64_t>(chunk.bytes.size())).has_value());
  }

  AcceptManifestParams amp;
  amp.transfer_id = tid_fill(std::byte{0x02});
  amp.peer_id = peer_id_fill(std::byte{0xBB});
  amp.destination_root = (root / "output").string();
  amp.manifest_cbor = manifest.bytes;
  amp.manifest_digest = manifest.digest.bytes();
  amp.manifest = manifest;
  amp.protocol_major = 1;
  amp.protocol_minor = 0;
  amp.manifest_schema = 1;
  FileDecision fd;
  fd.file_id = 0;
  fd.accepted = true;
  amp.file_decisions.push_back(fd);

  REQUIRE(store.accept_manifest(amp, now_ms_test()).has_value());
  // Session starts Active; load_resume_state requires Paused.
  REQUIRE(store.reconcile_active_sessions(now_ms_test()).has_value());

  // load_resume_state should return an empty missing_hashes list (all VERIFIED)
  auto resume_r = store.load_resume_state(amp.peer_id, amp.transfer_id, amp.manifest_digest);
  REQUIRE(resume_r.has_value());
  const auto& rs = *resume_r.value_if();
  CHECK(rs.missing_hashes.empty());

  std::filesystem::remove_all(root, ec);
}

TEST_CASE("M3 reconcile_active_sessions marks Active sessions Paused") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-reconcile-test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto content = make_bytes("reconcile test content");
  auto manifest = make_manifest_one_file("reconcile.txt", content, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  AcceptManifestParams amp;
  amp.transfer_id = tid_fill(std::byte{0x05});
  amp.peer_id = peer_id_fill(std::byte{0xCC});
  amp.destination_root = (root / "output").string();
  amp.manifest_cbor = manifest.bytes;
  amp.manifest_digest = manifest.digest.bytes();
  amp.manifest = manifest;
  amp.protocol_major = 1;
  amp.protocol_minor = 0;
  amp.manifest_schema = 1;
  FileDecision fd;
  fd.file_id = 0;
  fd.accepted = true;
  amp.file_decisions.push_back(fd);
  REQUIRE(store.accept_manifest(amp, now_ms_test()).has_value());

  // Session is Active; count_active_sessions should return 1
  auto count_r = store.count_active_sessions();
  REQUIRE(count_r.has_value());
  REQUIRE(*count_r.value_if() == 1U);

  // Reconcile: marks Active → Paused
  REQUIRE(store.reconcile_active_sessions(now_ms_test()).has_value());

  // After reconciliation, count_active_sessions should return 0
  auto count2_r = store.count_active_sessions();
  REQUIRE(count2_r.has_value());
  CHECK(*count2_r.value_if() == 0U);

  std::filesystem::remove_all(root, ec);
}

TEST_CASE("M3 transition_session CAS rejects wrong expected state") {
  const auto root = std::filesystem::temp_directory_path() / "spoink-m3-transition-test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "store", ec);

  auto content = make_bytes("transition test");
  auto manifest = make_manifest_one_file("t.txt", content, root / "store");

  auto store_r = MetadataStore::open(root / "state");
  REQUIRE(store_r.has_value());
  auto& store = *store_r.value_if();

  AcceptManifestParams amp;
  amp.transfer_id = tid_fill(std::byte{0x09});
  amp.peer_id = peer_id_fill(std::byte{0xDD});
  amp.destination_root = (root / "output").string();
  amp.manifest_cbor = manifest.bytes;
  amp.manifest_digest = manifest.digest.bytes();
  amp.manifest = manifest;
  amp.protocol_major = 1;
  amp.protocol_minor = 0;
  amp.manifest_schema = 1;
  FileDecision fd;
  fd.file_id = 0;
  fd.accepted = true;
  amp.file_decisions.push_back(fd);
  REQUIRE(store.accept_manifest(amp, now_ms_test()).has_value());

  // Correct CAS: Active → Paused
  REQUIRE(store.transition_session(amp.transfer_id, "Active", "Paused", "", now_ms_test()).has_value());

  // Wrong CAS: Active → Complete (session is now Paused, not Active)
  CHECK_FALSE(store.transition_session(amp.transfer_id, "Active", "Complete", "", now_ms_test()).has_value());

  std::filesystem::remove_all(root, ec);
}

}  // namespace
}  // namespace spoink::offline
