#pragma once

#include "GalleryWidgets.hpp"
#include "ImageCore.h"
#include "ImageDecodePipeline.hpp"
#include "PhotoLibrary.h"
#include "PhotoStageCanvas.hpp"
#include "lerp/kit/LerpKit.hpp"

#include <QFileSystemWatcher>
#include <QImage>
#include <QObject>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QTimer>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace lerpos::viewer::ui {

// Main Lerp Photos Application
class ViewerApp final : public QObject {
public:
  ViewerApp(int argc, char* argv[], bool pluginMode);
  ~ViewerApp() override;

  [[nodiscard]] lerp::kit::Window* window() const noexcept { return m_win; }

private:
  struct PhotoMetaText {
    QString aspect;
    QString mp;
    QString bytes;
    QString colorSpace;
    QString dimsWithMp;
  };

  static constexpr qreal kInspectorWidth = 296.0;
  static constexpr qreal kFilmstripHeight = 74.0;

  // Core window, lightbox stage, shortcuts & decode pipeline dispatch (ViewerApp.cpp)
  static QString badgeCountStr(std::size_t c);
  void syncFavoriteButton(bool fav);
  void setBusy(bool busy);
  void syncDensityButtons(int density);
  void buildUi();
  void buildLightboxView();
  void positionStageOverlays();
  void bindShortcuts();
  void setViewMode(int mode);
  void enterGalleryFromLightbox();
  void toggleSidebar();
  void toggleCurrentPhotoFavorite();
  void syncZoomLabel(bool fitMode, qreal scale);
  void syncFilmstripVisibility(bool animate);
  void toggleFilmstrip();
  void toggleCheckerboard();
  void toggleAnimPlayback();
  void advanceAnimFrame();
  void stopAnimation(bool releaseSession);
  void pumpAnimPrefetch();
  void onAnimFrameReady(AnimFrameResult res, std::uint64_t animGen);
  void scheduleVectorReraster(int targetW, int targetH);
  void syncWatchedFoldersWatcher();
  void stepNext();
  void stepPrev();
  void toggleFullscreen();
  void enqueueScan(std::vector<std::filesystem::path> paths);
  void enqueueLibraryScan();
  [[nodiscard]] int targetDecodeEdge() const noexcept;
  void scheduleNeighborPrefetch();
  void requestFullResUpgrade();
  void loadCurrentImage(bool forceReload = false);
  void presentDecodedEntry(std::shared_ptr<DecodedEntry> entry, bool resetView);
  [[nodiscard]] QImage transformImage(const QImage& src) const;

  // Gallery view, sidebar, search, selection & album/folder dialogs (ViewerGallery.cpp)
  void buildGalleryView();
  void positionGalleryOverlays();
  void openGallerySearch();
  void closeGallerySearch();
  void setSelectModeActive(bool on);
  void toggleSelectMode();
  void syncSelectBar();
  [[nodiscard]] QString activeSectionTitle() const;
  [[nodiscard]] QString activeSidebarId() const;
  void syncGalleryHeader();
  void onSidebarSelected(const QString& id);
  void selectSection(lerpos::viewer::LibrarySection sec, std::string key = {});
  void syncSidebarBadges();
  void rebuildSidebar();
  void refreshGalleryView(bool resetScroll);
  void openGalleryIndexInLightbox(std::size_t idx);
  void toggleGalleryIndexFavorite(std::size_t idx);
  void toggleGalleryIndexSelect(std::size_t idx);
  void openAddMenu(lerp::kit::Button* anchorBtn);
  void openGalleryTileMenu(std::size_t idx, QPointF pos);
  void openGalleryMenu();
  void batchFavoriteSelected();
  void showBatchAlbumMenu();
  void batchTrashSelected();
  void promptCreateAlbum(bool addSelected = false);
  void promptAddWatchedFolder();

  // Inspector drawer, EXIF details, lightbox menus & file actions (ViewerInspector.cpp)
  static PhotoMetaText formatPhotoMeta(const lerpos::viewer::ImageItem& item,
                                       const DecodedEntry& entry,
                                       const QSize& logicalOrig);
  lerp::kit::Label* addFormValueRow(lerp::kit::FormLayout* form, const QString& key);
  void buildInspectorDrawer();
  void toggleInspector();
  void applyTransformToDisplay(bool resetView);
  void showPhotoDetailsSheet();
  void copyTextToClipboard(const QString& text, const QString& toastMsg);
  void confirmDestructive(const QString& heading, const QString& body,
                          const QString& actionLabel, std::function<void()> onConfirm);
  void openAppMenu();
  void openCanvasContextMenu(QPointF windowPos);
  void openMenuAt(QPointF windowPos);
  void promptOpenPath();
  void promptOpenFolder();
  void setAsWallpaper();
  void saveTransformedCopy();
  void copyCurrentImage();
  void copyCurrentPath();
  void deleteCurrentImage(bool permanent);
  void showAbout();
  void showShortcuts();

  bool m_pluginMode = false;
  int m_viewMode = 0; // 0 = Gallery, 1 = Lightbox
  bool m_viewModeInitialized = false;
  int m_currentDensity = 1;
  bool m_sidebarOpen = true;
  bool m_searchOpen = false;
  bool m_libraryScanned = false;
  bool m_selectMode = false;
  bool m_selectBarShown = false;
  bool m_edgeNavShown = false;
  bool m_hudShown = false;
  bool m_whisperShown = false;
  bool m_inspectorOpen = false;
  bool m_filmstripOpen = false;
  bool m_filmstripShown = false;
  bool m_fullResRequested = false;
  std::atomic<std::uint64_t> m_loadGen{0};

  lerp::kit::Window* m_win = nullptr;
  std::shared_ptr<lerp::kit::UiDispatcher<ViewerApp>> m_ui;
  ImageDecodePipeline m_pipeline;
  lerpos::viewer::PhotoLibrary m_library;
  lerpos::viewer::LibrarySection m_activeSection = lerpos::viewer::LibrarySection::AllPhotos;
  std::string m_activeKey;
  std::string m_searchQuery;
  std::vector<lerpos::viewer::PhotoRecord> m_galleryFiltered;
  std::unordered_set<std::string> m_selectedPaths;

  lerpos::viewer::ImageCollection m_col;
  std::shared_ptr<DecodedEntry> m_currentEntry;

  struct BufferedAnimFrame {
    QImage frame;
    int delayMs = 40;
  };
  static constexpr std::size_t kMaxAnimRingFrames = 3;

  QFileSystemWatcher* m_fsWatcher = nullptr;
  QTimer* m_fsRescanTimer = nullptr;
  QTimer* m_svgRerasterTimer = nullptr;
  QSize m_pendingSvgTarget;

  QTimer* m_animTimer = nullptr;
  std::shared_ptr<GlycinAnimationSession> m_animSession;
  std::deque<BufferedAnimFrame> m_animRing;
  std::vector<QImage> m_fallbackAnimFrames;
  std::vector<int> m_fallbackAnimDelaysMs;
  std::size_t m_fallbackAnimIdx = 0;
  std::uint64_t m_animGen = 0;
  int m_currentAnimDelayMs = 40;
  bool m_isAnimated = false;
  bool m_animPlaying = false;
  bool m_animInFlight = false;
  bool m_animWaitingForFrame = false;

  lerp::kit::OverlaySplitView* m_splitView = nullptr;
  lerp::kit::Sidebar* m_sidebar = nullptr;
  lerp::kit::FlexItem* m_mainPane = nullptr;
  lerp::kit::ViewStack* m_viewStack = nullptr;
  lerp::kit::HeaderBar* m_headerBar = nullptr;
  lerp::kit::WindowTitle* m_windowTitle = nullptr;
  lerp::kit::Spinner* m_busySpinner = nullptr;

  lerp::kit::Button* m_sideAddBtn = nullptr;
  lerp::kit::Button* m_sidebarToggleBtn = nullptr;
  lerp::kit::Button* m_backBtn = nullptr;
  lerp::kit::FlexItem* m_galHeaderActions = nullptr;
  lerp::kit::Button* m_searchToggleBtn = nullptr;
  lerp::kit::FlexItem* m_searchWrap = nullptr;
  lerp::kit::SearchField* m_searchField = nullptr;
  lerp::kit::Button* m_selectBtn = nullptr;
  lerp::kit::Button* m_densityBtn = nullptr;
  lerp::kit::Button* m_galMenuBtn = nullptr;
  lerp::kit::FlexItem* m_lbHeaderActions = nullptr;
  lerp::kit::Button* m_favBtn = nullptr;
  lerp::kit::Button* m_filmstripBtn = nullptr;
  lerp::kit::Button* m_infoBtn = nullptr;
  lerp::kit::Button* m_menuBtn = nullptr;

  lerp::kit::FlexItem* m_galleryWrap = nullptr;
  lerp::kit::FlexItem* m_gallerySheet = nullptr;
  PhotoGalleryCanvas* m_galleryCanvas = nullptr;
  lerp::kit::StatusPage* m_galleryEmpty = nullptr;
  lerp::kit::FlexItem* m_selectBar = nullptr;
  lerp::kit::Label* m_selectCountLbl = nullptr;

  lerp::kit::FlexItem* m_lightboxWrap = nullptr;
  lerp::kit::FlexItem* m_sheet = nullptr;
  lerp::kit::FlexItem* m_stageHost = nullptr;
  PhotoStageCanvas* m_canvas = nullptr;
  lerp::kit::StatusPage* m_emptyPage = nullptr;
  lerp::kit::FlexItem* m_filmstripWrap = nullptr;
  FilmstripCanvas* m_filmstrip = nullptr;

  lerp::kit::Button* m_edgePrevBtn = nullptr;
  lerp::kit::Button* m_edgeNextBtn = nullptr;
  lerp::kit::FlexItem* m_hudPill = nullptr;
  lerp::kit::Button* m_zoomBtn = nullptr;
  lerp::kit::Button* m_animPlayBtn = nullptr;
  lerp::kit::FlexItem* m_whisperPill = nullptr;
  lerp::kit::Label* m_whisperLbl = nullptr;
  QString m_whisperLblText;

  lerp::kit::FlexItem* m_inspectorWrap = nullptr;
  lerp::kit::FlexItem* m_inspector = nullptr;
  HistogramCanvas* m_histogram = nullptr;
  lerp::kit::Label* m_insName = nullptr;
  lerp::kit::Label* m_insDims = nullptr;
  lerp::kit::Label* m_insAspect = nullptr;
  lerp::kit::Label* m_insFormat = nullptr;
  lerp::kit::Label* m_insSize = nullptr;
  lerp::kit::Label* m_insColor = nullptr;
  lerp::kit::Label* m_insTransform = nullptr;
  lerp::kit::Label* m_insFolder = nullptr;

  lerp::kit::FormLayout* m_exifBox = nullptr;
  lerp::kit::Label* m_insCamera = nullptr;
  lerp::kit::Label* m_insLens = nullptr;
  lerp::kit::Label* m_insExposure = nullptr;
  lerp::kit::Label* m_insDate = nullptr;
  lerp::kit::FlexItem* m_transformActionRow = nullptr;
};

} // namespace lerpos::viewer::ui
