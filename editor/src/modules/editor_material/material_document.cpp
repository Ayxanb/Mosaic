#include "modules/editor_material/material_document.hpp"

#include <algorithm>
#include <filesystem>
#include <span>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/project.hpp"
#include "node_graph/document_files.hpp"
#include "node_graph/snapshot_step.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] VoidResult WriteText(const fs::path &file, const std::string &text) {
  MOSAIC_TRY(platform::fs::CreateDirectories(file.parent_path()));
  return platform::fs::WriteFileAtomic(file, std::as_bytes(std::span(text)));
}

[[nodiscard]] Result<MaterialContent> Read(const ProjectManager &project,
                                           std::string_view virtual_path) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  MaterialContent content;
  MOSAIC_TRY_ASSIGN(content.asset, gfx_3d::LoadMaterialAsset(project.Content(), virtual_path));
  std::string text;
  // Without readable places the nodes are arranged; the next save writes them anew.
  if (const fs::path file = PlacesFile(project, virtual_path);
      platform::fs::Exists(file) && platform::fs::ReadTextFile(file, &text)) {
    if (const auto document = JsonValue::Parse(text)) {
      (void)ReadMaterialPlaces(document->View(), content);
    }
  }
  AddMissingNodes(content);
  return content;
}

} // namespace

void MaterialDocument::Show(const State &state) {
  if (!std::ranges::equal(state_->textures, state->textures, {}, &TextureNode::path,
                          &TextureNode::path)) {
    ++layout_revision_;
  }
  state_ = state;
}

void MaterialDocument::Start(std::string path, MaterialContent content) {
  undo_.Clear();
  undo_.MarkSaved();
  path_ = std::move(path);
  opened_ = content.asset;
  state_ = std::make_shared<const MaterialContent>(std::move(content));
  ++layout_revision_;
}

VoidResult MaterialDocument::Open(const ProjectManager &project, std::string_view virtual_path) {
  MOSAIC_TRY_ASSIGN(MaterialContent content, Read(project, virtual_path));
  Start(std::string(virtual_path), std::move(content));
  return {};
}

VoidResult MaterialDocument::Revert(const ProjectManager &project) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no material is open"));
  }
  MOSAIC_TRY_ASSIGN(MaterialContent content, Read(project, path_));
  const gfx_3d::MaterialAsset on_disk = content.asset;
  MOSAIC_TRY(Edit("Revert to File", [&](MaterialContent &now) -> VoidResult {
    now = std::move(content);
    return {};
  }));
  opened_ = on_disk;
  undo_.MarkSaved();
  return {};
}

VoidResult MaterialDocument::Create(const ProjectManager &project, std::string_view virtual_path) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  if (!virtual_path.ends_with(kExtension) || virtual_path.size() == kExtension.size() ||
      !IsInsideProject(virtual_path)) {
    return std::unexpected(Invalid("the path must be inside of the project and end in .mat.json"));
  }
  if (project.Packs().empty()) {
    return std::unexpected(Invalid("no project pack is mounted"));
  }
  const ProjectPack &base = project.Packs().front();
  std::string_view rel = virtual_path;
  if (const std::string &prefix = base.manifest.mount_prefix; !prefix.empty()) {
    if (!rel.starts_with(prefix) || !rel.substr(prefix.size()).starts_with('/')) {
      return std::unexpected(Invalid("the path must start with '" + prefix + "/'"));
    }
    rel.remove_prefix(prefix.size() + 1u);
  }
  const fs::path file = PathFromUtf8<fs::path>(base.path) / PathFromUtf8<fs::path>(rel);
  if (platform::fs::Exists(file)) {
    return std::unexpected(Invalid("there is already such a file"));
  }
  MOSAIC_TRY_ASSIGN(const std::string text, WriteMaterialText({}, {}, {}));
  MOSAIC_TRY(WriteText(file, text));
  Start(std::string(virtual_path), {});
  return {};
}

void MaterialDocument::Close() noexcept {
  undo_.Clear();
  undo_.MarkSaved();
  path_.clear();
  state_ = std::make_shared<const MaterialContent>();
  ++layout_revision_;
}

VoidResult MaterialDocument::Save(const ProjectManager &project) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no material is open"));
  }
  const std::string disk = project.DiskPath(path_);
  if (disk.empty()) {
    return std::unexpected(Invalid(path_ + " is not in a directory of the project"));
  }
  const fs::path file = PathFromUtf8<fs::path>(disk);
  std::string before;
  if (!platform::fs::ReadTextFile(file, &before)) {
    before.clear(); // nothing to keep
  }
  MOSAIC_TRY_ASSIGN(const std::string text, WriteMaterialText(state_->asset, opened_, before));
  MOSAIC_TRY(WriteText(file, text));
  opened_ = state_->asset;
  MOSAIC_TRY(WriteText(PlacesFile(project, path_), WriteMaterialPlaces(*state_).Dump(-1) + "\n"));
  undo_.MarkSaved();
  return {};
}

VoidResult MaterialDocument::WriteCopy(std::string_view file) const {
  JsonValue copy = JsonValue::Object();
  MOSAIC_TRY_ASSIGN(JsonValue asset, gfx_3d::WriteMaterialAsset(state_->asset));
  MOSAIC_TRY(copy.Set("material", std::move(asset)));
  MOSAIC_TRY(copy.Set("places", WriteMaterialPlaces(*state_)));
  return WriteText(PathFromUtf8<fs::path>(file), copy.Dump(-1) + "\n");
}

VoidResult MaterialDocument::RestoreCopy(const ProjectManager &project, std::string_view file,
                                         std::string_view virtual_path) {
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(file, &text));
  MOSAIC_TRY_ASSIGN(const JsonValue copy, JsonValue::Parse(text));
  const auto asset = copy.Find("material");
  const auto places = copy.Find("places");
  if (!asset || !places) {
    return std::unexpected(Invalid("the copy is not one of a material"));
  }
  MaterialContent content;
  MOSAIC_TRY_ASSIGN(content.asset, gfx_3d::ReadMaterialAsset(*asset, virtual_path));
  MOSAIC_TRY(ReadMaterialPlaces(*places, content));
  MOSAIC_TRY(Open(project, virtual_path));
  return Edit("Restore Unsaved Changes", [&](MaterialContent &now) -> VoidResult {
    now = std::move(content);
    return {};
  });
}

VoidResult MaterialDocument::Edit(std::string label,
                                  const std::function<VoidResult(MaterialContent &)> &change,
                                  u64 merge_key) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no material is open"));
  }
  MaterialContent content = *state_;
  MOSAIC_TRY(change(content));
  if (content == *state_) {
    return {};
  }
  return undo_.Execute(std::make_unique<SnapshotStep<State>>(
      std::move(label), state_, std::make_shared<const MaterialContent>(std::move(content)),
      [this](const State &state) { Show(state); }, merge_key));
}

} // namespace mosaic::editor
