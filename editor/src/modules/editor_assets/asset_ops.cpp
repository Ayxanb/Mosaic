#include "modules/editor_assets/asset_ops.hpp"

#include <filesystem>
#include <functional>
#include <set>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/gfx_3d/material_asset.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/serialize/type_registry.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/asset_rename.hpp"
#include "modules/editor_core/project.hpp"
#include "node_graph/document_files.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] Error IoFail(std::string message) {
  return Error{ErrorCategory::IoFailure, std::move(message)};
}

[[nodiscard]] bool IsSafeVirtualPath(std::string_view path) noexcept {
  if (path.empty() || path.starts_with('/') || path.ends_with('/') ||
      path.find('\\') != std::string_view::npos || path.find('\0') != std::string_view::npos) {
    return false;
  }
  size_t pos = 0u;
  while (pos < path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg =
        slash == std::string_view::npos ? path.substr(pos) : path.substr(pos, slash - pos);
    if (seg.empty() || seg == "." || seg == "..") {
      return false;
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1u;
  }
  return true;
}

[[nodiscard]] bool HasSuffix(std::string_view name, std::string_view suffix) noexcept {
  return name.size() > suffix.size() &&
         EqualsIgnoringCase(name.substr(name.size() - suffix.size()), suffix);
}

[[nodiscard]] std::string ToUtf8(const fs::path &path) {
  const auto text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

[[nodiscard]] VoidResult WriteNewJson(const ProjectManager &project, std::string_view virtual_path,
                                      std::string_view suffix, std::string_view content) {
  if (virtual_path.size() <= suffix.size() ||
      !EqualsIgnoringCase(virtual_path.substr(virtual_path.size() - suffix.size()), suffix)) {
    return std::unexpected(Invalid("path must end in '" + std::string(suffix) + "'"));
  }
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_path));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (fs::exists(disk, ec)) {
    return std::unexpected(Invalid("'" + std::string(virtual_path) + "' already exists"));
  }
  MOSAIC_TRY(platform::fs::CreateDirectories(disk.parent_path()));
  return platform::fs::WriteFileAtomic(disk, std::as_bytes(std::span(content)));
}

// Changes the references to a renamed asset in one document. The functions return whether they
// changed anything.
class ReferenceRewriter {
public:
  ReferenceRewriter(const AssetRename &rename, const serialize::TypeRegistry &types)
      : rename_(rename), types_(types) {}

  bool Scene(JsonValue &document) {
    return Child(document, "entities", [this](JsonValue &list) {
      return Items(list, [this](JsonValue &entity) {
        bool changed = Reference(entity, "prefab");
        changed |= Child(entity, "components", [this](JsonValue &v) { return Components(v); });
        changed |= Child(entity, "overrides", [this](JsonValue &v) { return Overrides(v); });
        return changed;
      });
    });
  }

  bool Material(JsonValue &document) {
    bool changed = false;
    const gfx_3d::MaterialAsset fields{};
    Reflect<gfx_3d::MaterialAsset>::ForEachField(
        fields, [&](const char *name, const auto &, const FieldMeta &meta) {
          changed |= !meta.asset.empty() && Reference(document, name);
        });
    return changed;
  }

  // Components that mention the asset, but whose code is not loaded to say which fields are paths.
  [[nodiscard]] const std::set<std::string, std::less<>> &Unknown() const { return unknown_; }

private:
  template <typename Fn> static bool Child(JsonValue &object, std::string_view key, Fn &&change) {
    const auto found = object.Find(key);
    if (!found) {
      return false;
    }
    JsonValue child = found->Clone();
    return change(child) && object.Set(key, std::move(child)).has_value();
  }

  template <typename Fn> static bool Items(JsonValue &list, Fn &&change) {
    if (!list.IsArray()) {
      return false;
    }
    JsonValue out = JsonValue::Array();
    bool changed = false;
    for (u64 i = 0u; i < list.Size(); ++i) {
      JsonValue item = list.At(i).Clone();
      changed |= change(item);
      (void)out.Push(std::move(item)); // cannot fail: it is an array
    }
    if (changed) {
      list = std::move(out);
    }
    return changed;
  }

  bool Path(JsonValue &value) const {
    const auto text = value.View().AsString();
    if (!text) {
      return false;
    }
    const std::string moved = rename_.NewPath(*text);
    if (moved == *text) {
      return false;
    }
    value = JsonValue(std::string_view(moved));
    return true;
  }

  // A path, or an object with "guid" and "path".
  bool AssetValue(JsonValue &value) const {
    return value.IsObject() ? Child(value, "path", [this](JsonValue &path) { return Path(path); })
                            : Path(value);
  }

  // One asset or a list of them.
  bool Reference(JsonValue &object, std::string_view key) const {
    return Child(object, key, [this](JsonValue &value) {
      return value.IsArray() ? Items(value, [this](JsonValue &item) { return AssetValue(item); })
                             : AssetValue(value);
    });
  }

  bool Component(std::string_view name, JsonValue &data) {
    const serialize::ComponentTypeDesc *const type = types_.Find(name);
    if (type == nullptr) {
      if (data.Dump().contains(rename_.from)) {
        unknown_.emplace(name);
      }
      return false;
    }
    bool changed = false;
    for (const serialize::ComponentFieldDesc &field : type->fields) {
      changed |= !field.meta.asset.empty() && Reference(data, field.name);
    }
    return changed;
  }

  // An object of name to data, or name to {"data": ..., "version": ...}.
  bool Components(JsonValue &object) {
    std::vector<std::string> names;
    object.View().ForEachMember([&](std::string_view name, JsonView) { names.emplace_back(name); });
    bool changed = false;
    for (const std::string &name : names) {
      changed |= Child(object, name, [&](JsonValue &entry) {
        const auto component = [&](JsonValue &data) { return Component(name, data); };
        return entry.Find("data") ? Child(entry, "data", component) : component(entry);
      });
    }
    return changed;
  }

  // The same object, or a list of {"component_name": ..., "patch": {...}}.
  bool Overrides(JsonValue &overrides) {
    if (!overrides.IsArray()) {
      return Components(overrides);
    }
    return Items(overrides, [this](JsonValue &item) {
      const auto name = item.Find("component_name");
      const auto text = name ? name->AsString() : Result<std::string_view>(std::string_view{});
      const std::string component = text ? std::string(*text) : std::string();
      return Child(item, "patch", [&](JsonValue &patch) { return Component(component, patch); });
    });
  }

  const AssetRename &rename_;
  const serialize::TypeRegistry &types_;
  std::set<std::string, std::less<>> unknown_{};
};

struct Rewrite {
  std::string virtual_path{}; // before the rename
  std::string before{};
  std::string after{};
};

// What to change in the files of Pack #0, before anything is touched.
[[nodiscard]] Result<std::vector<Rewrite>> PlanRewrites(const ProjectManager &project,
                                                        const serialize::TypeRegistry &types,
                                                        AssetRename &rename) {
  std::vector<Rewrite> rewrites;
  ReferenceRewriter rewriter(rename, types);
  const ProjectPack &base = project.Packs().front();
  const fs::path root = PathFromUtf8<fs::path>(base.path);
  const std::string prefix =
      base.manifest.mount_prefix.empty() ? std::string() : base.manifest.mount_prefix + "/";
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    const std::string name = ToUtf8(it->path().filename());
    if (it->is_directory(file_ec)) {
      if (name.starts_with('.') || (it.depth() == 0 && (name == "mods" || name == "build" ||
                                                        name.starts_with("cmake-build-")))) {
        it.disable_recursion_pending();
      }
      continue;
    }
    const bool is_material = HasSuffix(name, ".mat.json");
    if (!it->is_regular_file(file_ec) ||
        !(is_material || HasSuffix(name, ".scene.json") || HasSuffix(name, ".prefab.json"))) {
      continue;
    }
    Rewrite rewrite{.virtual_path = prefix + ToUtf8(it->path().lexically_relative(root))};
    auto document = platform::fs::ReadTextFile(it->path(), &rewrite.before).and_then([&] {
      return JsonValue::Parse(rewrite.before);
    });
    if (!document) {
      rename.warnings.push_back("'" + rewrite.virtual_path +
                                "' cannot be read: " + document.error().message);
      continue;
    }
    if (is_material ? rewriter.Material(*document) : rewriter.Scene(*document)) {
      rewrite.after = document->Dump(2) + "\n";
      rewrites.push_back(std::move(rewrite));
    }
  }
  if (ec) {
    return std::unexpected(IoFail("the project cannot be searched: " + ec.message()));
  }
  for (const std::string &name : rewriter.Unknown()) {
    rename.warnings.push_back("Components '" + name + "' name it, but their code is not loaded.");
  }
  return rewrites;
}

// The places of nodes are kept beside the project under the path of their graph.
void MovePlaces(const ProjectManager &project, const AssetRename &rename, bool is_dir) {
  const auto places = [&](const std::string &path) {
    return is_dir ? PlacesFile(project, path + "/_").parent_path() : PlacesFile(project, path);
  };
  const fs::path from = places(rename.from), to = places(rename.to);
  std::error_code ec;
  if (fs::exists(from, ec) && platform::fs::CreateDirectories(to.parent_path())) {
    fs::rename(from, to, ec); // without its places a graph is only arranged anew
  }
}

} // namespace

Result<std::string> ResolvePack0Path(const ProjectManager &project, std::string_view virtual_path) {
  if (!project.IsOpen() || project.Packs().empty()) {
    return std::unexpected(Invalid("no project is open"));
  }
  const ProjectPack &base = project.Packs().front();
  if (base.is_zip) {
    return std::unexpected(Invalid("project base pack is a read-only .zip archive"));
  }
  if (!IsSafeVirtualPath(virtual_path)) {
    return std::unexpected(Invalid("invalid asset path '" + std::string(virtual_path) + "'"));
  }
  std::string_view rel = virtual_path;
  if (const std::string &prefix = base.manifest.mount_prefix; !prefix.empty()) {
    if (!rel.starts_with(prefix) || !rel.substr(prefix.size()).starts_with('/')) {
      return std::unexpected(Invalid("path must start with '" + prefix + "/'"));
    }
    rel.remove_prefix(prefix.size() + 1u);
    if (rel.empty()) {
      return std::unexpected(Invalid("cannot modify the pack root"));
    }
  }
  if (EqualsIgnoringCase(rel, "pack.json")) {
    return std::unexpected(Invalid("cannot modify pack.json"));
  }
  const fs::path full = PathFromUtf8<fs::path>(base.path) / PathFromUtf8<fs::path>(rel);
  const auto text = full.u8string();
  return std::string(text.begin(), text.end());
}

VoidResult CreateAssetFolder(const ProjectManager &project, std::string_view virtual_dir) {
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_dir));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (fs::exists(disk, ec)) {
    return std::unexpected(Invalid("'" + std::string(virtual_dir) + "' already exists"));
  }
  return platform::fs::CreateDirectories(disk);
}

VoidResult CreateSceneFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".scene.json",
                      "{\n  \"schema_version\": 1,\n  \"entities\": []\n}\n");
}

VoidResult CreateMaterialFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".mat.json", "{\n  \"schema_version\": 1\n}\n");
}

VoidResult CreateAnimGraphFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".animgraph",
                      "{\n  \"version\": 1,\n  \"result_node\": 0,\n  \"nodes\": [{\"kind\": 0, "
                      "\"name\": \"Result\"}]\n}\n");
}

VoidResult CreatePrefabFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".prefab.json",
                      "{\n  \"schema_version\": 1,\n  \"entities\": []\n}\n");
}

VoidResult CreateShaderFile(const ProjectManager &project, std::string_view virtual_path) {
  return WriteNewJson(project, virtual_path, ".slang",
                      "[shader(\"fragment\")]\n"
                      "float4 fragmentMain() : SV_Target {\n"
                      "  return float4(1.0, 1.0, 1.0, 1.0);\n"
                      "}\n");
}

Result<AssetRename> RenameAsset(const ProjectManager &project, const serialize::TypeRegistry &types,
                                std::string_view old_virtual, std::string_view new_virtual) {
  AssetRename rename{.from = std::string(old_virtual), .to = std::string(new_virtual)};
  MOSAIC_TRY_ASSIGN(rename.from_disk, ResolvePack0Path(project, old_virtual));
  MOSAIC_TRY_ASSIGN(rename.to_disk, ResolvePack0Path(project, new_virtual));
  if (old_virtual == new_virtual) {
    return rename;
  }
  const fs::path old_disk = PathFromUtf8<fs::path>(rename.from_disk);
  const fs::path new_disk = PathFromUtf8<fs::path>(rename.to_disk);
  std::error_code ec;
  if (!fs::exists(old_disk, ec)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "'" + rename.from + "' does not exist"});
  }
  // The same file under both names is a change of upper and lower case.
  if (fs::exists(new_disk, ec) && !fs::equivalent(old_disk, new_disk, ec)) {
    return std::unexpected(Invalid("'" + rename.to + "' already exists"));
  }
  const bool is_dir = fs::is_directory(old_disk, ec);
  MOSAIC_TRY_ASSIGN(const std::vector<Rewrite> rewrites, PlanRewrites(project, types, rename));
  MOSAIC_TRY(platform::fs::CreateDirectories(new_disk.parent_path()));
  fs::rename(old_disk, new_disk, ec);
  if (ec) {
    return std::unexpected(IoFail("rename failed: " + ec.message()));
  }

  const auto write = [&](const std::string &virtual_path, const std::string &text) -> VoidResult {
    MOSAIC_TRY_ASSIGN(const std::string disk, ResolvePack0Path(project, virtual_path));
    return platform::fs::WriteFileAtomic(disk, std::as_bytes(std::span(text)));
  };
  for (const Rewrite &rewrite : rewrites) {
    std::string path = rename.NewPath(rewrite.virtual_path);
    if (const VoidResult written = write(path, rewrite.after); !written) {
      std::string message = "'" + path + "' cannot be written: " + written.error().message;
      for (size_t i = 0u; i < rename.rewritten.size(); ++i) {
        if (!write(rename.rewritten[i], rewrites[i].before)) {
          message += "; '" + rename.rewritten[i] + "' keeps the new name";
        }
      }
      fs::rename(new_disk, old_disk, ec);
      if (ec) {
        message += "; '" + rename.to + "' cannot be renamed back: " + ec.message();
      }
      return std::unexpected(IoFail(std::move(message)));
    }
    rename.rewritten.push_back(std::move(path));
  }
  MovePlaces(project, rename, is_dir);
  return rename;
}

VoidResult DeleteAsset(const ProjectManager &project, std::string_view virtual_path) {
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_path));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (!fs::exists(disk, ec)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "'" + std::string(virtual_path) + "' does not exist"});
  }
  fs::remove_all(disk, ec);
  if (ec) {
    return std::unexpected(IoFail("delete failed: " + ec.message()));
  }
  return {};
}

} // namespace mosaic::editor
