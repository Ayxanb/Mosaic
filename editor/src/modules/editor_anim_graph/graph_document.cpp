#include "modules/editor_anim_graph/graph_document.hpp"

#include <array>
#include <filesystem>
#include <span>
#include <system_error>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/json.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/platform/filesystem.hpp>

#include "modules/editor_core/disk_version.hpp"
#include "modules/editor_core/project.hpp"
#include "node_graph/document_files.hpp"
#include "modules/editor_anim_graph/graph_layout.hpp"
#include "node_graph/snapshot_step.hpp"

namespace mosaic::editor {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kExtension = ".animgraph";

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

// How many nodes, states and transitions a level has. Every step that moves indices changes them.
[[nodiscard]] std::array<size_t, 3> CountItems(const animation::AnimGraphAsset &asset,
                                               const GraphPath &level) {
  const animation::AnimGraphAsset *const graph = FindGraph(asset, level);
  const animation::GraphNode *const machine = FindMachine(asset, level);
  return {graph != nullptr ? graph->nodes.size() : 0u,
          machine != nullptr ? machine->states.size() : 0u,
          machine != nullptr ? machine->transitions.size() : 0u};
}

} // namespace

void GraphDocument::Show(const State &state, const GraphPath &level) {
  if (state_.asset != state.asset) {
    ++asset_revision_;
  }
  if (level != level_ || CountItems(*state_.asset, level) != CountItems(*state.asset, level)) {
    ++layout_revision_;
  }
  state_ = state;
  level_ = level;
}

std::unique_ptr<EditCommand> GraphDocument::MakeStep(std::string label, State after, u64 key) {
  return std::make_unique<SnapshotStep<State>>(
      std::move(label), state_, std::move(after),
      [this, level = level_](const State &state) { Show(state, level); }, key);
}

void GraphDocument::Start(std::string path, GraphContent content) {
  undo_.Clear();
  undo_.MarkSaved();
  path_ = std::move(path);
  state_ = {std::make_shared<const animation::AnimGraphAsset>(std::move(content.asset)),
            std::make_shared<const GraphPlaces>(std::move(content.places))};
  level_ = {};
  ++asset_revision_;
  ++layout_revision_;
}

VoidResult GraphDocument::Open(const ProjectManager &project, std::string_view virtual_path) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  MOSAIC_TRY_ASSIGN(animation::AnimGraphAsset asset,
                    animation::LoadGraph(project.Content(), virtual_path));
  GraphPlaces places;
  std::string text;
  // Without readable places the graph is arranged; the next save writes them anew.
  if (const fs::path file = PlacesFile(project, virtual_path);
      platform::fs::Exists(file) && platform::fs::ReadTextFile(file, &text)) {
    if (const auto document = JsonValue::Parse(text)) {
      if (auto read = ReadPlaces(document->View(), asset)) {
        places = *std::move(read);
      }
    }
  }
  if (places.nodes.size() != asset.nodes.size() || asset.nodes.empty()) {
    places = ArrangeGraph(asset);
  }
  Start(std::string(virtual_path), {std::move(asset), std::move(places)});
  on_disk_ = HashFile(project.DiskPath(path_));
  return {};
}

VoidResult GraphDocument::Create(const ProjectManager &project, std::string_view virtual_path) {
  if (!project.IsOpen()) {
    return std::unexpected(Invalid("no project is open"));
  }
  if (!virtual_path.ends_with(kExtension) || virtual_path.size() == kExtension.size() ||
      !IsInsideProject(virtual_path)) {
    return std::unexpected(Invalid("the path must be inside of the project and end in .animgraph"));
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
  MOSAIC_TRY(platform::fs::CreateDirectories(file.parent_path()));
  GraphContent content = MakeEmptyGraph();
  MOSAIC_TRY(animation::SaveGraph(content.asset, file));
  Start(std::string(virtual_path), std::move(content));
  on_disk_ = HashFile(file);
  return {};
}

void GraphDocument::Close() noexcept {
  undo_.Clear();
  undo_.MarkSaved();
  path_.clear();
  state_ = {};
  level_ = {};
  ++asset_revision_;
  ++layout_revision_;
}

VoidResult GraphDocument::Save(const ProjectManager &project) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no graph is open"));
  }
  const std::string file = project.DiskPath(path_);
  if (file.empty()) {
    return std::unexpected(Invalid(path_ + " is not in a directory of the project"));
  }
  MOSAIC_TRY(CheckUnchanged(file, on_disk_));
  MOSAIC_TRY(animation::SaveGraph(*state_.asset, file));
  on_disk_ = HashFile(file);
  const fs::path places = PlacesFile(project, path_);
  MOSAIC_TRY(platform::fs::CreateDirectories(places.parent_path()));
  const std::string text = WritePlaces(*state_.places).Dump(-1) + "\n";
  MOSAIC_TRY(platform::fs::WriteFileAtomic(places, std::as_bytes(std::span(text))));
  undo_.MarkSaved();
  return {};
}

VoidResult GraphDocument::WriteCopy(std::string_view file) const {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no graph is open"));
  }
  MOSAIC_TRY(animation::SaveGraph(*state_.asset, file));
  const std::string text = WritePlaces(*state_.places).Dump(-1) + "\n";
  return platform::fs::WriteFileAtomic(std::string(file) + ".places",
                                       std::as_bytes(std::span(text)));
}

VoidResult GraphDocument::RestoreCopy(const ProjectManager &project, std::string_view file,
                                      std::string_view virtual_path) {
  const fs::path path = PathFromUtf8<fs::path>(file);
  const auto directory = path.parent_path().u8string();
  const auto name = path.filename().u8string();
  Assets copies;
  MOSAIC_TRY(copies.MountDirectory("recovery", std::string(directory.begin(), directory.end())));
  GraphContent content;
  MOSAIC_TRY_ASSIGN(content.asset,
                    animation::LoadGraph(copies, std::string(name.begin(), name.end())));
  std::string text;
  MOSAIC_TRY(platform::fs::ReadTextFile(std::string(file) + ".places", &text));
  MOSAIC_TRY_ASSIGN(const JsonValue places, JsonValue::Parse(text));
  MOSAIC_TRY_ASSIGN(content.places, ReadPlaces(places.View(), content.asset));
  MOSAIC_TRY(Open(project, virtual_path));
  return Edit("Restore Unsaved Changes", [&](GraphContent &now) -> VoidResult {
    now = std::move(content);
    return {};
  });
}

bool GraphDocument::IsOutdated(const ProjectManager &project) const {
  return IsOpen() && HashFile(project.DiskPath(path_)) != on_disk_;
}

void GraphDocument::SetLevel(const GraphPath &level) {
  if (level != level_ && IsOpen() && LevelExists(*state_.asset, level)) {
    level_ = level;
    undo_.Seal();
    ++layout_revision_;
  }
}

VoidResult GraphDocument::Edit(std::string label,
                               const std::function<VoidResult(GraphContent &)> &change,
                               u64 merge_key) {
  if (!IsOpen()) {
    return std::unexpected(Invalid("no graph is open"));
  }
  GraphContent content{*state_.asset, *state_.places};
  MOSAIC_TRY(change(content));
  State after{std::make_shared<const animation::AnimGraphAsset>(std::move(content.asset)),
              content.places == *state_.places
                  ? state_.places
                  : std::make_shared<const GraphPlaces>(std::move(content.places))};
  return undo_.Execute(MakeStep(std::move(label), std::move(after), merge_key));
}

void GraphDocument::Move(std::string label, const std::function<void(GraphPlaces &)> &change) {
  if (!IsOpen()) {
    return;
  }
  GraphPlaces places = *state_.places;
  change(places);
  if (places == *state_.places) {
    return;
  }
  // Showing a state cannot fail.
  (void)undo_.Execute(
      MakeStep(std::move(label),
               State{state_.asset, std::make_shared<const GraphPlaces>(std::move(places))}, 0u));
}

const std::vector<GraphProblem> &GraphDocument::Problems() {
  if (problems_of_ != asset_revision_) {
    problems_of_ = asset_revision_;
    problems_ = IsOpen() ? FindProblems(*state_.asset) : std::vector<GraphProblem>{};
  }
  return problems_;
}

} // namespace mosaic::editor
