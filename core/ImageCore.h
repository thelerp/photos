#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lerpos::viewer {

struct ImageItem {
  std::filesystem::path path;
  std::string name;
  std::uint64_t sizeBytes = 0;
  std::int64_t modifiedEpochSec = 0;
};

struct TransformState {
  int rotationDeg = 0; // 0, 90, 180, 270
  bool flipH = false;
  bool flipV = false;

  [[nodiscard]] bool isIdentity() const noexcept {
    return rotationDeg == 0 && !flipH && !flipV;
  }
};

struct ImageMetadata {
  std::string camera;
  std::string lens;
  std::string focalLength;
  std::string aperture;
  std::string shutterSpeed;
  std::string iso;
  std::string exposureBias;
  std::string dateTaken;
  std::string colorSpace;
  std::string software;

  [[nodiscard]] bool hasCameraInfo() const noexcept {
    return !camera.empty() || !lens.empty() || !aperture.empty() ||
           !shutterSpeed.empty() || !iso.empty() || !focalLength.empty() ||
           !exposureBias.empty();
  }

  [[nodiscard]] std::string exposureSummary() const;
};

struct HistogramData {
  static constexpr std::size_t kBins = 64;
  std::array<float, kBins> r{};
  std::array<float, kBins> g{};
  std::array<float, kBins> b{};
  std::array<float, kBins> luma{};
  bool valid = false;
};

class ImageCollection {
public:
  static std::span<const std::string_view> supportedExtensions() noexcept;
  static bool isSupportedExtension(std::string_view extLower);
  static bool isSupportedImagePath(const std::filesystem::path& path);
  static bool naturalLess(std::string_view a, std::string_view b);
  static std::string formatAspectRatio(int w, int h);
  static std::string formatMegapixels(int w, int h);
  static std::string formatBytes(std::uint64_t bytes);

  static ImageMetadata extractMetadata(const std::filesystem::path& path);
  static std::optional<std::int64_t> extractDateTakenEpoch(const std::filesystem::path& path);
  static HistogramData computeHistogramRGB32(const std::uint8_t* bgraOrArgb,
                                             int width, int height,
                                             int bytesPerLine,
                                             bool isBgraOrder = true,
                                             bool isPremultiplied = true);

  bool openPath(const std::filesystem::path& path);
  bool openPaths(const std::vector<std::filesystem::path>& paths);
  void setItems(std::vector<ImageItem> items, std::size_t focusIndex = 0);
  void clear();

  [[nodiscard]] bool empty() const noexcept { return m_items.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return m_items.size(); }
  [[nodiscard]] std::size_t currentIndex() const noexcept { return m_index; }
  [[nodiscard]] const std::vector<ImageItem>& items() const noexcept { return m_items; }
  [[nodiscard]] const ImageItem* current() const noexcept;

  bool selectIndex(std::size_t index);
  bool next();
  bool prev();
  bool first();
  bool last();
  bool removeCurrent();

  void rotateCw();
  void rotateCcw();
  void toggleFlipH();
  void toggleFlipV();
  void resetTransform();
  [[nodiscard]] const TransformState& transform() const noexcept { return m_transform; }

private:
  void scanDirectory(const std::filesystem::path& dir, const std::filesystem::path& focusFile);

  std::vector<ImageItem> m_items;
  std::size_t m_index = 0;
  TransformState m_transform;
};

} // namespace lerpos::viewer
