#include <doctest.h>

#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "../../engine/src/rhi/rhi_backend.hpp"

namespace {
using namespace mosaic;
using namespace mosaic::rhi;
using namespace mosaic::rhi::detail;

struct TrackedObject final : NativeObject {
  explicit TrackedObject(u32 &destroyed) : destroyed(destroyed) {}
  ~TrackedObject() override { ++destroyed; }
  u32 &destroyed;
};

class DelayedBackend final : public Backend {
public:
  Result<MemoryRequirements> Requirements(const BufferDesc &) override {
    return MemoryRequirements{};
  }
  Result<MemoryRequirements> Requirements(const TextureDesc &) override {
    return MemoryRequirements{};
  }
  Result<std::unique_ptr<NativeObject>> CreateObject(const CreateInfo &,
                                                     std::span<NativeObject *const>, u64) override {
    return std::make_unique<TrackedObject>(destroyed);
  }
  VoidResult SyncMapped(NativeObject &, u64, u64, bool) override { return {}; }
  Result<std::unique_ptr<NativeEncoder>> Begin(QueueType) override {
    return std::make_unique<NativeEncoder>();
  }
  VoidResult Record(NativeEncoder &, const Operation &, std::span<NativeObject *const>) override {
    return {};
  }
  VoidResult Submit(QueueType queue, NativeEncoder *, u64 value, std::span<const NativeWait>,
                    NativeObject *) override {
    if (fail_submit)
      return std::unexpected(Error{ErrorCategory::DeviceLost, "Injected submit failure"});
    if (on_submit)
      on_submit(queue, value);
    return {};
  }
  Result<u64> Query(QueueType queue) override { return completed[QueueIndex(queue)]; }
  Result<bool> Wait(QueueType queue, u64 point, u64) override {
    return completed[QueueIndex(queue)] >= point;
  }
  VoidResult Drain() override { return {}; }
  Result<NativeAcquisition> Acquire(NativeObject &, u64) override { return Failure("Unavailable"); }
  Result<SwapchainStatus> Present(NativeObject &, bool &) override {
    return Failure("Unavailable");
  }
  VoidResult Release(NativeObject &) override { return Failure("Unavailable"); }
  VoidResult RetireSwapchain(NativeObject &) override { return Failure("Unavailable"); }
  Format GetSwapchainFormat(const NativeObject &) const override { return Format::UNKNOWN; }
  CompositeAlpha GetSwapchainCompositeAlpha(const NativeObject &) const override {
    return CompositeAlpha::Opaque;
  }
  std::vector<GpuPassTiming> GetLastGpuTimings() const override { return {}; }
  std::array<u64, QueueCount> completed{};
  u32 destroyed = 0;
  bool fail_submit = false;
  std::function<void(QueueType, u64)> on_submit;
};

TEST_CASE("RHI retirement waits for every physical queue and exhausts a "
          "wrapping generation") {
  auto mock = std::make_unique<DelayedBackend>();
  auto &native = *mock;
  DeviceState device(std::move(mock), 1);
  const BufferDesc desc{16, BufferUsage::TransferSource};
  const auto slot = device.Create(ResourceKind::Buffer, desc, desc);
  REQUIRE(slot);
  device.slots[*slot].generation = GenerationMask;
  const auto bits = Encode(*slot, GenerationMask, 1, ResourceKind::Buffer);

  for (const auto queue : {QueueType::Compute, QueueType::Graphics}) {
    EncoderState encoder(device, queue, std::make_unique<NativeEncoder>());
    REQUIRE(encoder.Use({bits, ResourceKind::Buffer}));
    REQUIRE(device.Submit(queue, &encoder, {}));
  }
  REQUIRE(device.Retire(*slot));
  CHECK(device.Lookup(bits, ResourceKind::Buffer) == nullptr);
  native.completed[QueueIndex(QueueType::Compute)] = 1;
  REQUIRE(device.Collect());
  CHECK(native.destroyed == 0);
  native.completed[QueueIndex(QueueType::Graphics)] = 1;
  REQUIRE(device.Collect());
  CHECK(native.destroyed == 1);
  const auto next = device.Create(ResourceKind::Buffer, desc, desc);
  REQUIRE(next);
  CHECK(*next != *slot);
}

TEST_CASE("RHI latches device loss without publishing an unsubmitted point") {
  auto mock = std::make_unique<DelayedBackend>();
  mock->fail_submit = true;
  DeviceState device(std::move(mock), 2);
  auto result = device.Submit(QueueType::Graphics, nullptr, {});
  REQUIRE_FALSE(result);
  CHECK(result.error().category == ErrorCategory::DeviceLost);
  CHECK(device.issued[QueueIndex(QueueType::Graphics)] == 0);
  CHECK(device.lost.load());
  result = device.Submit(QueueType::Compute, nullptr, {});
  REQUIRE_FALSE(result);
  CHECK(result.error().category == ErrorCategory::DeviceLost);
}

TEST_CASE("RHI collection during a submission accepts the value being submitted") {
  auto mock = std::make_unique<DelayedBackend>();
  auto &native = *mock;
  DeviceState device(std::move(mock), 3);
  const size_t graphics = QueueIndex(QueueType::Graphics);

  /* An unfinished submission makes Collect ask the backend. */
  REQUIRE(device.Submit(QueueType::Graphics, nullptr, {}));

  /* The GPU finishes, and another thread collects, before Submit has returned. */
  bool collected = false;
  native.on_submit = [&](QueueType queue, u64 value) {
    native.completed[QueueIndex(queue)] = value;
    std::unique_lock lock(device.mutex);
    collected = device.Collect().has_value();
  };
  const auto point = device.Submit(QueueType::Graphics, nullptr, {});
  CHECK(collected);
  REQUIRE(point);
  CHECK(point->value == 2u);
  CHECK_FALSE(device.lost.load());

  /* A value that was never submitted still means a lost device. */
  native.on_submit = nullptr;
  REQUIRE(device.Submit(QueueType::Graphics, nullptr, {}));
  native.completed[graphics] = 4u;
  std::unique_lock lock(device.mutex);
  CHECK_FALSE(device.Collect());
  CHECK(device.lost.load());
}

TEST_CASE("RHI encoder pins resources in O(1) with atomic deduplication "
          "across concurrent threads") {
  auto mock = std::make_unique<DelayedBackend>();
  DeviceState device(std::move(mock), 3);
  const BufferDesc desc{64, BufferUsage::Vertex | BufferUsage::TransferSource};

  constexpr u32 kResourceCount = 130;
  std::vector<u32> slot_indices;
  std::vector<u64> handle_bits;
  slot_indices.reserve(kResourceCount);
  handle_bits.reserve(kResourceCount);
  for (u32 i = 0; i < kResourceCount; ++i) {
    const auto slot = device.Create(ResourceKind::Buffer, desc, desc);
    REQUIRE(slot);
    slot_indices.push_back(*slot);
    handle_bits.push_back(Encode(*slot, device.slots[*slot].generation, 3, ResourceKind::Buffer));
  }

  constexpr size_t kThreads = 4;
  std::vector<std::unique_ptr<EncoderState>> encoders;
  encoders.reserve(kThreads);
  for (size_t t = 0; t < kThreads; ++t) {
    encoders.push_back(std::make_unique<EncoderState>(device, QueueType::Graphics,
                                                      std::make_unique<NativeEncoder>()));
  }

  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (size_t t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t]() {
      auto &enc = *encoders[t];
      /* Pin each resource multiple times to verify O(1) bitset deduplication. */
      for (int pass = 0; pass < 3; ++pass) {
        for (u64 bits : handle_bits) {
          const EncoderState::Reference ref{bits, ResourceKind::Buffer};
          REQUIRE(enc.Record(VertexOp{0, 0}, {&ref, 1}));
          REQUIRE(enc.Use(ref));
        }
      }
    });
  }
  for (auto &w : workers)
    w.join();

  for (size_t t = 0; t < kThreads; ++t) {
    CHECK(encoders[t]->references.size() == kResourceCount);
    for (u32 idx : slot_indices)
      CHECK(encoders[t]->IsPinned(idx));
  }
  for (u32 idx : slot_indices)
    CHECK(device.slots[idx].pins.load(std::memory_order_acquire) == kThreads);

  /* Submitting the first encoder clears its references and bitset. */
  REQUIRE(device.Submit(QueueType::Graphics, encoders[0].get(), {}));
  CHECK(encoders[0]->references.empty());
  CHECK(encoders[0]->pinned_bits.empty());
  for (u32 idx : slot_indices)
    CHECK(device.slots[idx].pins.load(std::memory_order_acquire) == kThreads - 1);

  /* Destroying remaining encoders releases all atomic pins cleanly. */
  encoders.clear();
  for (u32 idx : slot_indices)
    CHECK(device.slots[idx].pins.load(std::memory_order_acquire) == 0);
}

TEST_CASE("RHI retirement defers destruction while pinned by an active encoder "
          "and across transfer queue completion") {
  auto mock = std::make_unique<DelayedBackend>();
  auto &native = *mock;
  DeviceState device(std::move(mock), 4);
  const BufferDesc desc{32, BufferUsage::TransferSource};

  /* Resource A: pinned by a live unsubmitted encoder when retired. */
  const auto slot_a = device.Create(ResourceKind::Buffer, desc, desc);
  REQUIRE(slot_a);
  const auto bits_a = Encode(*slot_a, device.slots[*slot_a].generation, 4, ResourceKind::Buffer);
  {
    EncoderState live_encoder(device, QueueType::Graphics, std::make_unique<NativeEncoder>());
    REQUIRE(live_encoder.Use({bits_a, ResourceKind::Buffer}));
    REQUIRE(device.Retire(*slot_a));
    CHECK(device.Lookup(bits_a, ResourceKind::Buffer) == nullptr);
    REQUIRE(device.Collect());
    CHECK(native.destroyed == 0);
  }
  /* Once the unsubmitted encoder drops its pin, Collect() reclaims Resource A. */
  REQUIRE(device.Collect());
  CHECK(native.destroyed == 1);

  /* Resource B: submitted on the transfer queue and retired prior to GPU completion. */
  const auto slot_b = device.Create(ResourceKind::Buffer, desc, desc);
  REQUIRE(slot_b);
  const auto bits_b = Encode(*slot_b, device.slots[*slot_b].generation, 4, ResourceKind::Buffer);
  {
    EncoderState xfer_encoder(device, QueueType::Transfer, std::make_unique<NativeEncoder>());
    REQUIRE(xfer_encoder.Use({bits_b, ResourceKind::Buffer}));
    REQUIRE(device.Submit(QueueType::Transfer, &xfer_encoder, {}));
  }
  REQUIRE(device.Retire(*slot_b));
  REQUIRE(device.Collect());
  CHECK(native.destroyed == 1);

  native.completed[QueueIndex(QueueType::Transfer)] = 1;
  REQUIRE(device.Collect());
  CHECK(native.destroyed == 2);
}
} /* namespace */