#include "modules/editor_assets/asset_ops.hpp"

#include <algorithm>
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
#include "modules/editor_core/util.hpp"
#include "node_graph/document_files.hpp"
#include "shader_tools/shader_build.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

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

[[nodiscard]] VoidResult WriteNewJson(const ProjectManager &project, std::string_view virtual_path,
                                      std::string_view suffix, std::string_view content) {
  if (!EndsWithIgnoringCase(virtual_path, suffix)) {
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

// Calls `visit(path, relative)` for the files of Pack #0 that are neither hidden nor built.
template <typename Fn>
[[nodiscard]] VoidResult ForEachProjectFile(const fs::path &root, bool with_mods, Fn &&visit) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    const std::string name = Utf8(it->path().filename());
    if (it->is_directory(file_ec)) {
      if (name.starts_with('.') ||
          (it.depth() == 0 && ((!with_mods && name == "mods") || name == "build" ||
                               name.starts_with("cmake-build-")))) {
        it.disable_recursion_pending();
      }
    } else if (it->is_regular_file(file_ec)) {
      visit(it->path(), ForwardSlashes(Utf8(it->path().lexically_relative(root))));
    }
  }
  if (ec) {
    return std::unexpected(IoFail("the project cannot be searched: " + ec.message()));
  }
  return {};
}

[[nodiscard]] bool IsDocument(std::string_view name) {
  return EndsWithIgnoringCase(name, ".mat.json") || EndsWithIgnoringCase(name, ".scene.json") ||
         EndsWithIgnoringCase(name, ".prefab.json");
}

[[nodiscard]] std::string MountPrefix(const ProjectPack &pack) {
  return pack.manifest.mount_prefix.empty() ? std::string() : pack.manifest.mount_prefix + "/";
}

// What to change in the files of Pack #0, before anything is touched.
[[nodiscard]] Result<std::vector<Rewrite>> PlanRewrites(const ProjectManager &project,
                                                        const serialize::TypeRegistry &types,
                                                        AssetRename &rename) {
  std::vector<Rewrite> rewrites;
  ReferenceRewriter rewriter(rename, types);
  const ProjectPack &base = project.Packs().front();
  const std::string prefix = MountPrefix(base);
  MOSAIC_TRY(ForEachProjectFile(
      PathFromUtf8<fs::path>(base.path), false,
      [&](const fs::path &path, const std::string &relative) {
        if (!IsDocument(relative)) {
          return;
        }
        Rewrite rewrite{.virtual_path = prefix + relative};
        auto document = platform::fs::ReadTextFile(path, &rewrite.before).and_then([&] {
          return JsonValue::Parse(rewrite.before);
        });
        if (!document) {
          rename.warnings.push_back("'" + rewrite.virtual_path +
                                    "' cannot be read: " + document.error().message);
          return;
        }
        const bool material = EndsWithIgnoringCase(relative, ".mat.json");
        if (material ? rewriter.Material(*document) : rewriter.Scene(*document)) {
          rewrite.after = document->Dump(2) + "\n";
          rewrites.push_back(std::move(rewrite));
        }
      }));
  for (const std::string &name : rewriter.Unknown()) {
    rename.warnings.push_back("Components '" + name + "' name it, but their code is not loaded.");
  }
  return rewrites;
}

[[nodiscard]] bool IsOrIsInside(std::string_view path, std::string_view target) noexcept {
  return path == target ||
         (path.size() > target.size() && path.starts_with(target) && path[target.size()] == '/');
}

// "mods/name/textures/a.png" stands for "textures/a.png" of the project.
[[nodiscard]] std::string_view Replaced(std::string_view relative) noexcept {
  if (!relative.starts_with("mods/")) {
    return relative;
  }
  const size_t slash = relative.find('/', 5u);
  return slash == std::string_view::npos ? relative : relative.substr(slash + 1u);
}

[[nodiscard]] bool Includes(std::string_view source, std::string_view from,
                            std::string_view target) {
  const fs::path beside = PathFromUtf8<fs::path>(Replaced(from)).parent_path();
  return std::ranges::any_of(IncludedNames(source), [&](const std::string &name) {
    const std::string resolved =
        ForwardSlashes(Utf8((beside / PathFromUtf8<fs::path>(name)).lexically_normal()));
    return IsOrIsInside(resolved, target) || IsOrIsInside(name, target);
  });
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
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  const ProjectPack &base = project.Packs().front();
  if (base.is_zip) {
    return std::unexpected(Invalid("project base pack is a read-only .zip archive"));
  }
  if (!IsSafeVirtualPath(virtual_path)) {
    return std::unexpected(Invalid("invalid asset path '" + std::string(virtual_path) + "'"));
  }
  const auto inside = base.PathInside(virtual_path);
  if (!inside) {
    return std::unexpected(Invalid("path must start with '" + base.manifest.mount_prefix + "/'"));
  }
  if (EqualsIgnoringCase(*inside, "pack.json")) {
    return std::unexpected(Invalid("cannot modify pack.json"));
  }
  return Utf8(PathFromUtf8<fs::path>(base.path) / PathFromUtf8<fs::path>(*inside));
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
  MOSAIC_TRY_ASSIGN(const std::vector<std::string> users,
                    FindAssetUsers(project, types, old_virtual));
  for (const std::string &user : users) {
    if (std::ranges::find(rewrites, user, &Rewrite::virtual_path) == rewrites.end()) {
      rename.warnings.push_back("'" + user + "' still uses the old name.");
    }
  }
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

Result<std::vector<std::string>> FindAssetUsers(const ProjectManager &project,
                                                const serialize::TypeRegistry &types,
                                                std::string_view virtual_path) {
  MOSAIC_TRY(ResolvePack0Path(project, virtual_path));
  const ProjectPack &base = project.Packs().front();
  const std::string prefix = MountPrefix(base);
  const std::string_view target = virtual_path.substr(prefix.size());
  // A rename to anywhere else changes exactly the documents that name the path.
  const AssetRename probe{.from = std::string(virtual_path), .to = std::string(virtual_path) + "~"};
  ReferenceRewriter rewriter(probe, types);
  std::vector<std::string> users;
  MOSAIC_TRY(ForEachProjectFile(
      PathFromUtf8<fs::path>(base.path), true,
      [&](const fs::path &path, const std::string &relative) {
        const std::string_view inside = Replaced(relative);
        if (IsOrIsInside(relative, target)) {
          return;
        }
        bool uses = inside.size() != relative.size() && IsOrIsInside(inside, target);
        const bool shader = EndsWithIgnoringCase(relative, ".slang");
        std::string text;
        if (!uses && (shader || IsDocument(relative)) && platform::fs::ReadTextFile(path, &text)) {
          if (shader) {
            uses = Includes(text, relative, target);
          } else if (auto document = JsonValue::Parse(text)) {
            uses = EndsWithIgnoringCase(relative, ".mat.json") ? rewriter.Material(*document)
                                                               : rewriter.Scene(*document);
          }
        }
        if (uses) {
          users.push_back(prefix + relative);
        }
      }));
  std::ranges::sort(users);
  return users;
}

Result<std::string> DeleteAsset(const ProjectManager &project, std::string_view virtual_path) {
  MOSAIC_TRY_ASSIGN(const std::string disk_str, ResolvePack0Path(project, virtual_path));
  const fs::path disk = PathFromUtf8<fs::path>(disk_str);
  std::error_code ec;
  if (!fs::exists(disk, ec)) {
    return std::unexpected(
        Error{ErrorCategory::FileNotFound, "'" + std::string(virtual_path) + "' does not exist"});
  }
  const ProjectPack &base = project.Packs().front();
  const fs::path root = PathFromUtf8<fs::path>(base.path);
  const fs::path trash = root / ".editor" / "trash";
  MOSAIC_TRY(platform::fs::CreateDirectories(trash));
  // Deleted files are no part of the project, so version control leaves them out.
  if (!fs::exists(trash / ".gitignore", ec)) {
    constexpr std::string_view kIgnoreAll = "*\n";
    MOSAIC_TRY(
        platform::fs::WriteFileAtomic(trash / ".gitignore", std::as_bytes(std::span(kIgnoreAll))));
  }
  // A directory of its own for each deletion keeps earlier ones of the same path.
  u32 number = 1u;
  while (fs::exists(trash / std::to_string(number), ec)) {
    ++number;
  }
  const fs::path kept = trash / std::to_string(number) /
                        PathFromUtf8<fs::path>(virtual_path.substr(MountPrefix(base).size()));
  MOSAIC_TRY(platform::fs::CreateDirectories(kept.parent_path()));
  fs::rename(disk, kept, ec);
  if (ec) {
    return std::unexpected(IoFail("delete failed: " + ec.message()));
  }
  return ForwardSlashes(Utf8(kept.lexically_relative(root)));
}

} // namespace mosaic::editor
