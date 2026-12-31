#include "modules/editor_assets/json_compare.hpp"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

namespace mosaic::editor {

namespace {

constexpr size_t kInlineLength = 48u;
// Each element of an array is looked for in every layer. In longer arrays the elements get the
// layer of the array instead.
constexpr u64 kMaxTracedElements = 1024u;

using Value = std::optional<JsonView>;

struct Line {
  std::string text{};
  u32 depth = 0u;
};

[[nodiscard]] bool Inline(JsonView value) {
  if (value.Size() == 0u) {
    return true;
  }
  if (!value.IsArray()) {
    return false;
  }
  for (u64 i = 0u; i < value.Size(); ++i) {
    if (value.At(i).IsArray() || value.At(i).IsObject()) {
      return false;
    }
  }
  return value.Dump().size() <= kInlineLength;
}

// `label` is the quoted key with its colon; empty for an array element or the root.
void Print(const std::string &label, JsonView value, u32 depth, std::vector<Line> &lines) {
  if ((!value.IsArray() && !value.IsObject()) || Inline(value)) {
    lines.push_back({label + value.Dump(), depth});
    return;
  }
  lines.push_back({label + (value.IsObject() ? "{" : "["), depth});
  if (value.IsObject()) {
    value.ForEachMember([&](std::string_view key, JsonView member) {
      Print(JsonValue(key).Dump() + ": ", member, depth + 1u, lines);
    });
  } else {
    for (u64 i = 0u; i < value.Size(); ++i) {
      Print({}, value.At(i), depth + 1u, lines);
    }
  }
  lines.push_back({value.IsObject() ? "}" : "]", depth});
}

[[nodiscard]] bool Contains(const Value &array, JsonView element) {
  if (!array || !array->IsArray()) {
    return false;
  }
  for (u64 i = 0u; i < array->Size(); ++i) {
    if (array->At(i) == element) {
      return true;
    }
  }
  return false;
}

// The first of the last layers that all satisfy `same`.
template <typename Fn> [[nodiscard]] u32 Since(std::span<const Value> layers, Fn same) {
  size_t first = layers.size() - 1u;
  while (first > 0u && same(layers[first - 1u])) {
    --first;
  }
  return static_cast<u32>(first);
}

class Comparison {
public:
  std::vector<JsonRow> rows;

  // `layers` holds this value in every step of the merge. Inside an array element, which has no
  // counterpart in the other steps, it is empty and `origin` holds for everything below.
  void Walk(const std::string &label, const Value &left, const Value &right,
            std::span<const Value> layers, u32 origin, u32 depth) {
    if (!layers.empty()) {
      origin = Since(layers, [&](const Value &v) {
        return v.has_value() == right.has_value() && (!v || *v == *right);
      });
    }
    if (left && right && *left == *right) {
      Add(label, left, right, JsonChange::Same, 0u, depth);
    } else if (!left || !right) {
      Add(label, left, right, left ? JsonChange::Removed : JsonChange::Added, origin, depth);
    } else if (left->IsObject() && right->IsObject()) {
      Frame(label + "{", depth);
      Members(*left, *right, layers, origin, depth + 1u);
      Frame("}", depth);
    } else if (left->IsArray() && right->IsArray() && !(Inline(*left) && Inline(*right))) {
      Frame(label + "[", depth);
      Elements(*left, *right, layers, origin, depth + 1u);
      Frame("]", depth);
    } else {
      Add(label, left, right, JsonChange::Changed, origin, depth);
    }
  }

private:
  // The line that opens or closes a container with changes inside.
  void Frame(const std::string &text, u32 depth) {
    rows.push_back({.left = text, .right = text, .depth = depth});
  }

  void Add(const std::string &label, const Value &left, const Value &right, JsonChange change,
           u32 origin, u32 depth) {
    std::vector<Line> a;
    std::vector<Line> b;
    if (left) {
      Print(label, *left, depth, a);
    }
    if (right) {
      Print(label, *right, depth, b);
    }
    for (size_t i = 0u; i < std::max(a.size(), b.size()); ++i) {
      JsonRow row{
          .depth = i < b.size() ? b[i].depth : a[i].depth, .change = change, .origin = origin};
      if (i < a.size()) {
        row.left = std::move(a[i].text);
      }
      if (i < b.size()) {
        row.right = std::move(b[i].text);
      }
      rows.push_back(std::move(row));
    }
  }

  void Members(JsonView left, JsonView right, std::span<const Value> layers, u32 origin,
               u32 depth) {
    std::vector<std::string_view> keys;
    const auto collect = [&](std::string_view key, JsonView) { keys.push_back(key); };
    left.ForEachMember(collect);
    right.ForEachMember(collect);
    std::ranges::sort(keys);
    keys.erase(std::ranges::unique(keys).begin(), keys.end());

    std::vector<Value> below(layers.size());
    for (const std::string_view key : keys) {
      for (size_t i = 0u; i < layers.size(); ++i) {
        below[i] = layers[i] ? layers[i]->Find(key) : std::nullopt;
      }
      Walk(JsonValue(key).Dump() + ": ", left.Find(key), right.Find(key), below, origin, depth);
    }
  }

  void Elements(JsonView left, JsonView right, std::span<const Value> layers, u32 origin,
                u32 depth) {
    const u64 a = left.Size();
    const u64 b = right.Size();
    u64 head = 0u;
    while (head < std::min(a, b) && left.At(head) == right.At(head)) {
      ++head;
    }
    u64 tail = 0u;
    while (tail < std::min(a, b) - head && left.At(a - 1u - tail) == right.At(b - 1u - tail)) {
      ++tail;
    }
    const bool traced = !layers.empty() && std::ranges::all_of(layers, [](const Value &v) {
      return !v || v->Size() <= kMaxTracedElements;
    });
    const auto element = [&](Value from, Value to) {
      u32 since = origin;
      if (traced) {
        since = to ? Since(layers, [&](const Value &v) { return Contains(v, *to); })
                   : Since(layers, [&](const Value &v) { return !Contains(v, *from); });
      }
      Walk({}, from, to, {}, since, depth);
    };
    for (u64 i = 0u; i < head; ++i) {
      element(left.At(i), right.At(i));
    }
    const u64 middle = std::max(a, b) - head - tail;
    for (u64 i = head; i < head + middle; ++i) {
      element(i + tail < a ? Value(left.At(i)) : std::nullopt,
              i + tail < b ? Value(right.At(i)) : std::nullopt);
    }
    for (u64 i = tail; i-- > 0u;) {
      element(left.At(a - 1u - i), right.At(b - 1u - i));
    }
  }
};

} // namespace

std::vector<JsonRow> CompareJson(std::span<const JsonValue> layers) {
  if (layers.empty()) {
    return {};
  }
  std::vector<Value> views;
  for (const JsonValue &layer : layers) {
    views.emplace_back(layer.View());
  }
  Comparison comparison;
  comparison.Walk({}, views.front(), views.back(), views, 0u, 0u);
  return std::move(comparison.rows);
}

Result<std::vector<JsonValue>> PatchLayers(const AssetIndex &index, const AssetFile &file) {
  std::vector<JsonValue> layers;
  for (const u32 owner : file.packs) {
    MOSAIC_TRY_ASSIGN(const auto assets,
                      MountPacks(std::span(index.packs).first(static_cast<size_t>(owner) + 1u)));
    MOSAIC_TRY_ASSIGN(PatchedJsonResult patched, assets->ResolvePatchedJson(file.path));
    layers.push_back(std::move(patched.value));
  }
  return layers;
}

} // namespace mosaic::editor
