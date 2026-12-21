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

#include <livekit/livekit.h>
#include <livekit/local_data_track.h>
#include <livekit/remote_data_track.h>

#if LIVEKIT_CAPTURE_ENABLED
#include <livekit/capture/capture_source.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

constexpr std::string_view kLocalTestLiveKitUrl = "ws://localhost:7880";
constexpr int kFramesPerCycle = 3;
constexpr std::uint32_t kCaptureFramerateFps = 30;
constexpr auto kCaptureRunPeriod = 150ms;
constexpr auto kThreadQuiescencePeriod = 500ms;
constexpr auto kThreadQuiescencePollInterval = 50ms;
constexpr auto kThreadQuiescenceTimeout = 2s;

enum class Scenario {
  AudioTrack,
  VideoTrack,
  DataTrack,
  DataPacketSend,
  DataPacketReceive,
  RoomReuse,
  RoomClientLeave,
  RoomServerDelete,
  CaptureClock,
  CapturePattern,
  CaptureGstreamer,
};

struct Options {
  Scenario scenario{Scenario::AudioTrack};
  std::uint64_t iterations{100};
  std::uint64_t warmup{20};
  double max_rss_growth_mib{8.0};
  std::uint64_t max_thread_growth{0};
  double advisory_max_rss_growth_mib{8.0};
  std::uint64_t advisory_max_thread_growth{0};
};

struct ProcessSample {
  std::uint64_t rss_kib{};
  std::uint64_t threads{};
};

using ThreadNameCounts = std::map<std::string, std::uint64_t>;
using ThreadIdentities = std::map<std::string, std::string>;

struct ProcessSnapshot {
  ProcessSample process;
  ThreadIdentities threads;
};

struct RoomCredentials {
  std::string url;
  std::string token;
};

class SdkLifetime {
public:
  SdkLifetime() {
    if (!livekit::initialize(livekit::LogLevel::Warn)) {
      throw std::runtime_error("LiveKit initialization failed");
    }
  }

  ~SdkLifetime() { livekit::shutdown(); }

  SdkLifetime(const SdkLifetime&) = delete;
  SdkLifetime& operator=(const SdkLifetime&) = delete;
};

class DisconnectTrackingDelegate final : public livekit::RoomDelegate {
public:
  void onDisconnected(livekit::Room&, const livekit::DisconnectedEvent& event) override {
    {
      const std::scoped_lock lock(mutex_);
      reason_ = event.reason;
      ++disconnect_count_;
    }
    condition_.notify_all();
  }

  void onRoomEos(livekit::Room&, const livekit::RoomEosEvent&) override {
    {
      const std::scoped_lock lock(mutex_);
      ++eos_count_;
    }
    condition_.notify_all();
  }

  bool waitForTeardown(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, timeout, [this]() { return disconnect_count_ > 0 && eos_count_ > 0; });
  }

  void requireDisconnect(livekit::DisconnectReason expected_reason) const {
    const std::scoped_lock lock(mutex_);
    if (disconnect_count_ != 1 || reason_ != expected_reason) {
      throw std::runtime_error("unexpected room disconnect event");
    }
  }

  void requireServerTeardown() const {
    const std::scoped_lock lock(mutex_);
    if (disconnect_count_ != 1 || eos_count_ != 1 || reason_ != livekit::DisconnectReason::RoomDeleted) {
      throw std::runtime_error("unexpected server room teardown events");
    }
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  livekit::DisconnectReason reason_{livekit::DisconnectReason::Unknown};
  int disconnect_count_{0};
  int eos_count_{0};
};

std::string_view scenarioName(Scenario scenario) {
  switch (scenario) {
    case Scenario::AudioTrack:
      return "audio-track";
    case Scenario::VideoTrack:
      return "video-track";
    case Scenario::DataTrack:
      return "data-track";
    case Scenario::DataPacketSend:
      return "data-packet-send";
    case Scenario::DataPacketReceive:
      return "data-packet-receive";
    case Scenario::RoomReuse:
      return "room-reuse";
    case Scenario::RoomClientLeave:
      return "room-client-leave";
    case Scenario::RoomServerDelete:
      return "room-server-delete";
    case Scenario::CaptureClock:
      return "capture-clock";
    case Scenario::CapturePattern:
      return "capture-pattern";
    case Scenario::CaptureGstreamer:
      return "capture-gstreamer";
  }
  throw std::runtime_error("unknown scenario");
}

Scenario parseScenario(std::string_view value) {
  if (value == "audio-track") {
    return Scenario::AudioTrack;
  }
  if (value == "video-track") {
    return Scenario::VideoTrack;
  }
  if (value == "data-track") {
    return Scenario::DataTrack;
  }
  if (value == "data-packet-send") {
    return Scenario::DataPacketSend;
  }
  if (value == "data-packet-receive") {
    return Scenario::DataPacketReceive;
  }
  if (value == "room-reuse") {
    return Scenario::RoomReuse;
  }
  if (value == "room-client-leave") {
    return Scenario::RoomClientLeave;
  }
  if (value == "room-server-delete") {
    return Scenario::RoomServerDelete;
  }
  if (value == "capture-clock") {
    return Scenario::CaptureClock;
  }
  if (value == "capture-pattern") {
    return Scenario::CapturePattern;
  }
  if (value == "capture-gstreamer") {
    return Scenario::CaptureGstreamer;
  }
  throw std::runtime_error("invalid value for --scenario");
}

std::uint64_t parseUnsigned(std::string_view value, std::string_view option) {
  std::uint64_t parsed = 0;
  const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
  if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
    throw std::runtime_error("invalid value for " + std::string(option));
  }
  return parsed;
}

double parseNonnegativeDouble(std::string_view value, std::string_view option) {
  double parsed = 0.0;
  const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
  if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || !std::isfinite(parsed) || parsed < 0.0) {
    throw std::runtime_error("invalid value for " + std::string(option));
  }
  return parsed;
}

Options parseOptions(int argc, char* argv[]) {
  Options options;
  bool advisory_rss_limit_set = false;
  bool advisory_thread_limit_set = false;
  for (int index = 1; index < argc; ++index) {
    const std::string_view option(argv[index]);
    if (index + 1 >= argc) {
      throw std::runtime_error("missing value for " + std::string(option));
    }
    const std::string_view value(argv[++index]);
    if (option == "--scenario") {
      options.scenario = parseScenario(value);
    } else if (option == "--iterations") {
      options.iterations = parseUnsigned(value, option);
    } else if (option == "--warmup") {
      options.warmup = parseUnsigned(value, option);
    } else if (option == "--max-rss-growth-mib") {
      options.max_rss_growth_mib = parseNonnegativeDouble(value, option);
    } else if (option == "--max-thread-growth") {
      options.max_thread_growth = parseUnsigned(value, option);
    } else if (option == "--advisory-max-rss-growth-mib") {
      options.advisory_max_rss_growth_mib = parseNonnegativeDouble(value, option);
      advisory_rss_limit_set = true;
    } else if (option == "--advisory-max-thread-growth") {
      options.advisory_max_thread_growth = parseUnsigned(value, option);
      advisory_thread_limit_set = true;
    } else {
      throw std::runtime_error("unknown option: " + std::string(option));
    }
  }
  if (!advisory_rss_limit_set) {
    options.advisory_max_rss_growth_mib = options.max_rss_growth_mib;
  }
  if (!advisory_thread_limit_set) {
    options.advisory_max_thread_growth = options.max_thread_growth;
  }
  if (options.warmup == 0 || options.warmup >= options.iterations) {
    throw std::runtime_error("--warmup must be between 1 and --iterations - 1");
  }
  return options;
}

std::uint64_t statusValue(std::string_view line) {
  const auto separator = line.find(':');
  if (separator == std::string_view::npos) {
    throw std::runtime_error("malformed /proc/self/status value");
  }
  line.remove_prefix(separator + 1);
  while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())) != 0) {
    line.remove_prefix(1);
  }
  const auto end = line.find_first_not_of("0123456789");
  return parseUnsigned(line.substr(0, end), "/proc/self/status");
}

ProcessSample sampleProcess() {
  ProcessSample sample;
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      sample.rss_kib = statusValue(line);
    } else if (line.rfind("Threads:", 0) == 0) {
      sample.threads = statusValue(line);
    }
  }
  if (sample.rss_kib == 0 || sample.threads == 0) {
    throw std::runtime_error("failed to read RSS or thread count from /proc/self/status");
  }
  return sample;
}

ThreadIdentities sampleThreads() {
  ThreadIdentities threads;
  std::error_code error;
  std::filesystem::directory_iterator iterator("/proc/self/task", error);
  const std::filesystem::directory_iterator end;
  while (!error && iterator != end) {
    std::ifstream comm(iterator->path() / "comm");
    std::string name;
    if (std::getline(comm, name) && !name.empty()) {
      threads.emplace(iterator->path().filename().string(), std::move(name));
    }
    iterator.increment(error);
  }
  return threads;
}

ProcessSnapshot sampleProcessSnapshot() { return {sampleProcess(), sampleThreads()}; }

ProcessSnapshot sampleQuiescentProcess() {
  auto snapshot = sampleProcessSnapshot();
  auto stable_since = std::chrono::steady_clock::now();
  const auto deadline = stable_since + kThreadQuiescenceTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kThreadQuiescencePollInterval);
    auto next = sampleProcessSnapshot();
    if (next.threads != snapshot.threads) {
      stable_since = std::chrono::steady_clock::now();
    } else if (std::chrono::steady_clock::now() - stable_since >= kThreadQuiescencePeriod) {
      return next;
    }
    snapshot = std::move(next);
  }
  std::cerr << "memory tester: thread count did not quiesce within "
            << std::chrono::duration_cast<std::chrono::milliseconds>(kThreadQuiescenceTimeout).count()
            << " ms; using the latest sample\n";
  return snapshot;
}

ThreadNameCounts countThreadNames(const ThreadIdentities& threads) {
  ThreadNameCounts counts;
  for (const auto& [id, name] : threads) {
    static_cast<void>(id);
    ++counts[name];
  }
  return counts;
}

std::string formatThreadNames(const ThreadIdentities& threads) {
  std::ostringstream output;
  bool first = true;
  for (const auto& [name, count] : countThreadNames(threads)) {
    if (!first) {
      output << ", ";
    }
    output << name << '=' << count;
    first = false;
  }
  return output.str();
}

std::string formatThreadNameDelta(const ThreadIdentities& before_threads, const ThreadIdentities& after_threads) {
  const auto before = countThreadNames(before_threads);
  const auto after = countThreadNames(after_threads);
  ThreadNameCounts names = before;
  names.insert(after.begin(), after.end());

  std::ostringstream output;
  bool first = true;
  for (const auto& [name, unused] : names) {
    static_cast<void>(unused);
    const auto before_entry = before.find(name);
    const auto after_entry = after.find(name);
    const auto before_count = before_entry == before.end() ? 0 : before_entry->second;
    const auto after_count = after_entry == after.end() ? 0 : after_entry->second;
    const auto delta = static_cast<std::int64_t>(after_count) - static_cast<std::int64_t>(before_count);
    if (delta == 0) {
      continue;
    }
    if (!first) {
      output << ", ";
    }
    output << name << '=' << (delta > 0 ? "+" : "") << delta;
    first = false;
  }
  return output.str();
}

double kibToMib(std::uint64_t kib) { return static_cast<double>(kib) / 1024.0; }

double kibToMib(std::int64_t kib) { return static_cast<double>(kib) / 1024.0; }

RoomCredentials roomCredentials() {
  const char* url = std::getenv("LIVEKIT_URL");
  const char* token = std::getenv("LIVEKIT_TOKEN_A");
  if (url == nullptr || token == nullptr || *url == '\0' || *token == '\0') {
    throw std::runtime_error("memory scenarios require LIVEKIT_URL and LIVEKIT_TOKEN_A");
  }
  return {url, token};
}

void connectRoom(livekit::Room& room, const RoomCredentials& credentials) {
  if (!room.connect(credentials.url, credentials.token, livekit::RoomOptions{})) {
    throw std::runtime_error("room connection failed");
  }
  if (room.connectionState() != livekit::ConnectionState::Connected || room.localParticipant().expired()) {
    throw std::runtime_error("room did not reach a connected state");
  }
}

// Exercises SDK startup, room connection, audio publication and capture,
// explicit unpublication, client disconnect, and complete process-side teardown.
void runAudioTrackCycle(const RoomCredentials& credentials) {
  SdkLifetime sdk;
  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  auto audio_source = std::make_shared<livekit::AudioSource>(48'000, 1);
  auto audio_track = livekit::LocalAudioTrack::createLocalAudioTrack("memory-audio", audio_source);
  if (!audio_track) {
    throw std::runtime_error("failed to create local audio track");
  }

  auto participant = room.localParticipant().lock();
  if (!participant) {
    throw std::runtime_error("local participant expired before publishing audio track");
  }
  livekit::TrackPublishOptions publish_options;
  publish_options.source = livekit::TrackSource::SOURCE_MICROPHONE;
  participant->publishTrack(audio_track, publish_options);
  const auto publication = audio_track->publication();
  if (!publication) {
    throw std::runtime_error("failed to publish local audio track");
  }

  auto frame = livekit::AudioFrame::create(48'000, 1, 480);
  std::fill(frame.data().begin(), frame.data().end(), 100);
  for (int frame_index = 0; frame_index < kFramesPerCycle; ++frame_index) {
    audio_source->captureFrame(frame, 1'000);
  }

  participant->unpublishTrack(publication->sid());
  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  delegate.requireDisconnect(livekit::DisconnectReason::ClientInitiated);
}

// Exercises SDK startup, room connection, video publication and capture,
// encoder/resource teardown, explicit unpublication, and client disconnect.
void runVideoTrackCycle(const RoomCredentials& credentials) {
  SdkLifetime sdk;
  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  auto video_source = std::make_shared<livekit::VideoSource>(640, 360);
  auto video_track = livekit::LocalVideoTrack::createLocalVideoTrack("memory-video", video_source);
  if (!video_track) {
    throw std::runtime_error("failed to create local video track");
  }

  auto participant = room.localParticipant().lock();
  if (!participant) {
    throw std::runtime_error("local participant expired before publishing video track");
  }
  livekit::TrackPublishOptions publish_options;
  publish_options.source = livekit::TrackSource::SOURCE_CAMERA;
  publish_options.simulcast = false;
  participant->publishTrack(video_track, publish_options);
  const auto publication = video_track->publication();
  if (!publication) {
    throw std::runtime_error("failed to publish local video track");
  }

  auto frame = livekit::VideoFrame::create(640, 360, livekit::VideoBufferType::I420);
  std::fill(frame.data(), frame.data() + frame.dataSize(), 0x7f);
  for (int frame_index = 0; frame_index < kFramesPerCycle; ++frame_index) {
    video_source->captureFrame(frame);
  }

  participant->unpublishTrack(publication->sid());
  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  delegate.requireDisconnect(livekit::DisconnectReason::ClientInitiated);
}

// Exercises data-track publication, payload enqueueing, explicit unpublication,
// and room teardown while the SDK remains initialized across cycles.
void runDataTrackCycle(const RoomCredentials& credentials) {
  class SubscriberDelegate final : public livekit::RoomDelegate {
  public:
    void onDataTrackPublished(livekit::Room&, const livekit::DataTrackPublishedEvent& event) override {
      if (event.track && event.track->info().name == "memory-data") {
        std::lock_guard<std::mutex> lock(mutex_);
        track_ = event.track;
        published_.notify_one();
      }
    }

    std::shared_ptr<livekit::RemoteDataTrack> waitForTrack() {
      std::unique_lock<std::mutex> lock(mutex_);
      published_.wait_for(lock, 5s, [&]() { return track_ != nullptr; });
      return track_;
    }

  private:
    std::mutex mutex_;
    std::condition_variable published_;
    std::shared_ptr<livekit::RemoteDataTrack> track_;
  } subscriber_delegate;

  const char* subscriber_token = std::getenv("LIVEKIT_TOKEN_B");
  if (subscriber_token == nullptr || *subscriber_token == '\0') {
    throw std::runtime_error("the data track memory scenario requires LIVEKIT_TOKEN_B");
  }
  livekit::Room subscriber;
  subscriber.setDelegate(&subscriber_delegate);
  connectRoom(subscriber, {credentials.url, subscriber_token});

  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  auto participant = room.localParticipant().lock();
  if (!participant) {
    throw std::runtime_error("local participant expired before publishing data track");
  }
  auto publish_result = participant->publishDataTrack("memory-data");
  if (!publish_result) {
    throw std::runtime_error("failed to publish local data track");
  }

  const auto& track = publish_result.value();
  const auto remote_track = subscriber_delegate.waitForTrack();
  if (!remote_track) {
    throw std::runtime_error("subscriber did not discover the memory data track");
  }
  const auto subscription = remote_track->subscribe();
  if (!subscription) {
    throw std::runtime_error("failed to subscribe to the memory data track: " + subscription.error().message);
  }

  livekit::DataTrackFrame frame;
  frame.payload.assign(256, 0xFA);
  for (int frame_index = 0; frame_index < kFramesPerCycle; ++frame_index) {
    frame.user_timestamp = static_cast<std::uint64_t>(frame_index);
    const auto result = track->tryPush(frame);
    if (!result) {
      throw std::runtime_error("failed to push local data track frame: " + result.error().message);
    }
  }

  track->unpublishDataTrack();
  if (track->isPublished()) {
    throw std::runtime_error("local data track remained published");
  }
  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  delegate.requireDisconnect(livekit::DisconnectReason::ClientInitiated);
}

// Keep connections open across samples so room churn does not mask packet retention.
// At the default settings, 80 measured batches carry 40 MiB of user data.
class DataPacketSession final : public livekit::RoomDelegate {
public:
  DataPacketSession(const RoomCredentials& credentials, bool receive) {
    if (receive) {
      const char* token = std::getenv("LIVEKIT_TOKEN_B");
      if (token == nullptr || *token == '\0') {
        throw std::runtime_error("data-packet-receive requires LIVEKIT_TOKEN_B");
      }
      receiver_ = std::make_unique<livekit::Room>();
      receiver_->setDelegate(this);
      connectRoom(*receiver_, {credentials.url, token});
    }
    connectRoom(sender_, credentials);
  }

  void onUserPacketReceived(livekit::Room&, const livekit::UserDataPacketEvent& event) override {
    if (event.topic == topic_ && event.data == payload_) {
      ++received_;
    }
  }

  void runBatch() {
    const auto participant = sender_.localParticipant().lock();
    if (!participant) {
      throw std::runtime_error("data packet sender disconnected");
    }
    for (int i = 0; i < 64; ++i) {
      participant->publishData(payload_, true, {}, topic_);
      ++sent_;
    }
    if (!receiver_) {
      return;
    }
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (received_ < sent_) {
      if (std::chrono::steady_clock::now() >= deadline) {
        throw std::runtime_error("received " + std::to_string(received_.load()) + " of " + std::to_string(sent_) +
                                 " data packets");
      }
      std::this_thread::sleep_for(5ms);
    }
  }

private:
  const std::string topic_{"memory-data-packet"};
  const std::vector<std::uint8_t> payload_ = std::vector<std::uint8_t>(8192, 0x5a);
  std::atomic<std::uint64_t> received_{0};
  std::uint64_t sent_{0};
  livekit::Room sender_;
  std::unique_ptr<livekit::Room> receiver_;
};

// Exercises repeated connect/disconnect cycles on one Room instance to detect
// connection state, participant, listener, or FFI resources retained by reuse.
void runRoomReuseCycle(livekit::Room& room, const RoomCredentials& credentials) {
  connectRoom(room, credentials);
  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  if (room.connectionState() != livekit::ConnectionState::Disconnected || !room.localParticipant().expired()) {
    throw std::runtime_error("reused room disconnect did not tear down local state");
  }
}

// Exercises application-initiated disconnect and destruction of a fresh Room,
// including local-participant cleanup and the expected disconnect callback.
void runRoomClientLeaveCycle(const RoomCredentials& credentials) {
  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  if (room.connectionState() != livekit::ConnectionState::Disconnected || !room.localParticipant().expired()) {
    throw std::runtime_error("client room disconnect did not tear down local state");
  }
  delegate.requireDisconnect(livekit::DisconnectReason::ClientInitiated);
}

// Exercises server-initiated room deletion while one published video track is
// still attached. Teardown must release that publication after the peer
// connection has already closed; unpublishing first avoids the leak this
// scenario targets. The synthetic track uses the default software-capable
// encoder so the scenario can run in CI.
void runRoomServerDeleteCycle(const RoomCredentials& credentials) {
  if (std::string_view(credentials.url) != kLocalTestLiveKitUrl) {
    throw std::runtime_error("room-server-delete requires LIVEKIT_URL=ws://localhost:7880");
  }

  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  auto participant = room.localParticipant().lock();
  if (!participant) {
    throw std::runtime_error("local participant expired before publishing video track");
  }

  auto video_source = std::make_shared<livekit::VideoSource>(640, 360);
  auto video_track = livekit::LocalVideoTrack::createLocalVideoTrack("memory-video", video_source);
  if (!video_track) {
    throw std::runtime_error("failed to create local video track");
  }
  livekit::TrackPublishOptions publish_options;
  publish_options.source = livekit::TrackSource::SOURCE_CAMERA;
  publish_options.simulcast = false;
  participant->publishTrack(video_track, publish_options);
  if (!video_track->publication()) {
    throw std::runtime_error("failed to publish local video track");
  }

  auto frame = livekit::VideoFrame::create(640, 360, livekit::VideoBufferType::I420);
  std::fill(frame.data(), frame.data() + frame.dataSize(), 0x7f);
  for (int frame_index = 0; frame_index < kFramesPerCycle; ++frame_index) {
    video_source->captureFrame(frame);
  }

  // The room name is fixed rather than interpolating untrusted environment data into the command.
  if (std::system("lk --dev room delete --yes cpp_data_track_test") != 0) {
    throw std::runtime_error("failed to delete local test room");
  }
  if (!delegate.waitForTeardown(10s)) {
    throw std::runtime_error("timed out waiting for server room teardown");
  }
  if (room.connectionState() != livekit::ConnectionState::Disconnected || !room.localParticipant().expired()) {
    throw std::runtime_error("server room deletion did not tear down local state");
  }
  delegate.requireServerTeardown();
}

#if LIVEKIT_CAPTURE_ENABLED
template <typename Config>
void runCaptureSourceCycle(const RoomCredentials& credentials, Config config, const char* track_name) {
  SdkLifetime sdk;
  DisconnectTrackingDelegate delegate;
  livekit::Room room;
  room.setDelegate(&delegate);
  connectRoom(room, credentials);

  auto created = livekit::capture::CaptureSource::create(std::move(config)).get();
  if (!created) {
    throw std::runtime_error("failed to create capture source: " + created.error().message);
  }
  auto capture = std::move(created).value();
  auto track = livekit::LocalVideoTrack::createLocalVideoTrack(track_name, capture->videoSource());
  if (!track) {
    throw std::runtime_error("failed to create capture video track");
  }

  auto participant = room.localParticipant().lock();
  if (!participant) {
    throw std::runtime_error("local participant expired before publishing capture track");
  }
  livekit::TrackPublishOptions publish_options;
  publish_options.source = livekit::TrackSource::SOURCE_CAMERA;
  publish_options.simulcast = false;
  participant->publishTrack(track, capture->publishOptions(publish_options));
  const auto publication = track->publication();
  if (!publication) {
    throw std::runtime_error("failed to publish capture video track");
  }

  const auto started = capture->start();
  if (!started) {
    throw std::runtime_error("failed to start capture source: " + started.error().message);
  }
  std::this_thread::sleep_for(kCaptureRunPeriod);
  const auto stopped = capture->stop();
  if (!stopped) {
    throw std::runtime_error("failed to stop capture source: " + stopped.error().message);
  }
  const auto finished = capture->join().get();
  if (!finished) {
    throw std::runtime_error("capture source failed: " + finished.error().message);
  }
  if (finished.value().exit != livekit::capture::CaptureExit::Stopped ||
      finished.value().frames_captured < static_cast<std::uint64_t>(kFramesPerCycle)) {
    throw std::runtime_error("capture source stopped before producing the minimum frame count");
  }

  participant->unpublishTrack(publication->sid());
  if (!room.disconnect()) {
    throw std::runtime_error("client room disconnect failed");
  }
  delegate.requireDisconnect(livekit::DisconnectReason::ClientInitiated);
}

// Exercises clock-source creation, publication, pump synchronization,
// encoder/resource teardown, and complete SDK shutdown.
void runCaptureClockCycle(const RoomCredentials& credentials) {
  runCaptureSourceCycle(credentials, livekit::capture::ClockVideoSourceConfig{{640, 360}, kCaptureFramerateFps},
                        "memory-capture-clock");
}

// Exercises pattern-source creation, publication, pump synchronization,
// encoder/resource teardown, and complete SDK shutdown.
void runCapturePatternCycle(const RoomCredentials& credentials) {
  runCaptureSourceCycle(
      credentials,
      livekit::capture::PatternVideoSourceConfig{{640, 360}, kCaptureFramerateFps, livekit::capture::Pattern::Gradient},
      "memory-capture-pattern");
}

// Exercises a software-only GStreamer producer and encoder, encoded-frame
// ingest, publication, pump synchronization, and complete SDK shutdown.
void runCaptureGstreamerCycle(const RoomCredentials& credentials) {
  livekit::capture::GstreamerVideoSourceConfig config;
  config.pipeline =
      "videotestsrc is-live=true ! video/x-raw,width=640,height=360,framerate=30/1 ! "
      "vp8enc name=lk_encoder deadline=1 target-bitrate=500000 ! "
      "appsink name=lk_appsink max-buffers=2 drop=true";
  config.codec = livekit::VideoCodec::VP8;
  config.resolution = livekit::capture::CaptureResolution{640, 360};
  config.rate_control = livekit::capture::GstreamerRateControl{"lk_encoder", "target-bitrate",
                                                               livekit::capture::GstreamerBitrateUnit::Bps};
  runCaptureSourceCycle(credentials, std::move(config), "memory-capture-gstreamer");
}
#endif

void runCycle(Scenario scenario, const RoomCredentials& credentials, livekit::Room* reusable_room,
              DataPacketSession* packets) {
  switch (scenario) {
    case Scenario::AudioTrack:
      runAudioTrackCycle(credentials);
      return;
    case Scenario::VideoTrack:
      runVideoTrackCycle(credentials);
      return;
    case Scenario::DataTrack:
      runDataTrackCycle(credentials);
      return;
    case Scenario::DataPacketSend:
    case Scenario::DataPacketReceive:
      if (!packets) {
        throw std::runtime_error("missing data packet session");
      }
      packets->runBatch();
      return;
    case Scenario::RoomReuse:
      if (reusable_room == nullptr) {
        throw std::runtime_error("room-reuse scenario is missing its persistent room");
      }
      runRoomReuseCycle(*reusable_room, credentials);
      return;
    case Scenario::RoomClientLeave:
      runRoomClientLeaveCycle(credentials);
      return;
    case Scenario::RoomServerDelete:
      runRoomServerDeleteCycle(credentials);
      return;
#if LIVEKIT_CAPTURE_ENABLED
    case Scenario::CaptureClock:
      runCaptureClockCycle(credentials);
      return;
    case Scenario::CapturePattern:
      runCapturePatternCycle(credentials);
      return;
    case Scenario::CaptureGstreamer:
      runCaptureGstreamerCycle(credentials);
      return;
#else
    case Scenario::CaptureClock:
    case Scenario::CapturePattern:
    case Scenario::CaptureGstreamer:
      throw std::runtime_error("capture scenarios require a capture-enabled SDK build");
#endif
  }
  throw std::runtime_error("unknown scenario");
}

} // namespace

int main(int argc, char* argv[]) {
  try {
    const Options options = parseOptions(argc, argv);
    const RoomCredentials credentials = roomCredentials();
    const bool per_cycle_sdk = options.scenario == Scenario::AudioTrack || options.scenario == Scenario::VideoTrack ||
                               options.scenario == Scenario::CaptureClock ||
                               options.scenario == Scenario::CapturePattern ||
                               options.scenario == Scenario::CaptureGstreamer;
    std::unique_ptr<SdkLifetime> room_sdk;
    if (!per_cycle_sdk) {
      room_sdk = std::make_unique<SdkLifetime>();
    }
    std::unique_ptr<livekit::Room> reusable_room;
    if (options.scenario == Scenario::RoomReuse) {
      reusable_room = std::make_unique<livekit::Room>();
    }

    std::unique_ptr<DataPacketSession> packets;
    if (options.scenario == Scenario::DataPacketSend || options.scenario == Scenario::DataPacketReceive) {
      packets = std::make_unique<DataPacketSession>(credentials, options.scenario == Scenario::DataPacketReceive);
    }
    const ProcessSnapshot initial = sampleProcessSnapshot();
    ProcessSnapshot warmup;
    ProcessSnapshot final;
    std::uint64_t sustained_thread_growth_iteration = 0;
    ProcessSnapshot sustained_thread_growth;
    for (std::uint64_t iteration = 1; iteration <= options.iterations; ++iteration) {
      runCycle(options.scenario, credentials, reusable_room.get(), packets.get());
      std::this_thread::sleep_for(100ms);
      if (iteration == options.warmup) {
        warmup = sampleQuiescentProcess();
      } else if (iteration == options.iterations) {
        final = sampleQuiescentProcess();
      } else if (iteration > options.warmup) {
        auto current = sampleProcessSnapshot();
        if (current.process.threads <= warmup.process.threads) {
          sustained_thread_growth_iteration = 0;
          sustained_thread_growth = {};
        } else if (sustained_thread_growth_iteration == 0) {
          sustained_thread_growth_iteration = iteration;
          sustained_thread_growth = std::move(current);
        }
      }
    }

    const auto warmup_rss_growth =
        static_cast<std::int64_t>(warmup.process.rss_kib) - static_cast<std::int64_t>(initial.process.rss_kib);
    const auto final_rss_growth =
        static_cast<std::int64_t>(final.process.rss_kib) - static_cast<std::int64_t>(warmup.process.rss_kib);
    const auto warmup_thread_growth =
        static_cast<std::int64_t>(warmup.process.threads) - static_cast<std::int64_t>(initial.process.threads);
    const auto final_thread_growth =
        static_cast<std::int64_t>(final.process.threads) - static_cast<std::int64_t>(warmup.process.threads);
    const bool passed = kibToMib(final_rss_growth) <= options.max_rss_growth_mib &&
                        final_thread_growth <= static_cast<std::int64_t>(options.max_thread_growth);
    const bool advisory_passed = kibToMib(final_rss_growth) <= options.advisory_max_rss_growth_mib &&
                                 final_thread_growth <= static_cast<std::int64_t>(options.advisory_max_thread_growth);
    if (final_thread_growth > 0) {
      if (sustained_thread_growth_iteration == 0) {
        sustained_thread_growth_iteration = options.iterations;
        sustained_thread_growth = final;
      }
      std::cerr << "memory tester: final thread growth sustained since cycle " << sustained_thread_growth_iteration
                << "; warmup={" << formatThreadNames(warmup.threads) << "}; growth-start={"
                << formatThreadNames(sustained_thread_growth.threads) << "}; final={"
                << formatThreadNames(final.threads) << "}; warmup-to-final delta={"
                << formatThreadNameDelta(warmup.threads, final.threads) << "}\n";
    }
    std::cout << std::fixed << std::setprecision(2) << "memory tester: scenario=" << scenarioName(options.scenario)
              << ", RSS 0 " << kibToMib(initial.process.rss_kib) << " -> warmup " << kibToMib(warmup.process.rss_kib)
              << " MiB (" << kibToMib(warmup_rss_growth) << " MiB) -> final " << kibToMib(final.process.rss_kib)
              << " MiB (" << kibToMib(final_rss_growth) << " MiB), threads 0 " << initial.process.threads
              << " -> warmup " << warmup.process.threads << " (" << warmup_thread_growth << ") -> final "
              << final.process.threads << " (" << final_thread_growth << "), verdict=" << (passed ? "PASS" : "FAIL")
              << ", advisory=" << (advisory_passed ? "PASS" : "FAIL") << '\n';
    return passed ? 0 : 1;
  } catch (const std::exception& error) {
    std::cerr << "memory tester failed: " << error.what() << '\n';
    return 1;
  }
}
