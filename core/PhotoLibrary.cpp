#include "PhotoLibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <unordered_map>

namespace lerp::viewer {

namespace {

std::string toLowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char c : sv) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool containsCaseInsensitive(std::string_view haystack, std::string_view needleLower) {
  if (needleLower.empty()) return true;
  const std::string h = toLowerAscii(haystack);
  return h.find(needleLower) != std::string::npos;
}

std::int64_t currentEpochSec() {
  using namespace std::chrono;
  return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

void epochToLocalYmd(std::int64_t epochSec, int& year, int& month, int& day) {
  std::time_t tt = static_cast<std::time_t>(epochSec);
  std::tm tm{};
  localtime_r(&tt, &tm);
  year = tm.tm_year + 1900;
  month = tm.tm_mon + 1;
  day = tm.tm_mday;
}

std::int64_t fileTimeToEpochSec(std::filesystem::file_time_type ftime) {
  using namespace std::chrono;
  const auto sysNow = system_clock::now();
  const auto fileNow = std::filesystem::file_time_type::clock::now();
  const auto sysTime = time_point_cast<seconds>(ftime - fileNow + sysNow);
  return sysTime.time_since_epoch().count();
}

bool isIgnoredDirectoryName(const std::string& name) {
  if (name.empty() || name[0] == '.') return true;
  const std::string low = toLowerAscii(name);
  return low == "node_modules" || low == "target" || low == "build" || low == "__pycache__";
}

bool mayHaveExifDate(std::string_view extLower) {
  return extLower == "jpg" || extLower == "jpeg" || extLower == "tif" || extLower == "tiff" ||
         extLower == "heic" || extLower == "heif" || extLower == "avif" || extLower == "webp" ||
         extLower == "jxl" || extLower == "png" || extLower == "dng" || extLower == "cr2" ||
         extLower == "cr3" || extLower == "nef" || extLower == "arw" || extLower == "orf" ||
         extLower == "rw2" || extLower == "raf";
}

} // namespace

PhotoLibrary::PhotoLibrary() {
  for (const auto& p : defaultScanRoots()) {
    m_watchedFolders.push_back(canonicalFolderKey(p));
  }
}

std::string PhotoLibrary::canonicalFolderKey(const std::filesystem::path& path) {
  if (path.empty()) return {};
  std::error_code ec;
  const auto canon = std::filesystem::weakly_canonical(path, ec);
  std::string out = (ec ? path.lexically_normal() : canon).string();
  while (out.size() > 1 && out.back() == '/') out.pop_back();
  return out;
}

std::filesystem::path PhotoLibrary::defaultStorePath() {
  const QString home = QDir::homePath();
  return std::filesystem::path(QString(home + QStringLiteral("/.local/share/lerp/photos/library.json")).toStdString());
}

std::vector<std::filesystem::path> PhotoLibrary::defaultScanRoots() {
  std::vector<std::filesystem::path> roots;
  auto addIfExists = [&](const QString& qdir) {
    if (qdir.isEmpty()) return;
    std::error_code ec;
    std::filesystem::path p(qdir.toStdString());
    if (std::filesystem::is_directory(p, ec)) {
      const auto canon = std::filesystem::weakly_canonical(p, ec);
      const auto& finalPath = ec ? p : canon;
      if (std::find(roots.begin(), roots.end(), finalPath) == roots.end()) {
        roots.push_back(finalPath);
      }
    }
  };
  addIfExists(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
  addIfExists(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
  return roots;
}

bool PhotoLibrary::isScreenshotPath(const std::filesystem::path& path) {
  const std::string fname = toLowerAscii(path.filename().string());
  if (fname.rfind("screenshot", 0) == 0 || fname.rfind("screen shot", 0) == 0 ||
      fname.rfind("capture-", 0) == 0 || fname.rfind("grim-", 0) == 0) {
    return true;
  }
  const std::string parent = toLowerAscii(path.parent_path().filename().string());
  return parent.find("screenshot") != std::string::npos;
}

std::string PhotoLibrary::formatDateLabel(int year, int month, int day, std::int64_t nowEpochSec) {
  static constexpr const char* kMonths[12] = {
      "January", "February", "March", "April", "May", "June",
      "July", "August", "September", "October", "November", "December",
  };
  if (nowEpochSec <= 0) nowEpochSec = currentEpochSec();
  int ny = 0, nm = 0, nd = 0;
  epochToLocalYmd(nowEpochSec, ny, nm, nd);
  if (year == ny && month == nm && day == nd) return "Today";

  int yy = 0, ym = 0, yd = 0;
  epochToLocalYmd(nowEpochSec - 86400, yy, ym, yd);
  if (year == yy && month == ym && day == yd) return "Yesterday";

  const char* mName = (month >= 1 && month <= 12) ? kMonths[month - 1] : "Unknown";
  if (year == ny) {
    return std::string(mName) + " " + std::to_string(day);
  }
  return std::string(mName) + " " + std::to_string(day) + ", " + std::to_string(year);
}

bool PhotoLibrary::loadState(const std::filesystem::path& storePath) {
  QFile f(QString::fromStdString(storePath.string()));
  if (!f.open(QIODevice::ReadOnly)) return false;
  const auto doc = QJsonDocument::fromJson(f.readAll());
  if (!doc.isObject()) return false;
  const QJsonObject root = doc.object();

  m_favorites.clear();
  for (const QJsonValue& v : root.value(QStringLiteral("favorites")).toArray()) {
    const std::string s = v.toString().toStdString();
    if (!s.empty()) m_favorites.insert(s);
  }

  m_albums.clear();
  for (const QJsonValue& v : root.value(QStringLiteral("albums")).toArray()) {
    const QJsonObject o = v.toObject();
    PhotoAlbum alb;
    alb.id = o.value(QStringLiteral("id")).toString().toStdString();
    alb.name = o.value(QStringLiteral("name")).toString().toStdString();
    for (const QJsonValue& pv : o.value(QStringLiteral("paths")).toArray()) {
      const std::string s = pv.toString().toStdString();
      if (!s.empty()) alb.paths.push_back(s);
    }
    if (!alb.id.empty() && !alb.name.empty()) m_albums.push_back(std::move(alb));
  }

  const QJsonArray wArr = root.value(QStringLiteral("watchedFolders")).toArray();
  if (!wArr.isEmpty()) {
    m_watchedFolders.clear();
    for (const QJsonValue& v : wArr) {
      const std::string s = canonicalFolderKey(v.toString().toStdString());
      if (!s.empty() && std::find(m_watchedFolders.begin(), m_watchedFolders.end(), s) == m_watchedFolders.end()) {
        m_watchedFolders.push_back(s);
      }
    }
  }
  syncFavoriteFlags();
  return true;
}

bool PhotoLibrary::saveState(const std::filesystem::path& storePath) const {
  QDir().mkpath(QFileInfo(QString::fromStdString(storePath.string())).absolutePath());

  QJsonObject root;
  QJsonArray favArr;
  for (const auto& s : m_favorites) favArr.append(QString::fromStdString(s));
  root.insert(QStringLiteral("favorites"), favArr);

  QJsonArray albArr;
  for (const auto& alb : m_albums) {
    QJsonObject o;
    o.insert(QStringLiteral("id"), QString::fromStdString(alb.id));
    o.insert(QStringLiteral("name"), QString::fromStdString(alb.name));
    QJsonArray pArr;
    for (const auto& p : alb.paths) pArr.append(QString::fromStdString(p));
    o.insert(QStringLiteral("paths"), pArr);
    albArr.append(o);
  }
  root.insert(QStringLiteral("albums"), albArr);

  QJsonArray wArr;
  for (const auto& wf : m_watchedFolders) wArr.append(QString::fromStdString(wf));
  root.insert(QStringLiteral("watchedFolders"), wArr);

  QSaveFile out(QString::fromStdString(storePath.string()));
  if (!out.open(QIODevice::WriteOnly)) return false;
  if (out.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0) return false;
  return out.commit();
}

std::vector<PhotoRecord> PhotoLibrary::scanRoots(const std::vector<std::filesystem::path>& roots,
                                                 const std::unordered_set<std::string>& favorites) {
  std::vector<PhotoRecord> out;
  std::unordered_set<std::string> seen;

  for (const auto& rawRoot : roots) {
    std::error_code ec;
    const std::filesystem::path root(canonicalFolderKey(rawRoot));
    if (root.empty() || !std::filesystem::is_directory(root, ec)) continue;

    // Limit Downloads depth to 2 so deep unpacked source trees don't pollute Photos
    const std::string rootBase = toLowerAscii(root.filename().string());
    const int maxDepth = (rootBase == "downloads") ? 2 : 5;

    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    while (!ec && it != end) {
      const auto& entry = *it;
      const auto p = entry.path();
      if (entry.is_directory(ec)) {
        if (it.depth() >= maxDepth || isIgnoredDirectoryName(p.filename().string())) {
          it.disable_recursion_pending();
        }
      } else if (entry.is_regular_file(ec) && ImageCollection::isSupportedImagePath(p)) {
        std::error_code canonEc;
        const auto canonFile = std::filesystem::weakly_canonical(p, canonEc);
        const auto& finalPath = canonEc ? p : canonFile;
        const std::string pStr = finalPath.string();
        if (seen.insert(pStr).second) {
          PhotoRecord rec;
          rec.path = finalPath;
          rec.pathStr = pStr;
          rec.name = finalPath.filename().string();
          rec.folderPath = canonicalFolderKey(finalPath.parent_path());
          rec.folderName = std::filesystem::path(rec.folderPath).filename().string();
          std::string ext = finalPath.extension().string();
          if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
          rec.extLower = toLowerAscii(ext);

          std::error_code sec;
          rec.sizeBytes = entry.file_size(sec);
          const auto ft = entry.last_write_time(sec);
          const std::int64_t mtimeEpoch = sec ? 0 : fileTimeToEpochSec(ft);
          std::optional<std::int64_t> exifEpoch;
          if (mayHaveExifDate(rec.extLower)) {
            exifEpoch = ImageCollection::extractDateTakenEpoch(finalPath);
          }
          rec.modifiedEpochSec = exifEpoch.value_or(mtimeEpoch);
          epochToLocalYmd(rec.modifiedEpochSec, rec.year, rec.month, rec.day);
          rec.isScreenshot = isScreenshotPath(finalPath);
          rec.isFavorite = favorites.count(pStr) > 0;
          out.push_back(std::move(rec));
        }
      }
      it.increment(ec);
    }
  }

  std::sort(out.begin(), out.end(), [](const PhotoRecord& a, const PhotoRecord& b) {
    if (a.modifiedEpochSec != b.modifiedEpochSec) return a.modifiedEpochSec > b.modifiedEpochSec;
    return ImageCollection::naturalLess(a.name, b.name);
  });
  return out;
}

void PhotoLibrary::setScannedPhotos(std::vector<PhotoRecord> photos) {
  m_photos = std::move(photos);
  syncFavoriteFlags();
}

std::size_t PhotoLibrary::favoritesCount() const noexcept {
  std::size_t n = 0;
  for (const auto& p : m_photos) if (p.isFavorite) ++n;
  return n;
}

std::size_t PhotoLibrary::screenshotsCount() const noexcept {
  std::size_t n = 0;
  for (const auto& p : m_photos) if (p.isScreenshot) ++n;
  return n;
}

std::size_t PhotoLibrary::recentCount(std::int64_t nowEpochSec) const noexcept {
  if (nowEpochSec <= 0) nowEpochSec = currentEpochSec();
  const std::int64_t cutoff = nowEpochSec - 30LL * 86400LL;
  std::size_t n = 0;
  for (const auto& p : m_photos) if (p.modifiedEpochSec >= cutoff) ++n;
  return n;
}

std::vector<PhotoRecord> PhotoLibrary::filter(LibrarySection section,
                                              std::string_view folderOrAlbumKey,
                                              std::string_view searchQuery,
                                              std::int64_t nowEpochSec) const {
  if (nowEpochSec <= 0) nowEpochSec = currentEpochSec();
  const std::int64_t recentCutoff = nowEpochSec - 30LL * 86400LL;
  const std::string qLower = toLowerAscii(searchQuery);

  std::unordered_set<std::string> albumSet;
  if (section == LibrarySection::Album) {
    for (const auto& alb : m_albums) {
      if (alb.id == folderOrAlbumKey) {
        for (const auto& p : alb.paths) albumSet.insert(p);
        break;
      }
    }
  }

  std::string folderPrefix;
  if (section == LibrarySection::Folder) {
    folderPrefix = canonicalFolderKey(folderOrAlbumKey);
  }

  std::vector<PhotoRecord> out;
  out.reserve(m_photos.size());
  for (const auto& rec : m_photos) {
    bool keep = true;
    switch (section) {
      case LibrarySection::AllPhotos:
        keep = true;
        break;
      case LibrarySection::Favorites:
        keep = rec.isFavorite;
        break;
      case LibrarySection::Screenshots:
        keep = rec.isScreenshot;
        break;
      case LibrarySection::Recent:
        keep = (rec.modifiedEpochSec >= recentCutoff);
        break;
      case LibrarySection::Folder: {
        if (folderPrefix.empty()) {
          keep = false;
        } else {
          keep = (rec.folderPath == folderPrefix) ||
                 (rec.folderPath.size() > folderPrefix.size() &&
                  rec.folderPath.rfind(folderPrefix, 0) == 0 &&
                  rec.folderPath[folderPrefix.size()] == '/');
        }
        break;
      }
      case LibrarySection::Album:
        keep = albumSet.count(rec.pathStr) > 0;
        break;
    }
    if (!keep) continue;

    if (!qLower.empty()) {
      const std::string dateLabel = formatDateLabel(rec.year, rec.month, rec.day, nowEpochSec);
      const bool hit = containsCaseInsensitive(rec.name, qLower) ||
                       containsCaseInsensitive(rec.folderName, qLower) ||
                       containsCaseInsensitive(rec.extLower, qLower) ||
                       containsCaseInsensitive(dateLabel, qLower);
      if (!hit) continue;
    }

    out.push_back(rec);
  }
  return out;
}

std::vector<DateGroup> PhotoLibrary::groupByDate(const std::vector<PhotoRecord>& items,
                                                 std::int64_t nowEpochSec) {
  if (nowEpochSec <= 0) nowEpochSec = currentEpochSec();
  std::vector<DateGroup> groups;
  std::unordered_map<std::string, std::size_t> keyToGroup;

  for (std::size_t i = 0; i < items.size(); ++i) {
    const auto& r = items[i];
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", r.year, r.month, r.day);
    const std::string key(buf);
    auto it = keyToGroup.find(key);
    if (it == keyToGroup.end()) {
      keyToGroup.emplace(key, groups.size());
      DateGroup g;
      g.key = key;
      g.label = formatDateLabel(r.year, r.month, r.day, nowEpochSec);
      g.indices.push_back(i);
      groups.push_back(std::move(g));
    } else {
      groups[it->second].indices.push_back(i);
    }
  }
  return groups;
}

bool PhotoLibrary::isFavorite(const std::string& pathStr) const {
  return m_favorites.count(pathStr) > 0;
}

bool PhotoLibrary::toggleFavorite(const std::string& pathStr) {
  const bool nowFav = !isFavorite(pathStr);
  setFavorite(pathStr, nowFav);
  return nowFav;
}

void PhotoLibrary::setFavorite(const std::string& pathStr, bool fav) {
  if (fav) m_favorites.insert(pathStr);
  else m_favorites.erase(pathStr);
  for (auto& p : m_photos) {
    if (p.pathStr == pathStr) p.isFavorite = fav;
  }
}

std::string PhotoLibrary::createAlbum(const std::string& name) {
  if (name.empty()) return {};
  PhotoAlbum alb;
  alb.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
  alb.name = name;
  m_albums.push_back(alb);
  return alb.id;
}

bool PhotoLibrary::deleteAlbum(const std::string& albumId) {
  const auto it = std::find_if(m_albums.begin(), m_albums.end(),
                               [&](const PhotoAlbum& a) { return a.id == albumId; });
  if (it == m_albums.end()) return false;
  m_albums.erase(it);
  return true;
}

bool PhotoLibrary::addToAlbum(const std::string& albumId, const std::vector<std::string>& paths) {
  for (auto& alb : m_albums) {
    if (alb.id == albumId) {
      for (const auto& p : paths) {
        if (!p.empty() && std::find(alb.paths.begin(), alb.paths.end(), p) == alb.paths.end()) {
          alb.paths.push_back(p);
        }
      }
      return true;
    }
  }
  return false;
}

bool PhotoLibrary::removeFromAlbum(const std::string& albumId, const std::vector<std::string>& paths) {
  for (auto& alb : m_albums) {
    if (alb.id == albumId) {
      alb.paths.erase(
          std::remove_if(alb.paths.begin(), alb.paths.end(),
                         [&](const std::string& s) {
                           return std::find(paths.begin(), paths.end(), s) != paths.end();
                         }),
          alb.paths.end());
      return true;
    }
  }
  return false;
}

std::size_t PhotoLibrary::albumPhotoCount(const std::string& albumId) const {
  for (const auto& alb : m_albums) {
    if (alb.id != albumId) continue;
    std::unordered_set<std::string> set(alb.paths.begin(), alb.paths.end());
    std::size_t n = 0;
    for (const auto& p : m_photos) if (set.count(p.pathStr) > 0) ++n;
    return n;
  }
  return 0;
}

bool PhotoLibrary::addWatchedFolder(const std::filesystem::path& dir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) return false;
  const std::string s = canonicalFolderKey(dir);
  if (s.empty() || std::find(m_watchedFolders.begin(), m_watchedFolders.end(), s) != m_watchedFolders.end()) {
    return false;
  }
  m_watchedFolders.push_back(s);
  return true;
}

bool PhotoLibrary::removeWatchedFolder(const std::string& dirStr) {
  const std::string key = canonicalFolderKey(dirStr);
  const auto it = std::find_if(m_watchedFolders.begin(), m_watchedFolders.end(),
                               [&](const std::string& w) {
                                 return w == dirStr || (!key.empty() && canonicalFolderKey(w) == key);
                               });
  if (it == m_watchedFolders.end()) return false;
  m_watchedFolders.erase(it);
  return true;
}

std::vector<FolderEntry> PhotoLibrary::sidebarFolders() const {
  std::vector<FolderEntry> out;
  std::unordered_set<std::string> seen;

  auto countUnder = [&](const std::string& dir) {
    std::size_t n = 0;
    for (const auto& p : m_photos) {
      if (p.folderPath == dir ||
          (p.folderPath.size() > dir.size() && p.folderPath.rfind(dir, 0) == 0 && p.folderPath[dir.size()] == '/')) {
        ++n;
      }
    }
    return n;
  };

  for (const auto& rawWf : m_watchedFolders) {
    const std::string wf = canonicalFolderKey(rawWf);
    if (wf.empty() || !seen.insert(wf).second) continue;
    FolderEntry fe;
    fe.path = wf;
    fe.name = std::filesystem::path(wf).filename().string();
    if (fe.name.empty()) fe.name = wf;
    fe.count = countUnder(wf);
    fe.isDefault = true;
    out.push_back(std::move(fe));
  }

  // Also promote Wallpapers if present inside ~/Pictures
  const QString pics = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  if (!pics.isEmpty()) {
    const std::filesystem::path wp = std::filesystem::path(pics.toStdString()) / "Wallpapers";
    std::error_code ec;
    if (std::filesystem::is_directory(wp, ec)) {
      const std::string wpStr = canonicalFolderKey(wp);
      if (!wpStr.empty() && seen.insert(wpStr).second) {
        const std::size_t c = countUnder(wpStr);
        if (c > 0) {
          out.push_back(FolderEntry{wpStr, "Wallpapers", c, true});
        }
      }
    }
  }
  return out;
}

void PhotoLibrary::removePhotoPath(const std::string& pathStr) {
  m_photos.erase(
      std::remove_if(m_photos.begin(), m_photos.end(),
                     [&](const PhotoRecord& r) { return r.pathStr == pathStr; }),
      m_photos.end());
  m_favorites.erase(pathStr);
  for (auto& alb : m_albums) {
    alb.paths.erase(std::remove(alb.paths.begin(), alb.paths.end(), pathStr), alb.paths.end());
  }
}

void PhotoLibrary::syncFavoriteFlags() {
  for (auto& p : m_photos) {
    p.isFavorite = m_favorites.count(p.pathStr) > 0;
  }
}

} // namespace lerp::viewer
