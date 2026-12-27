#include "modules/editor_inspector/inspector_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <utility>

#include <glm/trigonometric.hpp>

#include <mosaic/ecs/components_core.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/fuzzy_match.hpp"
#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"

namespace mosaic::editor {

namespace {

using serialize::ComponentFieldDesc;
using serialize::ComponentFieldType;
using serialize::ComponentTypeDesc;

constexpr f64 kInfinity = std::numeric_limits<f64>::infinity();
// Room to type beyond the text that is there.
constexpr size_t kTextRoom = 256u;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] bool SameRotation(const glm::quat &a, const glm::quat &b) noexcept {
  // q and -q turn the same way.
  const f32 sign = glm::dot(a, b) < 0.0f ? -1.0f : 1.0f;
  constexpr f32 kTolerance = 1e-5f;
  return std::abs(a.w - sign * b.w) < kTolerance && std::abs(a.x - sign * b.x) < kTolerance &&
         std::abs(a.y - sign * b.y) < kTolerance && std::abs(a.z - sign * b.z) < kTolerance;
}

[[nodiscard]] bool IsNumbers(JsonView value) {
  if (!value.IsArray() || value.Size() < 2u || value.Size() > 4u)
    return false;
  for (u64 i = 0u; i < value.Size(); ++i) {
    if (!value.At(i).IsNumber())
      return false;
  }
  return true;
}

[[nodiscard]] bool IsAsset(JsonView value) {
  if (!value.IsObject() || value.Size() != 2u)
    return false;
  const auto guid = value.Find("guid");
  const auto path = value.Find("path");
  return guid && guid->IsString() && path && path->IsString();
}

// The control for a value of which only the JSON is known.
[[nodiscard]] ControlKind KindOf(JsonView value) {
  switch (value.Kind()) {
  case JsonKind::Bool:
    return ControlKind::Bool;
  case JsonKind::Int:
  case JsonKind::UInt:
    return ControlKind::Integer;
  case JsonKind::Float:
    return ControlKind::Number;
  case JsonKind::String:
    return ControlKind::Text;
  case JsonKind::Array:
    return IsNumbers(value) ? ControlKind::Vector : ControlKind::List;
  case JsonKind::Object:
    return IsAsset(value) ? ControlKind::Asset : ControlKind::Group;
  case JsonKind::Null:
    break;
  }
  return ControlKind::ReadOnly;
}

struct IntegerRange {
  f64 min = -kInfinity;
  f64 max = kInfinity;
};

template <typename T> [[nodiscard]] constexpr IntegerRange RangeOfType() {
  return {static_cast<f64>(std::numeric_limits<T>::min()),
          static_cast<f64>(std::numeric_limits<T>::max())};
}

[[nodiscard]] IntegerRange RangeOf(ComponentFieldType type) {
  switch (type) {
  case ComponentFieldType::I8:
    return RangeOfType<i8>();
  case ComponentFieldType::I16:
    return RangeOfType<i16>();
  case ComponentFieldType::I32:
    return RangeOfType<i32>();
  case ComponentFieldType::U8:
    return RangeOfType<u8>();
  case ComponentFieldType::U16:
    return RangeOfType<u16>();
  case ComponentFieldType::U32:
    return RangeOfType<u32>();
  case ComponentFieldType::U64:
    return {0.0, kInfinity};
  default:
    return {};
  }
}

// The control of a field as its descriptor and hint name it.
[[nodiscard]] ControlKind KindOfField(const ComponentFieldDesc &field, JsonView value) {
  if (value.IsNull())
    return ControlKind::ReadOnly;
  switch (field.type) {
  case ComponentFieldType::Vec3:
  case ComponentFieldType::Vec4:
    return field.meta.hint == FieldHint::Color ? ControlKind::Color : ControlKind::Vector;
  case ComponentFieldType::Quat:
    return ControlKind::Rotation;
  case ComponentFieldType::Path:
    return ControlKind::Path;
  case ComponentFieldType::Enum:
    return ControlKind::Enum;
  case ComponentFieldType::U32:
    return field.meta.hint == FieldHint::Color ? ControlKind::PackedColor : ControlKind::Integer;
  case ComponentFieldType::F32:
  case ComponentFieldType::F64:
    return ControlKind::Number;
  case ComponentFieldType::Blob:
    // Such as a matrix, or an enum without names, which is stored as its number.
    return value.IsInteger() ? ControlKind::Integer : ControlKind::ReadOnly;
  case ComponentFieldType::Array:
    // Vectors of values, and nested structs such as an asset reference.
    return value.IsArray() ? ControlKind::List : KindOf(value);
  default:
    return KindOf(value);
  }
}

void FillText(FieldRow &row, std::string_view text) {
  row.text.assign(text.size() + kTextRoom, '\0');
  std::ranges::copy(text, row.text.begin());
}

// Compares the value of a row with those of the other entities.
void Compare(FieldRow &row, std::span<const JsonValue> forms) {
  const bool parts = row.kind == ControlKind::Vector || row.kind == ControlKind::Color;
  for (const JsonValue &form : forms) {
    const JsonView other = At(form.View(), row.path);
    if (other == row.value.View())
      continue;
    row.mixed = true;
    if (!parts)
      continue;
    for (u64 i = 0u; i < row.value.Size(); ++i) {
      if (!(other.At(i) == row.value.At(i)))
        row.mixed_parts |= 1u << i;
    }
  }
}

// Appends the row for a value and, for lists and groups, the rows of what is inside.
void AddRows(std::vector<FieldRow> &rows, FieldRow row, std::span<const JsonValue> forms) {
  if (row.kind == ControlKind::Text || row.kind == ControlKind::Path) {
    const auto text = row.value.View().AsString();
    FillText(row, text ? *text : std::string_view());
  }
  if (row.kind == ControlKind::Asset) {
    const auto text = row.value.Find("path")->AsString();
    FillText(row, text ? *text : std::string_view());
  }
  if (row.kind != ControlKind::Entity && row.kind != ControlKind::Group)
    Compare(row, forms);
  if (row.mixed && !row.text.empty())
    FillText(row, {});
  const JsonValue value = row.value;
  const ControlKind kind = row.kind;
  const FieldPath path = row.path;
  const std::string id = row.id;
  const std::vector<std::string> enumerators = row.enumerators;
  const u32 depth = row.depth;
  rows.push_back(std::move(row));
  const auto child = [&](PathStep step, std::string label, JsonView part, bool element) {
    FieldRow below{.kind = KindOf(part), .depth = depth + 1u, .label = std::move(label)};
    below.id = id + "." + (step.element ? std::to_string(step.index) : step.key);
    below.path = path;
    below.path.push_back(std::move(step));
    below.min = -kInfinity;
    below.max = kInfinity;
    below.element = element;
    if (element && !enumerators.empty() && below.kind == ControlKind::Text) {
      below.kind = ControlKind::Enum;
      below.enumerators = enumerators;
    }
    below.value = part.Clone();
    AddRows(rows, std::move(below), forms);
  };
  if (kind == ControlKind::List && value.Size() <= FieldRow::kMostElements) {
    for (u64 i = 0u; i < value.Size(); ++i)
      child({.index = i, .element = true}, std::to_string(i), value.At(i), true);
  } else if (kind == ControlKind::Group) {
    value.View().ForEachMember([&](std::string_view key, JsonView part) {
      child({.key = std::string(key)}, FieldLabel(key), part, false);
    });
  }
}

[[nodiscard]] const u8 *Memory(const ComponentTypeDesc &type, const ecs::World &world,
                               ecs::Entity entity) {
  // A tag has no bytes worth comparing.
  return type.get_const != nullptr && !type.is_tag
             ? static_cast<const u8 *>(type.get_const(world, entity))
             : nullptr;
}

} // namespace

std::string FieldLabel(std::string_view name, std::string_view label) {
  if (!label.empty())
    return std::string(label);
  std::string text(name);
  std::ranges::replace(text, '_', ' ');
  if (!text.empty() && text.front() >= 'a' && text.front() <= 'z')
    text.front() = static_cast<char>(text.front() - 'a' + 'A');
  return text;
}

std::string EnumeratorLabel(std::string_view name) {
  const auto is_lower = [](char c) { return c >= 'a' && c <= 'z'; };
  if (std::ranges::any_of(name, is_lower))
    return std::string(name);
  std::string text(name);
  std::ranges::transform(text, text.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  });
  return FieldLabel(text);
}

bool IsListed(const ComponentTypeDesc &type) {
  return type.add != nullptr && type.has != nullptr && type.remove != nullptr &&
         type.get != nullptr && type.type_id != ecs::ComponentIdFor<ecs::NameComponent>() &&
         type.type_id != ecs::ComponentIdFor<ecs::HierarchyComponent>() &&
         type.type_id != ecs::ComponentIdFor<ecs::WorldTransformComponent>();
}

std::string_view PathOf(const FieldRow &row) {
  const std::optional<JsonView> member =
      row.kind == ControlKind::Asset ? row.value.Find("path") : row.value.View();
  if (!member) {
    return {};
  }
  const auto text = member->AsString();
  return text ? *text : std::string_view();
}

bool AcceptsAsset(const FieldRow &row, std::string_view path) {
  struct Word {
    std::string_view word;
    AssetKind kind;
  };
  constexpr Word kWords[] = {{"texture", AssetKind::Texture},    {"image", AssetKind::Texture},
                             {"mesh", AssetKind::Mesh},          {"model", AssetKind::Mesh},
                             {"scene", AssetKind::Scene},        {"prefab", AssetKind::Prefab},
                             {"shader", AssetKind::Shader},      {"sound", AssetKind::Sound},
                             {"audio", AssetKind::Sound},        {"material", AssetKind::Material},
                             {"animgraph", AssetKind::AnimGraph}};
  const AssetKind kind = KindOfPath(path);
  if (!row.asset.empty()) {
    for (const Word &word : kWords) {
      if (row.asset == word.word) {
        return kind == word.kind;
      }
    }
    const std::string_view extension = AssetExtension(path);
    if (row.asset == "font") {
      return EqualsIgnoringCase(extension, "ttf") || EqualsIgnoringCase(extension, "otf");
    }
    if (row.asset == "animgraph") {
      return EqualsIgnoringCase(extension, row.asset);
    }
  }
  const std::string_view field = row.path.empty() ? std::string_view() : row.path.back().key;
  for (const Word &word : kWords) {
    if (field.contains(word.word)) {
      return kind == word.kind;
    }
  }
  const std::string_view now = PathOf(row);
  if (now.empty() || kind != KindOfPath(now)) {
    return now.empty();
  }
  return kind != AssetKind::Other || EqualsIgnoringCase(AssetExtension(path), AssetExtension(now));
}

glm::vec3 EulerAngles::Sync(const glm::quat &rotation) noexcept {
  if (!valid_ || !SameRotation(rotation, rotation_)) {
    degrees_ = glm::degrees(glm::eulerAngles(rotation));
    // Rounding leaves remains of an angle that is not there, which would show as "-0.00".
    for (int axis = 0; axis < 3; ++axis) {
      if (std::abs(degrees_[axis]) < 1e-4f)
        degrees_[axis] = 0.0f;
    }
    rotation_ = rotation;
    valid_ = true;
  }
  return degrees_;
}

glm::quat EulerAngles::Set(const glm::vec3 &degrees) noexcept {
  degrees_ = degrees;
  rotation_ = glm::quat(glm::radians(degrees));
  valid_ = true;
  return rotation_;
}

JsonView At(JsonView root, const FieldPath &path) {
  for (const PathStep &step : path) {
    if (step.element) {
      root = root.At(step.index);
    } else {
      const auto member = root.Find(step.key);
      root = member ? *member : JsonView();
    }
  }
  return root;
}

JsonValue With(JsonView root, std::span<const PathStep> path, const JsonValue &value) {
  if (path.empty())
    return value;
  const PathStep &step = path.front();
  if (step.element) {
    if (!root.IsArray() || step.index >= root.Size())
      return root.Clone();
    JsonValue out = JsonValue::Array();
    for (u64 i = 0u; i < root.Size(); ++i) {
      // Only fails for a value that is no array.
      (void)out.Push(i == step.index ? With(root.At(i), path.subspan(1u), value)
                                     : root.At(i).Clone());
    }
    return out;
  }
  JsonValue out = root.Clone();
  if (const auto member = root.Find(step.key))
    (void)out.Set(step.key, With(*member, path.subspan(1u), value));
  return out;
}

InspectorModel::Stamp InspectorModel::Now() const noexcept {
  return {.selection = ctx_.selection.Revision(),
          .generation = ctx_.document.WorldRevision(),
          .history = undo_.Revision(),
          .edits = edits_,
          .types = ctx_.registry.Types().size()};
}

// Also sees what changes the world without a command, such as a drag in the viewport.
bool InspectorModel::Unchanged() const noexcept {
  if (!built_ || stamp_ != Now())
    return false;
  const ecs::World &world = std::as_const(ctx_.document).World();
  ecs::World &mutable_world = ctx_.document.World();
  for (const EditId id : ids_) {
    if (!world.IsValid(ctx_.directory.Resolve(id)))
      return false;
  }
  if (ids_.empty())
    return true;
  const ecs::Entity primary = ctx_.directory.Resolve(ids_.back());
  size_t present = 0u;
  for (const auto &type : ctx_.registry.Types()) {
    if (!IsListed(*type) || !type->has(mutable_world, primary))
      continue;
    if (present >= present_.size() || present_[present] != type.get())
      return false;
    ++present;
  }
  if (present != present_.size())
    return false;
  for (size_t s = 0u; s < sections_.size(); ++s) {
    const ComponentTypeDesc *type = ctx_.registry.Find(sections_[s].component);
    if (type == nullptr)
      return false;
    const FieldSnapshot &snap = snapshots_[s];
    const u8 *stored = snap.raw.data();
    size_t str_idx = 0u;
    for (const EditId id : ids_) {
      const ecs::Entity entity = ctx_.directory.Resolve(id);
      if (!type->has(mutable_world, entity))
        return false;
      const u8 *memory = Memory(*type, world, entity);
      if (memory == nullptr)
        continue;
      if (type->fields.empty()) {
        if (std::memcmp(stored, memory, type->size) != 0)
          return false;
        stored += type->size;
        continue;
      }
      for (const ComponentFieldDesc &field : type->fields) {
        if (field.type == ComponentFieldType::String || field.type == ComponentFieldType::Path) {
          const auto &current = *reinterpret_cast<const std::string *>(memory + field.offset);
          if (current != snap.strings[str_idx++])
            return false;
        } else if (field.type == ComponentFieldType::Array && field.array_write != nullptr) {
          scratch_.clear();
          field.array_write(memory + field.offset, scratch_, nullptr);
          u64 stored_len = 0u;
          std::memcpy(&stored_len, stored, sizeof(stored_len));
          stored += sizeof(stored_len);
          if (stored_len != scratch_.size() ||
              (stored_len > 0u && std::memcmp(stored, scratch_.data(), stored_len) != 0))
            return false;
          stored += stored_len;
        } else {
          if (std::memcmp(stored, memory + field.offset, field.size) != 0)
            return false;
          stored += field.size;
        }
      }
    }
  }
  return true;
}

bool InspectorModel::Refresh() {
  if (Unchanged())
    return false;
  Rebuild();
  return true;
}

void InspectorModel::Rebuild() {
  const ecs::World &world = std::as_const(ctx_.document).World();
  ids_.clear();
  for (const EditId id : ctx_.selection.Ids()) {
    if (world.IsValid(ctx_.directory.Resolve(id)))
      ids_.push_back(id);
  }
  sections_.clear();
  snapshots_.clear();
  present_.clear();
  stamp_ = Now();
  built_ = true;
  if (ids_.empty())
    return;
  ecs::World &mutable_world = ctx_.document.World();
  const ecs::Entity primary = ctx_.directory.Resolve(ids_.back());
  for (const auto &type : ctx_.registry.Types()) {
    if (!IsListed(*type) || !type->has(mutable_world, primary))
      continue;
    present_.push_back(type.get());
    const bool all = std::ranges::all_of(
        ids_, [&](EditId id) { return type->has(mutable_world, ctx_.directory.Resolve(id)); });
    if (all)
      BuildSection(*type);
  }
}

void InspectorModel::BuildSection(const ComponentTypeDesc &type) {
  const ecs::World &world = std::as_const(ctx_.document).World();
  Section section{.component = type.stable_name,
                  .title = type.display_name.empty() ? type.stable_name : type.display_name};
  FieldSnapshot snap;
  std::vector<JsonValue> forms; // of the entities, the primary last
  section.has_json = type.read_json && type.write_json;
  for (const EditId id : ids_) {
    const ecs::Entity entity = ctx_.directory.Resolve(id);
    if (const u8 *memory = Memory(type, world, entity)) {
      if (type.fields.empty()) {
        snap.raw.insert(snap.raw.end(), memory, memory + type.size);
      } else {
        for (const ComponentFieldDesc &field : type.fields) {
          if (field.type == ComponentFieldType::String || field.type == ComponentFieldType::Path) {
            snap.strings.push_back(*reinterpret_cast<const std::string *>(memory + field.offset));
          } else if (field.type == ComponentFieldType::Array && field.array_write != nullptr) {
            scratch_.clear();
            field.array_write(memory + field.offset, scratch_, nullptr);
            const u64 len = scratch_.size();
            const auto *len_bytes = reinterpret_cast<const u8 *>(&len);
            snap.raw.insert(snap.raw.end(), len_bytes, len_bytes + sizeof(len));
            snap.raw.insert(snap.raw.end(), scratch_.begin(), scratch_.end());
          } else {
            snap.raw.insert(snap.raw.end(), memory + field.offset,
                            memory + field.offset + field.size);
          }
        }
      }
    }
    if (!section.has_json)
      continue;
    if (auto form = type.write_json(world, entity))
      forms.push_back(std::move(*form));
    else
      section.has_json = false;
  }
  snapshots_.push_back(std::move(snap));
  if (!section.has_json) {
    sections_.push_back(std::move(section));
    return;
  }
  const JsonValue &primary = forms.back();
  const ecs::Entity primary_entity = ctx_.directory.Resolve(ids_.back());

  for (const ComponentFieldDesc &field : type.fields) {
    FieldRow row{.label = FieldLabel(field.name, field.meta.label), .id = field.name};
    row.path = {{.key = field.name}};
    row.tooltip = field.meta.tooltip;
    row.asset = field.meta.asset;
    row.unit = field.meta.unit;
    row.min = field.meta.min;
    row.max = field.meta.max;
    row.step = field.meta.step;
    row.angle = field.meta.hint == FieldHint::Angle;
    row.slider = std::isfinite(field.meta.min) && std::isfinite(field.meta.max);
    if (field.type == ComponentFieldType::EntityRef) {
      row.kind = ControlKind::Entity;
      const auto reference = [&](ecs::Entity entity) {
        ecs::Entity target{};
        if (const u8 *memory = Memory(type, world, entity))
          std::memcpy(&target, memory + field.offset, sizeof(target));
        return world.IsValid(target) ? target : ecs::InvalidEntity;
      };
      row.target = reference(primary_entity);
      row.mixed = std::ranges::any_of(
          ids_, [&](EditId id) { return reference(ctx_.directory.Resolve(id)) != row.target; });
    } else {
      const auto member = primary.Find(field.name);
      row.value = member ? member->Clone() : JsonValue::Null();
      row.kind = KindOfField(field, row.value.View());
      const IntegerRange range = RangeOf(field.type);
      row.min = std::max(row.min, range.min);
      row.max = std::min(row.max, range.max);
      if (field.type == ComponentFieldType::Enum)
        row.enumerators = field.enumerators;
      if (row.kind == ControlKind::List) {
        row.enumerators = field.enumerators;
        row.can_add = row.value.Size() < FieldRow::kMostElements &&
                      (row.value.Size() > 0u ||
                       (field.default_element != nullptr && field.default_element().has_value()));
      }
    }
    AddRows(section.rows, std::move(row), forms);
  }
  // A custom JSON form may hold members that are no reflected fields.
  primary.View().ForEachMember([&](std::string_view key, JsonView part) {
    if (type.FindField(key) != nullptr)
      return;
    FieldRow row{.kind = KindOf(part), .label = FieldLabel(key), .id = std::string(key)};
    row.path = {{.key = std::string(key)}};
    row.min = -kInfinity;
    row.max = kInfinity;
    row.value = part.Clone();
    AddRows(section.rows, std::move(row), forms);
  });
  sections_.push_back(std::move(section));
}

VoidResult InspectorModel::Execute(std::unique_ptr<EditCommand> command) {
  MOSAIC_TRY(undo_.Execute(std::move(command)));
  // A merged step leaves the history as it was, and a new text need not change the bytes.
  ++edits_;
  return {};
}

template <typename Change>
VoidResult InspectorModel::Edit(std::string_view component, std::string_view field, Change change) {
  const ComponentTypeDesc *type = ctx_.registry.Find(component);
  if (type == nullptr || !type->write_json)
    return std::unexpected(Invalid("the component has no JSON form"));
  const ecs::World &world = std::as_const(ctx_.document).World();
  std::vector<ComponentEdit> edits;
  for (const EditId id : ids_) {
    const ecs::Entity entity = ctx_.directory.Resolve(id);
    if (!world.IsValid(entity))
      return std::unexpected(Invalid("the entity does not exist"));
    MOSAIC_TRY_ASSIGN(JsonValue before, type->write_json(world, entity));
    if (before.IsNull())
      return std::unexpected(Invalid("the entity lacks the component"));
    JsonValue after = change(before);
    edits.push_back({.id = id, .before = std::move(before), .after = std::move(after)});
  }
  return Execute(MakeSetComponentJson(ctx_, component, field, std::move(edits)));
}

VoidResult InspectorModel::Set(std::string_view component, const FieldPath &path,
                               const JsonValue &value) {
  std::string field;
  for (const PathStep &step : path)
    field += (step.element ? std::to_string(step.index) : step.key) + ".";
  return Edit(component, field,
              [&](const JsonValue &before) { return With(before.View(), path, value); });
}

VoidResult InspectorModel::SetRotationAxis(std::string_view component, const FieldPath &path,
                                           int axis, f32 degrees) {
  if (axis < 0 || axis > 2)
    return std::unexpected(Invalid("rotation axis out of range"));
  std::string field;
  for (const PathStep &step : path)
    field += (step.element ? std::to_string(step.index) : step.key) + ".";
  field += std::to_string(axis);
  return Edit(component, field, [&](const JsonValue &before) {
    const JsonView current = At(before.View(), path);
    if (current.Size() < 4u)
      return before.View().Clone();
    const auto num = [&](u64 idx, f32 fallback) {
      const auto v = current.At(idx).AsF64();
      return v ? static_cast<f32>(*v) : fallback;
    };
    const glm::quat q(num(0u, 1.0f), num(1u, 0.0f), num(2u, 0.0f), num(3u, 0.0f));
    EulerAngles local{};
    glm::vec3 euler = local.Sync(q);
    euler[axis] = degrees;
    const glm::quat next = local.Set(euler);
    JsonValue quat = JsonValue::Array();
    for (const f32 part : {next.w, next.x, next.y, next.z})
      (void)quat.Push(JsonValue(part));
    return With(before.View(), path, quat);
  });
}

VoidResult InspectorModel::Append(std::string_view component, const FieldPath &path) {
  const ComponentTypeDesc *type = ctx_.registry.Find(component);
  if (type == nullptr || path.empty())
    return std::unexpected(Invalid("no list given"));
  // For the entities whose list is empty, what the primary's ends with.
  JsonValue fallback;
  if (!ids_.empty() && type->write_json) {
    MOSAIC_TRY_ASSIGN(const JsonValue form, type->write_json(std::as_const(ctx_.document).World(),
                                                             ctx_.directory.Resolve(ids_.back())));
    const JsonView list = At(form.View(), path);
    if (list.Size() > 0u) {
      fallback = list.At(list.Size() - 1u).Clone();
    } else if (path.size() == 1u) {
      const ComponentFieldDesc *const field = type->FindField(path.front().key);
      if (field != nullptr && field->default_element != nullptr) {
        MOSAIC_TRY_ASSIGN(fallback, field->default_element());
      }
    }
  }
  if (fallback.IsNull())
    return std::unexpected(Invalid("the list has no element to copy"));
  return Edit(component, {}, [&](const JsonValue &before) {
    const JsonView list = At(before.View(), path);
    JsonValue out = list.Clone();
    (void)out.Push(list.Size() > 0u ? list.At(list.Size() - 1u).Clone() : fallback);
    return With(before.View(), path, out);
  });
}

VoidResult InspectorModel::Erase(std::string_view component, const FieldPath &path) {
  if (path.empty() || !path.back().element)
    return std::unexpected(Invalid("no element given"));
  const FieldPath list_path(path.begin(), path.end() - 1);
  const u64 index = path.back().index;
  return Edit(component, {}, [&](const JsonValue &before) {
    const JsonView list = At(before.View(), list_path);
    if (index >= list.Size())
      return before;
    JsonValue out = JsonValue::Array();
    for (u64 i = 0u; i < list.Size(); ++i) {
      if (i != index)
        (void)out.Push(list.At(i).Clone());
    }
    return With(before.View(), list_path, out);
  });
}

VoidResult InspectorModel::SetEntity(std::string_view component, std::string_view field,
                                     EditId target) {
  return Execute(MakeSetEntityField(ctx_, ids_, component, field, target));
}

VoidResult InspectorModel::Reset(std::string_view component) {
  const ComponentTypeDesc *type = ctx_.registry.Find(component);
  if (type == nullptr || !type->write_json || type->add == nullptr)
    return std::unexpected(Invalid("the component has no JSON form"));
  ecs::World scratch;
  const ecs::Entity entity = scratch.Create();
  type->add(scratch, entity);
  MOSAIC_TRY_ASSIGN(const JsonValue defaults, type->write_json(scratch, entity));
  const ecs::World &world = std::as_const(ctx_.document).World();
  std::vector<ComponentEdit> edits;
  for (const EditId id : ids_) {
    MOSAIC_TRY_ASSIGN(JsonValue before, type->write_json(world, ctx_.directory.Resolve(id)));
    edits.push_back({.id = id, .before = std::move(before), .after = defaults});
  }
  std::vector<std::unique_ptr<EditCommand>> steps;
  steps.push_back(MakeSetComponentJson(ctx_, component, {}, std::move(edits)));
  for (const ComponentFieldDesc &field : type->fields) {
    if (field.type == ComponentFieldType::EntityRef)
      steps.push_back(MakeSetEntityField(ctx_, ids_, component, field.name, EditId::None));
  }
  MOSAIC_TRY(Execute(MakeGroup("Reset " + type->display_name, std::move(steps))));
  Seal();
  return {};
}

VoidResult InspectorModel::Remove(std::string_view component) {
  std::vector<std::unique_ptr<EditCommand>> steps;
  for (const EditId id : ids_)
    steps.push_back(MakeRemoveComponent(ctx_, id, component));
  MOSAIC_TRY(Execute(steps.size() == 1u
                         ? std::move(steps.front())
                         : MakeGroup(std::format("Remove {}", component), std::move(steps))));
  Seal();
  return {};
}

VoidResult InspectorModel::Rename(std::string_view name) {
  if (ids_.empty())
    return std::unexpected(Invalid("no entity to rename"));
  MOSAIC_TRY(Execute(MakeRenameEntity(ctx_, ids_.back(), std::string(name))));
  Seal();
  return {};
}

VoidResult InspectorModel::Add(std::string_view component) {
  const ComponentTypeDesc *type = ctx_.registry.Find(component);
  if (type == nullptr || type->has == nullptr)
    return std::unexpected(Invalid("unknown component type"));
  std::vector<std::unique_ptr<EditCommand>> steps;
  for (const EditId id : ids_) {
    const ecs::Entity entity = ctx_.directory.Resolve(id);
    if (!type->has(ctx_.document.World(), entity))
      steps.push_back(MakeAddComponent(ctx_, id, component));
  }
  if (steps.empty())
    return std::unexpected(Invalid("every selected entity has the component"));
  MOSAIC_TRY(Execute(steps.size() == 1u
                         ? std::move(steps.front())
                         : MakeGroup(std::format("Add {}", component), std::move(steps))));
  Seal();
  return {};
}

std::vector<const ComponentTypeDesc *> InspectorModel::Addable(std::string_view query) const {
  std::vector<const ComponentTypeDesc *> types;
  std::vector<std::string_view> names;
  ecs::World &world = ctx_.document.World();
  for (const auto &type : ctx_.registry.Types()) {
    if (!IsListed(*type))
      continue;
    const bool lacking = std::ranges::any_of(ids_, [&](EditId id) {
      const ecs::Entity entity = ctx_.directory.Resolve(id);
      return world.IsValid(entity) && !type->has(world, entity);
    });
    if (lacking) {
      types.push_back(type.get());
      names.push_back(type->display_name);
    }
  }
  std::vector<u32> order;
  RankByQuery(query, names, order);
  std::vector<const ComponentTypeDesc *> out;
  std::vector<std::string_view> groups;
  for (const u32 index : order) {
    if (std::ranges::find(groups, types[index]->group) == groups.end())
      groups.push_back(types[index]->group);
  }
  for (const std::string_view group : groups) {
    for (const u32 index : order) {
      if (types[index]->group == group)
        out.push_back(types[index]);
    }
  }
  return out;
}

} // namespace mosaic::editor
