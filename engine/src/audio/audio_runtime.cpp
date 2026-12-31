#include <atomic>
#include <mosaic/assets/assets.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/base/logging.hpp>

#include <mosaic/ecs/components_core.hpp>

#include "audio_log.hpp"
#include "occlusion_node.hpp"
#include "miniaudio.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/* Owns mixer state, off-thread PCM decoding, chunked Assets streaming, and
   preserves volume preferences across device shutdown. */

namespace mosaic::audio {

namespace {

[[nodiscard]] Result<DecodedAudio> DecodeAudioBytes(std::span<const std::byte> bytes,
                                                    std::string_view label) {
  auto config = ma_decoder_config_init(ma_format_f32, 0, 0);
  ma_decoder decoder{};
  const auto invalid = [&] {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Unable to decode audio " + std::string(label)});
  };
  if (ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &decoder) != MA_SUCCESS)
    return invalid();
  struct DecoderScope {
    ma_decoder &decoder;
    ~DecoderScope() { ma_decoder_uninit(&decoder); }
  } guard{decoder};
  DecodedAudio result;
  if (ma_decoder_get_data_format(&decoder, nullptr, &result.channels, &result.sample_rate, nullptr,
                                 0) != MA_SUCCESS ||
      !result.channels || result.channels > MA_MAX_CHANNELS || !result.sample_rate)
    return invalid();
  constexpr size_t max_samples = (256u << 20) / sizeof(f32);
  constexpr u32 frames_per_read = 2048;
  std::vector<f32> buffer(size_t(frames_per_read) * result.channels);
  for (;;) {
    ma_uint64 read = 0;
    const auto status = ma_decoder_read_pcm_frames(&decoder, buffer.data(), frames_per_read, &read);
    if (status != MA_SUCCESS && status != MA_AT_END)
      return invalid();
    const auto samples = static_cast<size_t>(read) * result.channels;
    if (samples > max_samples - result.samples.size())
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "Decoded audio exceeds its PCM budget"});
    result.samples.insert(result.samples.end(), buffer.begin(), buffer.begin() + samples);
    if (status == MA_AT_END || !read)
      break;
  }
  if (result.samples.empty())
    return invalid();
  return result;
}

struct CachedAudioEntry {
  std::shared_ptr<const DecodedAudio> audio;
  u64 last_used_tick = 0;
  std::size_t byte_size = 0;
};

[[nodiscard]] std::size_t AudioByteSize(const std::shared_ptr<const DecodedAudio> &audio) noexcept {
  return audio ? (audio->samples.size() * sizeof(f32)) : 0u;
}

template <typename Map, typename Key>
void EvictAudioCacheToBudget(Map &cache, std::size_t &total_bytes, std::size_t budget_bytes,
                             const Key *keep_key) {
  while (total_bytes > budget_bytes && !cache.empty()) {
    auto victim = cache.end();
    for (auto it = cache.begin(); it != cache.end(); ++it) {
      if (keep_key != nullptr && it->first == *keep_key)
        continue;
      if (victim == cache.end() || it->second.last_used_tick < victim->second.last_used_tick)
        victim = it;
    }
    if (victim == cache.end())
      break;
    if (total_bytes >= victim->second.byte_size)
      total_bytes -= victim->second.byte_size;
    else
      total_bytes = 0u;
    cache.erase(victim);
  }
}

struct VfsFileHandle {
  AssetReader reader;
  u64 cursor = 0u;
};

struct AssetsVfs {
  ma_vfs_callbacks cb = {};
  Runtime::Impl *owner = nullptr;
  std::atomic<u64> asset_stream_opens{0u};
};

struct DecodeJob {
  std::string key;
  u64 generation = 0u;
};

struct QueuedOneShot {
  OneShot3DDesc desc;
  VoiceHandle voice;
  std::shared_ptr<const DecodedAudio> decoded_audio;
};

struct VoiceSlot {
  u32 version = 0u;
  bool live = false;
  f32 occlusion = 0.0f;
};

/* Generational slots behind VoiceHandle, shared by callers and the audio thread. */
class VoiceTable {
public:
  [[nodiscard]] VoiceHandle Acquire(f32 occlusion) {
    std::lock_guard lock(mutex_);
    u32 index = 0u;
    if (free_.empty()) {
      index = static_cast<u32>(slots_.size());
      slots_.emplace_back();
    } else {
      index = free_.back();
      free_.pop_back();
    }
    slots_[index].live = true;
    slots_[index].occlusion = occlusion;
    return VoiceHandle{index, slots_[index].version};
  }

  void Release(VoiceHandle voice) {
    std::lock_guard lock(mutex_);
    if (MatchesLocked(voice))
      ReleaseLocked(voice.index);
  }

  void ReleaseAll() {
    std::lock_guard lock(mutex_);
    for (u32 i = 0; i < slots_.size(); ++i) {
      if (slots_[i].live)
        ReleaseLocked(i);
    }
  }

  void SetOcclusion(VoiceHandle voice, f32 occlusion) {
    std::lock_guard lock(mutex_);
    if (MatchesLocked(voice))
      slots_[voice.index].occlusion = occlusion;
  }

  /* The voice's current occlusion, or nullopt once the handle is stale. */
  [[nodiscard]] std::optional<f32> Occlusion(VoiceHandle voice) const {
    std::lock_guard lock(mutex_);
    if (!MatchesLocked(voice))
      return std::nullopt;
    return slots_[voice.index].occlusion;
  }

private:
  [[nodiscard]] bool MatchesLocked(VoiceHandle voice) const {
    return voice.index < slots_.size() && slots_[voice.index].live &&
           slots_[voice.index].version == voice.version;
  }

  void ReleaseLocked(u32 index) {
    slots_[index].live = false;
    ++slots_[index].version;
    free_.push_back(index);
  }

  mutable std::mutex mutex_;
  std::vector<VoiceSlot> slots_;
  std::vector<u32> free_;
};

} /* namespace */

/* Dedicated audio thread applies game state to the miniaudio mixer: the sim
   thread snapshots components into a plain-data AudioFrame and submits it,
   keeping blocking ma_sound_init_from_file and the sounds table off the
   simulation thread. PCM decoding runs on a separate decode worker thread
   completely outside all mixer and cache mutexes. */

/* One live miniaudio sound with the objects feeding it. Heap or map node storage
   keeps the addresses stable while miniaudio mixes them. */
struct SoundEntry {
  bool spatial = false;
  bool stream = false;
  ecs::AudioBus bus = ecs::AudioBus::SFX;
  ma_sound sound = {};
  OcclusionNode occlusion;
  bool initialized = false;
  ma_audio_buffer buffer{};
  std::shared_ptr<const DecodedAudio> audio;
  std::string path;
  u64 generation = 0u;
  VoiceHandle voice;
  std::chrono::steady_clock::time_point started_at{};
  std::chrono::steady_clock::time_point last_progress_at{};
  ma_uint64 last_cursor_frames = 0;
  i32 priority = 0;

  SoundEntry() = default;
  SoundEntry(const SoundEntry &) = delete;
  SoundEntry &operator=(const SoundEntry &) = delete;
  ~SoundEntry() {
    if (!initialized)
      return;
    ma_sound_stop(&sound);
    ma_sound_uninit(&sound);
    occlusion.Uninitialize();
    if (audio)
      ma_audio_buffer_uninit(&buffer);
  }
};

struct AudioSourceSnapshot {
  u64 entity_key = 0;
  std::string path;
  std::shared_ptr<const DecodedAudio> audio;
  u64 generation = 0u;
  f32 gain = 1.0f;
  f32 pitch = 1.0f;
  f32 max_distance = 0.0f;
  f32 occlusion = 0.0f;
  bool loop = false;
  bool spatial = false;
  bool auto_play = false;
  bool stream = false;
  ecs::AudioBus bus = ecs::AudioBus::SFX;
  glm::vec3 position = {0.0f, 0.0f, 0.0f};
};

constexpr size_t kNumBuses = 3; /* Music, SFX, UI - see ecs::AudioBus */

static size_t BusIndex(ecs::AudioBus bus) {
  const size_t idx = static_cast<size_t>(bus);
  return idx < kNumBuses ? idx : 1u; /* fallback to SFX */
}

struct AudioFrame {
  glm::vec3 listener_pos = {0.0f, 0.0f, 0.0f};
  glm::vec3 listener_fwd = {0.0f, 0.0f, -1.0f};
  glm::vec3 listener_up = {0.0f, 1.0f, 0.0f};
  std::vector<AudioSourceSnapshot> sources;
};

struct Runtime::Impl {
  AssetsVfs vfs = {};
  ma_log log = {}; /* outlives the context of each device that is opened */
  ma_context context = {};
  bool has_context = false;
  AudioOutput output = AudioOutput::Device;
  ma_engine engine = {};
  std::atomic<bool> initialized{false};
  std::atomic<bool> stopping{false}; /* Shutdown stops the device; it was not lost */

  /* Lock ordering hierarchy (never invert):
     1. lifecycle
     2. settings_mutex
     3. assets_mutex (shared for ReadBytes, unique for SetAssets)
     4. sources (cache + async decode tracking)
     5. decode_mutex (background decode queue)
     6. frame_mutex (audio thread handoff)
     The voice table locks itself and is a leaf. */
  std::mutex lifecycle;
  mutable std::mutex settings_mutex;
  mutable std::shared_mutex assets_mutex;
  mutable std::mutex sources;

  ma_sound_group bus_groups[kNumBuses] = {};
  size_t initialized_groups = 0;

  /* Cached independent of Initialize()'s lifetime so a settings load that runs
     before the audio device exists (or a headless/no-device run) doesn't lose
     the value - re-applied to the real ma_sound_group the moment Initialize()
     creates them. Survives Shutdown() for the same reason. */
  std::atomic<f32> bus_volume[kNumBuses];
  std::atomic<bool> bus_muted[kNumBuses];
  std::atomic<f32> master_volume{1.0f};
  std::atomic<bool> master_muted{false};
  std::atomic<f32> listener_gain{1.0f};
  /* Host play/pause silence gate, independent of the user's master preference
     so opening the gate doesn't clobber a volume the mixer/settings panel set. */
  std::atomic<f32> output_gate{1.0f};
  std::atomic<u32> active_voice_count{0u};
  VoiceTable voices;

  Impl() {
    (void)ma_log_init(nullptr, &log);
    for (size_t i = 0; i < kNumBuses; ++i) {
      bus_volume[i].store(1.0f, std::memory_order_relaxed);
      bus_muted[i].store(false, std::memory_order_relaxed);
    }
  }
  ~Impl() { ma_log_uninit(&log); }

  /* (entity.index, entity.version) -> active sound. Owned exclusively by the
     audio thread (or the main thread once the audio thread is joined, in
     Shutdown). */
  std::unordered_map<u64, std::unique_ptr<SoundEntry>> sounds;
  /* Active one-shot voices, owned like `sounds`. */
  std::vector<std::unique_ptr<SoundEntry>> active_one_shots;
  struct RetiredSound {
    std::unique_ptr<SoundEntry> entry;
    u64 retire_epoch = 0u;
  };
  std::vector<RetiredSound> retired_sounds;
  std::atomic<u64> mix_epoch{0u};
  std::mutex render_mutex;

  /* Background PCM decode worker thread. */
  std::thread decode_thread;
  std::mutex decode_mutex;
  std::condition_variable decode_cv;
  std::deque<DecodeJob> decode_queue;
  bool decode_running = false;
  std::atomic<u32> pending_decode_count{0u};

  /* Hand-off: the simulation thread overwrites pending_frame each frame and
     appends queued one-shots; the audio thread consumes the latest frame
     and drains pending_one_shots. */
  std::thread audio_thread;
  std::mutex frame_mutex;
  std::condition_variable frame_cv;
  AudioFrame pending_frame;
  std::vector<QueuedOneShot> pending_one_shots;
  bool has_frame = false;
  bool audio_running = false;

  mosaic::Assets *mosaic_assets = nullptr;
  std::atomic<bool> has_assets{false};
  std::atomic<std::size_t> cache_budget_bytes{kDefaultAudioCacheBudgetBytes};

  /* Unified decoded PCM LRU cache keyed by virtual asset path string. */
  std::unordered_map<std::string, CachedAudioEntry> decoded_audio_cache;
  std::size_t decoded_audio_cache_bytes = 0u;
  u64 decoded_audio_cache_tick = 0u;
  u64 assets_generation = 0u;
  std::unordered_set<std::string> in_flight_decodes;
  std::unordered_map<std::string, std::vector<QueuedOneShot>> pending_async_plays;
};

/* Read-only miniaudio VFS over Assets. The resource manager calls it from its job
   thread, never from the device callback. */

static ma_result AssetsVfsOnOpen(ma_vfs *pVFS, const char *pFilePath, ma_uint32 openMode,
                                 ma_vfs_file *pFile) {
  if (!pVFS || !pFilePath || !pFile)
    return MA_INVALID_ARGS;
  *pFile = nullptr;
  if ((openMode & MA_OPEN_MODE_WRITE) != 0u)
    return MA_ACCESS_DENIED;
  auto *vfs = reinterpret_cast<AssetsVfs *>(pVFS);
  std::shared_lock<std::shared_mutex> alk(vfs->owner->assets_mutex);
  if (!vfs->owner->mosaic_assets)
    return MA_DOES_NOT_EXIST;
  auto reader = vfs->owner->mosaic_assets->OpenReader(pFilePath);
  if (!reader || reader->Size() == 0u)
    return MA_DOES_NOT_EXIST;
  auto handle = std::make_unique<VfsFileHandle>(VfsFileHandle{std::move(*reader)});
  vfs->asset_stream_opens.fetch_add(1u, std::memory_order_relaxed);
  *pFile = static_cast<ma_vfs_file>(handle.release());
  return MA_SUCCESS;
}

static ma_result AssetsVfsOnClose(ma_vfs *, ma_vfs_file file) {
  if (!file)
    return MA_INVALID_ARGS;
  delete static_cast<VfsFileHandle *>(file);
  return MA_SUCCESS;
}

static ma_result AssetsVfsOnRead(ma_vfs *, ma_vfs_file file, void *pDst, size_t sizeInBytes,
                                 size_t *pBytesRead) {
  if (pBytesRead)
    *pBytesRead = 0u;
  if (!file || (!pDst && sizeInBytes > 0u))
    return MA_INVALID_ARGS;
  auto *handle = static_cast<VfsFileHandle *>(file);
  const auto read =
      handle->reader.ReadAt(handle->cursor, std::span<u8>(static_cast<u8 *>(pDst), sizeInBytes));
  if (!read)
    return MA_IO_ERROR;
  handle->cursor += *read;
  if (pBytesRead)
    *pBytesRead = *read;
  return (*read == 0u && sizeInBytes > 0u) ? MA_AT_END : MA_SUCCESS;
}

static ma_result AssetsVfsOnSeek(ma_vfs *, ma_vfs_file file, ma_int64 offset,
                                 ma_seek_origin origin) {
  if (!file)
    return MA_INVALID_ARGS;
  auto *handle = static_cast<VfsFileHandle *>(file);
  const auto size = static_cast<ma_int64>(handle->reader.Size());
  ma_int64 base = 0;
  switch (origin) {
  case ma_seek_origin_start:
    base = 0;
    break;
  case ma_seek_origin_current:
    base = static_cast<ma_int64>(handle->cursor);
    break;
  case ma_seek_origin_end:
    base = size;
    break;
  default:
    return MA_INVALID_ARGS;
  }
  const ma_int64 target = base + offset;
  if (target < 0 || target > size)
    return MA_BAD_SEEK;
  handle->cursor = static_cast<u64>(target);
  return MA_SUCCESS;
}

static ma_result AssetsVfsOnTell(ma_vfs *, ma_vfs_file file, ma_int64 *pCursor) {
  if (!file || !pCursor)
    return MA_INVALID_ARGS;
  *pCursor = static_cast<ma_int64>(static_cast<VfsFileHandle *>(file)->cursor);
  return MA_SUCCESS;
}

static ma_result AssetsVfsOnInfo(ma_vfs *, ma_vfs_file file, ma_file_info *pInfo) {
  if (!file || !pInfo)
    return MA_INVALID_ARGS;
  pInfo->sizeInBytes = static_cast<ma_uint64>(static_cast<VfsFileHandle *>(file)->reader.Size());
  return MA_SUCCESS;
}

/* Async decode queue helpers */

/* Caller must hold impl.sources. Acquires impl.decode_mutex briefly (strictly
   following lock hierarchy 4 -> 5). Returns true if a decode job was queued or
   was already in flight. */
static bool EnqueueDecodeLocked(Runtime::Impl &impl, const std::string &key,
                                const QueuedOneShot *pending_play) {
  if (pending_play != nullptr)
    impl.pending_async_plays[key].push_back(*pending_play);

  if (impl.in_flight_decodes.contains(key))
    return true;

  const u64 generation = impl.assets_generation;
  {
    std::lock_guard<std::mutex> dlk(impl.decode_mutex);
    if (!impl.decode_running) {
      if (pending_play != nullptr) {
        auto pit = impl.pending_async_plays.find(key);
        if (pit != impl.pending_async_plays.end() && !pit->second.empty()) {
          pit->second.pop_back();
          if (pit->second.empty())
            impl.pending_async_plays.erase(pit);
        }
      }
      return false;
    }
    impl.in_flight_decodes.insert(key);
    impl.decode_queue.push_back(DecodeJob{key, generation});
    impl.pending_decode_count.fetch_add(1u, std::memory_order_release);
  }
  impl.decode_cv.notify_one();
  return true;
}

static void DecodeThreadMain(Runtime::Impl &impl) {
  for (;;) {
    DecodeJob job;
    {
      std::unique_lock<std::mutex> lk(impl.decode_mutex);
      impl.decode_cv.wait(lk,
                          [&impl] { return !impl.decode_queue.empty() || !impl.decode_running; });
      if (!impl.decode_running)
        break;
      job = std::move(impl.decode_queue.front());
      impl.decode_queue.pop_front();
    }

    /* Step 1: Read encoded bytes from Assets under shared_lock only. */
    std::optional<std::vector<u8>> raw_bytes;
    {
      std::shared_lock<std::shared_mutex> alk(impl.assets_mutex);
      if (impl.mosaic_assets) {
        if (auto res = impl.mosaic_assets->ReadBytes(job.key); res && !res->empty())
          raw_bytes = std::move(*res);
      }
    }

    /* Step 2: Decode PCM completely outside ALL mutexes. */
    std::shared_ptr<const DecodedAudio> decoded_ptr;
    if (raw_bytes && !raw_bytes->empty()) {
      const auto span = std::as_bytes(std::span<const u8>(*raw_bytes));
      if (auto decoded = DecodeAudioBytes(span, job.key); decoded)
        decoded_ptr = std::make_shared<const DecodedAudio>(std::move(*decoded));
    }
    if (!decoded_ptr)
      MOSAIC_LOG_WARN(logcat::LogAudio, "Cannot load sound '{}'; it will not play", job.key);

    /* Step 3: Briefly lock sources only to insert into the LRU cache and
       collect any pending PlaySoundAsync requests waiting on this key. */
    std::vector<QueuedOneShot> ready_plays;
    {
      std::lock_guard<std::mutex> lk(impl.sources);
      impl.in_flight_decodes.erase(job.key);
      if (job.generation == impl.assets_generation) {
        auto &entry = impl.decoded_audio_cache[job.key];
        if (impl.decoded_audio_cache_bytes >= entry.byte_size)
          impl.decoded_audio_cache_bytes -= entry.byte_size;
        else
          impl.decoded_audio_cache_bytes = 0u;
        entry.audio = decoded_ptr;
        entry.byte_size = AudioByteSize(decoded_ptr);
        entry.last_used_tick = ++impl.decoded_audio_cache_tick;
        impl.decoded_audio_cache_bytes += entry.byte_size;

        const std::size_t budget_bytes = impl.cache_budget_bytes.load(std::memory_order_acquire);
        EvictAudioCacheToBudget<decltype(impl.decoded_audio_cache), std::string>(
            impl.decoded_audio_cache, impl.decoded_audio_cache_bytes, budget_bytes, &job.key);

        if (auto pit = impl.pending_async_plays.find(job.key);
            pit != impl.pending_async_plays.end()) {
          ready_plays.reserve(pit->second.size());
          for (auto &play : pit->second) {
            if (!decoded_ptr) {
              impl.voices.Release(play.voice);
              continue;
            }
            play.decoded_audio = decoded_ptr;
            ready_plays.push_back(std::move(play));
          }
          impl.pending_async_plays.erase(pit);
        }
      }
    }

    /* Step 4: Forward completed async play requests to the audio thread. */
    if (!ready_plays.empty()) {
      bool notify = false;
      {
        std::lock_guard<std::mutex> flk(impl.frame_mutex);
        if (impl.audio_running) {
          for (auto &item : ready_plays)
            impl.pending_one_shots.push_back(std::move(item));
          notify = true;
        }
      }
      if (notify)
        impl.frame_cv.notify_one();
    }

    impl.pending_decode_count.fetch_sub(1u, std::memory_order_release);
  }
}

Runtime::Runtime() : impl_(std::make_unique<Impl>()) {}

Runtime::~Runtime() { Shutdown(); }

void Runtime::SetAssets(mosaic::Assets *assets) noexcept {
  std::unique_lock<std::shared_mutex> alk(impl_->assets_mutex);
  std::lock_guard<std::mutex> lk(impl_->sources);
  impl_->decoded_audio_cache.clear();
  impl_->decoded_audio_cache_bytes = 0u;
  impl_->in_flight_decodes.clear();
  for (const auto &[key, plays] : impl_->pending_async_plays) {
    for (const QueuedOneShot &play : plays)
      impl_->voices.Release(play.voice);
  }
  impl_->pending_async_plays.clear();
  impl_->mosaic_assets = assets;
  impl_->has_assets.store(assets != nullptr, std::memory_order_release);
  ++impl_->assets_generation;
}

void Runtime::SetAudioCacheBudgetBytes(std::size_t max_bytes) {
  impl_->cache_budget_bytes.store(max_bytes, std::memory_order_release);
  std::lock_guard lk(impl_->sources);
  EvictAudioCacheToBudget<decltype(impl_->decoded_audio_cache), std::string>(
      impl_->decoded_audio_cache, impl_->decoded_audio_cache_bytes, max_bytes, nullptr);
}

std::size_t Runtime::AudioCacheBudgetBytes() const noexcept {
  return impl_->cache_budget_bytes.load(std::memory_order_acquire);
}

static void ApplyBusVolume(Runtime::Impl &impl, ecs::AudioBus bus) {
  if (!impl.initialized.load(std::memory_order_acquire))
    return;
  const size_t i = BusIndex(bus);
  const bool muted = impl.bus_muted[i].load(std::memory_order_relaxed);
  const f32 vol = impl.bus_volume[i].load(std::memory_order_relaxed);
  ma_sound_group_set_volume(&impl.bus_groups[i], muted ? 0.0f : vol);
}

static void ApplyMasterVolume(Runtime::Impl &impl) {
  if (impl.initialized.load(std::memory_order_acquire)) {
    const f32 gate = impl.output_gate.load(std::memory_order_relaxed);
    const bool muted = impl.master_muted.load(std::memory_order_relaxed);
    const f32 vol = impl.master_volume.load(std::memory_order_relaxed);
    const f32 ear = impl.listener_gain.load(std::memory_order_relaxed);
    ma_engine_set_volume(&impl.engine, gate * ear * (muted ? 0.0f : vol));
  }
}

/* Audio thread side */

/* Creates the miniaudio objects for `entry` and routes sound -> occlusion filter ->
   bus. Plays entry.audio when set, otherwise streams `path` through the VFS. */
static bool StartSound(Runtime::Impl &impl, SoundEntry &entry, f32 occlusion) {
  ma_uint32 flags = entry.spatial ? 0u : static_cast<ma_uint32>(MA_SOUND_FLAG_NO_SPATIALIZATION);
  auto *group = &impl.bus_groups[BusIndex(entry.bus)];
  ma_result r;
  if (entry.audio) {
    auto config = ma_audio_buffer_config_init(ma_format_f32, entry.audio->channels,
                                              entry.audio->samples.size() / entry.audio->channels,
                                              entry.audio->samples.data(), nullptr);
    config.sampleRate = entry.audio->sample_rate;
    r = ma_audio_buffer_init(&config, &entry.buffer);
    if (r == MA_SUCCESS) {
      r = ma_sound_init_from_data_source(&impl.engine, &entry.buffer, flags, group, &entry.sound);
      if (r != MA_SUCCESS)
        ma_audio_buffer_uninit(&entry.buffer);
    }
  } else {
    flags |= static_cast<ma_uint32>(MA_SOUND_FLAG_STREAM);
    r = ma_sound_init_from_file(&impl.engine, entry.path.c_str(), flags, group, nullptr,
                                &entry.sound);
  }
  if (r == MA_SUCCESS) {
    r = entry.occlusion.Initialize(impl.engine, occlusion);
    if (r == MA_SUCCESS)
      r = ma_node_attach_output_bus(&entry.occlusion.base, 0, group, 0);
    if (r == MA_SUCCESS)
      r = ma_node_attach_output_bus(&entry.sound, 0, &entry.occlusion.base, 0);
    if (r != MA_SUCCESS) {
      ma_sound_uninit(&entry.sound);
      entry.occlusion.Uninitialize();
      if (entry.audio)
        ma_audio_buffer_uninit(&entry.buffer);
    }
  }
  if (r != MA_SUCCESS) {
    MOSAIC_LOG_WARN(logcat::LogAudio,
                    "Loading sound '{}' failed: {} (ma_result {}); it will not play", entry.path,
                    ma_result_description(r), static_cast<int>(r));
    return false;
  }
  entry.initialized = true;
  return true;
}

static void OnEngineProcess(void *user_data, float *, ma_uint64) {
  auto *impl = static_cast<Runtime::Impl *>(user_data);
  impl->mix_epoch.fetch_add(1u, std::memory_order_release);
}

static void RetireSound(Runtime::Impl &impl, std::unique_ptr<SoundEntry> entry) {
  if (!entry)
    return;
  if (entry->initialized) {
    ma_sound_stop(&entry->sound);
    ma_node_detach_all_output_buses(&entry->sound);
    ma_node_detach_all_output_buses(&entry->occlusion.base);
  }
  if (impl.output == AudioOutput::Offline)
    return;
  impl.retired_sounds.push_back({std::move(entry), impl.mix_epoch.load(std::memory_order_acquire)});
}

static void ReapRetiredSounds(Runtime::Impl &impl) {
  const u64 cur_epoch = impl.mix_epoch.load(std::memory_order_acquire);
  std::erase_if(impl.retired_sounds, [cur_epoch](const Runtime::Impl::RetiredSound &r) {
    return cur_epoch >= r.retire_epoch + 2u;
  });
}

static void ApplyFrame(Runtime::Impl &impl, AudioFrame &frame) {
  if (!impl.initialized)
    return;

  ma_engine_listener_set_position(&impl.engine, 0, frame.listener_pos.x, frame.listener_pos.y,
                                  frame.listener_pos.z);
  ma_engine_listener_set_direction(&impl.engine, 0, frame.listener_fwd.x, frame.listener_fwd.y,
                                   frame.listener_fwd.z);
  ma_engine_listener_set_world_up(&impl.engine, 0, frame.listener_up.x, frame.listener_up.y,
                                  frame.listener_up.z);

  std::unordered_set<u64> live;
  for (AudioSourceSnapshot &src : frame.sources) {
    live.insert(src.entity_key);

    auto it = impl.sounds.find(src.entity_key);
    if (it != impl.sounds.end()) {
      const SoundEntry &old = *it->second;
      const bool changed = old.spatial != src.spatial || old.stream != src.stream ||
                           old.bus != src.bus || old.path != src.path ||
                           (src.audio && src.audio != old.audio) ||
                           (!old.initialized && old.generation != src.generation);
      if (changed) {
        RetireSound(impl, std::move(it->second));
        impl.sounds.erase(it);
        it = impl.sounds.end();
      }
    }
    if (it == impl.sounds.end()) {
      /* New source - load and start if auto_play is set. A decoded source waits
         until the worker has published its PCM. */
      if (!src.auto_play || src.path.empty() || (!src.stream && !src.audio))
        continue;

      auto new_entry = std::make_unique<SoundEntry>();
      new_entry->spatial = src.spatial;
      new_entry->stream = src.stream;
      new_entry->bus = src.bus;
      new_entry->path = std::move(src.path);
      new_entry->audio = std::move(src.audio);
      new_entry->generation = src.generation;
      it = impl.sounds.emplace(src.entity_key, std::move(new_entry)).first;
      SoundEntry &entry = *it->second;
      /* A failed entry stays behind so the load is not retried every frame. */
      if (!StartSound(impl, entry, src.occlusion))
        continue;
      ma_sound_set_looping(&entry.sound, src.loop ? MA_TRUE : MA_FALSE);
      ma_sound_start(&entry.sound);
    }

    SoundEntry &entry = *it->second;
    if (!entry.initialized)
      continue;

    /* Update dynamic properties and 3D position from the snapshotted component
       each frame. */
    ma_sound_set_volume(&entry.sound, src.gain);
    ma_sound_set_pitch(&entry.sound, src.pitch);
    ma_sound_set_looping(&entry.sound, src.loop ? MA_TRUE : MA_FALSE);
    entry.occlusion.SetOcclusion(src.occlusion);
    if (src.spatial) {
      ma_sound_set_max_distance(&entry.sound, src.max_distance);
      ma_sound_set_position(&entry.sound, src.position.x, src.position.y, src.position.z);
    }
  }

  /* Clean up sounds for entities that no longer have an AudioSourceComponent. */
  for (auto it = impl.sounds.begin(); it != impl.sounds.end();) {
    if (!live.contains(it->first)) {
      RetireSound(impl, std::move(it->second));
      it = impl.sounds.erase(it);
    } else {
      ++it;
    }
  }
}

static void ProcessOneShots(Runtime::Impl &impl, const std::vector<QueuedOneShot> &requests) {
  if (!impl.initialized)
    return;

  /* Reap stopped, finished and stalled one-shots on every tick so a stopped or
     rerouted device cannot wedge and leak voice slots. Offline output advances
     only when the caller renders, so it cannot stall. */
  static constexpr auto kOneShotStallTimeout = std::chrono::seconds(3);
  const auto now = std::chrono::steady_clock::now();
  for (auto it = impl.active_one_shots.begin(); it != impl.active_one_shots.end();) {
    SoundEntry &entry = **it;
    const std::optional<f32> occlusion = impl.voices.Occlusion(entry.voice);
    if (!occlusion) {
      RetireSound(impl, std::move(*it));
      it = impl.active_one_shots.erase(it);
      continue;
    }
    entry.occlusion.SetOcclusion(*occlusion);
    bool done = !ma_sound_is_playing(&entry.sound) || ma_sound_at_end(&entry.sound);
    ma_uint64 cursor = 0;
    if (ma_sound_get_cursor_in_pcm_frames(&entry.sound, &cursor) == MA_SUCCESS &&
        cursor != entry.last_cursor_frames) {
      entry.last_cursor_frames = cursor;
      entry.last_progress_at = now;
    }
    if (!done && impl.output != AudioOutput::Offline &&
        now - entry.last_progress_at >= kOneShotStallTimeout) {
      MOSAIC_LOG_WARN(logcat::LogAudio, "Stopping stalled one-shot sound '{}'", entry.path);
      done = true;
    }
    if (done) {
      impl.voices.Release(entry.voice);
      RetireSound(impl, std::move(*it));
      it = impl.active_one_shots.erase(it);
    } else {
      ++it;
    }
  }

  constexpr size_t kMaxConcurrentOneShots = 32;
  for (const QueuedOneShot &req : requests) {
    const OneShot3DDesc &desc = req.desc;
    const std::optional<f32> occlusion = impl.voices.Occlusion(req.voice);
    if (!occlusion)
      continue; /* stopped while queued */
    if (impl.active_one_shots.size() >= kMaxConcurrentOneShots) {
      /* Steal the lowest-priority (oldest on tie) active voice if its priority
         is at or below the incoming request. */
      auto victim = std::min_element(impl.active_one_shots.begin(), impl.active_one_shots.end(),
                                     [](const auto &a, const auto &b) {
                                       return a->priority != b->priority
                                                  ? a->priority < b->priority
                                                  : a->started_at < b->started_at;
                                     });
      if ((*victim)->priority > desc.priority) {
        impl.voices.Release(req.voice);
        continue;
      }
      impl.voices.Release((*victim)->voice);
      RetireSound(impl, std::move(*victim));
      impl.active_one_shots.erase(victim);
    }

    auto entry = std::make_unique<SoundEntry>();
    entry->spatial = desc.spatial;
    entry->stream = desc.stream || desc.bus == ecs::AudioBus::Music;
    entry->bus = desc.bus;
    entry->priority = desc.priority;
    entry->path = desc.asset_path;
    entry->audio = req.decoded_audio;
    entry->voice = req.voice;
    if (!StartSound(impl, *entry, *occlusion)) {
      impl.voices.Release(req.voice);
      continue;
    }

    ma_sound_set_volume(&entry->sound, std::max(0.0f, desc.gain));
    ma_sound_set_pitch(&entry->sound, desc.pitch > 0.0f ? desc.pitch : 1.0f);
    if (desc.spatial) {
      const f32 min_dist = std::max(0.0f, desc.min_distance);
      const f32 max_dist = std::max(min_dist, desc.max_distance);
      ma_sound_set_position(&entry->sound, desc.position.x, desc.position.y, desc.position.z);
      ma_sound_set_min_distance(&entry->sound, min_dist);
      ma_sound_set_max_distance(&entry->sound, max_dist);
    }
    ma_sound_set_looping(&entry->sound, MA_FALSE);
    const auto started = std::chrono::steady_clock::now();
    entry->started_at = started;
    entry->last_progress_at = started;
    ma_sound_start(&entry->sound);
    impl.active_one_shots.push_back(std::move(entry));
  }
}

#if !defined(MA_NO_DEVICE_IO)
static void OnDeviceNotification(const ma_device_notification *notification) {
  if (!notification)
    return;
  /* Never lock audio runtime mutexes from miniaudio's device notification
     thread; only emit lock-free diagnostic logs. */
  switch (notification->type) {
  case ma_device_notification_type_started:
    MOSAIC_LOG_INFO(logcat::LogAudio, "Audio device started");
    break;
  case ma_device_notification_type_stopped: {
    const auto *engine = static_cast<const ma_engine *>(notification->pDevice->pUserData);
    const auto *impl = static_cast<const Runtime::Impl *>(engine->pProcessUserData);
    if (impl->stopping.load(std::memory_order_acquire)) {
      MOSAIC_LOG_INFO(logcat::LogAudio, "Audio device stopped");
    } else {
      MOSAIC_LOG_WARN(logcat::LogAudio, "Audio device lost");
    }
    break;
  }
  case ma_device_notification_type_rerouted:
    MOSAIC_LOG_INFO(logcat::LogAudio, "Audio output rerouted to a new device");
    break;
  case ma_device_notification_type_interruption_began:
    MOSAIC_LOG_WARN(logcat::LogAudio, "Audio device interrupted by the system");
    break;
  case ma_device_notification_type_interruption_ended:
    MOSAIC_LOG_INFO(logcat::LogAudio, "Audio device interruption ended");
    break;
  case ma_device_notification_type_unlocked:
    MOSAIC_LOG_DEBUG(logcat::LogAudio, "Audio device unlocked");
    break;
  default:
    break;
  }
}

struct OutputWatch {
  u64 mix_epoch = 0;
  std::chrono::steady_clock::time_point last_mix = std::chrono::steady_clock::now();
  bool lost = false;
};

/* Opens the output again when it stops asking for audio, for example after a restart of the sound
   server. The state of the device does not tell: with PulseAudio it stays started. The mixer keeps
   its format, and its voices go on where they were. */
static void ReopenLostOutput(Runtime::Impl &impl, OutputWatch &watch) {
  constexpr std::chrono::seconds kTimeout{3};
  if (impl.output != AudioOutput::Device)
    return;
  ma_device *device = ma_engine_get_device(&impl.engine);
  const auto now = std::chrono::steady_clock::now();
  if (const u64 epoch = impl.mix_epoch.load(std::memory_order_acquire); epoch != watch.mix_epoch) {
    if (watch.lost)
      MOSAIC_LOG_INFO(logcat::LogAudio, "Audio output is back on '{}'", device->playback.name);
    watch = {epoch, now, false};
    return;
  }
  if (now - watch.last_mix < kTimeout)
    return;
  /* miniaudio follows WASAPI devices itself, on a system thread. A device that failed to open has
     no valid context. */
  if (ma_device_get_state(device) != ma_device_state_uninitialized &&
      device->pContext->backend == ma_backend_wasapi)
    return;
  if (!watch.lost)
    MOSAIC_LOG_WARN(logcat::LogAudio, "The audio output stopped responding; opening it again");
  watch.lost = true;
  watch.last_mix = now;

  /* The stop wakes a device thread that waits for its server, which the uninit would not. */
  (void)ma_device_stop(device);
  ma_device_uninit(device);
  ma_device_config config = ma_device_config_init(ma_device_type_playback);
  config.playback.format = ma_format_f32;
  config.playback.channels = ma_engine_get_channels(&impl.engine);
  config.sampleRate = ma_engine_get_sample_rate(&impl.engine);
  config.dataCallback = [](ma_device *output, void *frames, const void *, ma_uint32 frame_count) {
    ma_engine_read_pcm_frames(static_cast<ma_engine *>(output->pUserData), frames, frame_count,
                              nullptr);
  };
  config.notificationCallback = &OnDeviceNotification;
  config.pUserData = &impl.engine;
  config.noPreSilencedOutputBuffer = MA_TRUE;
  config.noClip = MA_TRUE;
  ma_context_config context = ma_context_config_init();
  context.pLog = &impl.log;
  /* Every backend but the null one, which would open and end the search for a real device. */
  std::array<ma_backend, ma_backend_null> backends;
  for (std::size_t i = 0; i < backends.size(); ++i)
    backends[i] = static_cast<ma_backend>(i);
  if (ma_device_init_ex(backends.data(), backends.size(), &context, &config, device) == MA_SUCCESS)
    (void)ma_device_start(device);
}
#endif

static void AudioThreadMain(Runtime::Impl &impl) {
#if !defined(MA_NO_DEVICE_IO)
  OutputWatch watch;
#endif
  for (;;) {
    AudioFrame frame;
    bool apply_frame = false;
    std::vector<QueuedOneShot> one_shots;
    {
      std::unique_lock<std::mutex> lk(impl.frame_mutex);
      /* The timeout ticks voice reaping, stops and occlusion changes. */
      impl.frame_cv.wait_for(lk, std::chrono::milliseconds(20), [&impl] {
        return impl.has_frame || !impl.pending_one_shots.empty() || !impl.audio_running;
      });
      if (!impl.audio_running)
        break;
      if (impl.has_frame) {
        frame = std::move(impl.pending_frame);
        impl.has_frame = false;
        apply_frame = true;
      }
      if (!impl.pending_one_shots.empty())
        one_shots.swap(impl.pending_one_shots);
    }
    if (impl.output == AudioOutput::Offline) {
      std::lock_guard render_lock(impl.render_mutex);
      if (apply_frame)
        ApplyFrame(impl, frame);
      ProcessOneShots(impl, one_shots);
    } else {
      if (apply_frame)
        ApplyFrame(impl, frame);
      ProcessOneShots(impl, one_shots);
      ReapRetiredSounds(impl);
#if !defined(MA_NO_DEVICE_IO)
      ReopenLostOutput(impl, watch);
#endif
    }
    const auto sources = std::count_if(impl.sounds.begin(), impl.sounds.end(),
                                       [](const auto &item) { return item.second->initialized; });
    impl.active_voice_count.store(
        static_cast<u32>(static_cast<std::size_t>(sources) + impl.active_one_shots.size()),
        std::memory_order_relaxed);
  }
}

/* Lifecycle */

static void ReleaseContext(Runtime::Impl &impl) {
#if !defined(MA_NO_DEVICE_IO)
  if (impl.has_context)
    ma_context_uninit(&impl.context);
#endif
  impl.has_context = false;
}

static VoidResult MixerFailed(const char *stage, ma_result r) {
  return std::unexpected(
      Error{ErrorCategory::DeviceFailure, std::string("Audio init failed ") + stage + ": " +
                                              ma_result_description(r) + " (ma_result " +
                                              std::to_string(static_cast<int>(r)) + ")"});
}

VoidResult Runtime::Initialize(const RuntimeConfig &config) {
  std::lock_guard lifecycle(impl_->lifecycle);
  std::lock_guard settings(impl_->settings_mutex);
  if (impl_->initialized)
    return {};

  impl_->vfs.cb.onOpen = &AssetsVfsOnOpen;
  impl_->vfs.cb.onClose = &AssetsVfsOnClose;
  impl_->vfs.cb.onRead = &AssetsVfsOnRead;
  impl_->vfs.cb.onSeek = &AssetsVfsOnSeek;
  impl_->vfs.cb.onTell = &AssetsVfsOnTell;
  impl_->vfs.cb.onInfo = &AssetsVfsOnInfo;
  impl_->vfs.owner = impl_.get();
  impl_->vfs.asset_stream_opens.store(0u, std::memory_order_relaxed);
  impl_->output = config.output;
  impl_->stopping.store(false, std::memory_order_release);

  ma_engine_config engine_cfg = ma_engine_config_init();
  engine_cfg.pLog = &impl_->log;
  engine_cfg.pResourceManagerVFS = &impl_->vfs;
  engine_cfg.onProcess = &OnEngineProcess;
  engine_cfg.pProcessUserData = impl_.get();
  if (config.output == AudioOutput::Offline) {
    engine_cfg.noDevice = MA_TRUE;
    engine_cfg.channels = kOfflineChannels;
    engine_cfg.sampleRate = kOfflineSampleRate;
  }
#if !defined(MA_NO_DEVICE_IO)
  engine_cfg.notificationCallback = &OnDeviceNotification;
  if (config.output == AudioOutput::Null) {
    const ma_backend backend = ma_backend_null;
    const ma_result cr = ma_context_init(&backend, 1, nullptr, &impl_->context);
    if (cr != MA_SUCCESS) {
      return MixerFailed("opening the null backend", cr);
    }
    impl_->has_context = true;
    engine_cfg.pContext = &impl_->context;
  }
#endif
  const ma_result r = ma_engine_init(&engine_cfg, &impl_->engine);
  if (r != MA_SUCCESS) {
    ReleaseContext(*impl_);
    return MixerFailed("opening the output", r);
  }

  impl_->initialized.store(true, std::memory_order_release);

  for (size_t i = 0; i < kNumBuses; ++i) {
    const ma_result gr = ma_sound_group_init(&impl_->engine, 0, nullptr, &impl_->bus_groups[i]);
    if (gr != MA_SUCCESS) {
      while (impl_->initialized_groups)
        ma_sound_group_uninit(&impl_->bus_groups[--impl_->initialized_groups]);
      ma_engine_uninit(&impl_->engine);
      ReleaseContext(*impl_);
      impl_->initialized.store(false, std::memory_order_release);
      return MixerFailed("creating a mixer bus", gr);
    }
    ++impl_->initialized_groups;
    ApplyBusVolume(*impl_, static_cast<ecs::AudioBus>(i));
  }

  {
    std::lock_guard guard(impl_->decode_mutex);
    impl_->decode_running = true;
    impl_->decode_queue.clear();
    impl_->pending_decode_count.store(0u, std::memory_order_release);
  }
  impl_->decode_thread = std::thread([impl = impl_.get()] { DecodeThreadMain(*impl); });

  {
    std::lock_guard guard(impl_->frame_mutex);
    impl_->audio_running = true;
  }
  impl_->audio_thread = std::thread([impl = impl_.get()] { AudioThreadMain(*impl); });

  ApplyMasterVolume(*impl_);
  MOSAIC_LOG_INFO(logcat::LogAudio, "Audio mixer started with {} buses", impl_->initialized_groups);
  return {};
}

void Runtime::Shutdown() {
  std::lock_guard lifecycle(impl_->lifecycle);
  if (!impl_->initialized)
    return;

  /* 1. Cancel queued decodes and join the decode worker thread first so no
     in-flight decode can publish late results after teardown begins. */
  {
    std::lock_guard<std::mutex> dlk(impl_->decode_mutex);
    impl_->decode_running = false;
    const u32 cancelled = static_cast<u32>(impl_->decode_queue.size());
    impl_->decode_queue.clear();
    if (cancelled > 0u)
      impl_->pending_decode_count.fetch_sub(cancelled, std::memory_order_release);
  }
  impl_->decode_cv.notify_all();
  if (impl_->decode_thread.joinable())
    impl_->decode_thread.join();
  impl_->pending_decode_count.store(0u, std::memory_order_release);

  /* 2. Stop + join the audio thread before touching sounds / the engine. */
  {
    std::lock_guard<std::mutex> lk(impl_->frame_mutex);
    impl_->audio_running = false;
    impl_->has_frame = false;
    impl_->pending_frame = {};
    impl_->pending_one_shots.clear();
  }
  impl_->frame_cv.notify_one();
  if (impl_->audio_thread.joinable())
    impl_->audio_thread.join();

  impl_->stopping.store(true, std::memory_order_release);
  (void)ma_engine_stop(&impl_->engine);
  std::scoped_lock guard(impl_->settings_mutex, impl_->sources);
  impl_->retired_sounds.clear();
  impl_->sounds.clear();
  impl_->active_one_shots.clear();
  impl_->decoded_audio_cache.clear();
  impl_->decoded_audio_cache_bytes = 0u;
  impl_->in_flight_decodes.clear();
  impl_->pending_async_plays.clear();
  impl_->voices.ReleaseAll();

  /* Sound groups must be uninitialized before the engine that owns them. */
  while (impl_->initialized_groups > 0)
    ma_sound_group_uninit(&impl_->bus_groups[--impl_->initialized_groups]);

  ma_engine_uninit(&impl_->engine);
  ReleaseContext(*impl_);
  impl_->active_voice_count.store(0u, std::memory_order_relaxed);
  impl_->initialized.store(false, std::memory_order_release);
}

bool Runtime::IsInitialized() const noexcept {
  return impl_->initialized.load(std::memory_order_acquire);
}

void Runtime::SetMasterVolume(f32 v) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->master_volume.store(v, std::memory_order_relaxed);
  ApplyMasterVolume(*impl_);
}

f32 Runtime::GetMasterVolume() const {
  return impl_->master_volume.load(std::memory_order_relaxed);
}

void Runtime::SetListenerGain(f32 gain) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->listener_gain.store(std::max(0.0f, gain), std::memory_order_relaxed);
  ApplyMasterVolume(*impl_);
}

f32 Runtime::GetListenerGain() const {
  return impl_->listener_gain.load(std::memory_order_relaxed);
}

void Runtime::SetMasterMuted(bool muted) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->master_muted.store(muted, std::memory_order_relaxed);
  ApplyMasterVolume(*impl_);
}

bool Runtime::IsMasterMuted() const { return impl_->master_muted.load(std::memory_order_relaxed); }

void Runtime::SetOutputEnabled(bool audible) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->output_gate.store(audible ? 1.0f : 0.0f, std::memory_order_relaxed);
  ApplyMasterVolume(*impl_);
}

void Runtime::SetBusVolume(ecs::AudioBus bus, f32 volume) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->bus_volume[BusIndex(bus)].store(volume, std::memory_order_relaxed);
  ApplyBusVolume(*impl_, bus);
}

f32 Runtime::GetBusVolume(ecs::AudioBus bus) const {
  return impl_->bus_volume[BusIndex(bus)].load(std::memory_order_relaxed);
}

void Runtime::SetBusMuted(ecs::AudioBus bus, bool muted) {
  std::lock_guard<std::mutex> lk(impl_->settings_mutex);
  impl_->bus_muted[BusIndex(bus)].store(muted, std::memory_order_relaxed);
  ApplyBusVolume(*impl_, bus);
}

bool Runtime::IsBusMuted(ecs::AudioBus bus) const {
  return impl_->bus_muted[BusIndex(bus)].load(std::memory_order_relaxed);
}

u32 Runtime::ActiveVoiceCount() const noexcept {
  return impl_->active_voice_count.load(std::memory_order_relaxed);
}

bool Runtime::IsSoundCached(std::string_view asset_path) const {
  std::lock_guard<std::mutex> lk(impl_->sources);
  const auto it = impl_->decoded_audio_cache.find(std::string(asset_path));
  return it != impl_->decoded_audio_cache.end() && it->second.audio != nullptr;
}

std::size_t Runtime::DecodedCacheEntryCount() const {
  std::lock_guard<std::mutex> lk(impl_->sources);
  std::size_t count = 0u;
  for (const auto &[key, entry] : impl_->decoded_audio_cache) {
    (void)key;
    if (entry.audio != nullptr)
      ++count;
  }
  return count;
}

std::size_t Runtime::DecodedCacheBytes() const {
  std::lock_guard<std::mutex> lk(impl_->sources);
  return impl_->decoded_audio_cache_bytes;
}

u32 Runtime::PendingDecodeCount() const noexcept {
  return impl_->pending_decode_count.load(std::memory_order_acquire);
}

u64 Runtime::AssetStreamOpenCount() const noexcept {
  return impl_->vfs.asset_stream_opens.load(std::memory_order_relaxed);
}

/* Async preload and off-mutex synchronous decode */

void Runtime::PreloadSoundAsync(std::string_view asset_path) {
  if (!impl_->initialized.load(std::memory_order_acquire) || asset_path.empty() ||
      !impl_->has_assets.load(std::memory_order_acquire))
    return;

  const std::string key(asset_path);
  std::lock_guard<std::mutex> lk(impl_->sources);
  if (auto it = impl_->decoded_audio_cache.find(key); it != impl_->decoded_audio_cache.end()) {
    it->second.last_used_tick = ++impl_->decoded_audio_cache_tick;
    return;
  }
  (void)EnqueueDecodeLocked(*impl_, key, nullptr);
}

std::shared_ptr<const DecodedAudio> Runtime::LoadSound(std::string_view asset_path) {
  if (asset_path.empty() || !impl_->has_assets.load(std::memory_order_acquire))
    return {};

  const std::string key(asset_path);
  u64 generation = 0u;
  {
    std::lock_guard<std::mutex> lk(impl_->sources);
    if (auto it = impl_->decoded_audio_cache.find(key); it != impl_->decoded_audio_cache.end()) {
      it->second.last_used_tick = ++impl_->decoded_audio_cache_tick;
      return it->second.audio;
    }
    generation = impl_->assets_generation;
  }

  /* Read bytes under shared_lock only, then decode completely outside ALL
     mutexes. */
  std::optional<std::vector<u8>> raw_bytes;
  {
    std::shared_lock<std::shared_mutex> alk(impl_->assets_mutex);
    if (impl_->mosaic_assets) {
      if (auto res = impl_->mosaic_assets->ReadBytes(key); res && !res->empty())
        raw_bytes = std::move(*res);
    }
  }

  std::shared_ptr<const DecodedAudio> decoded_ptr;
  if (raw_bytes && !raw_bytes->empty()) {
    const auto span = std::as_bytes(std::span<const u8>(*raw_bytes));
    if (auto decoded = DecodeAudioBytes(span, key); decoded)
      decoded_ptr = std::make_shared<const DecodedAudio>(std::move(*decoded));
  }

  std::lock_guard<std::mutex> lk(impl_->sources);
  if (generation != impl_->assets_generation)
    return decoded_ptr;
  auto &entry = impl_->decoded_audio_cache[key];
  if (impl_->decoded_audio_cache_bytes >= entry.byte_size)
    impl_->decoded_audio_cache_bytes -= entry.byte_size;
  else
    impl_->decoded_audio_cache_bytes = 0u;
  entry.audio = decoded_ptr;
  entry.byte_size = AudioByteSize(decoded_ptr);
  entry.last_used_tick = ++impl_->decoded_audio_cache_tick;
  impl_->decoded_audio_cache_bytes += entry.byte_size;

  const std::size_t budget_bytes = impl_->cache_budget_bytes.load(std::memory_order_acquire);
  EvictAudioCacheToBudget<decltype(impl_->decoded_audio_cache), std::string>(
      impl_->decoded_audio_cache, impl_->decoded_audio_cache_bytes, budget_bytes, &key);
  return decoded_ptr;
}

/* Simulation thread side */

static void Submit(Runtime::Impl &impl, AudioFrame &&frame) {
  {
    std::lock_guard<std::mutex> lk(impl.frame_mutex);
    if (!impl.audio_running)
      return;
    impl.pending_frame = std::move(frame);
    impl.has_frame = true;
  }
  impl.frame_cv.notify_one();
}

void Runtime::Update(ecs::World &world, const glm::vec3 &listener_pos,
                     const glm::vec3 &listener_fwd, const glm::vec3 &listener_up,
                     const SpatialOcclusion *occlusion) {
  if (!impl_->initialized.load(std::memory_order_acquire))
    return;

  /* Snapshot the listener + every source on this (simulation) thread -
     read-only over the World, zero file I/O and zero PCM decoding on the main
     thread - then hand the frame to the audio thread to apply. */
  AudioFrame frame;
  frame.listener_pos = listener_pos;
  frame.listener_fwd = listener_fwd;
  frame.listener_up = listener_up;

  u64 generation = 0u;
  {
    std::lock_guard guard(impl_->sources);
    generation = impl_->assets_generation;
  }
  const bool has_assets = impl_->has_assets.load(std::memory_order_acquire);

  for (auto [e, src] : world.View<const ecs::AudioSourceComponent>()) {
    AudioSourceSnapshot s;
    s.entity_key = (static_cast<u64>(e.index) << 32) | e.version;
    s.stream = src.stream || src.bus == ecs::AudioBus::Music;
    s.generation = generation;
    if (has_assets)
      s.path = src.path;
    if (!s.stream && !s.path.empty()) {
      std::lock_guard guard(impl_->sources);
      if (auto it = impl_->decoded_audio_cache.find(s.path);
          it != impl_->decoded_audio_cache.end()) {
        it->second.last_used_tick = ++impl_->decoded_audio_cache_tick;
        s.audio = it->second.audio;
      } else {
        /* Non-blocking: queue off-thread PCM decode; subsequent Update frames
           pick up the cached buffer automatically. */
        (void)EnqueueDecodeLocked(*impl_, s.path, nullptr);
      }
    }
    s.gain = src.gain;
    s.pitch = src.pitch;
    s.max_distance = src.max_distance;
    s.occlusion = SanitizeOcclusion(src.occlusion);
    s.loop = src.loop;
    s.spatial = src.spatial;
    s.auto_play = src.auto_play;
    s.bus = src.bus;
    if (src.spatial) {
      if (const auto *wt = world.TryGet<ecs::WorldTransformComponent>(e))
        s.position = glm::vec3(wt->world[3]);
      if (occlusion && occlusion->amount) {
        const f32 amount = occlusion->amount(occlusion->context, e, listener_pos, s.position);
        s.occlusion = std::max(s.occlusion, SanitizeOcclusion(amount));
      }
    }
    frame.sources.push_back(std::move(s));
  }

  Submit(*impl_, std::move(frame));
}

VoiceHandle Runtime::PlayOneShot3D(const OneShot3DDesc &desc) {
  if (!impl_->initialized.load(std::memory_order_acquire) || desc.asset_path.empty() ||
      !impl_->has_assets.load(std::memory_order_acquire))
    return {};

  const bool should_stream = desc.stream || desc.bus == ecs::AudioBus::Music;
  QueuedOneShot play{desc, {}, {}};

  if (!should_stream) {
    std::lock_guard<std::mutex> lk(impl_->sources);
    if (auto it = impl_->decoded_audio_cache.find(desc.asset_path);
        it != impl_->decoded_audio_cache.end()) {
      it->second.last_used_tick = ++impl_->decoded_audio_cache_tick;
      if (!it->second.audio)
        return {}; /* known to be unloadable; already reported */
      play.decoded_audio = it->second.audio;
    } else {
      /* Queue off-thread PCM decode and auto-start playback once ready. */
      play.voice = impl_->voices.Acquire(SanitizeOcclusion(desc.occlusion));
      if (!EnqueueDecodeLocked(*impl_, desc.asset_path, &play)) {
        impl_->voices.Release(play.voice);
        return {};
      }
      return play.voice;
    }
  }

  VoiceHandle voice;
  {
    std::lock_guard<std::mutex> lk(impl_->frame_mutex);
    if (!impl_->audio_running)
      return {};
    voice = impl_->voices.Acquire(SanitizeOcclusion(desc.occlusion));
    play.voice = voice;
    impl_->pending_one_shots.push_back(std::move(play));
  }
  impl_->frame_cv.notify_one();
  return voice;
}

VoiceHandle Runtime::PlayOneShot2D(std::string_view asset_path, f32 volume, AudioBus bus) {
  OneShot3DDesc desc{};
  desc.asset_path = std::string(asset_path);
  desc.bus = bus;
  desc.gain = std::max(0.0f, volume);
  desc.spatial = false;
  desc.priority = 1;
  return PlayOneShot3D(desc);
}

bool Runtime::IsVoiceActive(VoiceHandle voice) const {
  return impl_->voices.Occlusion(voice).has_value();
}

void Runtime::StopVoice(VoiceHandle voice) {
  impl_->voices.Release(voice);
  impl_->frame_cv.notify_one();
}

void Runtime::SetVoiceOcclusion(VoiceHandle voice, f32 occlusion) {
  impl_->voices.SetOcclusion(voice, SanitizeOcclusion(occlusion));
  impl_->frame_cv.notify_one();
}

std::size_t Runtime::Render(std::span<f32> interleaved) {
  std::lock_guard lifecycle(impl_->lifecycle);
  if (!impl_->initialized || impl_->output != AudioOutput::Offline)
    return 0u;
  std::lock_guard render_lock(impl_->render_mutex);
  ma_uint64 frames = 0;
  (void)ma_engine_read_pcm_frames(&impl_->engine, interleaved.data(),
                                  interleaved.size() / kOfflineChannels, &frames);
  return static_cast<std::size_t>(frames);
}

} /* namespace mosaic::audio */
