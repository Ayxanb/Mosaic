#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_assets/asset_index.hpp"

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

struct AssetRename;
class AssetLibrary;
struct AssetSnapshot;
class Thumbnails;
class UiFrame;

/// The files of the open project, as a tree or as a grid of pictures. Main thread only.
class AssetsPanel {
public:
  /// Both must outlive the object.
  AssetsPanel(AssetLibrary &library, Thumbnails &thumbnails) noexcept
      : library_(library), thumbnails_(thumbnails) {}

  void Draw(UiFrame &ui);
  /// Virtual path of the selected file; empty for none and for a directory.
  [[nodiscard]] std::string SelectedFile() const;
  /// Forgets what belongs to the last project.
  void Reset();

private:
  // What the rows and cells were built from.
  struct Stamp {
    u64 revision = 0u;
    u64 open_state = 0u;
    u32 kinds = 0u;
    bool grid = false;
    std::string search{};
    std::string directory{}; // of the grid
    bool operator==(const Stamp &) const = default;
  };

  /// The selected directory, or the one of the selected file.
  [[nodiscard]] std::string SelectedDirectory() const;
  void DrawToolbar();
  void DrawFilter();
  void DrawEmpty();
  void DrawTree();
  void DrawRow(const AssetSnapshot &snapshot, const AssetRow &row);
  void DrawBreadcrumbs();
  void DrawGrid();
  void DrawCell(const AssetSnapshot &snapshot, const AssetNode &node, f32 width, f32 height);
  void ShowOnDisk(const AssetNode &node);
  void OpenInCodeEditor(std::string_view virtual_path, bool is_dir);
  /// What every row and cell does with the mouse. The item is the one drawn last.
  void Interact(const AssetSnapshot &snapshot, const AssetNode &node);
  void Open(const AssetNode &node);
  void Run(const char *command);
  void RebuildWhenStale();
  void RequestCreate(size_t what, std::string_view dir);
  void SetModalInput(std::string_view text);
  void RequestRename(std::string_view path);
  void RequestDelete(std::string_view path, bool is_dir);
  /// `dir` is where a new file goes; empty for the directory of its kind.
  void DrawCreateMenu(std::string_view dir);
  void DrawModals();
  /// Renames a file or directory and lets open documents follow. Posts a notice either way.
  void Rename(std::string from, std::string to);

  void FollowRename(const AssetRename &rename);

  AssetLibrary &library_;
  Thumbnails &thumbnails_;
  App *app_ = nullptr; // of the frame being drawn
  std::array<char, 128> search_{};
  u32 kinds_ = 0u; // mask of the kinds shown; 0 shows all
  bool grid_ = false;
  std::string directory_{}; // shown by the grid
  std::string selected_{};
  std::unordered_set<std::string> open_{};
  u64 open_revision_ = 0u;
  std::optional<Stamp> stamp_{};
  std::vector<u8> passes_{}; // of the last search and filter
  std::vector<AssetRow> rows_{};
  std::vector<u32> cells_{};

  size_t creating_ = 0u; // in the table of what can be created
  bool open_create_modal_ = false;
  bool open_rename_modal_ = false;
  bool open_delete_modal_ = false;
  bool delete_is_dir_ = false;
  std::vector<std::string> delete_users_{};   // files that would miss what is deleted
  std::vector<std::string> delete_unsaved_{}; // titles of documents with unsaved changes
  std::string modal_target_{};
  std::array<char, 256> modal_input_{};
};

} // namespace mosaic::editor
