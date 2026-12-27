#include <app/folder_files.h>

#include <algorithm>
#include <utility>

#include <app/workspace_model.h>
#include <nexus/config.h>

namespace nexus::app {
namespace {

constexpr const char* kOpenError = "Could not open file";
constexpr const char* kSaveError = "Could not save file";

ToolResult fail(std::string& error, const char* text) {
  error = text;
  return ToolResult::error;
}

}  // namespace

void FolderFiles::set_folders(const std::vector<WorkspaceFolder>& folders, bool preserve_dirty,
                              const std::vector<PreparedWorkspaceRoot>& prepared_roots) {
  std::vector<Root> old = std::move(roots_);
  roots_.clear();
  folders_ = folders;
  existing_ = existing_folders(folders);
  for (const WorkspaceFolder& folder : existing_) {
    const auto stays = std::ranges::find_if(old, [&](const Root& root) {
      return same_path(root.folder.path, folder.path);
    });
    if (stays != old.end()) {
      roots_.push_back({folder, std::move(stays->files)});
      old.erase(stays);
    } else {
      roots_.emplace_back().folder = folder;
      const auto prepared = std::ranges::find_if(prepared_roots, [&](const auto& root) {
        return same_path(path_to_utf8(root.requested), folder.path);
      });
      if (prepared != prepared_roots.end()) roots_.back().files.set_workspace(*prepared);
      else roots_.back().files.set_workspace(path_from_utf8(folder.path));
    }
  }
  // An open file keeps its original WorkspaceFiles snapshot and disk identity.
  // Its workspace owner can change independently of that backing store.
  for (Root& root : old) {
    std::vector<std::string> closed;
    for (const EditorDocument& doc : root.files.documents()) {
      if (!(doc.dirty && preserve_dirty) && !owner(root.folder.path + "/" + doc.path)) closed.push_back(doc.path);
    }
    std::string ignored;
    for (const auto& path : closed) root.files.close_file(path, DirtyChoice::discard, ignored);
    if (!root.files.documents().empty()) roots_.push_back(std::move(root));
  }
  opened_path_.clear();
  sync();
}

std::optional<FolderFiles::Place> FolderFiles::owner(std::string_view absolute) const {
  return place(name_path(existing_, absolute));
}

// The folder that owns a named path, and the path in it.
std::optional<FolderFiles::Place> FolderFiles::place(std::string_view named) const {
  if (!folder_path(existing_, named)) return std::nullopt;
  const std::string owned = name_path(existing_, named);
  const std::size_t slash = owned.find('/');
  const std::string name = owned.substr(0, slash);
  for (std::size_t i = 0; i < existing_.size(); ++i) {
    if (existing_[i].name == name) {
      return Place{i, slash == std::string::npos ? std::string{} : owned.substr(slash + 1)};
    }
  }
  return std::nullopt;
}

const std::string& FolderFiles::path_of(const Held& at) const {
  return roots_[at.root].files.documents()[at.index].path;
}

std::optional<FolderFiles::Held> FolderFiles::held(std::string_view path) const {
  const auto index = find_document(path);
  return index ? std::optional(held_[*index]) : std::nullopt;
}

std::optional<std::size_t> FolderFiles::find_document(std::string_view path) const {
  const auto at = several() ? place(path) : std::nullopt;
  std::string display(path);
  if (at) display = name_path(existing_, path);
  for (std::size_t i = 0; i < documents_.size(); ++i) {
    if (same_path(documents_[i].path, display)) return i;
  }
  if (existing_.empty() || (several() && !at)) return std::nullopt;
  const std::size_t root = at ? at->root : 0;
  const auto index = roots_[root].files.find_document(at ? std::string_view(at->relative) : path);
  if (!index) return std::nullopt;
  for (std::size_t i = 0; i < held_.size(); ++i) {
    if (held_[i].root == root && held_[i].index == *index) return i;
  }
  return std::nullopt;
}

void FolderFiles::sync() {
  held_.clear();
  for (std::size_t i = 0; i < roots_.size(); ++i) {
    const Root& root = roots_[i];
    const auto& docs = root.files.documents();
    for (std::size_t j = 0; j < docs.size(); ++j) {
      const auto& doc = docs[j];
      const std::string absolute = root.folder.path + "/" + doc.path;
      const auto at = owner(absolute);
      if (held_.size() == documents_.size()) documents_.emplace_back();
      EditorDocument& shown = documents_[held_.size()];
      shown.path = !at ? absolute : several() ? name_path(existing_, absolute) : at->relative;
      if (shown.text != doc.text) shown.text = doc.text;
      shown.dirty = doc.dirty;
      held_.push_back({i, j});
    }
  }
  documents_.resize(held_.size());
}

const std::vector<EditorDocument>& FolderFiles::documents() const { return documents_; }

std::string FolderFiles::absolute_path(std::size_t document) const {
  for (const Root& root : roots_) {
    const auto& documents = root.files.documents();
    if (document < documents.size()) return root.folder.path + "/" + documents[document].path;
    document -= documents.size();
  }
  return {};
}

bool FolderFiles::usable() const {
  return !documents_.empty() || std::ranges::any_of(existing_, [&](const WorkspaceFolder& folder) {
    return !directory(folder.path).empty();
  });
}

bool FolderFiles::has_dirty() const {
  return std::ranges::any_of(roots_, [](const Root& root) { return root.files.has_dirty(); });
}

ToolResult FolderFiles::resolve_dirty(DirtyChoice choice, std::string& error) {
  error.clear();
  if (choice == DirtyChoice::cancel) return ToolResult::cancelled;
  for (Root& root : roots_) {
    if (root.files.resolve_dirty(choice, error) != ToolResult::error) continue;
    sync();
    return ToolResult::error;
  }
  sync();
  return ToolResult::ok;
}

ToolResult FolderFiles::open_file(std::string_view path, std::string& error) {
  error.clear();
  if (const auto open = find_document(path)) {
    opened_path_ = documents_[*open].path;
    return ToolResult::ok;
  }
  if (existing_.empty()) return fail(error, kOpenError);
  const auto at = several() ? place(path) : std::optional(Place{0, std::string(path)});
  if (!at) return fail(error, kOpenError);
  Root& root = roots_[at->root];
  const ToolResult result = root.files.open_file(at->relative, error);
  if (result != ToolResult::ok) return result;
  const auto owned = owner(root.folder.path + "/" + std::string(root.files.opened_path()));
  opened_path_ = several() ? name_path(existing_, root.folder.path + "/" + std::string(root.files.opened_path()))
                           : owned ? owned->relative : std::string(root.files.opened_path());
  sync();
  return result;
}

bool FolderFiles::edit_file(std::string_view path, std::string_view text) {
  const auto at = held(path);
  if (!at || !roots_[at->root].files.edit_file(path_of(*at), text)) return false;
  sync();
  return true;
}

ToolResult FolderFiles::save_file(std::string_view path, std::string& error) {
  const auto at = held(path);
  if (!at) return fail(error, kSaveError);
  const ToolResult result = roots_[at->root].files.save_file(path_of(*at), error);
  sync();
  return result;
}

ToolResult FolderFiles::reload_file(std::string_view path, std::string& error) {
  const auto at = held(path);
  if (!at) return fail(error, kOpenError);
  const ToolResult result = roots_[at->root].files.reload_file(path_of(*at), error);
  sync();
  return result;
}

ToolResult FolderFiles::close_file(std::string_view path, std::optional<DirtyChoice> choice,
                                   std::string& error) {
  const auto at = held(path);
  if (!at) return fail(error, kOpenError);
  const std::string relative = path_of(*at);   // closing it removes the text it is in
  const ToolResult result = roots_[at->root].files.close_file(relative, choice, error);
  sync();
  return result;
}

std::vector<WorkspaceFiles::Entry> FolderFiles::list(std::string_view path, std::string& error) const {
  Listing listing = lister(path)();
  error = std::move(listing.error);
  return std::move(listing.entries);
}

std::function<FolderFiles::Listing()> FolderFiles::lister(std::string_view path) const {
  const auto problem = [] { return Listing{{}, kOpenError}; };
  if (existing_.empty()) return problem;
  if (several() && path.empty()) {
    Listing names;
    for (const WorkspaceFolder& folder : existing_) names.entries.push_back({folder.name, folder.name, true});
    return [names = std::move(names)] { return names; };
  }
  const auto at = several() ? place(path) : std::optional(Place{0, std::string(path)});
  if (!at) return problem;
  return [root = roots_[at->root].files.prepared_root(), relative = at->relative,
          prefix = several() ? existing_[at->root].name + "/" : std::string()] {
    Listing listing;
    listing.entries = list_directory(root, relative, listing.error);
    for (auto& entry : listing.entries) entry.path = prefix + entry.path;
    return listing;
  };
}

const FolderFiles::Root* FolderFiles::root_at(std::string_view folder_path) const {
  const auto found = std::ranges::find_if(roots_, [&](const Root& root) {
    return same_path(root.folder.path, folder_path);
  });
  return found == roots_.end() ? nullptr : &*found;
}

bool FolderFiles::has_dirty_in(std::string_view folder_path) const {
  for (std::size_t i = 0; i < documents_.size(); ++i) {
    if (documents_[i].dirty && same_path(owner_path(i), folder_path)) return true;
  }
  return false;
}

std::string_view FolderFiles::owner_path(std::size_t index) const {
  const auto at = owner(absolute_path(index));
  return roots_[at ? at->root : held_[index].root].folder.path;
}

ToolResult FolderFiles::resolve_dirty_in(std::string_view folder_path, DirtyChoice choice,
                                         std::string& error) {
  error.clear();
  if (choice == DirtyChoice::cancel) return ToolResult::cancelled;
  for (std::size_t i = documents_.size(); i-- > 0;) {
    if (!documents_[i].dirty || !same_path(owner_path(i), folder_path)) continue;
    const auto at = held_[i];
    WorkspaceFiles& files = roots_[at.root].files;
    const std::string path = path_of(at);
    const auto result = choice == DirtyChoice::save_all ? files.save_file(path, error)
                                                        : files.close_file(path, choice, error);
    if (result != ToolResult::ok) {
      sync();
      return result;
    }
  }
  sync();
  return ToolResult::ok;
}

std::filesystem::path FolderFiles::directory(std::string_view folder_path) const {
  const Root* const root = root_at(folder_path);
  return root && std::ranges::any_of(existing_, [&](const WorkspaceFolder& folder) {
    return same_path(folder.path, folder_path);
  }) ? root->files.workspace() : std::filesystem::path{};
}

}  // namespace nexus::app
