#pragma once

#include "ImageCore.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace lerpos::viewer {

enum class LibrarySection {
  AllPhotos = 0,
  Favorites,
  Screenshots,
  Recent,
  Folder,
  Album,
};

struct PhotoRecord {
  std::filesystem::path path;
  std::string pathStr;
  std::string name;
  std::string folderPath;
  std::string folderName;
  std::string extLower;
  std::uint64_t sizeBytes = 0;
  std::int64_t modifiedEpochSec = 0;
  int year = 0;
  int month = 0;
  int day = 0;
  bool isScreenshot = false;
  bool isFavorite = false;
};

struct PhotoAlbum {
  std::string id;
  std::string name;
  std::vector<std::string> paths;
};

struct DateGroup {
  std::string key;   // "YYYY-MM-DD"
  std::string label; // "Today", "Yesterday", "December 18, 2026"
  std::vector<std::size_t> indices;
};

struct FolderEntry {
  std::string path;
  std::string name;
  std::size_t count = 0;
  bool isDefault = false;
};

class PhotoLibrary {
public:
  PhotoLibrary();

  // Persistent library metadata path (~/.local/share/lerp/photos/library.json)
  static std::filesystem::path defaultStorePath();
  static std::vector<std::filesystem::path> defaultScanRoots();
  static std::string canonicalFolderKey(const std::filesystem::path& path);
  static bool isScreenshotPath(const std::filesystem::path& path);
  static std::string formatDateLabel(int year, int month, int day, std::int64_t nowEpochSec);

  bool loadState(const std::filesystem::path& storePath = defaultStorePath());
  bool saveState(const std::filesystem::path& storePath = defaultStorePath()) const;

  // Scans roots recursively (safe on worker threads; returns freshly built photo vector).
  static std::vector<PhotoRecord> scanRoots(const std::vector<std::filesystem::path>& roots,
                                            const std::unordered_set<std::string>& favorites);

  void setScannedPhotos(std::vector<PhotoRecord> photos);
  [[nodiscard]] const std::vector<PhotoRecord>& allPhotos() const noexcept { return m_photos; }
  [[nodiscard]] std::size_t totalCount() const noexcept { return m_photos.size(); }
  [[nodiscard]] std::size_t favoritesCount() const noexcept;
  [[nodiscard]] std::size_t screenshotsCount() const noexcept;
  [[nodiscard]] std::size_t recentCount(std::int64_t nowEpochSec = 0) const noexcept;

  // Filtering + Date grouping
  [[nodiscard]] std::vector<PhotoRecord> filter(LibrarySection section,
                                                std::string_view folderOrAlbumKey,
                                                std::string_view searchQuery,
                                                std::int64_t nowEpochSec = 0) const;
  [[nodiscard]] static std::vector<DateGroup> groupByDate(const std::vector<PhotoRecord>& items,
                                                          std::int64_t nowEpochSec = 0);

  // Favorites
  [[nodiscard]] bool isFavorite(const std::string& pathStr) const;
  bool toggleFavorite(const std::string& pathStr);
  void setFavorite(const std::string& pathStr, bool fav);

  // Albums
  [[nodiscard]] const std::vector<PhotoAlbum>& albums() const noexcept { return m_albums; }
  std::string createAlbum(const std::string& name);
  bool deleteAlbum(const std::string& albumId);
  bool addToAlbum(const std::string& albumId, const std::vector<std::string>& paths);
  bool removeFromAlbum(const std::string& albumId, const std::vector<std::string>& paths);
  [[nodiscard]] std::size_t albumPhotoCount(const std::string& albumId) const;

  // Watched Folders & Auto-discovered Subfolders
  [[nodiscard]] const std::vector<std::string>& watchedFolders() const noexcept { return m_watchedFolders; }
  bool addWatchedFolder(const std::filesystem::path& dir);
  bool removeWatchedFolder(const std::string& dirStr);
  [[nodiscard]] std::vector<FolderEntry> sidebarFolders() const;

  // Remove deleted photo from memory + favorites + albums
  void removePhotoPath(const std::string& pathStr);

private:
  void syncFavoriteFlags();

  std::vector<PhotoRecord> m_photos;
  std::unordered_set<std::string> m_favorites;
  std::vector<PhotoAlbum> m_albums;
  std::vector<std::string> m_watchedFolders;
};

} // namespace lerpos::viewer
