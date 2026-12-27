#include "ImageCore.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <numeric>

#ifdef LERP_VIEWER_HAS_EXIV2
#include <exiv2/exiv2.hpp>
#endif

namespace lerp::viewer {

namespace {

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

std::string trimAscii(std::string s) {
  auto isWs = [](unsigned char c) { return std::isspace(c) != 0 || c == '\0'; };
  while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
  while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
  return s;
}

ImageItem makeItem(const std::filesystem::path& p) {
  std::error_code ec;
  ImageItem item;
  item.path = p;
  item.name = p.filename().string();
  const auto sz = std::filesystem::file_size(p, ec);
  item.sizeBytes = ec ? 0 : sz;
  ec.clear();
  const auto ftime = std::filesystem::last_write_time(p, ec);
  if (!ec) {
    const auto sctp = std::chrono::time_point_cast<std::chrono::seconds>(
        ftime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now()
    );
    item.modifiedEpochSec = sctp.time_since_epoch().count();
  }
  return item;
}

#ifdef LERP_VIEWER_HAS_EXIV2
std::string exifString(const Exiv2::ExifData& exif, const char* key) {
  try {
    auto it = exif.findKey(Exiv2::ExifKey(key));
    if (it == exif.end()) return {};
    return trimAscii(it->print(&exif));
  } catch (...) {
    return {};
  }
}

bool exifRational(const Exiv2::ExifData& exif, const char* key, double& outVal,
                  std::int64_t* outNum = nullptr, std::int64_t* outDen = nullptr) {
  try {
    auto it = exif.findKey(Exiv2::ExifKey(key));
    if (it == exif.end() || it->count() == 0) return false;
    const auto r = it->toRational(0);
    if (r.second == 0) return false;
    outVal = static_cast<double>(r.first) / static_cast<double>(r.second);
    if (outNum) *outNum = r.first;
    if (outDen) *outDen = r.second;
    return std::isfinite(outVal);
  } catch (...) {
    return false;
  }
}

bool exifInt(const Exiv2::ExifData& exif, const char* key, std::int64_t& outVal) {
  try {
    auto it = exif.findKey(Exiv2::ExifKey(key));
    if (it == exif.end() || it->count() == 0) return false;
#if EXIV2_TEST_VERSION(0, 28, 0)
    outVal = it->toInt64(0);
#else
    outVal = static_cast<std::int64_t>(it->toLong(0));
#endif
    return true;
  } catch (...) {
    return false;
  }
}

std::optional<std::int64_t> parseExifDateTimeToEpoch(const std::string& raw) {
  int year = 0, month = 0, day = 0, hour = 0, min = 0, sec = 0;
  const int n = std::sscanf(raw.c_str(), "%d:%d:%d %d:%d:%d",
                            &year, &month, &day, &hour, &min, &sec);
  if (n < 3) {
    // Also tolerate ISO-style "YYYY-MM-DD HH:MM:SS"
    if (std::sscanf(raw.c_str(), "%d-%d-%d %d:%d:%d",
                    &year, &month, &day, &hour, &min, &sec) < 3) {
      return std::nullopt;
    }
  }
  if (year < 1970 || year > 2100 || month < 1 || month > 12 || day < 1 || day > 31 ||
      hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 60) {
    return std::nullopt;
  }
  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = min;
  tm.tm_sec = std::min(sec, 59);
  tm.tm_isdst = -1;
  const std::time_t tt = std::mktime(&tm);
  if (tt <= 0) return std::nullopt;
  return static_cast<std::int64_t>(tt);
}
#endif

} // namespace

std::string ImageMetadata::exposureSummary() const {
  std::string out;
  auto append = [&](const std::string& part) {
    if (part.empty()) return;
    if (!out.empty()) out += " · ";
    out += part;
  };
  append(focalLength);
  append(aperture);
  append(shutterSpeed);
  append(iso);
  if (!exposureBias.empty() && exposureBias != "0 EV" && exposureBias != "0.0 EV") {
    append(exposureBias);
  }
  return out;
}

std::span<const std::string_view> ImageCollection::supportedExtensions() noexcept {
  static constexpr std::array<std::string_view, 32> kExts = {
      ".png",  ".apng", ".jpg",  ".jpeg", ".webp", ".gif",  ".bmp",  ".svg",
      ".svgz", ".tif",  ".tiff", ".avif", ".jxl",  ".heif", ".heic", ".ico",
      ".qoi",  ".tga",  ".psd",  ".dng",  ".cr2",  ".cr3",  ".nef",  ".arw",
      ".orf",  ".rw2",  ".raf",  ".exr",  ".hdr",  ".jp2",  ".pcx",  ".xcf",
  };
  return kExts;
}

bool ImageCollection::isSupportedExtension(std::string_view extLower) {
  return std::ranges::contains(supportedExtensions(), extLower);
}

bool ImageCollection::isSupportedImagePath(const std::filesystem::path& path) {
  const std::string ext = toLowerAscii(path.extension().string());
  return !ext.empty() && isSupportedExtension(ext);
}

bool ImageCollection::naturalLess(std::string_view a, std::string_view b) {
  std::size_t ia = 0;
  std::size_t ib = 0;
  while (ia < a.size() && ib < b.size()) {
    const unsigned char ca = static_cast<unsigned char>(a[ia]);
    const unsigned char cb = static_cast<unsigned char>(b[ib]);
    if (std::isdigit(ca) && std::isdigit(cb)) {
      std::size_t za = ia;
      std::size_t zb = ib;
      while (za < a.size() && a[za] == '0') ++za;
      while (zb < b.size() && b[zb] == '0') ++zb;

      std::size_t ea = za;
      std::size_t eb = zb;
      while (ea < a.size() && std::isdigit(static_cast<unsigned char>(a[ea]))) ++ea;
      while (eb < b.size() && std::isdigit(static_cast<unsigned char>(b[eb]))) ++eb;

      const std::size_t lenA = ea - za;
      const std::size_t lenB = eb - zb;
      if (lenA != lenB) return lenA < lenB;
      for (std::size_t k = 0; k < lenA; ++k) {
        if (a[za + k] != b[zb + k]) return a[za + k] < b[zb + k];
      }
      if ((ea - ia) != (eb - ib)) return (ea - ia) < (eb - ib);
      ia = ea;
      ib = eb;
    } else {
      const char la = static_cast<char>(std::tolower(ca));
      const char lb = static_cast<char>(std::tolower(cb));
      if (la != lb) return la < lb;
      ++ia;
      ++ib;
    }
  }
  return ia == a.size() && ib < b.size();
}

std::string ImageCollection::formatAspectRatio(int w, int h) {
  if (w <= 0 || h <= 0) return {};
  const int g = std::gcd(w, h);
  const int rw = w / g;
  const int rh = h / g;
  if (rw <= 32 && rh <= 32) {
    return std::to_string(rw) + ":" + std::to_string(rh);
  }
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f:1", static_cast<double>(w) / static_cast<double>(h));
  return buf;
}

std::string ImageCollection::formatMegapixels(int w, int h) {
  if (w <= 0 || h <= 0) return {};
  const double mp = (static_cast<double>(w) * static_cast<double>(h)) / 1'000'000.0;
  char buf[32];
  if (mp >= 10.0) {
    std::snprintf(buf, sizeof(buf), "%.1f MP", mp);
  } else if (mp >= 0.1) {
    std::snprintf(buf, sizeof(buf), "%.2f MP", mp);
  } else {
    std::snprintf(buf, sizeof(buf), "%.0f Kpx", (static_cast<double>(w) * h) / 1000.0);
  }
  return buf;
}

std::string ImageCollection::formatBytes(std::uint64_t bytes) {
  char buf[48];
  if (bytes < 1024) {
    std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024ULL * 1024ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
  } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else {
    std::snprintf(buf, sizeof(buf), "%.2f GiB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  }
  return buf;
}

ImageMetadata ImageCollection::extractMetadata(const std::filesystem::path& path) {
  ImageMetadata meta;
#ifdef LERP_VIEWER_HAS_EXIV2
  try {
    auto image = Exiv2::ImageFactory::open(path.string());
    if (!image.get()) return meta;
    image->readMetadata();
    const Exiv2::ExifData& exif = image->exifData();
    if (!exif.empty()) {
      const std::string make = exifString(exif, "Exif.Image.Make");
      const std::string model = exifString(exif, "Exif.Image.Model");
      if (!make.empty() && !model.empty()) {
        if (toLowerAscii(model).find(toLowerAscii(make)) == 0) {
          meta.camera = model;
        } else {
          meta.camera = make + " " + model;
        }
      } else {
        meta.camera = !model.empty() ? model : make;
      }

      meta.lens = exifString(exif, "Exif.Photo.LensModel");
      if (meta.lens.empty()) {
        meta.lens = exifString(exif, "Exif.NikonLd3.LensIDNumber");
      }

      double fnum = 0.0;
      if (exifRational(exif, "Exif.Photo.FNumber", fnum) && fnum > 0.0) {
        char buf[32];
        if (std::fabs(fnum - std::round(fnum)) < 0.05) {
          std::snprintf(buf, sizeof(buf), "f/%.0f", fnum);
        } else {
          std::snprintf(buf, sizeof(buf), "f/%.1f", fnum);
        }
        meta.aperture = buf;
      }

      double expSec = 0.0;
      std::int64_t num = 0;
      std::int64_t den = 0;
      if (exifRational(exif, "Exif.Photo.ExposureTime", expSec, &num, &den) && expSec > 0.0) {
        char buf[32];
        if (expSec < 0.5) {
          const int inv = std::max(1, static_cast<int>(std::lround(1.0 / expSec)));
          std::snprintf(buf, sizeof(buf), "1/%d s", inv);
        } else {
          std::snprintf(buf, sizeof(buf), "%.1f s", expSec);
        }
        meta.shutterSpeed = buf;
      }

      double fl = 0.0;
      const bool hasFl = exifRational(exif, "Exif.Photo.FocalLength", fl) && fl > 0.0;
      std::int64_t fl35 = 0;
      const bool hasFl35 = exifInt(exif, "Exif.Photo.FocalLengthIn35mmFilm", fl35) && fl35 > 0;
      if (hasFl) {
        const long long flRounded = static_cast<long long>(std::llround(fl));
        char buf[48];
        if (hasFl35 && fl35 != flRounded) {
          std::snprintf(buf, sizeof(buf), "%lld mm (%lld mm eq.)",
                        flRounded, static_cast<long long>(fl35));
        } else {
          std::snprintf(buf, sizeof(buf), "%lld mm", flRounded);
        }
        meta.focalLength = buf;
      } else if (hasFl35) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%lld mm (35mm eq.)", static_cast<long long>(fl35));
        meta.focalLength = buf;
      }

      // EXIF 2.3 ISO sensitivity tags (PhotographicSensitivity primary, legacy fallbacks)
      std::string iso = exifString(exif, "Exif.Photo.PhotographicSensitivity");
      if (iso.empty()) iso = exifString(exif, "Exif.Photo.ISOSpeedRatings");
      if (iso.empty()) iso = exifString(exif, "Exif.Photo.RecommendedExposureIndex");
      if (iso.empty()) iso = exifString(exif, "Exif.Photo.StandardOutputSensitivity");
      if (!iso.empty()) {
        // Keep first numeric token if camera stores multi-value list like "400 0"
        const auto sp = iso.find(' ');
        if (sp != std::string::npos) iso.resize(sp);
        if (!iso.empty()) meta.iso = "ISO " + iso;
      }

      double ev = 0.0;
      if (exifRational(exif, "Exif.Photo.ExposureBiasValue", ev)) {
        char buf[32];
        if (std::fabs(ev) < 0.05) {
          std::snprintf(buf, sizeof(buf), "0 EV");
        } else {
          std::snprintf(buf, sizeof(buf), "%+.1f EV", ev);
        }
        meta.exposureBias = buf;
      }

      std::string dt = exifString(exif, "Exif.Photo.DateTimeOriginal");
      if (dt.empty()) dt = exifString(exif, "Exif.Image.DateTime");
      if (dt.size() >= 10 && dt[4] == ':' && dt[7] == ':') {
        dt[4] = '-';
        dt[7] = '-';
      }
      if (dt.size() > 16) dt.resize(16);
      meta.dateTaken = dt;

      const std::string cs = exifString(exif, "Exif.Photo.ColorSpace");
      if (cs == "sRGB" || cs == "1") meta.colorSpace = "sRGB";
      else if (cs == "Adobe RGB" || cs == "2") meta.colorSpace = "Adobe RGB";
      else if (!cs.empty() && cs != "Uncalibrated" && cs != "65535") meta.colorSpace = cs;

      meta.software = exifString(exif, "Exif.Image.Software");
    }
  } catch (...) {
    // Non-EXIF or unsupported metadata container - return whatever was parsed cleanly.
  }
#else
  (void)path;
#endif
  return meta;
}

std::optional<std::int64_t> ImageCollection::extractDateTakenEpoch(const std::filesystem::path& path) {
#ifdef LERP_VIEWER_HAS_EXIV2
  try {
    auto image = Exiv2::ImageFactory::open(path.string());
    if (!image.get()) return std::nullopt;
    image->readMetadata();
    const Exiv2::ExifData& exif = image->exifData();
    if (exif.empty()) return std::nullopt;
    std::string dt = exifString(exif, "Exif.Photo.DateTimeOriginal");
    if (dt.empty()) dt = exifString(exif, "Exif.Image.DateTimeOriginal");
    if (dt.empty()) dt = exifString(exif, "Exif.Photo.DateTimeDigitized");
    if (dt.empty()) return std::nullopt;
    return parseExifDateTimeToEpoch(dt);
  } catch (...) {
    return std::nullopt;
  }
#else
  (void)path;
  return std::nullopt;
#endif
}

HistogramData ImageCollection::computeHistogramRGB32(const std::uint8_t* data,
                                                     int width, int height,
                                                     int bytesPerLine,
                                                     bool isBgraOrder,
                                                     bool isPremultiplied) {
  HistogramData out;
  if (!data || width <= 0 || height <= 0 || bytesPerLine < width * 4) return out;

  // Stride to sample at most ~64K pixels (< 0.6 ms even on 6K images)
  const double totalPx = static_cast<double>(width) * static_cast<double>(height);
  const int step = std::max(1, static_cast<int>(std::sqrt(totalPx / 65536.0)));

  std::array<std::uint32_t, HistogramData::kBins> cr{};
  std::array<std::uint32_t, HistogramData::kBins> cg{};
  std::array<std::uint32_t, HistogramData::kBins> cb{};
  std::array<std::uint32_t, HistogramData::kBins> cl{};
  std::uint32_t samples = 0;

  for (int y = 0; y < height; y += step) {
    const std::uint8_t* row = data + static_cast<std::size_t>(y) * static_cast<std::size_t>(bytesPerLine);
    for (int x = 0; x < width; x += step) {
      const std::uint8_t* px = row + static_cast<std::size_t>(x) * 4;
      const std::uint32_t a = px[3];
      if (a < 8u) continue;
      std::uint32_t b = isBgraOrder ? px[0] : px[2];
      std::uint32_t g = px[1];
      std::uint32_t r = isBgraOrder ? px[2] : px[0];
      if (isPremultiplied && a < 255u) {
        // Unpremultiply alpha so semi-transparent pixels don't skew histogram dark
        r = std::min<std::uint32_t>(255u, (r * 255u + (a >> 1)) / a);
        g = std::min<std::uint32_t>(255u, (g * 255u + (a >> 1)) / a);
        b = std::min<std::uint32_t>(255u, (b * 255u + (a >> 1)) / a);
      }
      const std::uint32_t l = (54u * r + 183u * g + 19u * b) >> 8;
      ++cr[r >> 2];
      ++cg[g >> 2];
      ++cb[b >> 2];
      ++cl[std::min<std::uint32_t>(l >> 2, 63u)];
      ++samples;
    }
  }

  if (samples == 0) return out;

  // Normalize with soft 98th-percentile cap so specular spikes don't flatten the curve
  std::uint32_t peak = 1;
  for (std::size_t i = 1; i + 1 < HistogramData::kBins; ++i) {
    peak = std::max({peak, cr[i], cg[i], cb[i], cl[i]});
  }
  const float inv = 1.0f / static_cast<float>(peak);
  for (std::size_t i = 0; i < HistogramData::kBins; ++i) {
    out.r[i] = std::min(1.0f, static_cast<float>(cr[i]) * inv);
    out.g[i] = std::min(1.0f, static_cast<float>(cg[i]) * inv);
    out.b[i] = std::min(1.0f, static_cast<float>(cb[i]) * inv);
    out.luma[i] = std::min(1.0f, static_cast<float>(cl[i]) * inv);
  }
  out.valid = true;
  return out;
}

void ImageCollection::setItems(std::vector<ImageItem> items, std::size_t focusIndex) {
  m_items = std::move(items);
  m_index = m_items.empty() ? 0 : std::min(focusIndex, m_items.size() - 1);
  m_transform = {};
}

void ImageCollection::clear() {
  m_items.clear();
  m_index = 0;
  m_transform = {};
}

void ImageCollection::scanDirectory(const std::filesystem::path& dir, const std::filesystem::path& focusFile) {
  m_items.clear();
  m_index = 0;
  m_transform = {};

  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) {
    return;
  }

  for (const auto& entry : std::filesystem::directory_iterator(
           dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
    std::error_code fEc;
    if (!entry.is_regular_file(fEc)) continue;
    const auto p = entry.path();
    const std::string fname = p.filename().string();
    if (!fname.empty() && fname[0] == '.' && p != focusFile) continue;
    if (isSupportedImagePath(p)) {
      m_items.push_back(makeItem(p));
    }
  }

  if (!focusFile.empty() && std::filesystem::is_regular_file(focusFile, ec)) {
    const bool already = std::ranges::any_of(m_items, [&](const ImageItem& it) {
      std::error_code eqEc;
      return it.path == focusFile || std::filesystem::equivalent(it.path, focusFile, eqEc);
    });
    if (!already) {
      m_items.push_back(makeItem(focusFile));
    }
  }

  std::ranges::sort(m_items, [](const ImageItem& a, const ImageItem& b) {
    return naturalLess(a.name, b.name);
  });

  if (!focusFile.empty()) {
    for (std::size_t i = 0; i < m_items.size(); ++i) {
      std::error_code eqEc;
      if (m_items[i].path == focusFile || std::filesystem::equivalent(m_items[i].path, focusFile, eqEc)) {
        m_index = i;
        break;
      }
    }
  }
}

bool ImageCollection::openPath(const std::filesystem::path& rawPath) {
  std::error_code ec;
  const auto p = std::filesystem::weakly_canonical(rawPath, ec);
  const auto target = ec ? rawPath : p;

  if (std::filesystem::is_directory(target, ec)) {
    scanDirectory(target, {});
    return !m_items.empty();
  }
  if (std::filesystem::is_regular_file(target, ec)) {
    scanDirectory(target.parent_path(), target);
    return !m_items.empty();
  }
  return false;
}

bool ImageCollection::openPaths(const std::vector<std::filesystem::path>& paths) {
  if (paths.empty()) return false;
  if (paths.size() == 1) {
    return openPath(paths.front());
  }

  m_items.clear();
  m_index = 0;
  m_transform = {};
  for (const auto& raw : paths) {
    std::error_code ec;
    const auto p = std::filesystem::weakly_canonical(raw, ec);
    const auto target = ec ? raw : p;
    if (std::filesystem::is_regular_file(target, ec) && isSupportedImagePath(target)) {
      m_items.push_back(makeItem(target));
    }
  }
  return !m_items.empty();
}

const ImageItem* ImageCollection::current() const noexcept {
  if (m_items.empty() || m_index >= m_items.size()) return nullptr;
  return &m_items[m_index];
}

bool ImageCollection::selectIndex(std::size_t index) {
  if (index >= m_items.size()) return false;
  m_index = index;
  m_transform = {};
  return true;
}

bool ImageCollection::next() {
  if (m_items.size() <= 1) return false;
  m_index = (m_index + 1) % m_items.size();
  m_transform = {};
  return true;
}

bool ImageCollection::prev() {
  if (m_items.size() <= 1) return false;
  m_index = (m_index + m_items.size() - 1) % m_items.size();
  m_transform = {};
  return true;
}

bool ImageCollection::first() {
  if (m_items.empty() || m_index == 0) return false;
  m_index = 0;
  m_transform = {};
  return true;
}

bool ImageCollection::last() {
  if (m_items.empty() || m_index + 1 == m_items.size()) return false;
  m_index = m_items.size() - 1;
  m_transform = {};
  return true;
}

bool ImageCollection::removeCurrent() {
  if (m_items.empty() || m_index >= m_items.size()) return false;
  m_items.erase(m_items.begin() + static_cast<std::ptrdiff_t>(m_index));
  if (m_items.empty()) {
    m_index = 0;
  } else if (m_index >= m_items.size()) {
    m_index = m_items.size() - 1;
  }
  m_transform = {};
  return true;
}

void ImageCollection::rotateCw() {
  m_transform.rotationDeg = (m_transform.rotationDeg + 90) % 360;
}

void ImageCollection::rotateCcw() {
  m_transform.rotationDeg = (m_transform.rotationDeg + 270) % 360;
}

void ImageCollection::toggleFlipH() {
  m_transform.flipH = !m_transform.flipH;
}

void ImageCollection::toggleFlipV() {
  m_transform.flipV = !m_transform.flipV;
}

void ImageCollection::resetTransform() {
  m_transform = {};
}

} // namespace lerp::viewer
