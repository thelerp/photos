#pragma once

#include "GlycinDecoder.hpp"
#include "ImageCore.h"
#include "PhotoLibrary.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace lerpos::viewer::ui {

inline constexpr int kMaxGpuTextureEdge = 8192;
inline constexpr int kMaxVectorRasterEdge = 4096;

// Applies rotation/flip while guaranteeing GPU-ready premultiplied/opaque format & texture cap.
[[nodiscard]] QImage applyImageTransform(const QImage& src,
                                         const lerpos::viewer::TransformState& tr,
                                         int maxEdge = kMaxGpuTextureEdge);

// Decoded Image Cache Entry (LRU + Streaming Animation + EXIF + Histogram)
struct DecodedEntry {
  QString path;
  QImage image; // Always Format_ARGB32_Premultiplied or Format_RGB32 (opaque), <= kMaxGpuTextureEdge
  QSize origSize;
  QString format;
  QString colorSpaceName;
  bool isFullRes = false;
  bool isVector = false;
  bool isAnimated = false;
  bool hasAlpha = false;
  int firstFrameDelayMs = 0;
  lerpos::viewer::ImageMetadata exif;
  lerpos::viewer::HistogramData histogram;
  // Streaming Glycin animation session (only attached to active decode, never held idle in LRU cache)
  std::shared_ptr<GlycinAnimationSession> animSession;
  // Bounded fallback animation frames (only for rare non-Glycin animated formats, <= 32 MiB)
  std::vector<QImage> fallbackAnimFrames;
  std::vector<int> fallbackAnimDelaysMs;
  std::size_t approxBytes = 0;
};

struct SaveJob {
  QString origPath;
  QString targetPath;
  lerpos::viewer::TransformState transform;
  QImage fallbackImg;
};

struct AnimFrameResult {
  QImage frame;
  int delayMs = 0;
  bool reachedEnd = false;
  std::shared_ptr<GlycinAnimationSession> session;
};

[[nodiscard]] DecodedEntry decodeImageFromDisk(const QString& pathStr,
                                               int maxEdge,
                                               bool wantFullRes,
                                               bool keepAnimSession = true);

// Dual-Lane Asynchronous Decode / Scan / Prefetch / Animation Pipeline
// Lane 1 (Active): Lightbox decode, SVG crisp zoom re-raster, streaming animation, quick folder scan.
// Lane 2 (Background): Recursive library scan, ±1 neighbor prefetch, save-to-disk.
// Slow RAW prefetch or full library scans NEVER head-of-line block active Lightbox image opening.
class ImageDecodePipeline final {
public:
  struct Callbacks {
    std::function<void(std::function<void()>)> postToUi;
    std::function<void(lerpos::viewer::ImageCollection)> onScanDone;
    std::function<void(std::vector<lerpos::viewer::PhotoRecord>)> onLibraryScanDone;
    std::function<void(std::shared_ptr<DecodedEntry>, std::uint64_t gen, bool resetView)> onDecodeDone;
    std::function<void(QImage, std::uint64_t gen)> onVectorRerasterDone;
    std::function<void(AnimFrameResult, std::uint64_t animGen)> onAnimFrameDone;
    std::function<void(bool ok, QString targetPath)> onSaveDone;
  };

  ImageDecodePipeline();
  ~ImageDecodePipeline();

  ImageDecodePipeline(const ImageDecodePipeline&) = delete;
  ImageDecodePipeline& operator=(const ImageDecodePipeline&) = delete;

  void start(Callbacks callbacks);
  void stop();

  // Active Lane
  void enqueueScan(std::vector<std::filesystem::path> paths);
  void enqueueDecode(const QString& path, int maxEdge, bool wantFullRes, std::uint64_t gen);
  void enqueueVectorReraster(const QString& path,
                             int targetW,
                             int targetH,
                             lerpos::viewer::TransformState transform,
                             std::uint64_t gen);
  void enqueueAnimFrame(std::shared_ptr<GlycinAnimationSession> session,
                        const QString& path,
                        lerpos::viewer::TransformState transform,
                        bool loop,
                        std::uint64_t animGen);
  void cancelPendingAnimFrames();

  // Background Lane
  void enqueueLibraryScan(std::vector<std::filesystem::path> roots,
                          std::unordered_set<std::string> favs);
  void enqueuePrefetch(std::vector<QString> paths, int maxEdge);
  void enqueueSave(SaveJob job);

  [[nodiscard]] std::shared_ptr<DecodedEntry> tryGetCached(const QString& path, bool requireFullRes);
  void invalidateCache(const QString& path);

private:
  struct State;
  std::shared_ptr<State> m_state;
  std::thread m_activeThread;
  std::thread m_bgThread;
};

} // namespace lerpos::viewer::ui
