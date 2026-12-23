/*
 * Copyright 2026 LiveKit
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <variant>

#include "../common/video_utils.h"
#include "tests/common/test_common.h"

namespace livekit::test {

class RemoteTrackPublicationServerTest : public LiveKitTestBase {};

namespace {

/// Inbound video counters read from a subscribed track's inbound-rtp stats.
struct InboundVideoCounters {
  std::uint64_t frames_decoded = 0;
  std::uint64_t fec_packets_received = 0;
  std::uint64_t fec_packets_discarded = 0;
};

InboundVideoCounters readInboundVideoCounters(const std::shared_ptr<Track>& track) {
  InboundVideoCounters counters;
  if (track == nullptr) {
    return counters;
  }
  for (const RtcStats& stats : track->getStats().get()) {
    const auto* inbound = std::get_if<RtcInboundRtpStats>(&stats.stats);
    if (inbound == nullptr || inbound->stream.kind != "video") {
      continue;
    }
    counters.frames_decoded += inbound->inbound.frames_decoded;
    counters.fec_packets_received += inbound->inbound.fec_packets_received;
    counters.fec_packets_discarded += inbound->inbound.fec_packets_discarded;
  }
  return counters;
}

/// Waits until the subscriber holds a subscribed remote track named @p track_name.
std::shared_ptr<RemoteTrackPublication> waitForSubscribedPublication(Room& room, const std::string& identity,
                                                                     const std::string& track_name,
                                                                     std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto publisher = room.remoteParticipant(identity).lock();
    if (publisher != nullptr) {
      for (const auto& [sid, candidate] : publisher->trackPublications()) {
        (void)sid;
        if (candidate != nullptr && candidate->name() == track_name && candidate->subscribed() &&
            candidate->track() != nullptr) {
          return candidate;
        }
      }
    }
    std::this_thread::sleep_for(10ms);
  }
  return nullptr;
}

/// Returns true when the test server is known to have FlexFEC enabled
/// (`rtc.flexfec.upstream_enabled` and `rtc.flexfec.downstream_enabled`).
bool flexFecServerConfigured() {
  const char* value = std::getenv("LIVEKIT_TEST_FLEXFEC");
  return value != nullptr && std::string(value) == "1";
}

/// Stops and joins a video loop thread when it goes out of scope, so a failed
/// assertion or exception cannot destroy a joinable std::thread (std::terminate).
class VideoLoopGuard {
public:
  VideoLoopGuard(std::atomic<bool>& running, std::thread& thread) : running_(running), thread_(thread) {}
  ~VideoLoopGuard() { stop(); }
  VideoLoopGuard(const VideoLoopGuard&) = delete;
  VideoLoopGuard& operator=(const VideoLoopGuard&) = delete;

  /// Stops the video loop and waits for it to exit. Safe to call more than once.
  void stop() {
    running_.store(false, std::memory_order_relaxed);
    if (thread_.joinable()) {
      thread_.join();
    }
  }

private:
  std::atomic<bool>& running_;
  std::thread& thread_;
};

} // namespace

TEST_F(RemoteTrackPublicationServerTest, PublicationControlsRoundTripAndDeduplicate) {
  failIfNotConfigured();

  Room publisher_room;
  Room subscriber_room;
  const RoomOptions options;

  ASSERT_TRUE(subscriber_room.connect(config_.url, config_.token_b, options));
  ASSERT_TRUE(publisher_room.connect(config_.url, config_.token_a, options));

  const std::string publisher_identity = lockLocalParticipant(publisher_room)->identity();
  ASSERT_TRUE(waitForParticipant(&subscriber_room, publisher_identity, 10s));

  constexpr std::uint32_t kSourceWidth = 640;
  constexpr std::uint32_t kSourceHeight = 360;
  constexpr std::uint32_t kRequestedWidth = 320;
  constexpr std::uint32_t kRequestedHeight = 180;
  const std::string track_name = "remote-dimension-update";

  auto source = std::make_shared<VideoSource>(kSourceWidth, kSourceHeight);
  auto track = LocalVideoTrack::createLocalVideoTrack(track_name, source);
  TrackPublishOptions publish_options;
  publish_options.source = TrackSource::SOURCE_CAMERA;
  publish_options.simulcast = true;
  ASSERT_NO_THROW(lockLocalParticipant(publisher_room)->publishTrack(track, publish_options));

  std::shared_ptr<RemoteTrackPublication> publication;
  const auto subscription_deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < subscription_deadline) {
    auto publisher = subscriber_room.remoteParticipant(publisher_identity).lock();
    if (publisher != nullptr) {
      for (const auto& [sid, candidate] : publisher->trackPublications()) {
        (void)sid;
        if (candidate != nullptr && candidate->name() == track_name && candidate->subscribed() &&
            candidate->track() != nullptr) {
          publication = candidate;
          break;
        }
      }
    }
    if (publication != nullptr) {
      break;
    }
    std::this_thread::sleep_for(10ms);
  }

  ASSERT_NE(publication, nullptr) << "Timed out waiting for remote video subscription";
  ASSERT_EQ(publication->kind(), TrackKind::KIND_VIDEO);
  ASSERT_TRUE(publication->simulcasted());
  EXPECT_EQ(publication->width(), kSourceWidth);
  EXPECT_EQ(publication->height(), kSourceHeight);

  EXPECT_TRUE(publication->setVideoDimensions(kRequestedWidth, kRequestedHeight));
  EXPECT_EQ(publication->width(), kSourceWidth);
  EXPECT_EQ(publication->height(), kSourceHeight);
  EXPECT_FALSE(publication->setVideoDimensions(kRequestedWidth, kRequestedHeight));

  EXPECT_FALSE(publication->setVideoQuality(static_cast<VideoQuality>(-1)));
  EXPECT_TRUE(publication->setVideoQuality(VideoQuality::LOW));
  EXPECT_EQ(publication->videoQuality(), VideoQuality::LOW);
  EXPECT_FALSE(publication->setVideoQuality(VideoQuality::LOW));
  EXPECT_TRUE(publication->setVideoDimensions(kRequestedWidth, kRequestedHeight));
  EXPECT_EQ(publication->videoQuality(), VideoQuality::HIGH);

  EXPECT_TRUE(publication->setEnabled(false));
  EXPECT_FALSE(publication->enabled());
  EXPECT_FALSE(publication->setEnabled(false));
  EXPECT_TRUE(publication->setEnabled(true));
  EXPECT_TRUE(publication->enabled());

  EXPECT_FALSE(publication->setVideoDimensions(0, kRequestedHeight));

  publication->setSubscribed(false);
  EXPECT_FALSE(publication->setVideoDimensions(kSourceWidth, kSourceHeight));
  EXPECT_FALSE(publication->setVideoQuality(VideoQuality::MEDIUM));
  EXPECT_FALSE(publication->setEnabled(false));

  if (track->publication() != nullptr) {
    lockLocalParticipant(publisher_room)->unpublishTrack(track->publication()->sid());
  }
}

TEST_F(RemoteTrackPublicationServerTest, FecProtectionRequestsAreAccepted) {
  failIfNotConfigured();

  Room publisher_room;
  Room subscriber_room;
  const RoomOptions options;

  ASSERT_TRUE(subscriber_room.connect(config_.url, config_.token_b, options));
  ASSERT_TRUE(publisher_room.connect(config_.url, config_.token_a, options));

  const std::string publisher_identity = lockLocalParticipant(publisher_room)->identity();
  ASSERT_TRUE(waitForParticipant(&subscriber_room, publisher_identity, 10s));

  const std::string track_name = "remote-fec-protection";
  auto source = std::make_shared<VideoSource>(640, 360);
  auto track = LocalVideoTrack::createLocalVideoTrack(track_name, source);
  TrackPublishOptions publish_options;
  publish_options.source = TrackSource::SOURCE_CAMERA;
  // Publisher FEC only applies without simulcast.
  publish_options.simulcast = false;
  publish_options.fec = FecProtection{FecProtectionMode::Fixed, FecProtectionLevel::Medium};
  ASSERT_NO_THROW(lockLocalParticipant(publisher_room)->publishTrack(track, publish_options));

  std::shared_ptr<RemoteTrackPublication> publication;
  const auto subscription_deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < subscription_deadline) {
    auto publisher = subscriber_room.remoteParticipant(publisher_identity).lock();
    if (publisher != nullptr) {
      for (const auto& [sid, candidate] : publisher->trackPublications()) {
        (void)sid;
        if (candidate != nullptr && candidate->name() == track_name && candidate->subscribed() &&
            candidate->track() != nullptr) {
          publication = candidate;
          break;
        }
      }
    }
    if (publication != nullptr) {
      break;
    }
    std::this_thread::sleep_for(10ms);
  }

  ASSERT_NE(publication, nullptr) << "Timed out waiting for remote video subscription";
  ASSERT_EQ(publication->kind(), TrackKind::KIND_VIDEO);
  EXPECT_FALSE(publication->simulcasted());

  EXPECT_TRUE(publication->setFecProtection(FecProtection{FecProtectionMode::Fixed, FecProtectionLevel::High}));
  EXPECT_TRUE(
      publication->setFecProtection(FecProtection{FecProtectionMode::Adaptive, FecProtectionLevel::Unspecified}));
  EXPECT_TRUE(publication->setFecProtection(FecProtection{}));

  // The publisher can switch the protection it sends without renegotiation.
  auto local_publication = track->publication();
  ASSERT_NE(local_publication, nullptr);
  EXPECT_TRUE(local_publication->setFecProtection(FecProtection{FecProtectionMode::Fixed, FecProtectionLevel::High}));
  EXPECT_TRUE(
      local_publication->setFecProtection(FecProtection{FecProtectionMode::Adaptive, FecProtectionLevel::Unspecified}));
  EXPECT_TRUE(local_publication->setFecProtection(FecProtection{}));

  // The protection is kept across resubscriptions, so it can be set while
  // unsubscribed.
  publication->setSubscribed(false);
  EXPECT_TRUE(publication->setFecProtection(FecProtection{FecProtectionMode::Minimum, FecProtectionLevel::Low}));

  if (track->publication() != nullptr) {
    lockLocalParticipant(publisher_room)->unpublishTrack(track->publication()->sid());
  }
}

// End-to-end FlexFEC check. Requires a livekit-server with FlexFEC enabled in
// both directions, signalled by LIVEKIT_TEST_FLEXFEC=1. Uses fixed protection
// because adaptive protection sends no delta-frame repairs at localhost RTTs.
TEST_F(RemoteTrackPublicationServerTest, FecProtectionDeliversRepairPackets) {
  failIfNotConfigured();
  if (!flexFecServerConfigured()) {
    GTEST_SKIP() << "LIVEKIT_TEST_FLEXFEC=1 not set; requires a server with rtc.flexfec enabled";
  }

  constexpr auto kWarmup = 4s;
  constexpr auto kProtectedWindow = 8s;
  constexpr auto kDisableGrace = 1s;
  constexpr auto kDisabledWindow = 5s;
  const FecProtection fixed_high{FecProtectionMode::Fixed, FecProtectionLevel::High};

  Room publisher_room;
  Room subscriber_room;
  const RoomOptions options;

  ASSERT_TRUE(subscriber_room.connect(config_.url, config_.token_b, options));
  ASSERT_TRUE(publisher_room.connect(config_.url, config_.token_a, options));

  const std::string publisher_identity = lockLocalParticipant(publisher_room)->identity();
  ASSERT_TRUE(waitForParticipant(&subscriber_room, publisher_identity, 10s));

  const std::string track_name = "remote-fec-e2e";
  auto source = std::make_shared<VideoSource>(kDefaultVideoWidth, kDefaultVideoHeight);
  auto track = LocalVideoTrack::createLocalVideoTrack(track_name, source);
  TrackPublishOptions publish_options;
  publish_options.source = TrackSource::SOURCE_CAMERA;
  publish_options.video_codec = VideoCodec::VP8;
  publish_options.simulcast = false;
  publish_options.fec = fixed_high;
  ASSERT_NO_THROW(lockLocalParticipant(publisher_room)->publishTrack(track, publish_options));

  std::atomic<bool> running{true};
  std::thread video_thread([&]() { runVideoLoop(source, running, fillWebcamWrapper); });
  VideoLoopGuard video_loop(running, video_thread);

  auto publication = waitForSubscribedPublication(subscriber_room, publisher_identity, track_name, 10s);
  ASSERT_NE(publication, nullptr) << "Timed out waiting for remote video subscription";

  // 1. Subscribed with the room default, adaptive protection: no repair packets
  // at localhost RTTs.
  std::this_thread::sleep_for(kWarmup);
  const InboundVideoCounters unrequested = readInboundVideoCounters(publication->track());

  // 2. Fixed/High requested: repair packets arrive.
  ASSERT_TRUE(publication->setFecProtection(fixed_high));
  std::this_thread::sleep_for(kProtectedWindow);
  const InboundVideoCounters is_protected = readInboundVideoCounters(publication->track());

  // 3. Disabled: no further repair packets after the in-flight ones drain.
  ASSERT_TRUE(publication->setFecProtection(FecProtection{}));
  std::this_thread::sleep_for(kDisableGrace);
  const InboundVideoCounters disabled_start = readInboundVideoCounters(publication->track());
  std::this_thread::sleep_for(kDisabledWindow);
  const InboundVideoCounters disabled_end = readInboundVideoCounters(publication->track());

  // 4. Requested while unsubscribed, then subscribed: the new subscription is
  // protected from the start.
  publication->setSubscribed(false);
  const auto unsubscribe_deadline = std::chrono::steady_clock::now() + 10s;
  while (publication->track() != nullptr && std::chrono::steady_clock::now() < unsubscribe_deadline) {
    std::this_thread::sleep_for(10ms);
  }
  ASSERT_EQ(publication->track(), nullptr) << "Timed out waiting for unsubscription";
  ASSERT_TRUE(publication->setFecProtection(fixed_high));
  publication->setSubscribed(true);
  publication = waitForSubscribedPublication(subscriber_room, publisher_identity, track_name, 10s);
  ASSERT_NE(publication, nullptr) << "Timed out waiting for resubscription";
  std::this_thread::sleep_for(kProtectedWindow);
  const InboundVideoCounters resubscribed = readInboundVideoCounters(publication->track());

  video_loop.stop();
  if (track->publication() != nullptr) {
    lockLocalParticipant(publisher_room)->unpublishTrack(track->publication()->sid());
  }

  const auto print = [](const char* step, const InboundVideoCounters& c) {
    std::cout << "[FlexFEC] " << step << ": frames_decoded=" << c.frames_decoded
              << " fec_packets_received=" << c.fec_packets_received
              << " fec_packets_discarded=" << c.fec_packets_discarded << std::endl;
  };
  print("1 subscribed, room default (adaptive)", unrequested);
  print("2 fixed/high requested", is_protected);
  print("3 disabled (window start)", disabled_start);
  print("3 disabled (window end)", disabled_end);
  print("4 requested before resubscribing", resubscribed);

  EXPECT_GT(unrequested.frames_decoded, 0u);
  EXPECT_EQ(unrequested.fec_packets_received, 0u);
  EXPECT_GT(is_protected.fec_packets_received, unrequested.fec_packets_received);
  EXPECT_GT(disabled_end.frames_decoded, disabled_start.frames_decoded);
  EXPECT_EQ(disabled_end.fec_packets_received, disabled_start.fec_packets_received);
  EXPECT_GT(resubscribed.frames_decoded, 0u);
  EXPECT_GT(resubscribed.fec_packets_received, 0u);
}

// With RoomOptions::flex_fec disabled, FlexFEC is not negotiated, so per-track
// requests are accepted but no repair packets arrive.
TEST_F(RemoteTrackPublicationServerTest, FlexFecDisabledInRoomOptionsSendsNoRepairPackets) {
  failIfNotConfigured();
  if (!flexFecServerConfigured()) {
    GTEST_SKIP() << "LIVEKIT_TEST_FLEXFEC=1 not set; requires a server with rtc.flexfec enabled";
  }

  constexpr auto kProtectedWindow = 8s;
  const FecProtection fixed_high{FecProtectionMode::Fixed, FecProtectionLevel::High};

  Room publisher_room;
  Room subscriber_room;
  RoomOptions options;
  options.flex_fec = false;

  ASSERT_TRUE(subscriber_room.connect(config_.url, config_.token_b, options));
  ASSERT_TRUE(publisher_room.connect(config_.url, config_.token_a, options));

  const std::string publisher_identity = lockLocalParticipant(publisher_room)->identity();
  ASSERT_TRUE(waitForParticipant(&subscriber_room, publisher_identity, 10s));

  const std::string track_name = "remote-fec-room-disabled";
  auto source = std::make_shared<VideoSource>(kDefaultVideoWidth, kDefaultVideoHeight);
  auto track = LocalVideoTrack::createLocalVideoTrack(track_name, source);
  TrackPublishOptions publish_options;
  publish_options.source = TrackSource::SOURCE_CAMERA;
  publish_options.video_codec = VideoCodec::VP8;
  publish_options.simulcast = false;
  publish_options.fec = fixed_high;
  ASSERT_NO_THROW(lockLocalParticipant(publisher_room)->publishTrack(track, publish_options));

  std::atomic<bool> running{true};
  std::thread video_thread([&]() { runVideoLoop(source, running, fillWebcamWrapper); });
  VideoLoopGuard video_loop(running, video_thread);

  auto publication = waitForSubscribedPublication(subscriber_room, publisher_identity, track_name, 10s);
  ASSERT_NE(publication, nullptr) << "Timed out waiting for remote video subscription";

  ASSERT_NE(track->publication(), nullptr);
  EXPECT_TRUE(track->publication()->setFecProtection(fixed_high));
  EXPECT_TRUE(publication->setFecProtection(fixed_high));
  std::this_thread::sleep_for(kProtectedWindow);
  const InboundVideoCounters counters = readInboundVideoCounters(publication->track());

  video_loop.stop();
  if (track->publication() != nullptr) {
    lockLocalParticipant(publisher_room)->unpublishTrack(track->publication()->sid());
  }

  EXPECT_GT(counters.frames_decoded, 0u);
  EXPECT_EQ(counters.fec_packets_received, 0u);
}

} // namespace livekit::test
