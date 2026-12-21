#include "GlycinDecoder.hpp"

#include <QByteArray>
#include <QColorSpace>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QMimeType>
#include <QtEndian>
#include <QtLogging>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

// Strictly isolate GLib/Glycin macros from Qt headers
#undef signals
#undef slots
#undef emit
#include <glycin.h>

namespace lerpos::viewer::ui {

namespace {

std::atomic<bool> g_useUnsandboxedFallback{false};

bool isSandboxFailureError(const GError* err) {
  if (!err || !err->message) return false;
  if (g_error_matches(err, GLY_LOADER_ERROR, GLY_LOADER_ERROR_UNKNOWN_IMAGE_FORMAT) ||
      g_error_matches(err, GLY_LOADER_ERROR, GLY_LOADER_ERROR_NO_MORE_FRAMES)) {
    return false;
  }
  const std::string msg(err->message);
  auto has = [&](const char* needle) {
    return msg.find(needle) != std::string::npos;
  };
  return has("bwrap") || has("sandbox") || has("Sandbox") ||
         has("namespace") || has("uid map") || has("uid_map") ||
         has("seccomp") || has("Operation not permitted") ||
         has("EPERM") || has("Permission denied");
}

GlyLoader* createConfiguredLoader(GFile* file, GlySandboxSelector selector) {
  GlyLoader* loader = gly_loader_new(file);
  if (!loader) return nullptr;
  gly_loader_set_sandbox_selector(loader, selector);
  gly_loader_set_accepted_memory_formats(
      loader,
      static_cast<GlyMemoryFormatSelection>(
          GLY_MEMORY_SELECTION_B8G8R8A8_PREMULTIPLIED |
          GLY_MEMORY_SELECTION_R8G8B8A8_PREMULTIPLIED));
  gly_loader_set_apply_transformations(loader, TRUE);
  gly_loader_set_color_convert_icc_srgb(loader, TRUE);
  return loader;
}

struct LoadedGlyImage {
  GlyImage* image = nullptr;
  bool usedUnsandboxedFallback = false;
  bool unsupportedFormat = false;
  QString errorMessage;
};

LoadedGlyImage loadGlyImageWithFallback(const QString& path) {
  LoadedGlyImage out;
  const QByteArray localPath = path.toUtf8();
  GFile* file = g_file_new_for_path(localPath.constData());
  if (!file) {
    out.errorMessage = QStringLiteral("Failed to construct GFile for path");
    return out;
  }

  const bool preferUnsandboxed = g_useUnsandboxedFallback.load(std::memory_order_acquire);
  const GlySandboxSelector initialSel =
      preferUnsandboxed ? GLY_SANDBOX_SELECTOR_NOT_SANDBOXED : GLY_SANDBOX_SELECTOR_AUTO;

  GlyLoader* loader = createConfiguredLoader(file, initialSel);
  if (!loader) {
    g_object_unref(file);
    out.errorMessage = QStringLiteral("Failed to allocate GlyLoader");
    return out;
  }

  GError* err = nullptr;
  out.image = gly_loader_load(loader, &err);
  out.usedUnsandboxedFallback = preferUnsandboxed;
  g_object_unref(loader);

  if (!out.image && err && !preferUnsandboxed && isSandboxFailureError(err)) {
    qWarning("GlycinDecoder: bwrap sandbox unavailable (%s); falling back to GLY_SANDBOX_SELECTOR_NOT_SANDBOXED",
             err->message ? err->message : "unknown error");
    g_useUnsandboxedFallback.store(true, std::memory_order_release);
    g_clear_error(&err);

    GlyLoader* fallbackLoader = createConfiguredLoader(file, GLY_SANDBOX_SELECTOR_NOT_SANDBOXED);
    if (fallbackLoader) {
      out.image = gly_loader_load(fallbackLoader, &err);
      out.usedUnsandboxedFallback = true;
      g_object_unref(fallbackLoader);
    }
  }

  g_object_unref(file);

  if (!out.image) {
    if (err) {
      out.unsupportedFormat =
          g_error_matches(err, GLY_LOADER_ERROR, GLY_LOADER_ERROR_UNKNOWN_IMAGE_FORMAT);
      if (err->message) out.errorMessage = QString::fromUtf8(err->message);
      g_clear_error(&err);
    } else {
      out.errorMessage = QStringLiteral("Glycin failed to load image");
    }
  }
  return out;
}

bool detectImageHasTransparency(const QImage& img) {
  if (img.isNull() || !img.hasAlphaChannel()) return false;
  if (img.format() != QImage::Format_ARGB32_Premultiplied &&
      img.format() != QImage::Format_ARGB32) {
    return true;
  }
  const int w = img.width();
  const int h = img.height();
  if (w <= 0 || h <= 0) return false;

  auto alphaAt = [&](int x, int y) -> std::uint8_t {
    const std::uint8_t* row = img.constScanLine(y);
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    return row[static_cast<std::size_t>(x) * 4 + 3];
#else
    return row[static_cast<std::size_t>(x) * 4 + 0];
#endif
  };

  // Fast corner check first (catches rounded-corner icons/UI assets immediately)
  if (alphaAt(0, 0) < 255 || alphaAt(w - 1, 0) < 255 ||
      alphaAt(0, h - 1) < 255 || alphaAt(w - 1, h - 1) < 255) {
    return true;
  }

  // Sample up to ~16K pixels across the frame
  const double total = static_cast<double>(w) * static_cast<double>(h);
  const int step = std::max(1, static_cast<int>(std::sqrt(total / 16384.0)));
  for (int y = 0; y < h; y += step) {
    const std::uint8_t* row = img.constScanLine(y);
    for (int x = 0; x < w; x += step) {
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
      if (row[static_cast<std::size_t>(x) * 4 + 3] < 255) return true;
#else
      if (row[static_cast<std::size_t>(x) * 4 + 0] < 255) return true;
#endif
    }
  }
  return false;
}

QString describeCicp(const GlyCicp& cicp, QColorSpace* outSdrColorSpace) {
  QString primName;
  QColorSpace::Primaries qtPrim = QColorSpace::Primaries::Custom;
  switch (cicp.color_primaries) {
    case 1:
      primName = QStringLiteral("BT.709");
      qtPrim = QColorSpace::Primaries::SRgb;
      break;
    case 9:
      primName = QStringLiteral("BT.2020");
      qtPrim = QColorSpace::Primaries::Bt2020;
      break;
    case 11:
      primName = QStringLiteral("DCI-P3");
      break;
    case 12:
      primName = QStringLiteral("Display P3");
      qtPrim = QColorSpace::Primaries::DciP3D65;
      break;
    default:
      primName = QStringLiteral("CICP (%1/%2)")
                     .arg(cicp.color_primaries)
                     .arg(cicp.transfer_characteristics);
      break;
  }

  QColorSpace::TransferFunction qtTf = QColorSpace::TransferFunction::Custom;
  QString suffix;
  switch (cicp.transfer_characteristics) {
    case 1:
      qtTf = QColorSpace::TransferFunction::Bt2020;
      break;
    case 8:
      qtTf = QColorSpace::TransferFunction::Linear;
      suffix = QStringLiteral(" Linear");
      break;
    case 13:
      qtTf = QColorSpace::TransferFunction::SRgb;
      if (cicp.color_primaries == 1) primName = QStringLiteral("sRGB");
      break;
    case 14:
    case 15:
      qtTf = QColorSpace::TransferFunction::Bt2020;
      break;
    case 16:
      suffix = QStringLiteral(" PQ");
      break;
    case 18:
      suffix = QStringLiteral(" HLG");
      break;
    default:
      break;
  }

  if (outSdrColorSpace &&
      qtPrim != QColorSpace::Primaries::Custom &&
      qtTf != QColorSpace::TransferFunction::Custom) {
    *outSdrColorSpace = QColorSpace(qtPrim, qtTf);
  }
  return primName + suffix;
}

int delayMicrosToMs(int64_t delayUs) {
  if (delayUs <= 0) return 0;
  const int ms = static_cast<int>((delayUs + 500) / 1000);
  return std::clamp(ms, 16, 5000);
}

GlycinFrameData extractFrameData(GlyFrame* frame, int maxEdge) {
  GlycinFrameData out;
  if (!frame) return out;

  const uint32_t w = gly_frame_get_width(frame);
  const uint32_t h = gly_frame_get_height(frame);
  const uint32_t stride = gly_frame_get_stride(frame);
  GBytes* buf = gly_frame_get_buf_bytes(frame);
  if (w == 0 || h == 0 || !buf) return out;

  gsize bufLen = 0;
  const auto* raw = static_cast<const uchar*>(g_bytes_get_data(buf, &bufLen));
  if (!raw || bufLen < static_cast<gsize>(stride) * static_cast<gsize>(h)) {
    return out;
  }

  auto wrapGBytes = [&](QImage::Format qfmt) -> QImage {
    GBytes* ref = g_bytes_ref(buf);
    return QImage(
        raw,
        static_cast<int>(w),
        static_cast<int>(h),
        static_cast<qsizetype>(stride),
        qfmt,
        [](void* info) { g_bytes_unref(static_cast<GBytes*>(info)); },
        ref);
  };

  QImage img;
  const GlyMemoryFormat memFmt = gly_frame_get_memory_format(frame);
  switch (memFmt) {
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    case GLY_MEMORY_B8G8R8A8_PREMULTIPLIED:
      // Bit-for-bit identical to QImage::Format_ARGB32_Premultiplied (no conversion copy).
      img = wrapGBytes(QImage::Format_ARGB32_Premultiplied);
      break;
    case GLY_MEMORY_R8G8B8A8_PREMULTIPLIED:
      img = wrapGBytes(QImage::Format_RGBA8888_Premultiplied)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
    case GLY_MEMORY_B8G8R8A8:
      img = wrapGBytes(QImage::Format_ARGB32)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
    case GLY_MEMORY_R8G8B8A8:
      img = wrapGBytes(QImage::Format_RGBA8888)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
#else
    case GLY_MEMORY_A8R8G8B8_PREMULTIPLIED:
      img = wrapGBytes(QImage::Format_ARGB32_Premultiplied);
      break;
    case GLY_MEMORY_R8G8B8A8_PREMULTIPLIED:
      img = wrapGBytes(QImage::Format_RGBA8888_Premultiplied)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
#endif
    case GLY_MEMORY_R8G8B8:
      img = wrapGBytes(QImage::Format_RGB888)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
    case GLY_MEMORY_G8:
      img = wrapGBytes(QImage::Format_Grayscale8)
                .convertToFormat(QImage::Format_ARGB32_Premultiplied);
      break;
    default:
      // Defensive fallback: should not happen because accepted memory formats are constrained above.
      return out;
  }

  if (img.isNull()) return out;

  // Color space metadata (and SDR wide-gamut conversion if Glycin kept CICP / ICC unconverted)
  const GlyColorMode colorMode = gly_frame_get_color_mode(frame);
  if (colorMode == GLY_COLOR_MODE_SRGB) {
    out.colorSpaceName = QStringLiteral("sRGB");
  } else if (colorMode == GLY_COLOR_MODE_CICP) {
    if (GlyCicp* cicp = gly_frame_get_color_cicp(frame)) {
      QColorSpace sdrCs;
      out.colorSpaceName = describeCicp(*cicp, &sdrCs);
      gly_cicp_free(cicp);
      if (sdrCs.isValid() && sdrCs != QColorSpace::SRgb) {
        img.setColorSpace(sdrCs);
        img.convertToColorSpace(QColorSpace::SRgb);
      }
    } else {
      out.colorSpaceName = QStringLiteral("CICP");
    }
  } else if (colorMode == GLY_COLOR_MODE_ICC_PROFILE) {
    if (GBytes* icc = gly_frame_get_color_icc_profile(frame)) {
      gsize iccLen = 0;
      const auto* iccPtr = static_cast<const char*>(g_bytes_get_data(icc, &iccLen));
      if (iccPtr && iccLen > 0) {
        const QColorSpace cs =
            QColorSpace::fromIccProfile(QByteArray::fromRawData(iccPtr, static_cast<qsizetype>(iccLen)));
        if (cs.isValid()) {
          out.colorSpaceName = cs.description().isEmpty() ? QStringLiteral("ICC Profile") : cs.description();
          if (cs != QColorSpace::SRgb) {
            img.setColorSpace(cs);
            img.convertToColorSpace(QColorSpace::SRgb);
          }
        } else {
          out.colorSpaceName = QStringLiteral("ICC Profile");
        }
      }
      g_bytes_unref(icc);
    }
  }

  if (maxEdge > 0 && (img.width() > maxEdge || img.height() > maxEdge)) {
    img = img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  if (img.format() != QImage::Format_ARGB32_Premultiplied) {
    img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }

  out.delayMs = delayMicrosToMs(gly_frame_get_delay(frame));
  out.hasAlpha = detectImageHasTransparency(img);
  out.image = std::move(img);
  return out;
}

} // namespace

// GlycinAnimationSession

struct GlycinAnimationSession::Impl {
  std::mutex mu;
  GlyImage* image = nullptr;

  ~Impl() {
    if (image) {
      g_object_unref(image);
      image = nullptr;
    }
  }
};

GlycinAnimationSession::GlycinAnimationSession(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl)) {}

GlycinAnimationSession::~GlycinAnimationSession() = default;

bool GlycinAnimationSession::isValid() const noexcept {
  return m_impl && m_impl->image != nullptr;
}

GlycinFrameData GlycinAnimationSession::nextFrame(bool loop, int maxEdge) {
  GlycinFrameData out;
  if (!m_impl) return out;
  std::lock_guard<std::mutex> lk(m_impl->mu);
  if (!m_impl->image) return out;

  GlyFrameRequest* req = gly_frame_request_new();
  gly_frame_request_set_loop_animation(req, loop ? TRUE : FALSE);
  GError* err = nullptr;
  GlyFrame* frame = gly_image_get_specific_frame(m_impl->image, req, &err);
  g_object_unref(req);

  if (!frame) {
    if (err) {
      if (g_error_matches(err, GLY_LOADER_ERROR, GLY_LOADER_ERROR_NO_MORE_FRAMES)) {
        out.reachedEnd = true;
      }
      g_clear_error(&err);
    }
    return out;
  }

  out = extractFrameData(frame, maxEdge);
  g_object_unref(frame);
  return out;
}

// GlycinDecoder

const std::unordered_set<std::string>& GlycinDecoder::supportedMimeTypes() {
  static const std::unordered_set<std::string> kMimes = []() {
    std::unordered_set<std::string> set;
    GStrv list = gly_loader_get_mime_types();
    if (list) {
      for (gchar** p = list; *p != nullptr; ++p) {
        if (**p != '\0') set.emplace(*p);
      }
      g_strfreev(list);
    }
    return set;
  }();
  return kMimes;
}

bool GlycinDecoder::supportsMimeType(const QString& mimeType) {
  if (mimeType.isEmpty()) return false;
  const std::string lower = mimeType.toLower().toStdString();
  return supportedMimeTypes().contains(lower);
}

bool GlycinDecoder::supportsFile(const QString& path) {
  if (path.isEmpty()) return false;
  const QString ext = QFileInfo(path).suffix().toLower();
  // Explicitly route camera RAW / PSD / XCF / PCX straight to QImageReader fallback
  // (avoids TIFF-based RAW formats matching image/tiff via MIME sniffing).
  if (ext == QLatin1String("cr2") || ext == QLatin1String("cr3") ||
      ext == QLatin1String("nef") || ext == QLatin1String("arw") ||
      ext == QLatin1String("dng") || ext == QLatin1String("orf") ||
      ext == QLatin1String("raf") || ext == QLatin1String("rw2") ||
      ext == QLatin1String("psd") || ext == QLatin1String("xcf") ||
      ext == QLatin1String("pcx")) {
    return false;
  }

  QMimeDatabase db;
  const QMimeType mime = db.mimeTypeForFile(path, QMimeDatabase::MatchDefault);
  if (mime.isValid()) {
    if (supportsMimeType(mime.name())) return true;
    for (const QString& alias : mime.aliases()) {
      if (supportsMimeType(alias)) return true;
    }
  }
  // Fallback for well-known extensions even if extension/content sniffing missed (e.g. .heic -> image/heif)
  if (ext == QLatin1String("heic") || ext == QLatin1String("heif")) {
    return supportsMimeType(QStringLiteral("image/heif"));
  }
  if (ext == QLatin1String("apng")) {
    return supportsMimeType(QStringLiteral("image/apng")) ||
           supportsMimeType(QStringLiteral("image/png"));
  }
  if (ext == QLatin1String("svgz")) {
    return supportsMimeType(QStringLiteral("image/svg+xml-compressed")) ||
           supportsMimeType(QStringLiteral("image/svg+xml"));
  }
  return false;
}

QString GlycinDecoder::formatLabelFromMime(const QString& mimeType, const QString& fallbackExt) {
  const QString m = mimeType.toLower();
  if (m == QLatin1String("image/png")) return QStringLiteral("PNG");
  if (m == QLatin1String("image/apng")) return QStringLiteral("APNG");
  if (m == QLatin1String("image/jpeg")) return QStringLiteral("JPEG");
  if (m == QLatin1String("image/webp")) return QStringLiteral("WEBP");
  if (m == QLatin1String("image/gif")) return QStringLiteral("GIF");
  if (m == QLatin1String("image/svg+xml") || m == QLatin1String("image/svg+xml-compressed")) {
    return QStringLiteral("SVG");
  }
  if (m == QLatin1String("image/avif")) return QStringLiteral("AVIF");
  if (m == QLatin1String("image/heif") || m == QLatin1String("image/heic")) return QStringLiteral("HEIF");
  if (m == QLatin1String("image/jxl")) return QStringLiteral("JXL");
  if (m == QLatin1String("image/tiff")) return QStringLiteral("TIFF");
  if (m == QLatin1String("image/bmp") || m == QLatin1String("image/x-win-bitmap")) return QStringLiteral("BMP");
  if (m == QLatin1String("image/vnd.microsoft.icon") || m == QLatin1String("image/x-icon")) {
    return QStringLiteral("ICO");
  }
  if (m == QLatin1String("image/qoi")) return QStringLiteral("QOI");
  if (m == QLatin1String("image/x-tga")) return QStringLiteral("TGA");
  if (m == QLatin1String("image/x-exr")) return QStringLiteral("EXR");
  if (m == QLatin1String("image/vnd.radiance")) return QStringLiteral("HDR");
  if (m == QLatin1String("image/jp2") || m == QLatin1String("image/x-jp2-codestream")) {
    return QStringLiteral("JP2");
  }
  if (!fallbackExt.isEmpty()) return fallbackExt.toUpper();
  return QStringLiteral("IMG");
}

GlycinDecodeResult GlycinDecoder::decodeFile(const QString& path,
                                             int scaleWidth,
                                             int scaleHeight,
                                             int maxEdge,
                                             bool keepAnimSession) {
  GlycinDecodeResult res;
  LoadedGlyImage loaded = loadGlyImageWithFallback(path);
  res.usedUnsandboxedFallback = loaded.usedUnsandboxedFallback;
  res.unsupportedFormat = loaded.unsupportedFormat;
  if (!loaded.image) {
    res.errorMessage = loaded.errorMessage;
    return res;
  }

  GlyImage* gimg = loaded.image;
  const char* mimeRaw = gly_image_get_mime_type(gimg);
  res.mimeType = mimeRaw ? QString::fromUtf8(mimeRaw) : QString();
  res.formatLabel = formatLabelFromMime(res.mimeType, QFileInfo(path).suffix());
  res.isVector = (res.mimeType == QLatin1String("image/svg+xml") ||
                  res.mimeType == QLatin1String("image/svg+xml-compressed"));

  const uint32_t earlyW = gly_image_get_width(gimg);
  const uint32_t earlyH = gly_image_get_height(gimg);

  GError* err = nullptr;
  GlyFrame* frame = nullptr;
  if (scaleWidth > 0 && scaleHeight > 0) {
    GlyFrameRequest* req = gly_frame_request_new();
    gly_frame_request_set_scale(req,
                                static_cast<uint32_t>(scaleWidth),
                                static_cast<uint32_t>(scaleHeight));
    frame = gly_image_get_specific_frame(gimg, req, &err);
    g_object_unref(req);
  } else {
    frame = gly_image_next_frame(gimg, &err);
  }

  if (!frame) {
    if (err) {
      res.unsupportedFormat =
          g_error_matches(err, GLY_LOADER_ERROR, GLY_LOADER_ERROR_UNKNOWN_IMAGE_FORMAT);
      if (err->message) res.errorMessage = QString::fromUtf8(err->message);
      g_clear_error(&err);
    } else {
      res.errorMessage = QStringLiteral("Glycin failed to decode frame");
    }
    g_object_unref(gimg);
    return res;
  }

  const uint32_t frameW = gly_frame_get_width(frame);
  const uint32_t frameH = gly_frame_get_height(frame);
  GlycinFrameData fd = extractFrameData(frame, maxEdge);
  g_object_unref(frame);

  if (fd.image.isNull()) {
    res.errorMessage = QStringLiteral("Glycin returned unsupported or empty pixel buffer");
    g_object_unref(gimg);
    return res;
  }

  res.ok = true;
  res.image = std::move(fd.image);
  res.hasAlpha = fd.hasAlpha;
  res.colorSpaceName = fd.colorSpaceName;
  res.firstFrameDelayMs = fd.delayMs;
  res.isAnimated = (fd.delayMs > 0);

  if (res.isVector && earlyW > 0 && earlyH > 0) {
    res.origSize = QSize(static_cast<int>(earlyW), static_cast<int>(earlyH));
  } else {
    res.origSize = QSize(static_cast<int>(frameW), static_cast<int>(frameH));
  }

  if (res.isAnimated && keepAnimSession) {
    auto impl = std::make_unique<GlycinAnimationSession::Impl>();
    impl->image = gimg; // Transfers ownership to streaming session
    res.animSession = std::make_shared<GlycinAnimationSession>(std::move(impl));
  } else {
    g_object_unref(gimg);
  }

  return res;
}

std::shared_ptr<GlycinAnimationSession> GlycinDecoder::openAnimationSession(const QString& path) {
  LoadedGlyImage loaded = loadGlyImageWithFallback(path);
  if (!loaded.image) return nullptr;
  auto impl = std::make_unique<GlycinAnimationSession::Impl>();
  impl->image = loaded.image;
  return std::make_shared<GlycinAnimationSession>(std::move(impl));
}

} // namespace lerpos::viewer::ui
