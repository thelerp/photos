// Image viewer and library application (libglycin-2/QImageReader decode, Exiv2 metadata, histogram).
#include "ViewerApp.hpp"
#include "lerp/kit/AppEntry.hpp"

#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QKeySequence>
#include <QPointer>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>

using namespace lerp::kit;
using lerp::viewer::LibrarySection;
using lerp::viewer::PhotoRecord;
using lerp::viewer::ui::ViewerApp;

namespace {
auto makeCircularIconBtn(IconId icon, std::function<void()> onClick,
                         qreal size = Tokens::ControlSize::Sm,
                         qreal iconPx = 15.0,
                         ButtonVariant variant = ButtonVariant::Ghost) {
  return ui::Btn(icon)
      .iconSize(iconPx)
      .variant(variant)
      .circular(true)
      .controlHeight(size)
      .fixedWidth(size)
      .onClick(std::move(onClick));
}
} // namespace

ViewerApp::ViewerApp(int argc, char* argv[], bool pluginMode)
    : m_pluginMode(pluginMode)
    , m_ui(std::make_shared<UiDispatcher<ViewerApp>>(this)) {
  QImageReader::setAllocationLimit(512);

  ImageDecodePipeline::Callbacks cbs;
  auto ui = m_ui;
  cbs.postToUi = [ui](std::function<void()> fn) {
    UiDispatcher<ViewerApp>::post(ui, [ui, fn = std::move(fn)]() mutable {
      if (ui->owner) fn();
    });
  };
  cbs.onScanDone = [this](lerp::viewer::ImageCollection col) {
    m_col = std::move(col);
    m_filmstrip->setItems(m_col.items(), m_col.currentIndex());
    syncFilmstripVisibility(true);
    loadCurrentImage();
    m_win->relayoutIfDirty(true);
    positionStageOverlays();
  };
  cbs.onLibraryScanDone = [this](std::vector<PhotoRecord> scanned) {
    setBusy(false);
    m_libraryScanned = true;
    m_library.setScannedPhotos(std::move(scanned));
    syncWatchedFoldersWatcher();
    rebuildSidebar();
    refreshGalleryView(false);
  };
  cbs.onDecodeDone = [this](std::shared_ptr<DecodedEntry> entry, std::uint64_t gen, bool resetView) {
    if (m_loadGen.load(std::memory_order_acquire) != gen) return;
    setBusy(false);
    presentDecodedEntry(std::move(entry), resetView);
  };
  cbs.onVectorRerasterDone = [this](QImage img, std::uint64_t gen) {
    if (m_loadGen.load(std::memory_order_acquire) != gen) return;
    if (!m_currentEntry || !m_currentEntry->isVector || img.isNull()) return;
    m_canvas->updateVectorImage(img);
  };
  cbs.onAnimFrameDone = [this](AnimFrameResult res, std::uint64_t animGen) {
    onAnimFrameReady(std::move(res), animGen);
  };
  cbs.onSaveDone = [this](bool ok, QString target) {
    setBusy(false);
    if (ok) {
      m_win->showToast(QStringLiteral("Saved %1").arg(QFileInfo(target).fileName()),
                       ToastTone::Success, 2200);
      enqueueScan({target.toStdString()});
    } else {
      m_win->showToast(QStringLiteral("Failed to save %1").arg(target), ToastTone::Danger);
    }
  };
  m_pipeline.start(std::move(cbs));

  m_animTimer = new QTimer(this);
  m_animTimer->setSingleShot(true);
  connect(m_animTimer, &QTimer::timeout, this, [this]() { advanceAnimFrame(); });

  m_svgRerasterTimer = new QTimer(this);
  m_svgRerasterTimer->setSingleShot(true);
  connect(m_svgRerasterTimer, &QTimer::timeout, this, [this]() {
    if (!m_currentEntry || !m_currentEntry->isVector || !m_pendingSvgTarget.isValid()) return;
    const std::uint64_t gen = m_loadGen.load(std::memory_order_acquire);
    m_pipeline.enqueueVectorReraster(m_currentEntry->path,
                                     m_pendingSvgTarget.width(),
                                     m_pendingSvgTarget.height(),
                                     m_col.transform(),
                                     gen);
  });

  m_fsWatcher = new QFileSystemWatcher(this);
  m_fsRescanTimer = new QTimer(this);
  m_fsRescanTimer->setSingleShot(true);
  connect(m_fsWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
    if (m_fsRescanTimer) m_fsRescanTimer->start(600);
  });
  connect(m_fsRescanTimer, &QTimer::timeout, this, [this]() {
    enqueueLibraryScan();
  });

  WindowConfig cfg;
  cfg.title = QStringLiteral("Photos");
  cfg.appId = QStringLiteral("org.lerp.ImageViewer");
  cfg.width = 1220;
  cfg.height = 780;
  cfg.minWidth = 740;
  cfg.minHeight = 500;
  cfg.windowRadius = Tokens::Radius::Window;
  cfg.showHeader = false; // Full-height Sidebar owns left column from y=0 to bottom
  cfg.frameBgRole = ColorRole::Transparent; // Lets compositor blur shine through frosted sidebar
  m_win = new Window(cfg);
  if (m_pluginMode) setParent(m_win);

  m_library.loadState();
  syncWatchedFoldersWatcher();

  buildUi();
  bindShortcuts();

  bool openFilmstripArg = false;
  bool openInspectorArg = false;
  bool forceGalleryArg = false;
  std::vector<std::filesystem::path> paths;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i] || argv[i][0] == '\0') continue;
    const std::string_view arg(argv[i]);
    if (arg == "--filmstrip") {
      openFilmstripArg = true;
    } else if (arg == "--inspector") {
      openInspectorArg = true;
    } else if (arg == "--gallery") {
      forceGalleryArg = true;
    } else if (argv[i][0] != '-') {
      paths.emplace_back(argv[i]);
    }
  }
  if (openFilmstripArg) toggleFilmstrip();
  if (openInspectorArg) toggleInspector();

  m_win->contentRoot()->setOnDrop([this](const QList<QUrl>& urls, Qt::DropAction) {
    std::vector<std::filesystem::path> dropped;
    for (const QUrl& u : urls) {
      if (!u.isLocalFile()) continue;
      const QString p = u.toLocalFile();
      if (QFileInfo::exists(p)) dropped.emplace_back(p.toStdString());
    }
    if (dropped.empty()) return;
    if (!std::filesystem::is_directory(dropped.front())) {
      setViewMode(1);
      enqueueScan(std::move(dropped));
    } else {
      m_library.addWatchedFolder(dropped.front());
      m_library.saveState();
      m_activeSection = LibrarySection::Folder;
      m_activeKey = lerp::viewer::PhotoLibrary::canonicalFolderKey(dropped.front());
      setViewMode(0);
      syncWatchedFoldersWatcher();
      rebuildSidebar();
      enqueueLibraryScan();
    }
  });
  const bool openDirectlyInLightbox = !forceGalleryArg && !paths.empty() &&
                                      !std::filesystem::is_directory(paths.front());
  if (openDirectlyInLightbox) {
    setViewMode(1);
    loadCurrentImage();
    m_win->relayoutIfDirty(true);
    enqueueScan(std::move(paths));
  } else {
    if (!paths.empty() && std::filesystem::is_directory(paths.front())) {
      m_library.addWatchedFolder(paths.front());
      m_activeSection = LibrarySection::Folder;
      m_activeKey = lerp::viewer::PhotoLibrary::canonicalFolderKey(paths.front());
      syncWatchedFoldersWatcher();
    }
    setViewMode(0);
    rebuildSidebar();
    m_win->relayoutIfDirty(true);
    enqueueLibraryScan();
  }
}

ViewerApp::~ViewerApp() {
  m_loadGen.fetch_add(1, std::memory_order_release);
  stopAnimation(true);
  if (m_svgRerasterTimer) m_svgRerasterTimer->stop();
  if (m_fsRescanTimer) m_fsRescanTimer->stop();
  if (m_ui) m_ui->shutdown();
  m_pipeline.stop();
  if (!m_pluginMode) {
    delete m_win;
    m_win = nullptr;
  }
}

QString ViewerApp::badgeCountStr(std::size_t c) {
  return c > 0 ? QString::number(c) : QString();
}

void ViewerApp::syncFavoriteButton(bool fav) {
  if (!m_favBtn) return;
  m_favBtn->setActive(fav);
  m_favBtn->setVariant(fav ? ButtonVariant::Danger : ButtonVariant::Ghost);
}

void ViewerApp::setBusy(bool busy) {
  if (!m_busySpinner) return;
  m_busySpinner->setSpinning(busy);
  if (m_busySpinner->isVisible() != busy) {
    m_busySpinner->setVisible(busy);
    if (auto* p = qobject_cast<FlexItem*>(m_busySpinner->parentItem())) p->markLayoutDirty();
    if (m_win) m_win->relayoutIfDirty(false);
  }
}

void ViewerApp::syncDensityButtons(int density) {
  m_currentDensity = std::clamp(density, 0, 2);
  static constexpr std::array<IconId, 3> kDensityIcons = {IconId::Square, IconId::Grid, IconId::Columns3};
  if (m_densityBtn) {
    m_densityBtn->setIcon(kDensityIcons[static_cast<std::size_t>(m_currentDensity)]);
  }
}

void ViewerApp::buildUi() {
  namespace ui = lerp::kit::ui;
  // Left: Full-Height Native Sidebar (y = 0 to bottom)
  m_sideAddBtn = makeCircularIconBtn(IconId::Plus, [this]() { openAddMenu(m_sideAddBtn); });
  m_sidebar = ui::Sidebar()
      .selectionStyle(SidebarSelectionStyle::Neutral)
      .titleHeader(m_win, QStringLiteral("Photos"), m_sideAddBtn)
      .onSelected([this](const QString& id) { onSidebarSelected(id); });

  // Right: Clean Borderless HeaderBar + Dual-Mode Content Pane
  m_galHeaderActions = ui::HStack()
      .align(FlexAlign::Center)
      .spacing(Tokens::Space::Xs)
      .children(
          makeCircularIconBtn(IconId::Search, [this]() { openGallerySearch(); })
              .ref(m_searchToggleBtn),
          ui::HStack()
              .ref(m_searchWrap)
              .align(FlexAlign::Center)
              .spacing(Tokens::Space::Xs)
              .visible(false)
              .children(
                  ui::SearchField(QStringLiteral("Search photos…"))
                      .ref(m_searchField)
                      .showNavigation(false)
                      .also([](SearchField* sf) { sf->setFixedWidth(196.0); })
                      .onTextChanged([this](const QString& q) {
                        m_searchQuery = q.trimmed().toStdString();
                        refreshGalleryView(true);
                      }),
                  makeCircularIconBtn(IconId::X, [this]() { closeGallerySearch(); },
                                      Tokens::ControlSize::Xs, 12.0)),
          ui::Btn(QStringLiteral("Select"))
              .ref(m_selectBtn)
              .font(Tokens::Type::BodySm, QFont::Medium)
              .variant(ButtonVariant::Ghost)
              .radius(Tokens::Radius::Pill)
              .also([](Button* b) { b->setCornerCurve(CornerCurve::Circular); })
              .controlHeight(Tokens::ControlSize::Sm)
              .onClick([this]() { toggleSelectMode(); }),
          makeCircularIconBtn(IconId::Grid, [this]() {
            const int next = (m_currentDensity + 1) % 3;
            syncDensityButtons(next);
            m_galleryCanvas->setDensity(next);
          }).ref(m_densityBtn),
          makeCircularIconBtn(IconId::MoreVertical, [this]() { openGalleryMenu(); })
              .ref(m_galMenuBtn));
  syncDensityButtons(1);

  m_lbHeaderActions = ui::HStack()
      .align(FlexAlign::Center)
      .spacing(Tokens::Space::Xs)
      .visible(false)
      .children(
          makeCircularIconBtn(IconId::Heart, [this]() { toggleCurrentPhotoFavorite(); })
              .ref(m_favBtn),
          makeCircularIconBtn(IconId::Gallery, [this]() { toggleFilmstrip(); })
              .ref(m_filmstripBtn),
          makeCircularIconBtn(IconId::Info, [this]() { toggleInspector(); })
              .ref(m_infoBtn),
          makeCircularIconBtn(IconId::MoreVertical, [this]() { openAppMenu(); })
              .ref(m_menuBtn));

  m_headerBar = ui::HeaderBar()
      .heightPx(Tokens::ControlSize::Header)
      .attachTo(m_win, /*showControls=*/true)
      .left(
          makeCircularIconBtn(IconId::PanelLeft, [this]() { toggleSidebar(); })
              .ref(m_sidebarToggleBtn)
              .active(m_sidebarOpen),
          makeCircularIconBtn(IconId::ChevL, [this]() { enterGalleryFromLightbox(); })
              .ref(m_backBtn)
              .visible(false),
          ui::WindowTitle(QStringLiteral("All Photos"))
              .ref(m_windowTitle)
              .align(FlexAlign::Start),
          ui::Spinner(16.0)
              .ref(m_busySpinner)
              .color(ColorRole::TextMuted)
              .spinning(false)
              .visible(false))
      .right(
          ui::Child(m_galHeaderActions, 0.0),
          ui::Child(m_lbHeaderActions, 0.0));

  m_viewStack = ui::ViewStack();
  m_mainPane = ui::VStack()
      .bg(ColorRole::WindowBg, Tokens::Radius::None)
      .children(
          ui::Child(m_headerBar, 0.0),
          ui::Child(m_viewStack, 1.0));

  buildGalleryView();
  buildLightboxView();
  buildInspectorDrawer();

  // Mount Responsive OverlaySplitView
  m_splitView = ui::OverlaySplitView()
      .collapseBreakpoint(760.0)
      .sidebar(m_sidebar, 224.0)
      .content(m_mainPane)
      .frostedSidebar(true)
      .onCollapsedChanged([self = QPointer<ViewerApp>(this)](bool) {
        auto* raw = self.data();
        if (!raw || !raw->m_splitView) return;
        if (raw->m_viewMode == 0) {
          raw->m_sidebarOpen = raw->m_splitView->isSidebarShown();
          if (raw->m_sidebarToggleBtn) raw->m_sidebarToggleBtn->setActive(raw->m_sidebarOpen);
          raw->positionGalleryOverlays();
        }
      });
  m_win->contentRoot()->addChild(m_splitView, 1.0);
}

void ViewerApp::buildLightboxView() {
  namespace ui = lerp::kit::ui;
  // MODE 1: INSTANT LIGHTBOX VIEW (Stage + Filmstrip + Collapsible Inspector)
  m_canvas = new PhotoStageCanvas();
  m_canvas->setOnZoomChanged([this](bool fitMode, qreal scale) { syncZoomLabel(fitMode, scale); });
  m_canvas->setOnNeedFullRes([this]() { requestFullResUpgrade(); });
  m_canvas->setOnNeedVectorReraster([this](int w, int h) { scheduleVectorReraster(w, h); });
  m_canvas->setOnContextMenu([this](QPointF pos) { openCanvasContextMenu(pos); });

  m_filmstrip = new FilmstripCanvas();
  m_filmstrip->setOnSelect([this](std::size_t idx) {
    if (m_col.selectIndex(idx)) loadCurrentImage();
  });

  m_lightboxWrap = ui::HStack()
      .spacing(Tokens::Space::None)
      .children(
          ui::VStack()
              .ref(m_sheet)
              .bg(ColorRole::WindowBg, Tokens::Radius::None)
              .clip(true)
              .grow(1.0)
              .children(
                  // Stage container (holds GPU PhotoStageCanvas + Floating Overlays)
                  ui::VStack()
                      .ref(m_stageHost)
                      .clip(true)
                      .grow(1.0)
                      .children(
                          ui::Child(m_canvas, 1.0),
                          ui::StatusPage(QStringLiteral("No Image Open"),
                                         QStringLiteral("Open an image or folder, or return to your photo library."))
                              .ref(m_emptyPage)
                              .icon(IconId::Gallery)
                              .primaryAction(QStringLiteral("Open Image"), [this]() { promptOpenPath(); })
                              .secondaryAction(QStringLiteral("Back to Gallery"), [this]() { enterGalleryFromLightbox(); })
                              .grow(1.0)
                              .also([](StatusPage* p) { p->setVisibleInLayout(false); })),
                  // Collapsible Filmstrip at bottom of stage (wrapped in FlexItem for Motion::revealHeight)
                  ui::VStack()
                      .ref(m_filmstripWrap)
                      .fixedHeight(kFilmstripHeight)
                      .visible(false)
                      .children(ui::Child(m_filmstrip, 0.0))));

  m_viewStack->addPage(QStringLiteral("lightbox"), QStringLiteral("Lightbox"), IconId::Maximize2, m_lightboxWrap);

  // Floating Overlays inside StageHost
  // 1. Left / Right Floating Edge Navigation Circles
  m_edgePrevBtn = makeCircularIconBtn(IconId::ChevL, [this]() { stepPrev(); },
                                      Tokens::ControlSize::Lg, 17.0, ButtonVariant::Subtle)
      .z(20.0)
      .also([](Button* b) { b->setVisible(false); })
      .mount(m_stageHost);

  m_edgeNextBtn = makeCircularIconBtn(IconId::ChevR, [this]() { stepNext(); },
                                      Tokens::ControlSize::Lg, 17.0, ButtonVariant::Subtle)
      .z(20.0)
      .also([](Button* b) { b->setVisible(false); })
      .mount(m_stageHost);

  // 2. Clean Single-Capsule Floating Bottom-Center Stage HUD (zero nested boxes!)
  auto makeHudDivider = []() {
    return ui::Divider(true)
        .color(ColorRole::BorderStrong)
        .height(14.0)
        .opacity(0.55);
  };

  m_hudPill = ui::HStack()
      .padding(Tokens::Space::Xs, Tokens::Space::Sm)
      .spacing(Tokens::Space::Xs)
      .align(FlexAlign::Center)
      .bg(ColorRole::PopoverBg, Tokens::Radius::Pill)
      .curve(CornerCurve::Circular)
      .z(22.0)
      .also([](FlexItem* f) { f->setVisible(false); })
      .children(
          makeCircularIconBtn(IconId::ZoomOut, [this]() { m_canvas->zoomBy(1.0 / 1.25); }),
          ui::Btn(QStringLiteral("Fit"))
              .ref(m_zoomBtn)
              .font(Tokens::Type::Label, QFont::Medium)
              .variant(ButtonVariant::Ghost)
              .radius(Tokens::Radius::Pill)
              .also([](Button* b) { b->setCornerCurve(CornerCurve::Circular); })
              .controlHeight(Tokens::ControlSize::Sm)
              .fixedWidth(46.0)
              .onClick([this]() { m_canvas->toggleFitActual(); }),
          makeCircularIconBtn(IconId::ZoomIn, [this]() { m_canvas->zoomBy(1.25); }),
          makeHudDivider(),
          makeCircularIconBtn(IconId::RotateCcw, [this]() {
            m_col.rotateCcw();
            applyTransformToDisplay(true);
          }),
          makeCircularIconBtn(IconId::RotateCw, [this]() {
            m_col.rotateCw();
            applyTransformToDisplay(true);
          }),
          makeCircularIconBtn(IconId::FlipH, [this]() {
            m_col.toggleFlipH();
            applyTransformToDisplay(false);
          }),
          makeHudDivider(),
          makeCircularIconBtn(IconId::Pause, [this]() { toggleAnimPlayback(); },
                              Tokens::ControlSize::Sm, 14.0)
              .ref(m_animPlayBtn)
              .visible(false),
          makeCircularIconBtn(IconId::Maximize2, [this]() { toggleFullscreen(); },
                              Tokens::ControlSize::Sm, 14.0))
      .mount(m_stageHost);

  // 3. Floating Bottom-Left Metadata Pill (clickable -> opens Details Sheet)
  m_whisperPill = ui::HStack()
      .padding(Tokens::Space::Xs, Tokens::Space::Md)
      .align(FlexAlign::Center)
      .bg(ColorRole::PopoverBg, Tokens::Radius::Pill)
      .curve(CornerCurve::Circular)
      .z(21.0)
      .also([](FlexItem* f) { f->setVisible(false); })
      .onClick([this]() { toggleInspector(); })
      .children(
          ui::Text()
              .ref(m_whisperLbl)
              .fontSize(Tokens::Type::Caption)
              .color(ColorRole::TextMuted))
      .mount(m_stageHost);

  connect(m_stageHost, &QQuickItem::widthChanged, this, [this]() { positionStageOverlays(); });
  connect(m_stageHost, &QQuickItem::heightChanged, this, [this]() { positionStageOverlays(); });
}

void ViewerApp::positionStageOverlays() {
  if (!m_stageHost) return;
  const qreal w = m_stageHost->width();
  const qreal h = m_stageHost->height();
  const bool hasImg = (m_col.current() != nullptr);
  const bool multi = m_col.size() > 1;

  const bool showEdges = hasImg && multi && w > 240.0;
  m_edgePrevBtn->setX(Tokens::Space::Md);
  m_edgePrevBtn->setY((h - m_edgePrevBtn->height()) * 0.5);
  m_edgeNextBtn->setX(w - m_edgeNextBtn->width() - Tokens::Space::Md);
  m_edgeNextBtn->setY((h - m_edgeNextBtn->height()) * 0.5);
  if (showEdges != m_edgeNavShown) {
    m_edgeNavShown = showEdges;
    Motion::fadeVisible(m_edgePrevBtn, showEdges, 150, 0.97);
    Motion::fadeVisible(m_edgeNextBtn, showEdges, 150, 0.97);
  }

  const bool showHud = hasImg && w > 300.0 && h > 120.0;
  m_hudPill->relayout(true);
  const qreal hudW = std::max<qreal>(m_hudPill->implicitWidth(), 240.0);
  const qreal hudH = std::max<qreal>(m_hudPill->implicitHeight(), Tokens::ControlSize::Lg);
  m_hudPill->setWidth(hudW);
  m_hudPill->setHeight(hudH);
  m_hudPill->setX((w - hudW) * 0.5);
  m_hudPill->setY(h - hudH - Tokens::Space::Md);
  if (showHud != m_hudShown) {
    m_hudShown = showHud;
    Motion::fadeVisible(m_hudPill, showHud, 150, 0.97);
  }

  const bool showWhisper = hasImg && !m_whisperLblText.isEmpty() && w > 640.0 && h > 140.0;
  if (showWhisper || m_whisperPill->isVisible()) {
    m_whisperPill->relayout(true);
    const qreal ww = std::min<qreal>(m_whisperPill->implicitWidth(), (w - hudW) * 0.5 - Tokens::Space::Xxl);
    const qreal wh = std::max<qreal>(m_whisperPill->implicitHeight(), Tokens::ControlSize::Xs);
    m_whisperPill->setWidth(std::max<qreal>(40.0, ww));
    m_whisperPill->setHeight(wh);
    m_whisperPill->setX(Tokens::Space::Md);
    m_whisperPill->setY(h - wh - Tokens::Space::Xl);
  }
  if (showWhisper != m_whisperShown) {
    m_whisperShown = showWhisper;
    Motion::fadeVisible(m_whisperPill, showWhisper, 150, 0.97);
  }
}

void ViewerApp::bindShortcuts() {
  auto addLbKey = [this](const QKeySequence& seq, std::function<void()> fn) {
    m_win->addShortcut(seq, [this, cb = std::move(fn)]() {
      if (m_viewMode == 1) cb();
    });
  };

  addLbKey(QKeySequence(Qt::Key_Right), [this]() { stepNext(); });
  addLbKey(QKeySequence(Qt::Key_Left), [this]() { stepPrev(); });
  addLbKey(QKeySequence(Qt::Key_Space), [this]() {
    if (m_isAnimated) toggleAnimPlayback();
    else stepNext();
  });
  addLbKey(QKeySequence(Qt::Key_Home), [this]() {
    if (m_col.first()) loadCurrentImage();
  });
  addLbKey(QKeySequence(Qt::Key_End), [this]() {
    if (m_col.last()) loadCurrentImage();
  });

  // Zoom shortcuts (work in both Gallery and Lightbox)
  addLbKey(QKeySequence(QStringLiteral("+")), [this]() { m_canvas->zoomBy(1.25); });
  addLbKey(QKeySequence(QStringLiteral("=")), [this]() { m_canvas->zoomBy(1.25); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl++")), [this]() {
    if (m_viewMode == 0) m_galleryCanvas->zoomTilesBy(1.18);
    else m_canvas->zoomBy(1.25);
  });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+=")), [this]() {
    if (m_viewMode == 0) m_galleryCanvas->zoomTilesBy(1.18);
    else m_canvas->zoomBy(1.25);
  });
  addLbKey(QKeySequence(QStringLiteral("-")), [this]() { m_canvas->zoomBy(1.0 / 1.25); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+-")), [this]() {
    if (m_viewMode == 0) m_galleryCanvas->zoomTilesBy(1.0 / 1.18);
    else m_canvas->zoomBy(1.0 / 1.25);
  });
  addLbKey(QKeySequence(QStringLiteral("1")), [this]() { m_canvas->zoomToActual(); });
  addLbKey(QKeySequence(QStringLiteral("0")), [this]() { m_canvas->zoomToFit(); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+0")), [this]() {
    if (m_viewMode == 0) m_galleryCanvas->resetTileZoom();
    else m_canvas->zoomToFit();
  });
  addLbKey(QKeySequence(QStringLiteral("F")), [this]() { m_canvas->zoomToFit(); });

  // Transforms
  addLbKey(QKeySequence(QStringLiteral("]")), [this]() {
    m_col.rotateCw();
    applyTransformToDisplay(true);
  });
  addLbKey(QKeySequence(QStringLiteral("Ctrl+R")), [this]() {
    m_col.rotateCw();
    applyTransformToDisplay(true);
  });
  addLbKey(QKeySequence(QStringLiteral("[")), [this]() {
    m_col.rotateCcw();
    applyTransformToDisplay(true);
  });
  addLbKey(QKeySequence(QStringLiteral("Ctrl+Shift+R")), [this]() {
    m_col.rotateCcw();
    applyTransformToDisplay(true);
  });
  addLbKey(QKeySequence(QStringLiteral("H")), [this]() {
    m_col.toggleFlipH();
    applyTransformToDisplay(false);
  });
  addLbKey(QKeySequence(QStringLiteral("V")), [this]() {
    m_col.toggleFlipV();
    applyTransformToDisplay(false);
  });

  // Panels & Actions
  addLbKey(QKeySequence(QStringLiteral("G")), [this]() { toggleFilmstrip(); });
  addLbKey(QKeySequence(QStringLiteral("B")), [this]() { toggleCheckerboard(); });
  addLbKey(QKeySequence(QStringLiteral("I")), [this]() { toggleInspector(); });
  addLbKey(QKeySequence(Qt::Key_F9), [this]() { toggleInspector(); });
  addLbKey(QKeySequence(QStringLiteral("Alt+Return")), [this]() { showPhotoDetailsSheet(); });
  addLbKey(QKeySequence(QStringLiteral("W")), [this]() { setAsWallpaper(); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+O")), [this]() { promptOpenPath(); });
  addLbKey(QKeySequence(QStringLiteral("Ctrl+S")), [this]() { saveTransformedCopy(); });
  addLbKey(QKeySequence(QStringLiteral("Ctrl+C")), [this]() { copyCurrentImage(); });
  addLbKey(QKeySequence(QStringLiteral("Ctrl+Shift+C")), [this]() { copyCurrentPath(); });
  m_win->addShortcut(QKeySequence(Qt::Key_F5), [this]() {
    if (m_viewMode == 0) enqueueLibraryScan();
    else loadCurrentImage(true);
  });
  m_win->addShortcut(QKeySequence(Qt::Key_F11), [this]() { toggleFullscreen(); });
  addLbKey(QKeySequence(Qt::Key_Delete), [this]() { deleteCurrentImage(false); });
  addLbKey(QKeySequence(QStringLiteral("Shift+Del")), [this]() { deleteCurrentImage(true); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this]() { m_win->close(); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+Q")), [this]() { m_win->close(); });
  m_win->addShortcut(QKeySequence(Qt::Key_F1), [this]() { showShortcuts(); });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+?")), [this]() { showShortcuts(); });
  m_win->addShortcut(QKeySequence(Qt::Key_Escape), [this]() {
    if (m_viewMode == 0) {
      if (m_searchOpen) {
        closeGallerySearch();
        return;
      }
      if (m_selectMode) toggleSelectMode();
      return;
    }
    if (m_win->visibility() == QWindow::FullScreen) {
      m_win->showNormal();
    } else if (m_inspectorOpen) {
      toggleInspector();
    } else if (!m_canvas->isFitMode()) {
      m_canvas->zoomToFit();
    } else {
      enterGalleryFromLightbox();
    }
  });
  m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+F")), [this]() {
    if (m_viewMode == 0) {
      openGallerySearch();
    }
  });
}

// Dual-Mode Switching (0 = Gallery, 1 = Lightbox)

void ViewerApp::setViewMode(int mode) {
  const bool modeChanged = (m_viewModeInitialized && m_viewMode != mode);
  m_viewMode = mode;
  m_viewModeInitialized = true;
  const bool isGal = (mode == 0);
  if (m_viewStack) {
    m_viewStack->setVisibleChildName(isGal ? QStringLiteral("gallery") : QStringLiteral("lightbox"));
  }

  m_sidebarToggleBtn->setVisibleInLayout(isGal);
  m_backBtn->setVisibleInLayout(!isGal);
  m_galHeaderActions->setVisibleInLayout(isGal);
  m_lbHeaderActions->setVisibleInLayout(!isGal);

  if (m_splitView) {
    m_splitView->setShowSidebar(isGal && m_sidebarOpen);
  }

  if (isGal) {
    stopAnimation(false);
    if (m_svgRerasterTimer) m_svgRerasterTimer->stop();
    syncGalleryHeader();
  } else if (m_selectBar && m_selectBarShown) {
    m_selectBarShown = false;
    Motion::fadeVisible(m_selectBar, false, 150, 0.97);
  }
  m_win->relayoutIfDirty(true);
  positionGalleryOverlays();
  positionStageOverlays();

  if (modeChanged) {
    Motion::stop(isGal ? m_lightboxWrap : m_galleryWrap, "motion_fade_in");
    Motion::stop(isGal ? m_lbHeaderActions : m_galHeaderActions, "motion_fade_in");
    Motion::stop(isGal ? static_cast<QQuickItem*>(m_backBtn)
                       : static_cast<QQuickItem*>(m_sidebarToggleBtn),
                 "motion_fade_in");

    Motion::fadeIn(isGal ? m_galleryWrap : m_lightboxWrap, 160, 0.985);
    Motion::fadeIn(isGal ? m_galHeaderActions : m_lbHeaderActions, 160, 0.985);
    Motion::fadeIn(isGal ? static_cast<QQuickItem*>(m_sidebarToggleBtn)
                         : static_cast<QQuickItem*>(m_backBtn),
                   160, 0.985);
  }
}

void ViewerApp::enterGalleryFromLightbox() {
  setViewMode(0);
  if (!m_libraryScanned) {
    rebuildSidebar();
    enqueueLibraryScan();
  } else {
    syncSidebarBadges();
    m_sidebar->setSelectedId(activeSidebarId(), false);
    refreshGalleryView(false);
  }
}

void ViewerApp::toggleSidebar() {
  if (!m_splitView) return;
  m_sidebarOpen = !m_splitView->isSidebarShown();
  m_splitView->setShowSidebar(m_sidebarOpen);
  m_sidebarToggleBtn->setActive(m_sidebarOpen);
  m_win->relayoutIfDirty(true);
  positionGalleryOverlays();
}

void ViewerApp::toggleCurrentPhotoFavorite() {
  const auto* cur = m_col.current();
  if (!cur) return;
  const std::string p = cur->path.string();
  const bool nowFav = m_library.toggleFavorite(p);
  m_library.saveState();
  syncFavoriteButton(nowFav);
  m_sidebar->setItemBadge(QStringLiteral("favorites"), badgeCountStr(m_library.favoritesCount()));
  m_win->showToast(nowFav ? QStringLiteral("Added to Favorites") : QStringLiteral("Removed from Favorites"),
                   ToastTone::Neutral, 1300);
}

// Lightbox Navigation, Animation & Decode Pipeline Dispatch

void ViewerApp::syncZoomLabel(bool fitMode, qreal scale) {
  if (!m_zoomBtn) return;
  if (fitMode) {
    m_zoomBtn->setText(QStringLiteral("Fit"));
  } else {
    const int pct = std::max(1, static_cast<int>(std::lround(scale * 100.0)));
    m_zoomBtn->setText(QStringLiteral("%1%").arg(pct));
  }
}

void ViewerApp::syncFilmstripVisibility(bool animate) {
  if (!m_filmstripWrap) return;
  const bool want = m_filmstripOpen && m_col.size() > 1;
  if (want == m_filmstripShown && animate) return;
  m_filmstripShown = want;
  if (animate) {
    QPointer<ViewerApp> self(this);
    Motion::revealHeight(m_filmstripWrap, want, kFilmstripHeight, 190, [self]() {
      auto* raw = self.data();
      if (!raw) return;
      raw->m_sheet->markLayoutDirty();
      raw->m_win->relayoutIfDirty(false);
      raw->positionStageOverlays();
    });
  } else {
    Motion::stop(m_filmstripWrap, "motion_reveal_h");
    m_filmstripWrap->setClip(false);
    m_filmstripWrap->setFixedHeight(kFilmstripHeight);
    m_filmstripWrap->setOpacity(1.0);
    m_filmstripWrap->setVisibleInLayout(want);
  }
}

void ViewerApp::toggleFilmstrip() {
  m_filmstripOpen = !m_filmstripOpen;
  m_filmstripBtn->setActive(m_filmstripOpen);
  syncFilmstripVisibility(true);
  m_sheet->markLayoutDirty();
  m_win->relayoutIfDirty(true);
  positionStageOverlays();
}

void ViewerApp::toggleCheckerboard() {
  m_canvas->setShowCheckerboard(!m_canvas->showCheckerboard());
  m_win->showToast(m_canvas->showCheckerboard() ? QStringLiteral("Transparency grid on")
                                                : QStringLiteral("Transparency grid off"),
                   ToastTone::Neutral, 1400);
}

void ViewerApp::stopAnimation(bool releaseSession) {
  if (m_animTimer) m_animTimer->stop();
  m_animRing.clear();
  ++m_animGen;
  m_animInFlight = false;
  m_animWaitingForFrame = false;
  m_pipeline.cancelPendingAnimFrames();
  if (releaseSession) {
    m_animSession.reset();
    m_fallbackAnimFrames.clear();
    m_fallbackAnimDelaysMs.clear();
    m_fallbackAnimIdx = 0;
    m_isAnimated = false;
    m_animPlaying = false;
  }
}

void ViewerApp::pumpAnimPrefetch() {
  if (!m_isAnimated || !m_animPlaying || m_animInFlight || !m_currentEntry) return;
  if (!m_animSession || m_animRing.size() >= kMaxAnimRingFrames) return;
  m_animInFlight = true;
  m_pipeline.enqueueAnimFrame(m_animSession, m_currentEntry->path, m_col.transform(), true, m_animGen);
}

void ViewerApp::onAnimFrameReady(AnimFrameResult res, std::uint64_t animGen) {
  if (animGen != m_animGen) return;
  m_animInFlight = false;
  if (res.session) m_animSession = std::move(res.session);

  if (res.reachedEnd || res.frame.isNull()) {
    m_animPlaying = false;
    if (m_animTimer) m_animTimer->stop();
    if (m_animPlayBtn) m_animPlayBtn->setIcon(IconId::Play);
    return;
  }

  m_animRing.push_back(BufferedAnimFrame{std::move(res.frame), std::max(16, res.delayMs)});
  if (m_animWaitingForFrame && m_animPlaying) {
    m_animWaitingForFrame = false;
    advanceAnimFrame();
  } else {
    pumpAnimPrefetch();
  }
}

void ViewerApp::scheduleVectorReraster(int targetW, int targetH) {
  if (!m_currentEntry || !m_currentEntry->isVector) return;
  m_pendingSvgTarget = QSize(targetW, targetH);
  if (m_svgRerasterTimer) m_svgRerasterTimer->start(75);
}

void ViewerApp::syncWatchedFoldersWatcher() {
  if (!m_fsWatcher) return;
  QStringList desired;
  std::unordered_set<std::string> seen;
  constexpr std::size_t kMaxWatchedDirs = 64;

  auto addDir = [&](const std::filesystem::path& p) {
    if (seen.size() >= kMaxWatchedDirs) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(p, ec)) return;
    const std::string key = lerp::viewer::PhotoLibrary::canonicalFolderKey(p);
    if (!key.empty() && seen.insert(key).second) {
      desired.push_back(QString::fromStdString(key));
    }
  };

  for (const auto& wf : m_library.watchedFolders()) {
    const std::filesystem::path root(wf);
    addDir(root);
    // Also watch immediate non-hidden child folders (e.g. ~/Pictures/Screenshots, ~/Pictures/Wallpapers)
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(
             root, std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (seen.size() >= kMaxWatchedDirs) break;
      std::error_code dec;
      if (!entry.is_directory(dec)) continue;
      const std::string name = entry.path().filename().string();
      if (!name.empty() && name[0] != '.') addDir(entry.path());
    }
  }

  const QStringList existing = m_fsWatcher->directories();
  QStringList toRemove;
  for (const QString& d : existing) {
    if (!desired.contains(d)) toRemove.push_back(d);
  }
  if (!toRemove.isEmpty()) m_fsWatcher->removePaths(toRemove);

  QStringList toAdd;
  for (const QString& d : desired) {
    if (!existing.contains(d)) toAdd.push_back(d);
  }
  if (!toAdd.isEmpty()) m_fsWatcher->addPaths(toAdd);
}

void ViewerApp::toggleAnimPlayback() {
  if (!m_isAnimated) return;
  m_animPlaying = !m_animPlaying;
  m_animPlayBtn->setIcon(m_animPlaying ? IconId::Pause : IconId::Play);
  if (m_animPlaying) {
    m_animTimer->start(std::max(16, m_currentAnimDelayMs));
    pumpAnimPrefetch();
  } else {
    m_animTimer->stop();
  }
}

void ViewerApp::advanceAnimFrame() {
  if (!m_isAnimated || !m_animPlaying) {
    m_animTimer->stop();
    return;
  }

  if (m_animSession) {
    if (m_animRing.empty()) {
      m_animWaitingForFrame = true;
      pumpAnimPrefetch();
      return;
    }
    BufferedAnimFrame next = std::move(m_animRing.front());
    m_animRing.pop_front();
    // Already transformed & GPU-normalized on worker thread (no UI-thread rotation).
    m_canvas->updateAnimationFrame(next.frame);
    m_currentAnimDelayMs = std::max(16, next.delayMs);
    m_animTimer->start(m_currentAnimDelayMs);
    pumpAnimPrefetch();
    return;
  }

  if (m_fallbackAnimFrames.size() <= 1) {
    m_animTimer->stop();
    return;
  }
  m_fallbackAnimIdx = (m_fallbackAnimIdx + 1) % m_fallbackAnimFrames.size();
  m_canvas->updateAnimationFrame(m_fallbackAnimFrames[m_fallbackAnimIdx]);
  m_currentAnimDelayMs = std::max(16, m_fallbackAnimDelaysMs[m_fallbackAnimIdx % m_fallbackAnimDelaysMs.size()]);
  m_animTimer->start(m_currentAnimDelayMs);
}

void ViewerApp::stepNext() {
  if (m_col.next()) loadCurrentImage();
}

void ViewerApp::stepPrev() {
  if (m_col.prev()) loadCurrentImage();
}

void ViewerApp::toggleFullscreen() {
  if (m_win->visibility() == QWindow::FullScreen) m_win->showNormal();
  else m_win->showFullScreen();
}

void ViewerApp::enqueueScan(std::vector<std::filesystem::path> paths) {
  setViewMode(1);
  setBusy(true);
  m_pipeline.enqueueScan(std::move(paths));
}

void ViewerApp::enqueueLibraryScan() {
  setBusy(true);
  std::vector<std::filesystem::path> roots;
  for (const auto& s : m_library.watchedFolders()) roots.emplace_back(s);
  std::unordered_set<std::string> favs;
  for (const auto& r : m_library.allPhotos()) if (r.isFavorite) favs.insert(r.pathStr);
  m_pipeline.enqueueLibraryScan(std::move(roots), std::move(favs));
}

int ViewerApp::targetDecodeEdge() const noexcept {
  const qreal dpr = m_win ? m_win->effectiveDevicePixelRatio() : 1.0;
  const qreal maxDim = m_win ? std::max<qreal>(m_win->width(), m_win->height()) : 1280.0;
  return std::clamp(static_cast<int>(std::ceil(maxDim * dpr * 1.6)), 1600, 3200);
}

void ViewerApp::scheduleNeighborPrefetch() {
  if (m_col.size() <= 1) return;
  const std::size_t n = m_col.size();
  const std::size_t cur = m_col.currentIndex();
  const std::size_t nextIdx = (cur + 1) % n;
  const std::size_t prevIdx = (cur + n - 1) % n;
  std::vector<QString> paths;
  paths.push_back(QString::fromStdString(m_col.items()[nextIdx].path.string()));
  if (prevIdx != nextIdx) {
    paths.push_back(QString::fromStdString(m_col.items()[prevIdx].path.string()));
  }
  m_pipeline.enqueuePrefetch(std::move(paths), targetDecodeEdge());
}

void ViewerApp::requestFullResUpgrade() {
  const auto* cur = m_col.current();
  if (!cur || m_fullResRequested || !m_currentEntry || m_currentEntry->isFullRes) return;
  m_fullResRequested = true;
  const QString pathStr = QString::fromStdString(cur->path.string());
  const std::uint64_t gen = m_loadGen.load(std::memory_order_acquire);
  setBusy(true);
  m_pipeline.enqueueDecode(pathStr, 0, true, gen);
}

void ViewerApp::loadCurrentImage(bool forceReload) {
  stopAnimation(true);
  if (m_svgRerasterTimer) m_svgRerasterTimer->stop();
  m_animPlayBtn->setVisibleInLayout(false);
  m_fullResRequested = false;

  const auto* cur = m_col.current();
  const bool hasImg = (cur != nullptr);
  m_canvas->setVisible(hasImg);
  m_emptyPage->setVisibleInLayout(!hasImg);
  syncFilmstripVisibility(true);
  if (hasImg) m_filmstrip->setActiveIndex(m_col.currentIndex());

  if (!cur) {
    setBusy(false);
    m_windowTitle->setTitle(QStringLiteral("Photos"));
    m_windowTitle->setSubtitle(QString());
    m_whisperLblText.clear();
    m_whisperLbl->setText(QString());
    m_canvas->clear();
    m_currentEntry.reset();
    positionStageOverlays();
    return;
  }

  const QString pathStr = QString::fromStdString(cur->path.string());
  const QString nameStr = QString::fromStdString(cur->name);
  const QString sizeStr = QString::fromStdString(lerp::viewer::ImageCollection::formatBytes(cur->sizeBytes));

  syncFavoriteButton(m_library.isFavorite(cur->path.string()));
  m_windowTitle->setTitle(nameStr);
  m_windowTitle->setSubtitle(
      m_col.size() > 1
          ? QStringLiteral("%1 / %2").arg(m_col.currentIndex() + 1).arg(m_col.size())
          : QString());

  m_insName->setText(nameStr);
  m_insSize->setText(sizeStr);
  m_insFolder->setText(QFileInfo(pathStr).absolutePath());
  m_win->relayoutIfDirty(false);

  const std::uint64_t gen = m_loadGen.fetch_add(1, std::memory_order_acq_rel) + 1;

  if (!forceReload) {
    if (auto hit = m_pipeline.tryGetCached(pathStr, false);
        hit && !hit->image.isNull() && !hit->isAnimated) {
      setBusy(false);
      presentDecodedEntry(std::move(hit), true);
      scheduleNeighborPrefetch();
      return;
    }
  } else {
    m_pipeline.invalidateCache(pathStr);
  }

  setBusy(true);
  m_pipeline.enqueueDecode(pathStr, targetDecodeEdge(), false, gen);
  positionStageOverlays();
}

void ViewerApp::presentDecodedEntry(std::shared_ptr<DecodedEntry> entry, bool resetView) {
  m_currentEntry = std::move(entry);
  if (!m_currentEntry || m_currentEntry->image.isNull()) {
    m_canvas->clear();
    m_whisperLblText = QStringLiteral("Failed to decode image");
    m_whisperLbl->setText(m_whisperLblText);
    positionStageOverlays();
    return;
  }

  stopAnimation(true);
  m_animSession = m_currentEntry->animSession;
  m_fallbackAnimFrames = m_currentEntry->fallbackAnimFrames;
  m_fallbackAnimDelaysMs = m_currentEntry->fallbackAnimDelaysMs;
  m_fallbackAnimIdx = 0;

  const bool hasAnim = m_currentEntry->isAnimated &&
                       (m_animSession != nullptr || m_fallbackAnimFrames.size() > 1);
  m_isAnimated = hasAnim;
  m_animPlaying = hasAnim;
  m_currentAnimDelayMs = std::max(16, m_currentEntry->firstFrameDelayMs > 0
                                          ? m_currentEntry->firstFrameDelayMs
                                          : (!m_fallbackAnimDelaysMs.empty() ? m_fallbackAnimDelaysMs.front() : 40));
  m_animPlayBtn->setVisibleInLayout(hasAnim);

  m_histogram->setHistogram(m_currentEntry->histogram);
  applyTransformToDisplay(resetView);

  if (hasAnim) {
    m_animPlayBtn->setIcon(IconId::Pause);
    m_animTimer->start(m_currentAnimDelayMs);
    pumpAnimPrefetch();
  }
  scheduleNeighborPrefetch();
}

QImage ViewerApp::transformImage(const QImage& src) const {
  return applyImageTransform(src, m_col.transform());
}

LERPKIT_APP_ENTRY("view", "org.lerp.ImageViewer", "Photos", lerp::viewer::ui::ViewerApp)
