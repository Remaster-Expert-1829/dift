// TEST-M3-CODEC-001: Resume message encode/decode round-trip.

#include "spoink/protocol/codec.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <vector>

namespace spoink::protocol {
namespace {

TEST_CASE("M3 resume_request round-trip") {
  ResumeRequestMsg msg;
  msg.transfer_id.fill(std::byte{0xAB});
  msg.manifest_digest.fill(std::byte{0xCD});
  msg.sender_peer_id.fill(std::byte{0xEF});

  auto enc = encode_resume_request(msg);
  auto dec_r = decode_resume_request(enc);
  REQUIRE(dec_r.has_value());
  const auto& dec = *dec_r.value_if();
  CHECK(dec.transfer_id == msg.transfer_id);
  CHECK(dec.manifest_digest == msg.manifest_digest);
  CHECK(dec.sender_peer_id == msg.sender_peer_id);
}

TEST_CASE("M3 resume_accept round-trip with hashes") {
  ResumeAcceptMsg msg;
  msg.transfer_id.fill(std::byte{0x01});
  msg.session_capability.fill(std::byte{0x02});
  msg.accepted_file_states = {0, 1, 2};
  msg.plan_part = 0;
  msg.plan_final = true;
  std::array<std::byte, 32> hash1{};
  hash1.fill(std::byte{0x11});
  std::array<std::byte, 32> hash2{};
  hash2.fill(std::byte{0x22});
  msg.missing_chunk_hashes = {hash1, hash2};

  auto enc = encode_resume_accept(msg);
  auto dec_r = decode_resume_accept(enc);
  REQUIRE(dec_r.has_value());
  const auto& dec = *dec_r.value_if();
  CHECK(dec.transfer_id == msg.transfer_id);
  CHECK(dec.session_capability == msg.session_capability);
  CHECK(dec.accepted_file_states == msg.accepted_file_states);
  CHECK(dec.plan_part == msg.plan_part);
  CHECK(dec.plan_final == msg.plan_final);
  REQUIRE(dec.missing_chunk_hashes.size() == 2U);
  CHECK(dec.missing_chunk_hashes[0] == hash1);
  CHECK(dec.missing_chunk_hashes[1] == hash2);
}

TEST_CASE("M3 resume_accept round-trip with empty missing hashes") {
  ResumeAcceptMsg msg;
  msg.transfer_id.fill(std::byte{0x07});
  msg.session_capability.fill(std::byte{0x08});
  msg.plan_part = 0;
  msg.plan_final = true;

  auto enc = encode_resume_accept(msg);
  auto dec_r = decode_resume_accept(enc);
  REQUIRE(dec_r.has_value());
  const auto& dec = *dec_r.value_if();
  CHECK(dec.missing_chunk_hashes.empty());
  CHECK(dec.accepted_file_states.empty());
}

TEST_CASE("M3 resume_reject round-trip") {
  ResumeRejectMsg msg;
  msg.transfer_id.fill(std::byte{0x05});
  msg.reason = "session_not_found";

  auto enc = encode_resume_reject(msg);
  auto dec_r = decode_resume_reject(enc);
  REQUIRE(dec_r.has_value());
  const auto& dec = *dec_r.value_if();
  CHECK(dec.transfer_id == msg.transfer_id);
  CHECK(dec.reason == msg.reason);
}

TEST_CASE("M3 resume codec rejects truncated input") {
  ResumeRequestMsg msg;
  msg.transfer_id.fill(std::byte{0x01});
  msg.manifest_digest.fill(std::byte{0x02});
  msg.sender_peer_id.fill(std::byte{0x03});

  auto enc = encode_resume_request(msg);
  enc.resize(enc.size() / 2);
  CHECK_FALSE(decode_resume_request(enc).has_value());
}

}  // namespace
}  // namespace spoink::protocol
