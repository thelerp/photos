#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include <memory>
#include <string>
#include <unordered_set>

namespace lerpos::viewer::ui {

class GlycinAnimationSession;

struct GlycinFrameData {
  QImage image;            // Always QImage::Format_ARGB32_Premultiplied when non-null
  int delayMs = 0;         // Frame display duration in ms (> 0 for animated images)
  bool reachedEnd = false; // True when loop == false and animation reached the last frame
  bool hasAlpha = false;
  QString colorSpaceName;
};

struct GlycinDecodeResult {
  bool ok = false;
  bool unsupportedFormat = false;
  bool usedUnsandboxedFallback = false;
  QImage image;            // Always QImage::Format_ARGB32_Premultiplied when ok
  QSize origSize;          // Natural dimensions (intrinsic SVG size or post-EXIF raster size)
  QString mimeType;
  QString formatLabel;     // Short display name ("PNG", "JPEG", "SVG", "APNG", "WEBP", etc.)
  QString colorSpaceName;  // Human-readable color profile ("sRGB", "Display P3", ICC name, etc.)
  bool isVector = false;
  bool isAnimated = false;
  bool hasAlpha = false;
  int firstFrameDelayMs = 0;
  std::shared_ptr<GlycinAnimationSession> animSession;
  QString errorMessage;
};

// Thread-safe streaming animation session backed by a live GlyImage handle.
// Callers decode frames on demand on a worker thread rather than buffering hundreds of frames in RAM.
class GlycinAnimationSession final {
public:
  struct Impl;
  explicit GlycinAnimationSession(std::unique_ptr<Impl> impl);
  ~GlycinAnimationSession();

  GlycinAnimationSession(const GlycinAnimationSession&) = delete;
  GlycinAnimationSession& operator=(const GlycinAnimationSession&) = delete;

  // Decodes the next animation frame (blocking; call on worker thread).
  [[nodiscard]] GlycinFrameData nextFrame(bool loop = true, int maxEdge = 0);
  [[nodiscard]] bool isValid() const noexcept;

private:
  std::unique_ptr<Impl> m_impl;
};

// Sandboxed image decoder powered by libglycin-2 (bwrap + seccomp + memfd).
// All GLib/Glycin headers are strictly isolated inside GlycinDecoder.cpp.
class GlycinDecoder final {
public:
  // Cached once via gly_loader_get_mime_types().
  [[nodiscard]] static const std::unordered_set<std::string>& supportedMimeTypes();
  [[nodiscard]] static bool supportsMimeType(const QString& mimeType);
  [[nodiscard]] static bool supportsFile(const QString& path);

  // Decodes an image file via libglycin-2.
  // - scaleWidth / scaleHeight: when > 0, requests scaled rasterization via GlyFrameRequest (for crisp SVG zoom).
  // - maxEdge: when > 0, smoothly caps decoded image dimensions to fit within maxEdge (e.g. GPU texture limit).
  // - keepAnimSession: when true and the image is animated (delay > 0), returns an open GlycinAnimationSession.
  [[nodiscard]] static GlycinDecodeResult decodeFile(const QString& path,
                                                     int scaleWidth = 0,
                                                     int scaleHeight = 0,
                                                     int maxEdge = 0,
                                                     bool keepAnimSession = true);

  // Opens a fresh streaming animation session positioned before frame 0 (first nextFrame() returns frame 0).
  [[nodiscard]] static std::shared_ptr<GlycinAnimationSession> openAnimationSession(const QString& path);

  [[nodiscard]] static QString formatLabelFromMime(const QString& mimeType,
                                                   const QString& fallbackExt = {});
};

} // namespace lerpos::viewer::ui
