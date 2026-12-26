#include "ViewerApp.hpp"

#include <QClipboard>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QStandardPaths>
#include <QUrl>

#include <filesystem>
#include <utility>

using namespace lerp::kit;
using lerp::viewer::ui::ViewerApp;

namespace {
auto makeInspectorIconBtn(IconId icon, std::function<void()> onClick) {
  return ui::Btn(icon)
      .iconSize(13.0)
      .variant(ButtonVariant::Ghost)
      .circular(true)
      .controlHeight(Tokens::ControlSize::Xs)
      .fixedWidth(Tokens::ControlSize::Xs)
      .onClick(std::move(onClick));
}
} // namespace

ViewerApp::PhotoMetaText ViewerApp::formatPhotoMeta(const lerp::viewer::ImageItem& item,
                                                    const DecodedEntry& entry,
                                                    const QSize& logicalOrig) {
  PhotoMetaText out;
  const int w = logicalOrig.width();
  const int h = logicalOrig.height();
  out.aspect = QString::fromStdString(lerp::viewer::ImageCollection::formatAspectRatio(w, h));
  out.mp = QString::fromStdString(lerp::viewer::ImageCollection::formatMegapixels(w, h));
  out.bytes = QString::fromStdString(lerp::viewer::ImageCollection::formatBytes(item.sizeBytes));
  out.colorSpace = entry.exif.colorSpace.empty()
                       ? QStringLiteral("sRGB")
                       : QString::fromStdString(entry.exif.colorSpace);
  out.dimsWithMp = QStringLiteral("%1 × %2 (%3)").arg(w).arg(h).arg(out.mp);
  return out;
}

Label* ViewerApp::addFormValueRow(FormLayout* form, const QString& key) {
  namespace ui = lerp::kit::ui;
  Label* v = ui::Text(QStringLiteral("—"))
      .font(Tokens::Type::Label, QFont::Medium)
      .color(ColorRole::Text)
      .align(TextAlign::End)
      .elide(TextElide::Left);
  form->addRow(key, v, 1.0);
  return v;
}

// Collapsible Right Inspector Drawer (Native FormLayout + Histogram)

void ViewerApp::buildInspectorDrawer() {
  namespace ui = lerp::kit::ui;
  m_histogram = new HistogramCanvas();

  FormLayout* fileForm = ui::FormLayout().labelWidth(82.0).section(QStringLiteral("File"));
  m_insName = addFormValueRow(fileForm, QStringLiteral("Name"));
  m_insDims = addFormValueRow(fileForm, QStringLiteral("Size"));
  m_insAspect = addFormValueRow(fileForm, QStringLiteral("Aspect"));
  m_insFormat = addFormValueRow(fileForm, QStringLiteral("Format"));
  m_insSize = addFormValueRow(fileForm, QStringLiteral("Disk"));
  m_insColor = addFormValueRow(fileForm, QStringLiteral("Color"));
  m_insTransform = addFormValueRow(fileForm, QStringLiteral("Transform"));
  m_insFolder = addFormValueRow(fileForm, QStringLiteral("Folder"));

  // Camera / EXIF section (auto-hidden when image has no camera EXIF)
  m_exifBox = ui::FormLayout()
      .labelWidth(82.0)
      .section(QStringLiteral("Camera & EXIF"))
      .also([](FormLayout* f) { f->setVisibleInLayout(false); });
  m_insCamera = addFormValueRow(m_exifBox, QStringLiteral("Camera"));
  m_insLens = addFormValueRow(m_exifBox, QStringLiteral("Lens"));
  m_insExposure = addFormValueRow(m_exifBox, QStringLiteral("Exposure"));
  m_insDate = addFormValueRow(m_exifBox, QStringLiteral("Captured"));

  m_inspectorWrap = ui::HStack()
      .fixedWidth(kInspectorWidth)
      .visible(false)
      .children(
          ui::Divider(true),
          ui::VStack()
              .ref(m_inspector)
              .bg(ColorRole::SidebarBg, Tokens::Radius::None)
              .padding(Tokens::Space::Md, Tokens::Space::Md)
              .spacing(Tokens::Space::Md)
              .grow(1.0)
              .children(
                  ui::HStack()
                      .align(FlexAlign::Center)
                      .spacing(Tokens::Space::Xs)
                      .children(
                          ui::Text(QStringLiteral("Inspector"))
                              .font(Tokens::Type::BodySm, QFont::DemiBold)
                              .color(ColorRole::Text)
                              .grow(1.0),
                          makeInspectorIconBtn(IconId::FileText, [this]() { showPhotoDetailsSheet(); }),
                          makeInspectorIconBtn(IconId::X, [this]() { toggleInspector(); })),
                  ui::Scroll()
                      .contentPadding(Tokens::Space::None, Tokens::Space::None)
                      .contentSpacing(Tokens::Space::Md)
                      .grow(1.0)
                      .children(
                          ui::Child(m_histogram, 0.0),
                          ui::Child(fileForm, 0.0),
                          ui::Child(m_exifBox, 0.0)),
                  // Quick Actions Footer
                  ui::HStack()
                      .spacing(Tokens::Space::Sm)
                      .children(
                          ui::Btn(QStringLiteral("Wallpaper"))
                              .icon(IconId::Wallpaper)
                              .iconSize(13.0)
                              .font(Tokens::Type::Label, QFont::Medium)
                              .variant(ButtonVariant::Subtle)
                              .radius(Tokens::Radius::Md)
                              .controlHeight(Tokens::ControlSize::Md)
                              .onClick([this]() { setAsWallpaper(); })
                              .grow(1.0),
                          ui::Btn(QStringLiteral("Copy"))
                              .icon(IconId::Copy)
                              .iconSize(13.0)
                              .font(Tokens::Type::Label, QFont::Medium)
                              .variant(ButtonVariant::Subtle)
                              .radius(Tokens::Radius::Md)
                              .controlHeight(Tokens::ControlSize::Md)
                              .onClick([this]() { copyCurrentImage(); })
                              .grow(1.0)),
                  ui::HStack()
                      .ref(m_transformActionRow)
                      .spacing(Tokens::Space::Sm)
                      .visible(false)
                      .children(
                          ui::Btn(QStringLiteral("Save Copy"))
                              .icon(IconId::Save)
                              .iconSize(13.0)
                              .font(Tokens::Type::Label, QFont::Medium)
                              .variant(ButtonVariant::Primary)
                              .radius(Tokens::Radius::Md)
                              .controlHeight(Tokens::ControlSize::Md)
                              .onClick([this]() { saveTransformedCopy(); })
                              .grow(1.0),
                          ui::Btn(QStringLiteral("Reset"))
                              .font(Tokens::Type::Label, QFont::Medium)
                              .variant(ButtonVariant::Subtle)
                              .radius(Tokens::Radius::Md)
                              .controlHeight(Tokens::ControlSize::Md)
                              .onClick([this]() {
                                m_col.resetTransform();
                                applyTransformToDisplay(true);
                              }))));

  m_lightboxWrap->addChild(m_inspectorWrap, 0.0);
}

void ViewerApp::toggleInspector() {
  m_inspectorOpen = !m_inspectorOpen;
  m_infoBtn->setActive(m_inspectorOpen);
  QPointer<ViewerApp> self(this);
  Motion::revealWidth(m_inspectorWrap, m_inspectorOpen, kInspectorWidth, nullptr, 200, [self]() {
    auto* raw = self.data();
    if (!raw) return;
    raw->m_win->relayoutIfDirty(false);
    raw->positionStageOverlays();
  });
  m_win->relayoutIfDirty(true);
  positionStageOverlays();
}

void ViewerApp::applyTransformToDisplay(bool resetView) {
  const auto* cur = m_col.current();
  if (!cur || !m_currentEntry || m_currentEntry->image.isNull()) return;

  const auto& tr = m_col.transform();
  const QImage& baseImg = (!m_fallbackAnimFrames.empty())
                              ? m_currentEntry->fallbackAnimFrames[m_fallbackAnimIdx % m_currentEntry->fallbackAnimFrames.size()]
                              : m_currentEntry->image;
  QImage disp = transformImage(baseImg);

  // If using fallback animation frames, pre-transform them once on transform change so ticks stay O(1)
  if (!m_currentEntry->fallbackAnimFrames.empty()) {
    m_fallbackAnimFrames.clear();
    m_fallbackAnimFrames.reserve(m_currentEntry->fallbackAnimFrames.size());
    for (const auto& f : m_currentEntry->fallbackAnimFrames) {
      m_fallbackAnimFrames.push_back(transformImage(f));
    }
  }

  // If streaming animation via Glycin, flush ring buffer so upcoming frames stream with the new transform
  if (m_animSession) {
    const bool wasPlaying = m_animPlaying;
    stopAnimation(false);
    m_animPlaying = wasPlaying;
    if (m_animPlaying) {
      m_animTimer->start(std::max(16, m_currentAnimDelayMs));
      pumpAnimPrefetch();
    }
  }

  QSize logicalOrig = m_currentEntry->origSize;
  if (tr.rotationDeg == 90 || tr.rotationDeg == 270) {
    logicalOrig.transpose();
  }
  m_canvas->setImage(disp, logicalOrig, m_currentEntry->isFullRes, resetView,
                     m_currentEntry->hasAlpha, m_currentEntry->isVector);

  const PhotoMetaText meta = formatPhotoMeta(*cur, *m_currentEntry, logicalOrig);
  m_insDims->setText(meta.dimsWithMp);
  m_insAspect->setText(meta.aspect);
  m_insFormat->setText(m_currentEntry->format);
  m_insColor->setText(meta.colorSpace);

  QString trTxt = QStringLiteral("%1°").arg(tr.rotationDeg);
  if (tr.flipH) trTxt += QStringLiteral(" · Flip H");
  if (tr.flipV) trTxt += QStringLiteral(" · Flip V");
  m_insTransform->setText(trTxt);
  m_transformActionRow->setVisibleInLayout(!tr.isIdentity());

  const auto& ex = m_currentEntry->exif;
  const bool hasExif = ex.hasCameraInfo() || !ex.dateTaken.empty();
  m_exifBox->setVisibleInLayout(hasExif);
  if (hasExif) {
    m_insCamera->setText(ex.camera.empty() ? QStringLiteral("—") : QString::fromStdString(ex.camera));
    m_insLens->setText(ex.lens.empty() ? QStringLiteral("—") : QString::fromStdString(ex.lens));
    const std::string exp = ex.exposureSummary();
    m_insExposure->setText(exp.empty() ? QStringLiteral("—") : QString::fromStdString(exp));
    m_insDate->setText(ex.dateTaken.empty() ? QStringLiteral("—") : QString::fromStdString(ex.dateTaken));
  }

  m_whisperLblText = QStringLiteral("%1 × %2  ·  %3  ·  %4  ·  %5")
                         .arg(logicalOrig.width())
                         .arg(logicalOrig.height())
                         .arg(meta.aspect, m_currentEntry->format, meta.bytes);
  m_whisperLbl->setText(m_whisperLblText);

  m_win->relayoutIfDirty(false);
  positionStageOverlays();
}

void ViewerApp::showPhotoDetailsSheet() {
  namespace ui = lerp::kit::ui;
  const auto* cur = m_col.current();
  if (!cur || !m_currentEntry) return;

  auto makeDetailRow = [](IconId ic, const QString& title, const QString& value) {
    return ui::ActionRow(title)
        .icon(ic)
        .subtitle(value.isEmpty() ? QStringLiteral("—") : value);
  };

  const QSize sz = m_currentEntry->origSize;
  const PhotoMetaText meta = formatPhotoMeta(*cur, *m_currentEntry, sz);

  PreferencesGroup* fileGrp = ui::PreferencesGroup(QStringLiteral("File & Image"))
      .rows(
          makeDetailRow(IconId::FileText, QStringLiteral("Filename"), QString::fromStdString(cur->name)),
          makeDetailRow(IconId::Maximize2, QStringLiteral("Dimensions"),
                        QStringLiteral("%1 × %2 (%3 · %4)").arg(sz.width()).arg(sz.height()).arg(meta.mp, meta.aspect)),
          makeDetailRow(IconId::Gallery, QStringLiteral("Format & Size"),
                        QStringLiteral("%1 · %2").arg(m_currentEntry->format, meta.bytes)),
          makeDetailRow(IconId::Palette, QStringLiteral("Color Space"), meta.colorSpace),
          makeDetailRow(IconId::Folder, QStringLiteral("Location"),
                        QFileInfo(QString::fromStdString(cur->path.string())).absolutePath()));

  const auto& ex = m_currentEntry->exif;
  PreferencesGroup* exifGrp = nullptr;
  if (ex.hasCameraInfo() || !ex.dateTaken.empty()) {
    exifGrp = ui::PreferencesGroup(QStringLiteral("Camera & EXIF"));
    if (!ex.camera.empty())
      exifGrp->addRow(makeDetailRow(IconId::Camera, QStringLiteral("Camera"), QString::fromStdString(ex.camera)));
    if (!ex.lens.empty())
      exifGrp->addRow(makeDetailRow(IconId::Eye, QStringLiteral("Lens"), QString::fromStdString(ex.lens)));
    const std::string exp = ex.exposureSummary();
    if (!exp.empty())
      exifGrp->addRow(makeDetailRow(IconId::Sliders, QStringLiteral("Exposure"), QString::fromStdString(exp)));
    if (!ex.dateTaken.empty())
      exifGrp->addRow(makeDetailRow(IconId::Calendar, QStringLiteral("Captured"), QString::fromStdString(ex.dateTaken)));
  }

  PreferencesGroup* actGrp = ui::PreferencesGroup(QStringLiteral("Actions"))
      .rows(
          ui::ButtonRow(QStringLiteral("Set as Desktop Wallpaper"))
              .startIcon(IconId::Wallpaper)
              .tone(RowTone::Suggested)
              .onActivated([this]() {
                m_win->hideOverlay();
                setAsWallpaper();
              }),
          ui::ButtonRow(QStringLiteral("Copy Image to Clipboard"))
              .startIcon(IconId::Copy)
              .onActivated([this]() {
                m_win->hideOverlay();
                copyCurrentImage();
              }));

  ScrollView* scroll = ui::Scroll()
      .contentPadding(Tokens::Space::Xs, Tokens::Space::None)
      .contentSpacing(Tokens::Space::Md)
      .height(360.0)
      .children(
          ui::Child(fileGrp, 0.0),
          ui::When(exifGrp != nullptr, [exifGrp]() { return ui::Child(exifGrp, 0.0); }),
          ui::Child(actGrp, 0.0));

  BottomSheetSpec spec;
  spec.title = QStringLiteral("Photo Details");
  spec.content = scroll;
  spec.maxWidth = 520.0;
  spec.maxHeight = 460.0;
  showBottomSheet(m_win, spec);
}

// Lightbox Menus, File Dialogs & System Actions

void ViewerApp::copyTextToClipboard(const QString& text, const QString& toastMsg) {
  if (auto* cb = QGuiApplication::clipboard()) {
    cb->setText(text);
    m_win->showToast(toastMsg, ToastTone::Neutral, 1500);
  }
}

void ViewerApp::confirmDestructive(const QString& heading, const QString& body,
                                   const QString& actionLabel, std::function<void()> onConfirm) {
  AlertDialogSpec spec;
  spec.icon = IconId::Trash;
  spec.heading = heading;
  spec.body = body;
  spec.responses = {
      {QStringLiteral("cancel"), QStringLiteral("Cancel"), RowTone::Default, false},
      {QStringLiteral("confirm"), actionLabel, RowTone::Destructive, true},
  };
  spec.onResponse = [cb = std::move(onConfirm)](const QString& resp) {
    if (resp == QLatin1String("confirm") && cb) cb();
  };
  showAlertDialog(m_win, spec);
}

void ViewerApp::openAppMenu() {
  const QPointF anchor = m_menuBtn->mapToScene(QPointF(m_menuBtn->width(), m_menuBtn->height() + Tokens::Space::Xs));
  openMenuAt(anchor);
}

void ViewerApp::openCanvasContextMenu(QPointF windowPos) {
  openMenuAt(windowPos);
}

void ViewerApp::openMenuAt(QPointF windowPos) {
  const bool hasImg = (m_col.current() != nullptr);
  const bool hasTransform = hasImg && !m_col.transform().isIdentity();
  std::vector<MenuItem> items;
  items.push_back({QStringLiteral("Open Image…"), QStringLiteral("Ctrl+O"), IconId::Gallery,
                   false, false, true, false, [this]() { promptOpenPath(); }});
  items.push_back({QStringLiteral("Open Folder…"), {}, IconId::Folder,
                   false, false, true, false, [this]() { promptOpenFolder(); }});
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Actual Size (100%)"), QStringLiteral("1"), IconId::ZoomIn,
                   false, false, hasImg, false, [this]() { m_canvas->zoomToActual(); }});
  items.push_back({QStringLiteral("Fit to Window"), QStringLiteral("0"), IconId::Maximize2,
                   m_canvas->isFitMode(), false, hasImg, false, [this]() { m_canvas->zoomToFit(); }});
  items.push_back({QStringLiteral("Show Filmstrip"), QStringLiteral("G"), IconId::Gallery,
                   m_filmstripOpen, false, m_col.size() > 1, false, [this]() { toggleFilmstrip(); }});
  items.push_back({QStringLiteral("Transparency Grid"), QStringLiteral("B"), IconId::Grid,
                   m_canvas->showCheckerboard(), false, hasImg, false, [this]() { toggleCheckerboard(); }});
  items.push_back({QStringLiteral("Photo Details…"), QStringLiteral("Alt+Enter"), IconId::Info,
                   false, false, hasImg, false, [this]() { showPhotoDetailsSheet(); }});
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Set as Wallpaper"), QStringLiteral("W"), IconId::Wallpaper,
                   false, false, hasImg, false, [this]() { setAsWallpaper(); }});
  items.push_back({QStringLiteral("Copy Image"), QStringLiteral("Ctrl+C"), IconId::Copy,
                   false, false, hasImg, false, [this]() { copyCurrentImage(); }});
  items.push_back({QStringLiteral("Copy File Path"), QStringLiteral("Ctrl+Shift+C"), IconId::FileText,
                   false, false, hasImg, false, [this]() { copyCurrentPath(); }});
  items.push_back({QStringLiteral("Save Transformed Copy…"), QStringLiteral("Ctrl+S"), IconId::Save,
                   false, false, hasTransform, false, [this]() { saveTransformedCopy(); }});
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Move to Trash"), QStringLiteral("Del"), IconId::Trash,
                   false, true, hasImg, false, [this]() { deleteCurrentImage(false); }});
  items.push_back({QStringLiteral("Keyboard Shortcuts"), QStringLiteral("F1"), IconId::Keyboard,
                   false, false, true, false, [this]() { showShortcuts(); }});
  items.push_back({QStringLiteral("About Photos"), {}, IconId::Info,
                   false, false, true, false, [this]() { showAbout(); }});
  showContextMenu(m_win, windowPos, items, 232.0);
}

void ViewerApp::promptOpenPath() {
  FileChooserSpec spec;
  spec.mode = FileChooserMode::OpenFiles;
  spec.title = QStringLiteral("Open Image");
  spec.acceptLabel = QStringLiteral("Open");
  if (const auto* cur = m_col.current()) {
    spec.currentFolder = QFileInfo(QString::fromStdString(cur->path.string())).absolutePath();
  } else {
    spec.currentFolder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  }
  QStringList imagePatterns;
  const auto exts = lerp::viewer::ImageCollection::supportedExtensions();
  imagePatterns.reserve(static_cast<qsizetype>(exts.size()));
  for (std::string_view ext : exts) {
    imagePatterns.push_back(QStringLiteral("*") + QString::fromUtf8(ext.data(), static_cast<qsizetype>(ext.size())));
  }
  spec.filters = {
      {QStringLiteral("Images"), std::move(imagePatterns)},
      {QStringLiteral("All Files"), {QStringLiteral("*")}},
  };
  spec.onAccept = [this](const QStringList& paths) {
    std::vector<std::filesystem::path> stdPaths;
    for (const QString& p : paths) stdPaths.emplace_back(p.toStdString());
    if (!stdPaths.empty()) enqueueScan(std::move(stdPaths));
  };
  showFileChooser(m_win, spec);
}

void ViewerApp::promptOpenFolder() {
  FileChooserSpec spec;
  spec.mode = FileChooserMode::OpenFolder;
  spec.title = QStringLiteral("Open Image Folder");
  spec.acceptLabel = QStringLiteral("Open");
  if (const auto* cur = m_col.current()) {
    spec.currentFolder = QFileInfo(QString::fromStdString(cur->path.string())).absolutePath();
  } else {
    spec.currentFolder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
  }
  spec.onAccept = [this](const QStringList& paths) {
    if (!paths.isEmpty()) enqueueScan({paths.first().toStdString()});
  };
  showFileChooser(m_win, spec);
}

void ViewerApp::setAsWallpaper() {
  const auto* cur = m_col.current();
  if (!cur) return;
  const QString wpPath = QString::fromStdString(cur->path.string());
  const QString wpName = QString::fromStdString(cur->name);

  // Set wallpaper via org.freedesktop.portal.Wallpaper.
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected()) {
    m_win->showToast(QStringLiteral("Session D-Bus unavailable"), ToastTone::Danger);
    return;
  }

  QDBusMessage msg = QDBusMessage::createMethodCall(
      QStringLiteral("org.freedesktop.portal.Desktop"),
      QStringLiteral("/org/freedesktop/portal/desktop"),
      QStringLiteral("org.freedesktop.portal.Wallpaper"),
      QStringLiteral("SetWallpaperURI"));
  QVariantMap opts;
  opts.insert(QStringLiteral("show-preview"), false);
  opts.insert(QStringLiteral("set-on"), QStringLiteral("background"));
  msg << QString() << QUrl::fromLocalFile(wpPath).toString() << opts;

  auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(msg, 5000), this);
  connect(watcher, &QDBusPendingCallWatcher::finished, this,
          [this, wpName](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusMessage reply = w->reply();
            if (reply.type() == QDBusMessage::ErrorMessage) {
              m_win->showToast(QStringLiteral("Could not update desktop wallpaper"),
                               ToastTone::Danger);
              return;
            }
            m_win->showToast(QStringLiteral("Wallpaper set to %1").arg(wpName),
                             ToastTone::Success, 2200);
          });
}

void ViewerApp::saveTransformedCopy() {
  const auto* cur = m_col.current();
  if (!cur || !m_currentEntry || m_currentEntry->image.isNull()) return;
  const QFileInfo fi(QString::fromStdString(cur->path.string()));
  const QString suffix = fi.suffix().isEmpty() ? QStringLiteral("png") : fi.suffix();
  FileChooserSpec spec;
  spec.mode = FileChooserMode::SaveFile;
  spec.title = QStringLiteral("Save Transformed Copy");
  spec.acceptLabel = QStringLiteral("Save");
  spec.currentFolder = fi.absolutePath();
  spec.currentName = fi.completeBaseName() + QStringLiteral("_edited.") + suffix;
  spec.filters = {
      {QStringLiteral("Images"), {QStringLiteral("*.png"), QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.webp")}},
      {QStringLiteral("All Files"), {QStringLiteral("*")}},
  };
  spec.onAccept = [this, origPath = QString::fromStdString(cur->path.string()),
                   tr = m_col.transform(),
                   fallback = m_currentEntry->image](const QStringList& paths) {
    if (paths.isEmpty()) return;
    setBusy(true);
    m_pipeline.enqueueSave(SaveJob{origPath, paths.first(), tr, fallback});
  };
  showFileChooser(m_win, spec);
}

void ViewerApp::copyCurrentImage() {
  if (!m_currentEntry || m_currentEntry->image.isNull()) return;
  if (auto* cb = QGuiApplication::clipboard()) {
    cb->setImage(transformImage(m_currentEntry->image));
    m_win->showToast(QStringLiteral("Image copied to clipboard"), ToastTone::Neutral, 1800);
  }
}

void ViewerApp::copyCurrentPath() {
  const auto* cur = m_col.current();
  if (!cur) return;
  copyTextToClipboard(QString::fromStdString(cur->path.string()), QStringLiteral("File path copied"));
}

void ViewerApp::deleteCurrentImage(bool permanent) {
  const auto* cur = m_col.current();
  if (!cur) return;
  const QString path = QString::fromStdString(cur->path.string());
  const QString name = QString::fromStdString(cur->name);
  auto perform = [this, path, name, permanent]() {
    bool ok = false;
    if (permanent) {
      std::error_code ec;
      ok = std::filesystem::remove(path.toStdString(), ec);
    } else {
      ok = QFile::moveToTrash(path);
    }
    if (!ok) {
      m_win->showToast(QStringLiteral("Failed to remove %1").arg(name), ToastTone::Danger);
      return;
    }
    m_pipeline.invalidateCache(path);
    m_col.removeCurrent();
    m_library.removePhotoPath(path.toStdString());
    m_library.saveState();
    syncSidebarBadges();
    m_filmstrip->setItems(m_col.items(), m_col.currentIndex());
    loadCurrentImage();
    m_win->showToast(permanent ? QStringLiteral("Deleted %1").arg(name)
                               : QStringLiteral("Moved %1 to Trash").arg(name),
                     ToastTone::Neutral, 2400);
  };
  if (permanent) {
    confirmDestructive(
        QStringLiteral("Delete Permanently?"),
        QStringLiteral("\"%1\" will be permanently deleted and cannot be recovered.").arg(name),
        QStringLiteral("Delete"),
        std::move(perform));
  } else {
    perform();
  }
}

void ViewerApp::showAbout() {
  AboutDialogSpec spec;
  spec.icon = IconId::Gallery;
  spec.applicationName = QStringLiteral("Photos");
  spec.version = QStringLiteral("1.0.0");
  spec.developerName = QStringLiteral("Lerp Desktop");
  spec.summary = QStringLiteral("Hardware-accelerated image viewer and photo library with sandboxed Glycin decoding, ICC color management, and EXIF inspection.");
  spec.license = QStringLiteral("GPL-3.0");
  showAboutDialog(m_win, spec);
}

void ViewerApp::showShortcuts() {
  m_win->showShortcutsSheet(QStringLiteral("Image Viewer"), {
      {QStringLiteral("View & Zoom"), {
          {QStringLiteral("Scroll Wheel / + / -"), QStringLiteral("Cursor-anchored zoom in / out")},
          {QStringLiteral("Double-Click / 1 / 0"), QStringLiteral("Toggle 100% Actual Size / Fit to Window")},
          {QStringLiteral("Click & Drag"), QStringLiteral("Pan zoomed image")},
          {QStringLiteral("G / B / I"), QStringLiteral("Toggle Filmstrip / Transparency Grid / Inspector")},
          {QStringLiteral("Alt+Enter"), QStringLiteral("Open Photo Details sheet")},
          {QStringLiteral("F11 / Escape"), QStringLiteral("Fullscreen / Exit fullscreen or fit")},
      }},
      {QStringLiteral("Navigation & Actions"), {
          {QStringLiteral("Left / Right / Home / End"), QStringLiteral("Previous / Next / First / Last image")},
          {QStringLiteral("Space"), QStringLiteral("Next image (or Play / Pause animation)")},
          {QStringLiteral("[ / ] / H / V"), QStringLiteral("Rotate CCW / CW / Flip Horizontal / Vertical")},
          {QStringLiteral("W / Ctrl+O / Ctrl+S"), QStringLiteral("Set as Wallpaper / Open / Save Copy")},
          {QStringLiteral("Ctrl+C / Ctrl+Shift+C"), QStringLiteral("Copy image / Copy file path")},
          {QStringLiteral("Del / Shift+Del"), QStringLiteral("Move to Trash / Delete permanently")},
      }},
  });
}
