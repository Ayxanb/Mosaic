#pragma once

// Owns mixer state, bus preferences and the audio-worker frame handoff.

#include <mosaic/audio/components.hpp> // ecs::AudioBus
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/ecs/world.hpp>

#include <glm/vec3.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::audio {

using AudioBus = ecs::AudioBus;
struct VoiceTag {};
/// Names one one-shot voice. A handle goes stale when its voice finishes, is stopped or stolen, or
/// the runtime shuts down; every operation on a stale handle does nothing.
using VoiceHandle = mosaic::Handle<VoiceTag>;

enum class AudioOutput : u8 {
  Device, // the system's default playback device
  Null,   // miniaudio's silent device, which consumes audio in real time
  Offline // no device: the caller pulls the mix with Runtime::Render
};

struct RuntimeConfig {
  AudioOutput output = AudioOutput::Device;
};

/// Format of the mix produced by Runtime::Render.
inline constexpr u32 kOfflineChannels = 2;
inline constexpr u32 kOfflineSampleRate = 48000;

inline constexpr std::size_t kDefaultAudioCacheBudgetBytes = 64u * 1024u * 1024u;

/// Decoded PCM: interleaved 32-bit float samples.
struct DecodedAudio {
  u32 channels = 0;
  u32 sample_rate = 0;
  std::vector<f32> samples;
};

/// World query for spatial AudioSourceComponents, called from Runtime::Update on its thread.
/// Returns occlusion in [0, 1]; the larger of this and the component's own occlusion applies.
struct SpatialOcclusion {
  f32 (*amount)(const void *, ecs::Entity, const glm::vec3 &listener,
                const glm::vec3 &source) = nullptr;
  const void *context = nullptr;
};

/// Distances are in world units. A higher priority may steal a voice from a lower or equal one when
/// all 32 one-shot voices are busy.
struct OneShot3DDesc {
  std::string asset_path;
  glm::vec3 position{0.0f};
  ecs::AudioBus bus = ecs::AudioBus::SFX;
  f32 gain = 1.0f;
  f32 pitch = 1.0f;
  f32 min_distance = 1.0f;
  f32 max_distance = 40.0f;
  bool spatial = true;
  bool stream = false;
  i32 priority = 0;
  f32 occlusion = 0.0f;
};

/// The mixer service: it owns the device, an audio thread, a decode thread and the decoded-sound
/// cache. Methods are internally locked, apart from construction and destruction. Volumes are
/// linear factors and are not clamped.
struct MOSAIC_AUDIO_API Runtime {
  /// The mixer state (ma_engine, bus groups, volumes, the audio thread). The struct itself is
  /// defined only in audio_runtime.cpp - public here only so that TU's file-local helpers can name
  /// it (physics's equivalent helpers operate on the public detail::State instead).
  struct Impl;

  Runtime(); // defined out-of-line: impl_ is unique_ptr<Impl> (incomplete here)
  ~Runtime();
  Runtime(const Runtime &) = delete;
  Runtime &operator=(const Runtime &) = delete;

  /// Opens the output and starts the threads. Idempotent; fails with DeviceFailure when the output
  /// cannot be opened, leaving the runtime silent but usable.
  [[nodiscard]] VoidResult Initialize(const RuntimeConfig &config = {});
  /// The store every sound path is read from; without one nothing plays. Borrowed until
  /// SetAssets(nullptr) returns: detach before destroying the store. Changing it empties the
  /// decoded cache and drops plays waiting on a decode.
  void SetAssets(mosaic::Assets *assets) noexcept;
  /// Stops the threads and all sounds; voice handles become stale. Volumes and mutes are kept.
  void Shutdown();
  bool IsInitialized() const noexcept;

  /// LRU byte budget for decoded sounds (default 64 MiB).
  void SetAudioCacheBudgetBytes(std::size_t max_bytes);
  [[nodiscard]] std::size_t AudioCacheBudgetBytes() const noexcept;

  /// Queues decoding on the decode thread; ignored before Initialize or without assets.
  void PreloadSoundAsync(std::string_view asset_path);

  /// Reads and decodes on the calling thread, filling the cache. Returns nullptr on failure, which
  /// is cached too.
  [[nodiscard]] std::shared_ptr<const DecodedAudio> LoadSound(std::string_view asset_path);

  /// Snapshots the listener and every AudioSourceComponent for the audio thread to apply; call once
  /// per frame from the thread owning the world. Spatial sources are placed by
  /// WorldTransformComponent, or at the origin without one. Non-streaming sounds start once
  /// decoded.
  void Update(ecs::World &world, const glm::vec3 &listener_pos, const glm::vec3 &listener_fwd,
              const glm::vec3 &listener_up = {0.f, 1.f, 0.f},
              const SpatialOcclusion *occlusion = nullptr);

  /// The ecs::World::Origin() that the positions of sounds started from now on refer to. Sounds
  /// that play already stay where they are. Update() sets it, so call this only to start sounds
  /// between world::ShiftOrigin() and the next Update().
  void SetOrigin(const glm::dvec3 &origin);

  /// Queues a fire-and-forget sound, spatialized unless desc.spatial is false, without file I/O on
  /// the caller. An uncached sound starts when decoded; desc.stream or the Music bus reads in
  /// chunks. Returns an invalid handle if not initialized, without assets, for an empty path or for
  /// a sound already known to fail.
  VoiceHandle PlayOneShot3D(const OneShot3DDesc &desc);

  /// Non-spatialized one-shot with priority 1.
  VoiceHandle PlayOneShot2D(std::string_view asset_path, f32 volume = 1.0f,
                            AudioBus bus = AudioBus::UI);

  /// True from the play call until the voice finishes or is stopped.
  [[nodiscard]] bool IsVoiceActive(VoiceHandle voice) const;
  void StopVoice(VoiceHandle voice);
  void SetVoiceOcclusion(VoiceHandle voice, f32 occlusion);

  /// AudioOutput::Offline only: mixes the next frames into interleaved stereo (kOfflineChannels at
  /// kOfflineSampleRate). Returns the frames written, 0 in other modes.
  std::size_t Render(std::span<f32> interleaved);

  /// Master volume and mute preference. Effective output is output_gate * listener_gain *
  /// (muted ? 0 : master_volume).
  void SetMasterVolume(f32 v);
  f32 GetMasterVolume() const;
  void SetMasterMuted(bool muted);
  bool IsMasterMuted() const;

  /// Gain of the listening entity (AudioListenerComponent::gain, set by AudioUpdateSystem).
  void SetListenerGain(f32 gain);
  [[nodiscard]] f32 GetListenerGain() const;

  /// Opens or closes the output gate without touching the master preference.
  void SetOutputEnabled(bool audible);

  /// Per-bus volume and mute. May be set before Initialize; kept across Shutdown.
  void SetBusVolume(ecs::AudioBus bus, f32 volume);
  f32 GetBusVolume(ecs::AudioBus bus) const;
  void SetBusMuted(ecs::AudioBus bus, bool muted);
  bool IsBusMuted(ecs::AudioBus bus) const;

  /// Voices the mixer held at the audio thread's last tick.
  [[nodiscard]] u32 ActiveVoiceCount() const noexcept;

  /// Diagnostic inspection helpers for decoded cache and Assets VFS streaming.
  [[nodiscard]] bool IsSoundCached(std::string_view asset_path) const;
  [[nodiscard]] std::size_t DecodedCacheEntryCount() const;
  [[nodiscard]] std::size_t DecodedCacheBytes() const;
  [[nodiscard]] u32 PendingDecodeCount() const noexcept;
  [[nodiscard]] u64 AssetStreamOpenCount() const noexcept;

private:
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::audio