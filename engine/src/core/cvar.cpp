#include <mosaic/base/hash.hpp>
#include <mosaic/core/cvar.hpp>
#include <mosaic/core/json_reflect.hpp>
#include "core_log.hpp"
#include <mosaic/platform/filesystem.hpp>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mosaic::cvar {
struct CVarPair {
  std::string key;
  std::string value;
};

struct CVarRegistryImpl {
  std::vector<std::shared_ptr<ICVar>> cvars;
  mosaic::base::StringMap<std::shared_ptr<ICVar>> lookup;
  std::mutex mutex;
};

std::shared_ptr<ICVar> FindLocked(CVarRegistryImpl &impl, const std::string_view name) {
  const auto it = impl.lookup.find(name);

  if (it == impl.lookup.end())
    return nullptr;

  return it->second;
}

CVarRegistry::CVarRegistry() : impl_(std::make_unique<CVarRegistryImpl>()) {}
CVarRegistry::~CVarRegistry() = default;

template <class T>
VoidResult CVarRegistry::Register(const char *name, const char *description, const char *category,
                                  T initial, T low, T high, CVarFlags flags) {
  if (!name || !*name || !description || !category)
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string("CVar '") + (name ? name : "") +
                                     "' needs a name, description, category and ordered limits"});
  if constexpr (std::is_floating_point_v<T>) {
    if (!std::isfinite(initial) || !std::isfinite(low) || !std::isfinite(high)) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument,
                std::string("CVar '") + name + "' requires finite initial value and clamp bounds"});
    }
  }
  if (HasFlag(flags, CVarFlags::Clamp) && high < low)
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string("CVar '") + name +
                                     "' needs a name, description, category and ordered limits"});
  auto var = std::make_shared<CVar<T>>(name, description, category, initial, low, high, flags);
  std::lock_guard lock(impl_->mutex);
  if (!impl_->lookup.emplace(name, var).second) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 std::string("CVar '") + name + "' is already registered"});
  }
  impl_->cvars.push_back(std::move(var));
  return {};
}
template VoidResult CVarRegistry::Register<bool>(const char *, const char *, const char *, bool,
                                                 bool, bool, CVarFlags);
template VoidResult CVarRegistry::Register<f32>(const char *, const char *, const char *, f32, f32,
                                                f32, CVarFlags);
template VoidResult CVarRegistry::Register<f64>(const char *, const char *, const char *, f64, f64,
                                                f64, CVarFlags);
template VoidResult CVarRegistry::Register<i32>(const char *, const char *, const char *, i32, i32,
                                                i32, CVarFlags);
template VoidResult CVarRegistry::Register<u32>(const char *, const char *, const char *, u32, u32,
                                                u32, CVarFlags);
template VoidResult CVarRegistry::Register<std::string>(const char *, const char *, const char *,
                                                        std::string, std::string, std::string,
                                                        CVarFlags);

void CVarRegistry::Unregister(std::string_view name) {
  std::lock_guard lock(impl_->mutex);
  auto it = impl_->lookup.find(name);
  if (it == impl_->lookup.end())
    return;
  std::erase(impl_->cvars, it->second);
  impl_->lookup.erase(it);
}

void CVarRegistry::ForEach(const InplaceFunction<void(ICVar &)> &fn) {
  auto &impl = *impl_;

  std::vector<std::shared_ptr<ICVar>> snapshot;

  {
    std::scoped_lock lock{impl.mutex};
    snapshot = impl.cvars;
  }

  for (const auto &cvar : snapshot)
    fn(*cvar);
}

std::shared_ptr<ICVar> CVarRegistry::Find(const std::string_view name) {
  auto &impl = *impl_;
  std::scoped_lock lock{impl.mutex};

  return FindLocked(impl, name);
}

u32 CVarRegistry::Count() const {
  auto &impl = *impl_;
  std::scoped_lock lock{impl.mutex};

  return static_cast<u32>(impl.cvars.size());
}

void CVarRegistry::ResetAllToDefaults() {
  auto &impl = *impl_;

  std::vector<std::shared_ptr<ICVar>> snapshot;

  {
    std::scoped_lock lock{impl.mutex};
    snapshot = impl.cvars;
  }

  for (const auto &cvar : snapshot)
    cvar->ResetToDefault();
}

VoidResult CVarRegistry::SaveToFile(PathArg path) {
  if (path.Utf8().empty())
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Saving cvars: empty path"});

  std::vector<std::shared_ptr<ICVar>> snapshot;
  {
    auto &impl = *impl_;
    std::scoped_lock lock{impl.mutex};
    snapshot = impl.cvars;
  }

  std::vector<CVarPair> values;
  values.reserve(snapshot.size());
  for (const auto &cvar : snapshot) {
    if (!HasFlag(cvar->Flags(), CVarFlags::Save))
      continue;

    values.push_back({.key = std::string{cvar->Name()}, .value = cvar->ToString()});
  }

  std::vector<mosaic::core::JsonFieldView> fields;
  fields.reserve(values.size());
  for (CVarPair &pair : values) {
    fields.push_back(mosaic::core::JsonFieldView{
        .name = pair.key.c_str(),
        .type = mosaic::core::JsonFieldType::String,
        .ptr = &pair.value,
    });
  }

  const std::filesystem::path file = PathFromUtf8<std::filesystem::path>(path.Utf8());
  if (VoidResult saved = mosaic::core::SaveJsonFields(fields, file); !saved) {
    return std::unexpected(
        std::move(saved).error().WithContext("Saving cvars to '" + std::string(path.Utf8()) + "'"));
  }

  LOG_INFO(logcat::LogCVar, "Saved {} cvars to '{}'", values.size(), path.Utf8());
  return {};
}

VoidResult CVarRegistry::LoadFromFile(PathArg path) {
  const std::string context = "Loading cvars from '" + std::string(path.Utf8()) + "'";
  std::string data;
  if (VoidResult read = mosaic::platform::fs::ReadTextFile(path, &data); !read)
    return std::unexpected(std::move(read).error().WithContext(context));

  mosaic::base::StringMap<std::string> pairs;
  if (VoidResult parsed = mosaic::core::LoadJsonStringMap(pairs, data, path.Utf8()); !parsed)
    return std::unexpected(std::move(parsed).error().WithContext(context));
  u32 applied = 0;
  std::string rejected;

  struct PendingLoad {
    std::shared_ptr<ICVar> cvar;
    std::string_view value;
  };
  std::vector<PendingLoad> pending;
  pending.reserve(pairs.size());

  {
    auto &impl = *impl_;
    std::scoped_lock lock{impl.mutex};

    for (const auto &[name, value] : pairs) {
      auto cvar = FindLocked(impl, name);
      if (cvar == nullptr)
        continue;
      pending.push_back({std::move(cvar), value});
    }
  }

  for (const PendingLoad &entry : pending) {
    if (HasFlag(entry.cvar->Flags(), CVarFlags::ReadOnly))
      continue;
    if (!HasFlag(entry.cvar->Flags(), CVarFlags::Save))
      continue;
    if (VoidResult set = entry.cvar->FromString(entry.value); set)
      ++applied;
    else
      rejected += (rejected.empty() ? "" : "; ") + set.error().message;
  }

  if (applied > 0)
    LOG_INFO(logcat::LogCVar, "Loaded {} cvars from '{}'", applied, path.Utf8());
  if (!rejected.empty()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, std::move(rejected)}.WithContext(context));
  }
  return {};
}

} /* namespace mosaic::cvar */