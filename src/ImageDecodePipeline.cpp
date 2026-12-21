#include "ImageDecodePipeline.hpp"

#include <QColorSpace>
#include <QFileInfo>
#include <QImageReader>
#include <QTransform>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>

namespace lerpos::viewer::ui {

namespace {

constexpr std::size_t kMaxFallbackAnimBytes = 32ULL * 1024ULL * 1024ULL;

QImage ensureGpuReadyFormat(QImage img, int maxEdge) {
  if (img.isNull()) return img;
  if (maxEdge > 0 && (img.width() > maxEdge || img.height() > maxEdge)) {
    img = img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  if (img.format() == QImage::Format_ARGB32_Premultiplied ||
      img.format() == QImage::Format_RGB32) {
    return img;
  }
  if (img.hasAlphaChannel()) {
    return img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  }
  return img.convertToFormat(QImage::Format_RGB32);
}

QString convertQtColorSpaceToSrgb(QImage& img) {
  QString csName;
  if (img.isNull()) return csName;
  const QColorSpace cs = img.colorSpace();
  if (!cs.isValid()) return csName;

  if (!cs.description().isEmpty()) {
    csName = cs.description();
  } else if (cs.primaries() == QColorSpace::Primaries::DciP3D65) {
    csName = QStringLiteral("Display P3");
  } else if (cs.primaries() == QColorSpace::Primaries::AdobeRgb) {
    csName = QStringLiteral("Adobe RGB");
  } else if (cs.primaries() == QColorSpace::Primaries::ProPhotoRgb) {
    csName = QStringLiteral("ProPhoto RGB");
  } else if (cs.primaries() == QColorSpace::Primaries::Bt2020) {
    csName = QStringLiteral("BT.2020");
  } else if (cs.primaries() == QColorSpace::Primaries::SRgb) {
    csName = QStringLiteral("sRGB");
  } else {
    csName = QStringLiteral("ICC Profile");
  }

  // Always convert any valid non-sRGB color space (including Custom ICC primaries!) to sRGB
  if (cs != QColorSpace::SRgb) {
    img.convertToColorSpace(QColorSpace::SRgb);
  }
  return csName;
}

bool detectOpaqueAlphaChannel(const QImage& img) {
  if (img.isNull() || !img.hasAlphaChannel()) return false;
  if (img.format() == QImage::Format_RGB32) return false;
  if (img.format() != QImage::Format_ARGB32_Premultiplied &&
      img.format() != QImage::Format_ARGB32) {
    return true;
  }
  const int w = img.width();
  const int h = img.height();
  if (w <= 0 || h <= 0) return false;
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

bool isSvgExtension(const QString& extLower) {
  return extLower == QLatin1String("svg") || extLower == QLatin1String("svgz");
}

std::shared_ptr<DecodedEntry> makeCacheableCopy(const std::shared_ptr<DecodedEntry>& entry) {
  if (!entry) return nullptr;
  if (!entry->animSession) return entry;
  // Never keep live sandboxed GlyImage animation sessions pinned inside the LRU cache
  auto copy = std::make_shared<DecodedEntry>(*entry);
  copy->animSession.reset();
  return copy;
}

} // namespace

QImage applyImageTransform(const QImage& src,
                           const lerpos::viewer::TransformState& tr,
                           int maxEdge) {
  if (src.isNull()) return src;
  QImage img = src;
  if (!tr.isIdentity()) {
    QTransform qt;
    if (tr.flipH) qt.scale(-1.0, 1.0);
    if (tr.flipV) qt.scale(1.0, -1.0);
    if (tr.rotationDeg != 0) qt.rotate(tr.rotationDeg);
    img = img.transformed(qt, Qt::SmoothTransformation);
  }
  return ensureGpuReadyFormat(std::move(img), maxEdge);
}

DecodedEntry decodeImageFromDisk(const QString& pathStr,
                                 int maxEdge,
                                 bool wantFullRes,
                                 bool keepAnimSession) {
  DecodedEntry out;
  out.path = pathStr;
  out.isFullRes = wantFullRes;

  const QString ext = QFileInfo(pathStr).suffix().toLower();
  const int gpuCap = kMaxGpuTextureEdge;
  const int effectiveMaxEdge =
      wantFullRes ? gpuCap : std::clamp(maxEdge > 0 ? maxEdge : 2880, 512, gpuCap);

  bool decodedByGlycin = false;
  if (GlycinDecoder::supportsFile(pathStr)) {
    const bool svgHint = isSvgExtension(ext);
    const int svgScale = svgHint ? std::clamp(maxEdge > 0 ? maxEdge : 2048, 512, kMaxVectorRasterEdge) : 0;
    GlycinDecodeResult gres = GlycinDecoder::decodeFile(
        pathStr, svgScale, svgScale, effectiveMaxEdge, keepAnimSession);
    if (gres.ok && !gres.image.isNull()) {
      decodedByGlycin = true;
      out.image = std::move(gres.image);
      out.origSize = gres.origSize.isValid() ? gres.origSize : out.image.size();
      out.format = gres.formatLabel;
      out.colorSpaceName = gres.colorSpaceName;
      out.isVector = gres.isVector;
      out.isAnimated = gres.isAnimated;
      out.hasAlpha = gres.hasAlpha;
      out.firstFrameDelayMs = gres.firstFrameDelayMs;
      out.animSession = std::move(gres.animSession);
      out.isFullRes = out.isVector || wantFullRes ||
                      (out.image.width() >= out.origSize.width() &&
                       out.image.height() >= out.origSize.height()) ||
                      (out.origSize.width() > gpuCap || out.origSize.height() > gpuCap);
    }
  }

  // Clean fallback for formats not handled by installed Glycin loaders (RAW, PSD, XCF, etc.)
  if (!decodedByGlycin) {
    QImageReader reader(pathStr);
    reader.setAutoTransform(true);
    const QSize rawSize = reader.size();
    const QByteArray fmt = reader.format().toUpper();
    out.format = QString::fromLatin1(fmt.isEmpty() ? (ext.isEmpty() ? QByteArrayLiteral("IMG") : ext.toUpper().toLatin1()) : fmt);

    const bool isAnim = reader.supportsAnimation() && reader.imageCount() > 1;
    if (isAnim) {
      const int maxFrames = std::min(reader.imageCount(), 120);
      std::size_t budgetUsed = 0;
      for (int f = 0; f < maxFrames; ++f) {
        QImage frame = reader.read();
        if (frame.isNull()) break;
        const QString csName = convertQtColorSpaceToSrgb(frame);
        if (out.colorSpaceName.isEmpty() && !csName.isEmpty()) out.colorSpaceName = csName;
        frame = ensureGpuReadyFormat(std::move(frame), effectiveMaxEdge);
        const std::size_t frameBytes = static_cast<std::size_t>(frame.sizeInBytes());
        if (!out.fallbackAnimFrames.empty() && budgetUsed + frameBytes > kMaxFallbackAnimBytes) {
          break;
        }
        budgetUsed += frameBytes;
        const int delay = std::clamp(reader.nextImageDelay(), 16, 5000);
        out.fallbackAnimFrames.push_back(std::move(frame));
        out.fallbackAnimDelaysMs.push_back(delay);
      }
      if (!out.fallbackAnimFrames.empty()) {
        out.image = out.fallbackAnimFrames.front();
        out.origSize = rawSize.isValid() ? rawSize : out.image.size();
        out.isAnimated = out.fallbackAnimFrames.size() > 1;
        out.firstFrameDelayMs = out.fallbackAnimDelaysMs.front();
        out.isFullRes = true;
      }
    } else {
      if (rawSize.isValid() && (rawSize.width() > effectiveMaxEdge || rawSize.height() > effectiveMaxEdge)) {
        reader.setScaledSize(rawSize.scaled(effectiveMaxEdge, effectiveMaxEdge, Qt::KeepAspectRatio));
        out.isFullRes = wantFullRes || (rawSize.width() > gpuCap || rawSize.height() > gpuCap);
      } else {
        out.isFullRes = true;
      }
      QImage img = reader.read();
      if (!img.isNull()) {
        out.colorSpaceName = convertQtColorSpaceToSrgb(img);
        out.image = ensureGpuReadyFormat(std::move(img), effectiveMaxEdge);
        out.origSize = rawSize.isValid() ? rawSize : out.image.size();
      }
    }

    if (!out.image.isNull()) {
      out.hasAlpha = detectOpaqueAlphaChannel(out.image);
    }
  }

  if (!out.image.isNull()) {
    // Compute unpremultiplied histogram on worker thread
    const QImage::Format qfmt = out.image.format();
    const bool isPremul = (qfmt == QImage::Format_ARGB32_Premultiplied ||
                           qfmt == QImage::Format_RGBA8888_Premultiplied);
    const bool isRgbaBytes = (qfmt == QImage::Format_RGBA8888 ||
                              qfmt == QImage::Format_RGBX8888 ||
                              qfmt == QImage::Format_RGBA8888_Premultiplied);
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    const bool isBgraBytes = (qfmt == QImage::Format_ARGB32 ||
                              qfmt == QImage::Format_ARGB32_Premultiplied ||
                              qfmt == QImage::Format_RGB32);
#else
    const bool isBgraBytes = false;
#endif
    if (isRgbaBytes || isBgraBytes) {
      out.histogram = lerpos::viewer::ImageCollection::computeHistogramRGB32(
          out.image.constBits(), out.image.width(), out.image.height(),
          static_cast<int>(out.image.bytesPerLine()), isBgraBytes, isPremul);
    } else {
      QImage histImg = out.image.convertToFormat(QImage::Format_ARGB32);
      out.histogram = lerpos::viewer::ImageCollection::computeHistogramRGB32(
          histImg.constBits(), histImg.width(), histImg.height(),
          static_cast<int>(histImg.bytesPerLine()), true, false);
    }

    out.approxBytes = static_cast<std::size_t>(out.image.sizeInBytes());
    for (const auto& f : out.fallbackAnimFrames) {
      out.approxBytes += static_cast<std::size_t>(f.sizeInBytes());
    }
  }

  out.exif = lerpos::viewer::ImageCollection::extractMetadata(pathStr.toStdString());
  if (out.exif.colorSpace.empty() && !out.colorSpaceName.isEmpty()) {
    out.exif.colorSpace = out.colorSpaceName.toStdString();
  }
  return out;
}

// ImageDecodePipeline (Dual-Lane Worker Pool)

struct ImageDecodePipeline::State {
  std::mutex mu;
  std::condition_variable activeCv;
  std::condition_variable bgCv;
  bool stop = false;
  Callbacks callbacks;

  // Lane 1 (Active / Interactive)
  bool hasScan = false;
  std::vector<std::filesystem::path> scanPaths;

  bool hasDecode = false;
  QString decodePath;
  int decodeMaxEdge = 2880;
  bool decodeFullRes = false;
  std::uint64_t decodeGen = 0;

  bool hasVectorReraster = false;
  QString vectorPath;
  int vectorW = 0;
  int vectorH = 0;
  lerpos::viewer::TransformState vectorTransform;
  std::uint64_t vectorGen = 0;

  bool hasAnimRequest = false;
  std::shared_ptr<GlycinAnimationSession> animSession;
  QString animPath;
  lerpos::viewer::TransformState animTransform;
  bool animLoop = true;
  std::uint64_t animGen = 0;

  // Lane 2 (Background)
  bool hasLibScan = false;
  std::vector<std::filesystem::path> libScanRoots;
  std::unordered_set<std::string> libScanFavs;

  std::deque<SaveJob> saveQueue;
  std::deque<QString> prefetchQueue;
  int prefetchMaxEdge = 2880;

  // Shared LRU Cache (protected by mu)
  std::deque<std::shared_ptr<DecodedEntry>> cache;
  std::size_t cacheBytes = 0;
  static constexpr std::size_t kMaxCacheItems = 6;
  static constexpr std::size_t kMaxCacheBytes = 192ULL * 1024ULL * 1024ULL;

  std::shared_ptr<DecodedEntry> findInCacheLocked(const QString& path, bool requireFullRes) {
    for (auto it = cache.begin(); it != cache.end(); ++it) {
      if ((*it)->path == path && (!requireFullRes || (*it)->isFullRes)) {
        auto entry = *it;
        cache.erase(it);
        cache.push_front(entry);
        return entry;
      }
    }
    return nullptr;
  }

  void putInCacheLocked(std::shared_ptr<DecodedEntry> entry) {
    if (!entry || entry->image.isNull()) return;
    auto cacheable = makeCacheableCopy(entry);
    for (auto it = cache.begin(); it != cache.end(); ++it) {
      if ((*it)->path == cacheable->path) {
        cacheBytes -= (*it)->approxBytes;
        cache.erase(it);
        break;
      }
    }
    cacheBytes += cacheable->approxBytes;
    cache.push_front(std::move(cacheable));
    while (cache.size() > 1 && (cache.size() > kMaxCacheItems || cacheBytes > kMaxCacheBytes)) {
      cacheBytes -= cache.back()->approxBytes;
      cache.pop_back();
    }
  }

  void invalidateCacheLocked(const QString& path) {
    for (auto it = cache.begin(); it != cache.end(); ++it) {
      if ((*it)->path == path) {
        cacheBytes -= (*it)->approxBytes;
        cache.erase(it);
        return;
      }
    }
  }
};

ImageDecodePipeline::ImageDecodePipeline()
    : m_state(std::make_shared<State>()) {}

ImageDecodePipeline::~ImageDecodePipeline() {
  stop();
}

void ImageDecodePipeline::start(Callbacks callbacks) {
  stop();
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->stop = false;
    m_state->callbacks = std::move(callbacks);
  }

  auto st = m_state;

  // Lane 1: Interactive Active Decode / SVG Zoom / Streaming Animation
  m_activeThread = std::thread([st]() {
    while (true) {
      enum class JobKind { None, Scan, Decode, VectorReraster, AnimFrame };
      JobKind kind = JobKind::None;

      std::vector<std::filesystem::path> scanPaths;
      QString decodePath;
      int maxEdge = 2880;
      bool wantFullRes = false;
      std::uint64_t gen = 0;

      int vecW = 0;
      int vecH = 0;
      lerpos::viewer::TransformState transform;

      std::shared_ptr<GlycinAnimationSession> animSession;
      bool animLoop = true;

      {
        std::unique_lock<std::mutex> lk(st->mu);
        st->activeCv.wait(lk, [&st]() {
          return st->stop || st->hasScan || st->hasDecode ||
                 st->hasVectorReraster || st->hasAnimRequest;
        });
        if (st->stop) return;

        // Priority: Active Decode > Quick Folder Scan > Crisp SVG Reraster > Streaming Animation Frame
        if (st->hasDecode) {
          kind = JobKind::Decode;
          decodePath = std::move(st->decodePath);
          maxEdge = st->decodeMaxEdge;
          wantFullRes = st->decodeFullRes;
          gen = st->decodeGen;
          st->hasDecode = false;
        } else if (st->hasScan) {
          kind = JobKind::Scan;
          scanPaths = std::move(st->scanPaths);
          st->hasScan = false;
        } else if (st->hasVectorReraster) {
          kind = JobKind::VectorReraster;
          decodePath = std::move(st->vectorPath);
          vecW = st->vectorW;
          vecH = st->vectorH;
          transform = st->vectorTransform;
          gen = st->vectorGen;
          st->hasVectorReraster = false;
        } else if (st->hasAnimRequest) {
          kind = JobKind::AnimFrame;
          animSession = std::move(st->animSession);
          decodePath = std::move(st->animPath);
          transform = st->animTransform;
          animLoop = st->animLoop;
          gen = st->animGen;
          st->hasAnimRequest = false;
        }
      }

      if (kind == JobKind::Scan) {
        lerpos::viewer::ImageCollection col;
        if (scanPaths.size() == 1) col.openPath(scanPaths[0]);
        else if (scanPaths.size() > 1) col.openPaths(scanPaths);
        if (st->callbacks.postToUi && st->callbacks.onScanDone) {
          auto sharedCol = std::make_shared<lerpos::viewer::ImageCollection>(std::move(col));
          st->callbacks.postToUi([st, sharedCol]() {
            st->callbacks.onScanDone(std::move(*sharedCol));
          });
        }
      } else if (kind == JobKind::Decode) {
        std::shared_ptr<DecodedEntry> cached;
        {
          std::lock_guard<std::mutex> lk(st->mu);
          cached = st->findInCacheLocked(decodePath, wantFullRes);
        }
        if (cached && cached->isAnimated && !cached->animSession &&
            cached->fallbackAnimFrames.empty() && GlycinDecoder::supportsFile(decodePath)) {
          // Re-open streaming session lazily when revisiting an animated image from LRU cache
          auto cloned = std::make_shared<DecodedEntry>(*cached);
          cloned->animSession = GlycinDecoder::openAnimationSession(decodePath);
          if (cloned->animSession) {
            // Advance past frame 0 since cloned->image already holds frame 0
            (void)cloned->animSession->nextFrame(true, kMaxGpuTextureEdge);
          }
          cached = std::move(cloned);
        }
        if (!cached) {
          auto decoded = std::make_shared<DecodedEntry>(
              decodeImageFromDisk(decodePath, maxEdge, wantFullRes, true));
          if (!decoded->image.isNull()) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->putInCacheLocked(decoded);
          }
          cached = std::move(decoded);
        }
        if (st->callbacks.postToUi && st->callbacks.onDecodeDone) {
          st->callbacks.postToUi([st, entry = std::move(cached), gen, wantFullRes]() mutable {
            st->callbacks.onDecodeDone(std::move(entry), gen, !wantFullRes);
          });
        }
      } else if (kind == JobKind::VectorReraster) {
        int reqW = std::clamp(vecW, 64, kMaxVectorRasterEdge);
        int reqH = std::clamp(vecH, 64, kMaxVectorRasterEdge);
        if (transform.rotationDeg == 90 || transform.rotationDeg == 270) {
          std::swap(reqW, reqH);
        }
        GlycinDecodeResult gres = GlycinDecoder::decodeFile(
            decodePath, reqW, reqH, kMaxGpuTextureEdge, false);
        QImage outImg = gres.ok ? applyImageTransform(gres.image, transform, kMaxGpuTextureEdge) : QImage();
        if (!outImg.isNull() && st->callbacks.postToUi && st->callbacks.onVectorRerasterDone) {
          st->callbacks.postToUi([st, img = std::move(outImg), gen]() mutable {
            st->callbacks.onVectorRerasterDone(std::move(img), gen);
          });
        }
      } else if (kind == JobKind::AnimFrame) {
        if (!animSession && !decodePath.isEmpty()) {
          animSession = GlycinDecoder::openAnimationSession(decodePath);
        }
        AnimFrameResult res;
        res.session = animSession;
        if (animSession && animSession->isValid()) {
          GlycinFrameData fd = animSession->nextFrame(animLoop, kMaxGpuTextureEdge);
          res.delayMs = fd.delayMs;
          res.reachedEnd = fd.reachedEnd;
          if (!fd.image.isNull()) {
            // Apply rotation/flip on the worker thread, never synchronously on the UI thread.
            res.frame = applyImageTransform(fd.image, transform, kMaxGpuTextureEdge);
          }
        }
        if (st->callbacks.postToUi && st->callbacks.onAnimFrameDone) {
          st->callbacks.postToUi([st, res = std::move(res), gen]() mutable {
            st->callbacks.onAnimFrameDone(std::move(res), gen);
          });
        }
      }
    }
  });

  // Lane 2: Background Library Scan / ±1 Neighbor Prefetch / Save
  m_bgThread = std::thread([st]() {
    while (true) {
      enum class BgKind { None, LibScan, Save, Prefetch };
      BgKind kind = BgKind::None;

      std::vector<std::filesystem::path> libRoots;
      std::unordered_set<std::string> libFavs;
      SaveJob saveJob;
      QString prefetchPath;
      int prefetchMaxEdge = 2880;

      {
        std::unique_lock<std::mutex> lk(st->mu);
        st->bgCv.wait(lk, [&st]() {
          return st->stop || st->hasLibScan || !st->saveQueue.empty() || !st->prefetchQueue.empty();
        });
        if (st->stop) return;

        if (!st->saveQueue.empty()) {
          kind = BgKind::Save;
          saveJob = std::move(st->saveQueue.front());
          st->saveQueue.pop_front();
        } else if (st->hasLibScan) {
          kind = BgKind::LibScan;
          libRoots = std::move(st->libScanRoots);
          libFavs = std::move(st->libScanFavs);
          st->hasLibScan = false;
        } else if (!st->prefetchQueue.empty()) {
          kind = BgKind::Prefetch;
          prefetchPath = std::move(st->prefetchQueue.front());
          st->prefetchQueue.pop_front();
          prefetchMaxEdge = st->prefetchMaxEdge;
        }
      }

      if (kind == BgKind::LibScan) {
        auto scanned = lerpos::viewer::PhotoLibrary::scanRoots(libRoots, libFavs);
        if (st->callbacks.postToUi && st->callbacks.onLibraryScanDone) {
          auto sharedScanned =
              std::make_shared<std::vector<lerpos::viewer::PhotoRecord>>(std::move(scanned));
          st->callbacks.postToUi([st, sharedScanned]() {
            st->callbacks.onLibraryScanDone(std::move(*sharedScanned));
          });
        }
      } else if (kind == BgKind::Save) {
        QImage full;
        if (GlycinDecoder::supportsFile(saveJob.origPath)) {
          GlycinDecodeResult gres = GlycinDecoder::decodeFile(saveJob.origPath, 0, 0, 0, false);
          if (gres.ok && !gres.image.isNull()) full = std::move(gres.image);
        }
        if (full.isNull()) {
          QImageReader reader(saveJob.origPath);
          reader.setAutoTransform(true);
          full = reader.read();
          if (!full.isNull()) (void)convertQtColorSpaceToSrgb(full);
        }
        if (full.isNull()) full = saveJob.fallbackImg;
        QImage transformed = applyImageTransform(full, saveJob.transform, 0);
        const bool ok = !transformed.isNull() && transformed.save(saveJob.targetPath);
        if (st->callbacks.postToUi && st->callbacks.onSaveDone) {
          st->callbacks.postToUi([st, ok, target = saveJob.targetPath]() mutable {
            st->callbacks.onSaveDone(ok, std::move(target));
          });
        }
      } else if (kind == BgKind::Prefetch && !prefetchPath.isEmpty()) {
        bool already = false;
        {
          std::lock_guard<std::mutex> lk(st->mu);
          already = (st->findInCacheLocked(prefetchPath, false) != nullptr);
        }
        if (!already) {
          auto decoded = std::make_shared<DecodedEntry>(
              decodeImageFromDisk(prefetchPath, prefetchMaxEdge, false, false));
          if (!decoded->image.isNull()) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->putInCacheLocked(std::move(decoded));
          }
        }
      }
    }
  });
}

void ImageDecodePipeline::stop() {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->stop = true;
    m_state->animSession.reset();
    m_state->hasAnimRequest = false;
  }
  m_state->activeCv.notify_all();
  m_state->bgCv.notify_all();
  if (m_activeThread.joinable()) m_activeThread.join();
  if (m_bgThread.joinable()) m_bgThread.join();
}

void ImageDecodePipeline::enqueueScan(std::vector<std::filesystem::path> paths) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->scanPaths = std::move(paths);
    m_state->hasScan = true;
  }
  m_state->activeCv.notify_one();
}

void ImageDecodePipeline::enqueueLibraryScan(std::vector<std::filesystem::path> roots,
                                             std::unordered_set<std::string> favs) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->libScanRoots = std::move(roots);
    m_state->libScanFavs = std::move(favs);
    m_state->hasLibScan = true;
  }
  m_state->bgCv.notify_one();
}

void ImageDecodePipeline::enqueueDecode(const QString& path, int maxEdge,
                                        bool wantFullRes, std::uint64_t gen) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->decodePath = path;
    m_state->decodeMaxEdge = maxEdge;
    m_state->decodeFullRes = wantFullRes;
    m_state->decodeGen = gen;
    m_state->hasDecode = true;
    m_state->hasVectorReraster = false;
  }
  m_state->activeCv.notify_one();
}

void ImageDecodePipeline::enqueueVectorReraster(const QString& path,
                                                int targetW,
                                                int targetH,
                                                lerpos::viewer::TransformState transform,
                                                std::uint64_t gen) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->vectorPath = path;
    m_state->vectorW = targetW;
    m_state->vectorH = targetH;
    m_state->vectorTransform = transform;
    m_state->vectorGen = gen;
    m_state->hasVectorReraster = true;
  }
  m_state->activeCv.notify_one();
}

void ImageDecodePipeline::enqueueAnimFrame(std::shared_ptr<GlycinAnimationSession> session,
                                           const QString& path,
                                           lerpos::viewer::TransformState transform,
                                           bool loop,
                                           std::uint64_t animGen) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->animSession = std::move(session);
    m_state->animPath = path;
    m_state->animTransform = transform;
    m_state->animLoop = loop;
    m_state->animGen = animGen;
    m_state->hasAnimRequest = true;
  }
  m_state->activeCv.notify_one();
}

void ImageDecodePipeline::cancelPendingAnimFrames() {
  std::lock_guard<std::mutex> lk(m_state->mu);
  m_state->hasAnimRequest = false;
  m_state->animSession.reset();
}

void ImageDecodePipeline::enqueuePrefetch(std::vector<QString> paths, int maxEdge) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->prefetchQueue.clear();
    m_state->prefetchMaxEdge = maxEdge;
    for (auto& p : paths) m_state->prefetchQueue.push_back(std::move(p));
  }
  m_state->bgCv.notify_one();
}

void ImageDecodePipeline::enqueueSave(SaveJob job) {
  {
    std::lock_guard<std::mutex> lk(m_state->mu);
    m_state->saveQueue.push_back(std::move(job));
  }
  m_state->bgCv.notify_one();
}

std::shared_ptr<DecodedEntry> ImageDecodePipeline::tryGetCached(const QString& path, bool requireFullRes) {
  std::lock_guard<std::mutex> lk(m_state->mu);
  return m_state->findInCacheLocked(path, requireFullRes);
}

void ImageDecodePipeline::invalidateCache(const QString& path) {
  std::lock_guard<std::mutex> lk(m_state->mu);
  m_state->invalidateCacheLocked(path);
}

} // namespace lerpos::viewer::ui
