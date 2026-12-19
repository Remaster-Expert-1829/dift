// TEST-M3-SM-001: kResumePending transitions, multi-file SESSION_OFFER, resume flow.

#include "spoink/session/state_machine.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "spoink/protocol/codec.h"
#include "spoink/protocol/framing.h"
#include "spoink/support/types.h"

namespace spoink::session {
namespace {

support::PeerId make_peer(std::byte fill) {
  std::array<std::byte, 32> bytes{};
  bytes.fill(fill);
  return support::PeerId{bytes};
}

std::vector<Effect> feed_msg(SessionStateMachine& sm, protocol::Channel ch, protocol::MessageType mt,
                              std::vector<std::byte> header, std::vector<std::byte> payload = {}) {
  protocol::FramePrefix pfx;
  pfx.channel = ch;
  pfx.message_type = mt;
  pfx.header_length = static_cast<std::uint32_t>(header.size());
  pfx.payload_length = static_cast<std::uint64_t>(payload.size());
  pfx.request_id = 0;
  return sm.process(MsgIn{pfx, std::move(header), std::move(payload)});
}

void do_hello(SessionStateMachine& sm, const support::PeerId& peer_id, const std::string& peer_role) {
  protocol::HelloMsg h;
  h.peer_id = peer_id.bytes();
  h.role = peer_role;
  h.instance_nonce = {};
  (void)sm.start();
  (void)feed_msg(sm, protocol::Channel::kControl, protocol::MessageType::kHello, protocol::encode_hello(h));
}

TEST_CASE("M3 sender transitions to kResumePending and emits RESUME_REQUEST frame") {
  auto local_id = make_peer(std::byte{0xAA});
  auto peer_id = make_peer(std::byte{0xBB});
  SessionStateMachine sender(Role::kSender, local_id, 1);
  do_hello(sender, peer_id, "RECEIVER");
  REQUIRE(sender.state() == State::kReady);

  protocol::ResumeRequestMsg req;
  req.transfer_id.fill(std::byte{0x01});
  req.manifest_digest.fill(std::byte{0x02});
  req.sender_peer_id = local_id.bytes();
  auto effects = sender.process(StartResume{peer_id, req});

  CHECK(sender.state() == State::kResumePending);
  bool found_send = false;
  for (const auto& e : effects) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kResumeRequest) found_send = true;
    }
  }
  CHECK(found_send);
}

TEST_CASE("M3 receiver kResumePending → kTransferring on LocalResumeAccept") {
  auto local_id = make_peer(std::byte{0xCC});
  auto peer_id = make_peer(std::byte{0xDD});
  SessionStateMachine receiver(Role::kReceiver, local_id, 2);
  do_hello(receiver, peer_id, "SENDER");
  REQUIRE(receiver.state() == State::kReady);

  protocol::ResumeRequestMsg req;
  req.transfer_id.fill(std::byte{0x10});
  req.manifest_digest.fill(std::byte{0x11});
  req.sender_peer_id = peer_id.bytes();
  auto req_hdr = protocol::encode_resume_request(req);
  auto effects = feed_msg(receiver, protocol::Channel::kControl, protocol::MessageType::kResumeRequest, req_hdr);

  REQUIRE(receiver.state() == State::kResumePending);
  bool found_recv = false;
  for (const auto& e : effects) {
    if (std::get_if<EffResumeReceived>(&e)) found_recv = true;
  }
  CHECK(found_recv);

  protocol::ResumeAcceptMsg acc;
  acc.transfer_id.fill(std::byte{0x10});
  acc.session_capability.fill(std::byte{0x20});
  acc.plan_part = 0;
  acc.plan_final = true;
  auto acc_effects = receiver.process(LocalResumeAccept{acc});

  CHECK(receiver.state() == State::kTransferring);
  bool found_send_accept = false;
  for (const auto& e : acc_effects) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kResumeAccept) found_send_accept = true;
    }
  }
  CHECK(found_send_accept);
}

TEST_CASE("M3 receiver kResumePending → kReady on LocalResumeReject") {
  auto local_id = make_peer(std::byte{0xEE});
  auto peer_id = make_peer(std::byte{0xFF});
  SessionStateMachine receiver(Role::kReceiver, local_id, 3);
  do_hello(receiver, peer_id, "SENDER");

  protocol::ResumeRequestMsg req;
  req.transfer_id.fill(std::byte{0x30});
  req.manifest_digest.fill(std::byte{0x31});
  req.sender_peer_id = peer_id.bytes();
  auto req_hdr = protocol::encode_resume_request(req);
  (void)feed_msg(receiver, protocol::Channel::kControl, protocol::MessageType::kResumeRequest, req_hdr);

  protocol::ResumeRejectMsg rej;
  rej.transfer_id.fill(std::byte{0x30});
  rej.reason = "not_found";
  auto rej_effects = receiver.process(LocalResumeReject{rej});

  CHECK(receiver.state() == State::kReady);
  bool found_send_reject = false;
  for (const auto& e : rej_effects) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kResumeReject) found_send_reject = true;
    }
  }
  CHECK(found_send_reject);
}

TEST_CASE("M3 sender transitions kResumePending → kTransferring on RESUME_ACCEPT") {
  auto local_id = make_peer(std::byte{0x01});
  auto peer_id = make_peer(std::byte{0x02});
  SessionStateMachine sender(Role::kSender, local_id, 10);
  do_hello(sender, peer_id, "RECEIVER");

  protocol::ResumeRequestMsg req;
  req.transfer_id.fill(std::byte{0x50});
  req.manifest_digest.fill(std::byte{0x51});
  req.sender_peer_id = local_id.bytes();
  (void)sender.process(StartResume{peer_id, req});
  REQUIRE(sender.state() == State::kResumePending);

  protocol::ResumeAcceptMsg acc;
  acc.transfer_id.fill(std::byte{0x50});
  acc.session_capability.fill(std::byte{0x60});
  acc.plan_part = 0;
  acc.plan_final = true;
  auto acc_hdr = protocol::encode_resume_accept(acc);
  auto effects = feed_msg(sender, protocol::Channel::kControl, protocol::MessageType::kResumeAccept, acc_hdr);

  CHECK(sender.state() == State::kTransferring);
  bool found_resume_accepted = false;
  for (const auto& e : effects) {
    if (const auto* ea = std::get_if<EffResumeAccepted>(&e)) {
      found_resume_accepted = true;
      CHECK(ea->accept.session_capability == acc.session_capability);
    }
  }
  CHECK(found_resume_accepted);
}

TEST_CASE("M3 multi-file SESSION_OFFER accepted by receiver") {
  auto sender_id = make_peer(std::byte{0x11});
  auto receiver_id = make_peer(std::byte{0x22});
  SessionStateMachine sender(Role::kSender, sender_id, 20);
  SessionStateMachine receiver(Role::kReceiver, receiver_id, 21);

  // Exchange HELLOs
  auto s_hellos = sender.start();
  auto r_hellos = receiver.start();
  // Feed each HELLO to the other
  for (const auto& e : s_hellos) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kHello) {
        (void)feed_msg(receiver, sf->prefix.channel, sf->prefix.message_type, sf->header, sf->payload);
      }
    }
  }
  for (const auto& e : r_hellos) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kHello) {
        (void)feed_msg(sender, sf->prefix.channel, sf->prefix.message_type, sf->header, sf->payload);
      }
    }
  }
  REQUIRE(sender.state() == State::kReady);
  REQUIRE(receiver.state() == State::kReady);

  // Send 3-file SESSION_OFFER
  protocol::SessionOfferMsg offer;
  offer.manifest_digest.fill(std::byte{0x05});
  offer.manifest_schema = 1;
  offer.chunk_profile_id = "rabin-v1";
  offer.file_count = 3;
  offer.logical_bytes = 300;
  offer.overwrite_requested = false;
  for (std::uint32_t i = 0; i < 3; ++i) {
    protocol::FileSummary fs;
    fs.file_id = i;
    fs.relative_path = "file" + std::to_string(i) + ".txt";
    fs.logical_size = 100;
    fs.file_sha256.fill(static_cast<std::byte>(i + 1));
    offer.files.push_back(fs);
  }
  auto offer_effects = sender.process(StartSender{receiver_id, offer, {}});
  CHECK(sender.state() == State::kOfferSent);

  // Deliver SESSION_OFFER to receiver
  for (const auto& e : offer_effects) {
    if (const auto* sf = std::get_if<EffSendFrame>(&e)) {
      if (sf->prefix.message_type == protocol::MessageType::kSessionOffer) {
        auto recv_effects = feed_msg(receiver, sf->prefix.channel, sf->prefix.message_type, sf->header, sf->payload);
        // Should emit EffOfferReceived
        bool found_offer_received = false;
        for (const auto& re : recv_effects) {
          if (const auto* eo = std::get_if<EffOfferReceived>(&re)) {
            found_offer_received = true;
            CHECK(eo->offer.file_count == 3U);
          }
        }
        CHECK(found_offer_received);
      }
    }
  }
  CHECK(receiver.state() == State::kOfferPending);
}

}  // namespace
}  // namespace spoink::session
