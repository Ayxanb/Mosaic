#include <doctest.h>

#if defined(MOSAIC_ENABLE_AUDIO) && MOSAIC_ENABLE_AUDIO

#include "data/tone_ogg.inl"

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/zip_pack.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/ecs/world_origin.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

/* Build a valid 16-bit mono PCM WAV buffer in memory. */
std::vector<u8> MakeSyntheticWav(u32 sample_rate, u32 num_frames, double hz = 440.0) {
  constexpr u16 kNumChannels = 1u;
  constexpr u16 kBitsPerSample = 16u;
  const u32 byte_rate = sample_rate * kNumChannels * (kBitsPerSample / 8u);
  const u16 block_align = static_cast<u16>(kNumChannels * (kBitsPerSample / 8u));
  const u32 data_size = num_frames * block_align;
  const u32 riff_size = 36u + data_size;

  std::vector<u8> out;
  out.reserve(44u + data_size);

  auto append_bytes = [&](const void *ptr, std::size_t n) {
    const auto *p = static_cast<const u8 *>(ptr);
    out.insert(out.end(), p, p + n);
  };
  auto append_u16 = [&](u16 v) {
    u8 b[2] = {static_cast<u8>(v & 0xFFu), static_cast<u8>((v >> 8u) & 0xFFu)};
    append_bytes(b, 2u);
  };
  auto append_u32 = [&](u32 v) {
    u8 b[4] = {static_cast<u8>(v & 0xFFu), static_cast<u8>((v >> 8u) & 0xFFu),
               static_cast<u8>((v >> 16u) & 0xFFu), static_cast<u8>((v >> 24u) & 0xFFu)};
    append_bytes(b, 4u);
  };

  append_bytes("RIFF", 4u);
  append_u32(riff_size);
  append_bytes("WAVE", 4u);
  append_bytes("fmt ", 4u);
  append_u32(16u);
  append_u16(1u); /* PCM */
  append_u16(kNumChannels);
  append_u32(sample_rate);
  append_u32(byte_rate);
  append_u16(block_align);
  append_u16(kBitsPerSample);
  append_bytes("data", 4u);
  append_u32(data_size);

  constexpr double kTwoPi = 6.28318530717958647692;
  for (u32 i = 0u; i < num_frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(sample_rate);
    const i16 sample = static_cast<i16>(std::sin(kTwoPi * hz * t) * 12000.0);
    append_u16(static_cast<u16>(sample));
  }
  return out;
}

struct ScopedTempDir {
  std::filesystem::path path;

  explicit ScopedTempDir(const std::string &suffix) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           ("mosaic_audio_test_" + suffix + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }

  bool WriteFile(const std::string &rel, const std::vector<u8> &data) const {
    const auto full = path / rel;
    std::error_code ec;
    std::filesystem::create_directories(full.parent_path(), ec);
    std::ofstream ofs(full, std::ios::binary | std::ios::trunc);
    if (!ofs)
      return false;
    ofs.write(reinterpret_cast<const char *>(data.data()),
              static_cast<std::streamsize>(data.size()));
    return ofs.good();
  }
};

template <typename Pred>
bool WaitUntil(Pred &&pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred();
}

std::vector<u8> ToneOgg() { return {std::begin(kToneOgg), std::end(kToneOgg)}; }

constexpr mosaic::audio::RuntimeConfig kNullOutput{.output = mosaic::audio::AudioOutput::Null};
constexpr mosaic::audio::RuntimeConfig kOffline{.output = mosaic::audio::AudioOutput::Offline};

/* A loose-directory asset store plus an offline mixer whose output the test can measure. */
struct OfflineMix {
  ScopedTempDir tmp;
  mosaic::Assets assets;
  mosaic::audio::Runtime runtime;

  explicit OfflineMix(const std::string &name) : tmp(name) {
    REQUIRE(assets.MountDirectory("test_pack", tmp.path.string()).has_value());
    runtime.SetAssets(&assets);
    REQUIRE(runtime.Initialize(kOffline).has_value());
  }
  ~OfflineMix() {
    runtime.Shutdown();
    runtime.SetAssets(nullptr);
  }

  /* RMS level of the next `frames` mixed frames. */
  f32 Level(std::size_t frames = 4800u) {
    std::vector<f32> mix(frames * mosaic::audio::kOfflineChannels);
    CHECK(runtime.Render(mix) == frames);
    double sum = 0.0;
    for (const f32 sample : mix)
      sum += static_cast<double>(sample) * sample;
    return static_cast<f32>(std::sqrt(sum / static_cast<double>(mix.size())));
  }

  bool WaitForVoices(u32 count) {
    return WaitUntil(
        [&] { return runtime.PendingDecodeCount() == 0u && runtime.ActiveVoiceCount() == count; });
  }

  mosaic::audio::VoiceHandle Play(const std::string &path, f32 occlusion = 0.0f,
                                  bool stream = false) {
    mosaic::audio::OneShot3DDesc desc{};
    desc.asset_path = path;
    desc.spatial = false;
    desc.stream = stream;
    desc.occlusion = occlusion;
    return runtime.PlayOneShot3D(desc);
  }
};

} /* namespace */

TEST_SUITE("AudioAsyncAndStreaming") {

  TEST_CASE("Audio Runtime preloads and plays sounds asynchronously off-mutex") {
    ScopedTempDir tmp("async_preload");
    const auto wav = MakeSyntheticWav(22050u, 22050u); /* 1 second */
    REQUIRE(tmp.WriteFile("sfx/ping.wav", wav));
    REQUIRE(tmp.WriteFile("sfx/boom.wav", wav));
    REQUIRE(tmp.WriteFile("sfx/sync.wav", wav));

    mosaic::Assets assets;
    REQUIRE(assets.MountDirectory("test_pack", tmp.path.string()).has_value());

    mosaic::audio::Runtime runtime;
    runtime.SetAssets(&assets);
    REQUIRE(runtime.Initialize(kNullOutput).has_value());

    /* 1. Off-thread async preload populates decoded cache without blocking. */
    CHECK_FALSE(runtime.IsSoundCached("sfx/ping.wav"));
    runtime.PreloadSoundAsync("sfx/ping.wav");
    REQUIRE(WaitUntil([&] {
      return runtime.PendingDecodeCount() == 0u && runtime.IsSoundCached("sfx/ping.wav");
    }));
    CHECK(runtime.DecodedCacheEntryCount() == 1u);
    CHECK(runtime.DecodedCacheBytes() > 0u);

    /* 2. PlayOneShot3D decodes off-thread and starts playback automatically. */
    mosaic::audio::OneShot3DDesc desc{};
    desc.asset_path = "sfx/boom.wav";
    desc.bus = mosaic::ecs::AudioBus::SFX;
    desc.spatial = false;
    desc.stream = false;
    runtime.PlayOneShot3D(desc);
    REQUIRE(WaitUntil([&] {
      return runtime.PendingDecodeCount() == 0u && runtime.IsSoundCached("sfx/boom.wav") &&
             runtime.ActiveVoiceCount() >= 1u;
    }));
    CHECK(runtime.DecodedCacheEntryCount() == 2u);

    /* 3. Synchronous LoadSound decodes off-mutex and populates the cache. */
    auto loaded = runtime.LoadSound("sfx/sync.wav");
    REQUIRE(loaded != nullptr);
    CHECK(loaded->channels == 1u);
    CHECK(loaded->sample_rate == 22050u);
    CHECK(loaded->samples.size() == 22050u);
    CHECK(runtime.IsSoundCached("sfx/sync.wav"));
    CHECK(runtime.DecodedCacheEntryCount() == 3u);

    runtime.Shutdown();
    runtime.SetAssets(nullptr);
    CHECK_FALSE(runtime.IsInitialized());
    CHECK(runtime.PendingDecodeCount() == 0u);
    CHECK(runtime.ActiveVoiceCount() == 0u);
  }

  TEST_CASE("Audio Runtime shuts down cleanly with in-flight async decodes") {
    ScopedTempDir tmp("shutdown_inflight");
    const auto wav = MakeSyntheticWav(22050u, 44100u); /* 2 seconds */
    constexpr int kFileCount = 16;
    for (int i = 0; i < kFileCount; ++i) {
      REQUIRE(tmp.WriteFile("sfx/burst_" + std::to_string(i) + ".wav", wav));
    }

    mosaic::Assets assets;
    REQUIRE(assets.MountDirectory("test_pack", tmp.path.string()).has_value());

    mosaic::audio::Runtime runtime;
    runtime.SetAssets(&assets);

    /* Stress repeated initialize -> burst async decode -> immediate shutdown. */
    for (int cycle = 0; cycle < 3; ++cycle) {
      REQUIRE(runtime.Initialize(kNullOutput).has_value());
      for (int i = 0; i < kFileCount; ++i) {
        const std::string path = "sfx/burst_" + std::to_string(i) + ".wav";
        if ((i & 1) == 0) {
          runtime.PreloadSoundAsync(path);
        } else {
          mosaic::audio::OneShot3DDesc desc{};
          desc.asset_path = path;
          desc.spatial = false;
          runtime.PlayOneShot3D(desc);
        }
      }
      runtime.Shutdown();
      CHECK_FALSE(runtime.IsInitialized());
      CHECK(runtime.PendingDecodeCount() == 0u);
      CHECK(runtime.ActiveVoiceCount() == 0u);
    }

    runtime.SetAssets(nullptr);
  }

  TEST_CASE("Audio Runtime keeps streaming enabled when Assets is bound without full PCM decode") {
    ScopedTempDir tmp("assets_stream");
    const auto wav = MakeSyntheticWav(22050u, 44100u); /* 2 seconds */
    REQUIRE(tmp.WriteFile("music/ambient.wav", wav));
    REQUIRE(tmp.WriteFile("music/theme.wav", wav));

    mosaic::Assets assets;
    REQUIRE(assets.MountDirectory("test_pack", tmp.path.string()).has_value());

    mosaic::audio::Runtime runtime;
    runtime.SetAssets(&assets);
    REQUIRE(runtime.Initialize(kNullOutput).has_value());

    /* 1. Streaming one-shot with Assets bound must open through AssetsVfs and
       must NOT decode into the full-PCM cache. */
    mosaic::audio::OneShot3DDesc stream_desc{};
    stream_desc.asset_path = "music/ambient.wav";
    stream_desc.bus = mosaic::ecs::AudioBus::SFX;
    stream_desc.spatial = false;
    stream_desc.stream = true;
    runtime.PlayOneShot3D(stream_desc);

    REQUIRE(WaitUntil(
        [&] { return runtime.AssetStreamOpenCount() >= 1u && runtime.ActiveVoiceCount() >= 1u; }));
    CHECK_FALSE(runtime.IsSoundCached("music/ambient.wav"));
    CHECK(runtime.DecodedCacheEntryCount() == 0u);
    CHECK(runtime.DecodedCacheBytes() == 0u);

    /* 2. Streaming AudioSourceComponent with Assets bound must also stream
       through AssetsVfs with zero full-PCM decode cache entries. */
    mosaic::ecs::World world;
    const mosaic::ecs::Entity music_entity = world.Create();
    (void)mosaic::ecs::AddTransform(world, music_entity);
    auto &src = world.Add<mosaic::ecs::AudioSourceComponent>(music_entity);
    src.path = "music/theme.wav";
    src.spatial = false;
    src.stream = true;
    src.auto_play = true;
    src.loop = true;
    src.bus = mosaic::ecs::AudioBus::Music;

    runtime.Update(world, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                   glm::vec3(0.0f, 1.0f, 0.0f));

    REQUIRE(WaitUntil(
        [&] { return runtime.AssetStreamOpenCount() >= 2u && runtime.ActiveVoiceCount() >= 2u; }));
    CHECK_FALSE(runtime.IsSoundCached("music/theme.wav"));
    CHECK(runtime.DecodedCacheEntryCount() == 0u);
    CHECK(runtime.DecodedCacheBytes() == 0u);

    runtime.Shutdown();
    runtime.SetAssets(nullptr);
    CHECK_FALSE(runtime.IsInitialized());
  }

  TEST_CASE("Ogg Vorbis decodes through the sound cache") {
    OfflineMix mix("ogg_decode");
    REQUIRE(mix.tmp.WriteFile("sfx/tone.ogg", ToneOgg()));

    const auto decoded = mix.runtime.LoadSound("sfx/tone.ogg");
    REQUIRE(decoded != nullptr);
    CHECK(decoded->channels == 1u);
    CHECK(decoded->sample_rate == 8000u);
    CHECK(decoded->samples.size() == 2048u);
    CHECK(std::ranges::any_of(decoded->samples, [](f32 s) { return std::abs(s) > 0.01f; }));
  }

  TEST_CASE("AssetReader reads chunks without loading stored entries or loose files") {
    ScopedTempDir tmp("reader");
    const auto wav = MakeSyntheticWav(8000u, 8000u);
    REQUIRE(tmp.WriteFile("loose/a.wav", wav));
    const std::string zip_path = (tmp.path / "pack.zip").string();
    const std::array<mosaic::ZipEntryInput, 2> entries{
        mosaic::ZipEntryInput{.path = "stored.wav", .data = wav, .compress = false},
        mosaic::ZipEntryInput{.path = "deflated.wav", .data = wav, .compress = true}};
    REQUIRE(mosaic::WriteZipArchive(zip_path, entries).has_value());

    mosaic::Assets assets;
    REQUIRE(assets.MountDirectory("loose", (tmp.path / "loose").string()).has_value());
    REQUIRE(assets.MountZip("zipped", zip_path).has_value());

    for (const auto &[path, buffered] :
         {std::pair{"a.wav", false}, {"stored.wav", false}, {"deflated.wav", true}}) {
      CAPTURE(path);
      auto reader = assets.OpenReader(path);
      REQUIRE(reader.has_value());
      CHECK(reader->Size() == wav.size());
      CHECK(reader->IsBuffered() == buffered);

      std::vector<u8> joined;
      std::array<u8, 1000> chunk{};
      for (;;) {
        const auto read = reader->ReadAt(joined.size(), chunk);
        REQUIRE(read.has_value());
        if (*read == 0u)
          break;
        joined.insert(joined.end(), chunk.begin(), chunk.begin() + *read);
      }
      CHECK(joined == wav);
    }
    CHECK_FALSE(assets.OpenReader("missing.wav").has_value());
  }

  TEST_CASE("Ogg and WAV stream out of a zip pack") {
    ScopedTempDir tmp("zip_stream");
    const std::string zip_path = (tmp.path / "pack.zip").string();
    const std::array<mosaic::ZipEntryInput, 3> entries{
        mosaic::ZipEntryInput{.path = "tone.ogg", .data = ToneOgg(), .compress = false},
        mosaic::ZipEntryInput{.path = "tone_deflated.ogg", .data = ToneOgg(), .compress = true},
        mosaic::ZipEntryInput{
            .path = "long.wav", .data = MakeSyntheticWav(22050u, 88200u), .compress = false}};
    REQUIRE(mosaic::WriteZipArchive(zip_path, entries).has_value());

    OfflineMix mix("zip_stream_mix");
    REQUIRE(mix.assets.MountZip("zipped", zip_path).has_value());

    u64 opens = 0u;
    for (const char *path : {"tone.ogg", "tone_deflated.ogg", "long.wav"}) {
      CAPTURE(path);
      const auto voice = mix.Play(path, 0.0f, true);
      REQUIRE(mix.WaitForVoices(1u));
      CHECK(mix.runtime.AssetStreamOpenCount() > opens);
      opens = mix.runtime.AssetStreamOpenCount();
      CHECK(mix.Level(1024u) > 0.01f);
      mix.runtime.StopVoice(voice);
      REQUIRE(mix.WaitForVoices(0u));
    }
    CHECK(mix.runtime.DecodedCacheEntryCount() == 0u);
  }

  TEST_CASE("Voice handles go stale and stale handles are harmless") {
    OfflineMix mix("handles");
    REQUIRE(mix.tmp.WriteFile("long.wav", MakeSyntheticWav(8000u, 16000u)));
    REQUIRE(mix.tmp.WriteFile("short.wav", MakeSyntheticWav(8000u, 800u)));

    CHECK_FALSE(mosaic::audio::VoiceHandle{}.IsValid());
    CHECK_FALSE(mix.runtime.IsVoiceActive({}));

    const auto first = mix.Play("long.wav");
    REQUIRE(first.IsValid());
    CHECK(mix.runtime.IsVoiceActive(first));
    REQUIRE(mix.WaitForVoices(1u));
    mix.runtime.StopVoice(first);
    CHECK_FALSE(mix.runtime.IsVoiceActive(first));
    REQUIRE(mix.WaitForVoices(0u));

    /* The next voice reuses the slot; the old handle must not touch it. */
    const auto second = mix.Play("long.wav");
    CHECK(second.index == first.index);
    CHECK(second != first);
    REQUIRE(mix.WaitForVoices(1u));
    mix.runtime.StopVoice(first);
    mix.runtime.SetVoiceOcclusion(first, 1.0f);
    CHECK(mix.runtime.IsVoiceActive(second));
    CHECK(mix.Level() > 0.1f);
    mix.runtime.StopVoice(second);
    REQUIRE(mix.WaitForVoices(0u));

    /* Finishing naturally, failing to load and shutting down all retire handles. */
    const auto finished = mix.Play("short.wav");
    REQUIRE(mix.WaitForVoices(1u));
    (void)mix.Level(mosaic::audio::kOfflineSampleRate / 2u);
    CHECK(WaitUntil([&] { return !mix.runtime.IsVoiceActive(finished); }));

    const auto missing = mix.Play("missing.wav");
    CHECK(WaitUntil([&] { return !mix.runtime.IsVoiceActive(missing); }));

    const auto live = mix.Play("long.wav");
    mix.runtime.Shutdown();
    CHECK_FALSE(mix.runtime.IsVoiceActive(live));
    mix.runtime.StopVoice(live);
  }

  TEST_CASE("Voices play past thirty seconds") {
    OfflineMix mix("long_voice");
    REQUIRE(mix.tmp.WriteFile("drone.wav", MakeSyntheticWav(8000u, 8000u * 40u)));

    const auto voice = mix.Play("drone.wav");
    REQUIRE(mix.WaitForVoices(1u));
    f32 level = 0.0f;
    for (int second = 0; second < 35; ++second)
      level = mix.Level(mosaic::audio::kOfflineSampleRate);
    CHECK(level > 0.1f);
    /* Give the audio thread several reaping ticks. */
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(mix.runtime.IsVoiceActive(voice));
    CHECK(mix.runtime.ActiveVoiceCount() == 1u);
  }

  TEST_CASE("Occlusion low-passes a voice") {
    OfflineMix mix("occlusion");
    REQUIRE(mix.tmp.WriteFile("high.wav", MakeSyntheticWav(48000u, 96000u, 4000.0)));
    REQUIRE(mix.tmp.WriteFile("low.wav", MakeSyntheticWav(48000u, 96000u, 100.0)));

    const auto level_of = [&mix](const char *path, f32 occlusion) {
      const auto voice = mix.Play(path, occlusion);
      REQUIRE(mix.WaitForVoices(1u));
      (void)mix.Level(); /* filter settling */
      const f32 level = mix.Level();
      mix.runtime.StopVoice(voice);
      REQUIRE(mix.WaitForVoices(0u));
      return level;
    };
    /* A high tone nearly vanishes; a low one only loses the occlusion gain. */
    CHECK(level_of("high.wav", 1.0f) < 0.05f * level_of("high.wav", 0.0f));
    const f32 low_ratio = level_of("low.wav", 1.0f) / level_of("low.wav", 0.0f);
    CHECK(low_ratio > 0.4f);
    CHECK(low_ratio < 0.55f);

    /* Changing the value on a live voice takes effect. */
    const auto voice = mix.Play("high.wav");
    REQUIRE(mix.WaitForVoices(1u));
    const f32 open = mix.Level();
    mix.runtime.SetVoiceOcclusion(voice, 1.0f);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    (void)mix.Level();
    CHECK(mix.Level() < 0.05f * open);
  }

  TEST_CASE("Component sources use virtual paths and honor both occlusion inputs") {
    OfflineMix mix("component_occlusion");
    REQUIRE(mix.tmp.WriteFile("sfx/high.wav", MakeSyntheticWav(48000u, 96000u, 4000.0)));

    mosaic::ecs::World world;
    const mosaic::ecs::Entity entity = world.Create();
    (void)mosaic::ecs::AddTransform(world, entity);
    auto &source = world.Add<mosaic::ecs::AudioSourceComponent>(entity);
    source.path = "sfx/high.wav";
    source.loop = true;

    const mosaic::audio::SpatialOcclusion wall{.amount = [](const void *, mosaic::ecs::Entity,
                                                            const glm::vec3 &,
                                                            const glm::vec3 &) { return 1.0f; }};
    const auto level_after_update = [&](const mosaic::audio::SpatialOcclusion *occlusion) {
      mix.runtime.Update(world, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), {0.f, 1.f, 0.f},
                         occlusion);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      (void)mix.Level();
      return mix.Level();
    };

    /* The first Update queues the decode; the next one starts the voice. */
    mix.runtime.Update(world, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    REQUIRE(WaitUntil([&] { return mix.runtime.IsSoundCached("sfx/high.wav"); }));
    const f32 open = level_after_update(nullptr);
    REQUIRE(open > 0.05f);
    CHECK(level_after_update(&wall) < 0.05f * open);
    CHECK(level_after_update(nullptr) > 0.9f * open);
    world.TryGet<mosaic::ecs::AudioSourceComponent>(entity)->occlusion = 1.0f;
    CHECK(level_after_update(nullptr) < 0.05f * open);
  }

  TEST_CASE("Sounds stay where they are when the origin of the world moves") {
    OfflineMix mix("origin");
    REQUIRE(mix.tmp.WriteFile("sfx/tone.wav", MakeSyntheticWav(48000u, 480000u)));
    REQUIRE(mix.runtime.LoadSound("sfx/tone.wav") != nullptr);

    mosaic::ecs::World world;
    const auto listen = [&](const glm::vec3 &at) {
      mix.runtime.Update(world, at, {0.0f, 0.0f, -1.0f});
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      (void)mix.Level(4800u); /* past the smoothing of the volume */
      return mix.Level();
    };
    mosaic::audio::OneShot3DDesc desc{};
    desc.asset_path = "sfx/tone.wav";
    desc.position = {5001.0f, 0.0f, 0.0f};
    mix.runtime.Update(world, {5000.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f});
    (void)mix.runtime.PlayOneShot3D(desc);
    REQUIRE(mix.WaitForVoices(1u));
    const f32 near_level = listen({5000.0f, 0.0f, 0.0f});
    REQUIRE(near_level > 0.01f);

    mosaic::world::ShiftOrigin(world, {5000.0f, 0.0f, 0.0f});
    CHECK(listen({0.0f, 0.0f, 0.0f}) == doctest::Approx(near_level).epsilon(0.1));
    CHECK(listen({-5000.0f, 0.0f, 0.0f}) < 0.2f * near_level);

    /* One started after the move, in the new coordinates. */
    desc.position = {-4999.0f, 0.0f, 0.0f};
    (void)mix.runtime.PlayOneShot3D(desc);
    REQUIRE(mix.WaitForVoices(2u));
    CHECK(listen({-5000.0f, 0.0f, 0.0f}) > 0.5f * near_level);
  }

  TEST_CASE("Sounds need a bound Assets store") {
    mosaic::audio::Runtime runtime;
    REQUIRE(runtime.Initialize(kOffline).has_value());
    CHECK_FALSE(runtime.PlayOneShot2D("sfx/any.wav").IsValid());
    runtime.Shutdown();
  }

} /* TEST_SUITE("AudioAsyncAndStreaming") */

TEST_CASE("audio: stopping the device on purpose is not a warning") {
  struct Warnings final : mosaic::logging::Sink {
    std::string text;
    void Write(mosaic::logging::Priority priority, std::string_view line) override {
      if (priority >= mosaic::logging::Priority::Warning) {
        text += line;
      }
    }
  } warnings;
  mosaic::logging::AddSink(&warnings);
  mosaic::audio::Runtime runtime;
  /* The second round is one after a stop. */
  for (int i = 0; i < 2; ++i) {
    REQUIRE(runtime.Initialize(kNullOutput).has_value());
    runtime.Shutdown();
  }
  mosaic::logging::RemoveSink(&warnings);
  CHECK(warnings.text == "");
}

#endif /* MOSAIC_ENABLE_AUDIO */
