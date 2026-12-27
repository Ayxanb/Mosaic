#pragma once

/* Build-only bridge between mosaic::JsonValue/JsonView and their nlohmann
   storage. Never installed; engine sources and tools reach it through the
   mosaic_json_internal target. */

#ifndef JSON_NOEXCEPTION
#define JSON_NOEXCEPTION
#endif
#ifndef JSON_HAS_FILESYSTEM
#define JSON_HAS_FILESYSTEM 0
#endif
#ifndef JSON_HAS_EXPERIMENTAL_FILESYSTEM
#define JSON_HAS_EXPERIMENTAL_FILESYSTEM 0
#endif
#include <nlohmann/json.hpp>

#include <memory>
#include <utility>

#include <mosaic/base/json.hpp>

namespace mosaic {

struct JsonValue::Impl {
  nlohmann::json value;
};

namespace detail {

struct JsonAccess {
  /* Mutable storage of `v`, materializing JSON null when `v` has none. */
  [[nodiscard]] static nlohmann::json &Raw(JsonValue &v) {
    if (!v.impl_)
      v.impl_ = std::make_unique<JsonValue::Impl>();
    return v.impl_->value;
  }

  [[nodiscard]] static const nlohmann::json &Raw(const JsonValue &v) noexcept {
    return v.impl_ ? v.impl_->value : NullNode();
  }

  [[nodiscard]] static const nlohmann::json &Raw(JsonView v) noexcept {
    return v.node_ ? *static_cast<const nlohmann::json *>(v.node_) : NullNode();
  }

  [[nodiscard]] static JsonValue Adopt(nlohmann::json &&j) {
    JsonValue out;
    out.impl_ = std::make_unique<JsonValue::Impl>();
    out.impl_->value = std::move(j);
    return out;
  }

  [[nodiscard]] static JsonView ViewOf(const nlohmann::json &j) noexcept { return JsonView(&j); }

  [[nodiscard]] static const nlohmann::json &NullNode() noexcept {
    static const nlohmann::json kNull;
    return kNull;
  }
};

} /* namespace detail */
} /* namespace mosaic */
