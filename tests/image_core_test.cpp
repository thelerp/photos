#include "GlycinDecoder.hpp"
#include "ImageCore.h"
#include "PhotoLibrary.h"

#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QString>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

using lerpos::viewer::ImageCollection;
using lerpos::viewer::ImageMetadata;
using lerpos::viewer::LibrarySection;
using lerpos::viewer::PhotoLibrary;
using lerpos::viewer::ui::GlycinDecoder;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
  }
}

void checkEq(const std::string& a, const std::string& b, const char* msg) {
  if (a != b) {
    std::cerr << "FAIL: " << msg << " (got \"" << a << "\", expected \"" << b << "\")\n";
    ++g_failures;
  }
}

} // namespace

int main(int argc, char* argv[]) {
  QCoreApplication app(argc, argv);

  // Natural ordering
  check(ImageCollection::naturalLess("img2.png", "img10.png"), "naturalLess 2 < 10");
  check(!ImageCollection::naturalLess("img10.png", "img2.png"), "naturalLess !(10 < 2)");
  check(ImageCollection::naturalLess("photo_01.jpg", "photo_2.jpg"), "naturalLess 01 < 2");

  // Formatting helpers
  checkEq(ImageCollection::formatAspectRatio(5120, 2880), "16:9", "aspect 5K 16:9");
  checkEq(ImageCollection::formatAspectRatio(1920, 1080), "16:9", "aspect 1080p");
  checkEq(ImageCollection::formatMegapixels(5120, 2880), "14.7 MP", "megapixels 5K");
  checkEq(ImageCollection::formatBytes(1536), "1.5 KiB", "bytes KiB");

  // Supported extensions (including APNG, modern formats, SVGZ, and RAW)
  check(ImageCollection::isSupportedImagePath("anim.apng"), "apng supported");
  check(ImageCollection::isSupportedImagePath("photo.avif"), "avif supported");
  check(ImageCollection::isSupportedImagePath("photo.jxl"), "jxl supported");
  check(ImageCollection::isSupportedImagePath("shot.dng"), "dng RAW supported");
  check(ImageCollection::isSupportedImagePath("logo.SVG"), "uppercase SVG supported");
  check(ImageCollection::isSupportedImagePath("icon.svgz"), "svgz supported");
  check(!ImageCollection::isSupportedImagePath("notes.txt"), "txt rejected");
  check(ImageCollection::supportedExtensions().size() >= 32, "supportedExtensions populated");

  // Histogram computation on synthetic opaque BGRA gradient
  {
    std::vector<std::uint8_t> pixels(64 * 64 * 4, 0);
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        std::size_t off = (static_cast<std::size_t>(y) * 64 + static_cast<std::size_t>(x)) * 4;
        pixels[off + 0] = static_cast<std::uint8_t>(x * 4);       // B
        pixels[off + 1] = static_cast<std::uint8_t>(y * 4);       // G
        pixels[off + 2] = static_cast<std::uint8_t>((x + y) * 2); // R
        pixels[off + 3] = 255;                                    // A
      }
    }
    auto hist = ImageCollection::computeHistogramRGB32(pixels.data(), 64, 64, 64 * 4, true, true);
    check(hist.valid, "histogram valid on opaque image");
    check(hist.b[32] > 0.1f && hist.g[32] > 0.1f && hist.luma[32] > 0.1f, "histogram populated");
  }

  // Unpremultiplied histogram accuracy on semi-transparent premultiplied BGRA pixels
  {
    // Pure white (255, 255, 255) at 50% opacity (A=128) => premultiplied bytes are (128, 128, 128, 128).
    // Half of pixels at 25% opacity (A=64) => premultiplied bytes (64, 64, 64, 64).
    // Must land in bin 63 (white), NOT mid-gray bin 32 or dark bin 16!
    std::vector<std::uint8_t> premulWhite(64 * 64 * 4, 0);
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        const std::size_t off = (static_cast<std::size_t>(y) * 64 + static_cast<std::size_t>(x)) * 4;
        const std::uint8_t v = (y < 32) ? 128 : 64;
        premulWhite[off + 0] = v; // B premul
        premulWhite[off + 1] = v; // G premul
        premulWhite[off + 2] = v; // R premul
        premulWhite[off + 3] = v; // A
      }
    }
    auto hist = ImageCollection::computeHistogramRGB32(premulWhite.data(), 64, 64, 64 * 4, true, true);
    check(hist.valid, "unpremultiplied histogram valid");
    check(hist.r[63] > 0.99f && hist.g[63] > 0.99f && hist.b[63] > 0.99f && hist.luma[63] > 0.99f,
          "semi-transparent white lands in top bin 63");
    check(hist.luma[32] == 0.0f && hist.luma[16] == 0.0f,
          "semi-transparent white does NOT skew dark into mid/low bins");
  }

  // Exposure summary formatting (including EXIF 2.3 ExposureBiasValue)
  {
    ImageMetadata m;
    m.focalLength = "35 mm";
    m.aperture = "f/1.8";
    m.shutterSpeed = "1/250 s";
    m.iso = "ISO 400";
    check(m.hasCameraInfo(), "hasCameraInfo true");
    checkEq(m.exposureSummary(), "35 mm · f/1.8 · 1/250 s · ISO 400", "exposureSummary");
    m.exposureBias = "+0.7 EV";
    checkEq(m.exposureSummary(), "35 mm · f/1.8 · 1/250 s · ISO 400 · +0.7 EV",
            "exposureSummary with EV bias");
    m.exposureBias = "0 EV";
    checkEq(m.exposureSummary(), "35 mm · f/1.8 · 1/250 s · ISO 400",
            "exposureSummary omits 0 EV");
  }

  // Collection navigation & transforms
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / "lerp_viewer_core_test";
  std::error_code rmEc;
  fs::remove_all(tmpDir, rmEc);
  fs::create_directories(tmpDir);
  for (const char* name : {"a1.png", "a2.jpg", "a10.webp"}) {
    std::ofstream(tmpDir / name) << "x";
  }
  ImageCollection col;
  check(col.openPath(tmpDir / "a2.jpg"), "openPath file in dir");
  check(col.size() == 3, "scanned 3 images");
  check(col.currentIndex() == 1, "focused on a2.jpg (index 1)");
  check(col.next() && col.current()->name == "a10.webp", "natural next -> a10.webp");
  check(col.next() && col.current()->name == "a1.png", "wraps to a1.png");
  col.rotateCw();
  col.toggleFlipH();
  check(!col.transform().isIdentity() && col.transform().rotationDeg == 90 && col.transform().flipH,
        "transform state updated");
  col.resetTransform();
  check(col.transform().isIdentity(), "resetTransform works");

  // PhotoLibrary: scanning, screenshot detection, symlink canonicalization, favorites, albums, persistence
  {
    const fs::path shotDir = tmpDir / "Screenshots";
    fs::create_directories(shotDir);
    std::ofstream(shotDir / "Screenshot-2026-12-20.png") << "x";

    const fs::path symShots = tmpDir / "ScreenshotsLink";
    std::error_code symEc;
    fs::create_directory_symlink(shotDir, symShots, symEc);

    PhotoLibrary lib;
    auto scanned = PhotoLibrary::scanRoots({tmpDir}, {});
    check(scanned.size() == 4, "PhotoLibrary scanned 4 images recursively");
    lib.setScannedPhotos(std::move(scanned));
    check(lib.screenshotsCount() == 1, "detected 1 screenshot");

    if (!symEc) {
      checkEq(PhotoLibrary::canonicalFolderKey(symShots),
              PhotoLibrary::canonicalFolderKey(shotDir),
              "canonicalFolderKey resolves symlink to target");
      auto bySymlink = lib.filter(LibrarySection::Folder, symShots.string(), "");
      check(bySymlink.size() == 1 && bySymlink[0].name == "Screenshot-2026-12-20.png",
            "folder filter via symlink matches canonicalized records");
    }

    const std::string p0 = PhotoLibrary::canonicalFolderKey(tmpDir) + "/a1.png";
    check(lib.toggleFavorite(p0), "toggleFavorite -> true");
    check(lib.favoritesCount() == 1, "favoritesCount == 1");

    const std::string albId = lib.createAlbum("Trips");
    check(!albId.empty(), "createAlbum returned id");
    check(lib.addToAlbum(albId, {p0}), "addToAlbum succeeded");
    check(lib.albumPhotoCount(albId) == 1, "albumPhotoCount == 1");

    auto filteredAlb = lib.filter(LibrarySection::Album, albId, "");
    check(filteredAlb.size() == 1 && filteredAlb[0].name == "a1.png", "album filter returns a1.png");

    auto filteredSearch = lib.filter(LibrarySection::AllPhotos, "", "screenshot");
    check(filteredSearch.size() == 1, "search filter finds screenshot");

    auto groups = PhotoLibrary::groupByDate(lib.allPhotos());
    check(!groups.empty() && groups[0].indices.size() == 4, "date grouping groups same-day files");

    const fs::path storeFile = tmpDir / "library.json";
    check(lib.saveState(storeFile), "saveState succeeded");
    PhotoLibrary lib2;
    check(lib2.loadState(storeFile), "loadState succeeded");
    check(lib2.isFavorite(p0), "loaded favorite persisted");
    check(lib2.albums().size() == 1 && lib2.albums()[0].name == "Trips", "loaded album persisted");
  }

  // Real libglycin-2 GlycinDecoder tests (PNG with alpha, JPEG, SVG default & scaled crisp render)
  {
    const auto& mimes = GlycinDecoder::supportedMimeTypes();
    check(!mimes.empty(), "GlycinDecoder reports supported MIME types");
    check(GlycinDecoder::supportsMimeType(QStringLiteral("image/png")), "Glycin supports image/png");
    check(GlycinDecoder::supportsMimeType(QStringLiteral("image/jpeg")), "Glycin supports image/jpeg");
    check(GlycinDecoder::supportsMimeType(QStringLiteral("image/svg+xml")), "Glycin supports image/svg+xml");

    // Non-Glycin formats route to QImageReader fallback
    check(!GlycinDecoder::supportsFile(QStringLiteral("/tmp/raw.dng")), "RAW .dng routes to fallback");
    check(!GlycinDecoder::supportsFile(QStringLiteral("/tmp/raw.cr2")), "RAW .cr2 routes to fallback");
    check(!GlycinDecoder::supportsFile(QStringLiteral("/tmp/layer.psd")), "PSD routes to fallback");
    check(!GlycinDecoder::supportsFile(QStringLiteral("/tmp/art.xcf")), "XCF routes to fallback");

    // 1. Real PNG with opaque + semi-transparent alpha
    const QString pngPath = QString::fromStdString((tmpDir / "real_alpha.png").string());
    {
      QImage src(32, 24, QImage::Format_ARGB32);
      for (int y = 0; y < 24; ++y) {
        for (int x = 0; x < 32; ++x) {
          src.setPixelColor(x, y, x < 16 ? QColor(240, 20, 30, 255) : QColor(0, 200, 40, 128));
        }
      }
      check(src.save(pngPath, "PNG"), "generated real_alpha.png");
    }
    check(GlycinDecoder::supportsFile(pngPath), "Glycin supports real_alpha.png");
    {
      const auto res = GlycinDecoder::decodeFile(pngPath);
      check(res.ok, "Glycin decoded real_alpha.png");
      check(res.image.format() == QImage::Format_ARGB32_Premultiplied,
            "PNG decoded directly as Format_ARGB32_Premultiplied");
      check(res.image.size() == QSize(32, 24) && res.origSize == QSize(32, 24),
            "PNG decoded dimensions 32x24");
      check(res.formatLabel == QLatin1String("PNG"), "PNG format label");
      check(res.hasAlpha, "PNG detected alpha channel");
      check(!res.isVector && !res.isAnimated, "PNG is still raster");
      check(!res.colorSpaceName.isEmpty(), "PNG color space populated");

      // Verify premultiplied pixel accuracy on semi-transparent right half (0, 200, 40, 128)
      const QRgb pxRight = res.image.pixel(24, 12);
      check(qAlpha(pxRight) == 128, "PNG semi-transparent pixel alpha == 128");
      check(std::abs(qGreen(pxRight) - 100) <= 2, "PNG semi-transparent green is premultiplied (~100)");
      check(qRed(pxRight) == 0, "PNG semi-transparent red == 0");

      // Verify unpremultiplied histogram on Glycin-decoded semi-transparent PNG
      auto hist = ImageCollection::computeHistogramRGB32(
          res.image.constBits(), res.image.width(), res.image.height(),
          static_cast<int>(res.image.bytesPerLine()), true, true);
      check(hist.valid, "histogram valid on Glycin PNG");
      // Right half green=200 premultiplied at A=128 is ~100 (bin 25); unpremultiplied is 199..200 (bin 49..50)
      check(hist.g[49] > 0.2f || hist.g[50] > 0.2f,
            "unpremultiplied green bin 49..50 populated for semi-transparent PNG");
      check(hist.g[25] == 0.0f,
            "semi-transparent PNG green does NOT skew dark into premultiplied bin 25");
    }

    // 2. Real JPEG
    const QString jpgPath = QString::fromStdString((tmpDir / "real_photo.jpg").string());
    {
      QImage src(48, 32, QImage::Format_RGB32);
      src.fill(QColor(30, 90, 220));
      check(src.save(jpgPath, "JPEG", 95), "generated real_photo.jpg");
    }
    check(GlycinDecoder::supportsFile(jpgPath), "Glycin supports real_photo.jpg");
    {
      const auto res = GlycinDecoder::decodeFile(jpgPath);
      check(res.ok, "Glycin decoded real_photo.jpg");
      check(res.image.format() == QImage::Format_ARGB32_Premultiplied,
            "JPEG decoded as Format_ARGB32_Premultiplied");
      check(res.image.size() == QSize(48, 32) && res.origSize == QSize(48, 32),
            "JPEG decoded dimensions 48x32");
      check(res.formatLabel == QLatin1String("JPEG"), "JPEG format label");
      check(!res.hasAlpha, "JPEG detected as opaque (no transparency)");
    }

    // 3. Real SVG (default + scaled crisp zoom render)
    const QString svgPath = QString::fromStdString((tmpDir / "real_vector.svg").string());
    {
      std::ofstream out(svgPath.toStdString());
      out << R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32" viewBox="0 0 64 32">)"
          << R"(<rect x="0" y="0" width="64" height="32" fill="#22aa44"/>)"
          << R"(</svg>)";
    }
    check(GlycinDecoder::supportsFile(svgPath), "Glycin supports real_vector.svg");
    {
      const auto resDefault = GlycinDecoder::decodeFile(svgPath);
      check(resDefault.ok, "Glycin decoded real_vector.svg at default size");
      check(resDefault.isVector, "SVG flagged as vector");
      check(resDefault.formatLabel == QLatin1String("SVG"), "SVG format label");
      check(resDefault.image.format() == QImage::Format_ARGB32_Premultiplied,
            "SVG decoded as Format_ARGB32_Premultiplied");
      check(resDefault.origSize == QSize(64, 32), "SVG intrinsic origSize 64x32");

      // Zoomed 4x crisp vector rasterization via GlyFrameRequest::set_scale
      const auto resScaled = GlycinDecoder::decodeFile(svgPath, 256, 256);
      check(resScaled.ok, "Glycin decoded scaled real_vector.svg");
      check(resScaled.isVector, "Scaled SVG flagged as vector");
      check(resScaled.image.format() == QImage::Format_ARGB32_Premultiplied,
            "Scaled SVG decoded as Format_ARGB32_Premultiplied");
      check(resScaled.origSize == QSize(64, 32), "Scaled SVG preserves intrinsic origSize 64x32");
      check(resScaled.image.width() == 256 && resScaled.image.height() == 128,
            "Scaled SVG rendered sharply at 256x128");
    }

    // 4. Real 2-frame animated GIF89a streaming via GlycinAnimationSession
    const QString gifPath = QString::fromStdString((tmpDir / "anim2.gif").string());
    {
      // Minimal valid 1x1 2-frame GIF89a: Frame 0 = red (50ms), Frame 1 = blue (80ms)
      static constexpr std::uint8_t kGif2[] = {
          'G','I','F','8','9','a',
          0x01, 0x00, 0x01, 0x00, // 1x1 logical screen
          0x80, 0x00, 0x00,       // GCT flag, 2 colors
          0xFF, 0x00, 0x00,       // Color 0: Red
          0x00, 0x00, 0xFF,       // Color 1: Blue
          // NETSCAPE2.0 looping extension
          0x21, 0xFF, 0x0B, 'N','E','T','S','C','A','P','E','2','.','0',
          0x03, 0x01, 0x00, 0x00, 0x00,
          // Frame 0: GCE (delay = 5 * 10ms = 50ms)
          0x21, 0xF9, 0x04, 0x04, 0x05, 0x00, 0x00, 0x00,
          0x2C, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
          0x02, 0x02, 0x44, 0x01, 0x00, // LZW min=2: Clear(4), 0, EOI(5)
          // Frame 1: GCE (delay = 8 * 10ms = 80ms)
          0x21, 0xF9, 0x04, 0x04, 0x08, 0x00, 0x00, 0x00,
          0x2C, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
          0x02, 0x02, 0x4C, 0x01, 0x00, // LZW min=2: Clear(4), 1, EOI(5)
          0x3B
      };
      std::ofstream out(gifPath.toStdString(), std::ios::binary);
      out.write(reinterpret_cast<const char*>(kGif2), sizeof(kGif2));
    }
    check(GlycinDecoder::supportsFile(gifPath), "Glycin supports anim2.gif");
    {
      const auto res = GlycinDecoder::decodeFile(gifPath, 0, 0, 0, true);
      check(res.ok, "Glycin decoded anim2.gif frame 0");
      check(res.isAnimated, "anim2.gif detected as animated");
      check(res.firstFrameDelayMs == 50, "anim2.gif frame 0 delay == 50ms");
      check(res.animSession != nullptr && res.animSession->isValid(),
            "anim2.gif opened streaming GlycinAnimationSession");
      check(res.image.format() == QImage::Format_ARGB32_Premultiplied,
            "GIF frame 0 is Format_ARGB32_Premultiplied");
      check(qRed(res.image.pixel(0, 0)) > 200 && qBlue(res.image.pixel(0, 0)) < 20,
            "GIF frame 0 is red");
      if (res.animSession) {
        const auto f1 = res.animSession->nextFrame(true);
        check(!f1.image.isNull() && f1.delayMs == 80, "GIF streamed frame 1 (delay 80ms)");
        check(f1.image.format() == QImage::Format_ARGB32_Premultiplied,
              "GIF frame 1 is Format_ARGB32_Premultiplied");
        check(qBlue(f1.image.pixel(0, 0)) > 200 && qRed(f1.image.pixel(0, 0)) < 20,
              "GIF frame 1 is blue");
        const auto fWrap = res.animSession->nextFrame(true);
        check(!fWrap.image.isNull() && qRed(fWrap.image.pixel(0, 0)) > 200,
              "GIF streaming loops back to red frame 0");
      }
    }
  }

  fs::remove_all(tmpDir, rmEc);

  if (g_failures == 0) {
    std::cout << "image_core_test: ALL TESTS PASSED\n";
    return EXIT_SUCCESS;
  }
  std::cerr << "image_core_test: " << g_failures << " FAILURE(S)\n";
  return EXIT_FAILURE;
}
