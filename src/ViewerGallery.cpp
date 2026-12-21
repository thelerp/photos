#include "ViewerApp.hpp"

#include <QDir>
#include <QFile>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

namespace lerpos::viewer::ui {

using namespace lerp::kit;
using lerpos::viewer::LibrarySection;
using lerpos::viewer::PhotoLibrary;

// MODE 0: Gallery View Construction & Overlays

void ViewerApp::buildGalleryView() {
  m_galleryWrap = new FlexItem(FlexDirection::Column);
  m_galleryWrap->setSpacing(Tokens::Space::None);
  m_viewStack->addPage(QStringLiteral("gallery"), QStringLiteral("Gallery"), IconId::Gallery, m_galleryWrap);

  m_gallerySheet = new FlexItem(FlexDirection::Column);
  m_gallerySheet->setBackground(ColorRole::WindowBg, Tokens::Radius::None);
  m_gallerySheet->setClip(true);
  m_galleryWrap->addChild(m_gallerySheet, 1.0);

  m_galleryCanvas = new PhotoGalleryCanvas();
  m_galleryCanvas->setOnOpenPhoto([this](std::size_t idx) { openGalleryIndexInLightbox(idx); });
  m_galleryCanvas->setOnToggleFavorite([this](std::size_t idx) { toggleGalleryIndexFavorite(idx); });
  m_galleryCanvas->setOnToggleSelect([this](std::size_t idx) { toggleGalleryIndexSelect(idx); });
  m_galleryCanvas->setOnContextMenu([this](std::size_t idx, QPointF pos) { openGalleryTileMenu(idx, pos); });
  m_galleryCanvas->setOnDensitySynced([this](int d) { syncDensityButtons(d); });
  m_gallerySheet->addChild(m_galleryCanvas, 1.0);

  m_galleryEmpty = new StatusPage();
  m_galleryEmpty->setIcon(IconId::Gallery);
  m_galleryEmpty->setTitle(QStringLiteral("No Photos Here"));
  m_galleryEmpty->setDescription(QStringLiteral("Open images or add a watched folder to populate this library view."));
  m_galleryEmpty->setPrimaryAction(QStringLiteral("Open Images"), [this]() { promptOpenPath(); });
  m_galleryEmpty->setSecondaryAction(QStringLiteral("Add Folder"), [this]() { promptAddWatchedFolder(); });
  m_galleryEmpty->setVisibleInLayout(false);
  m_gallerySheet->addChild(m_galleryEmpty, 1.0);

  // Floating Bottom-Center Multi-Select Action Capsule inside Gallery Sheet
  m_selectBar = new FlexItem(FlexDirection::Row, m_gallerySheet);
  m_selectBar->setPadding(Tokens::Space::Xs, Tokens::Space::Md);
  m_selectBar->setSpacing(Tokens::Space::Xs);
  m_selectBar->setAlign(FlexAlign::Center);
  m_selectBar->setBackground(ColorRole::PopoverBg, Tokens::Radius::Pill);
  m_selectBar->setCornerCurve(CornerCurve::Circular);
  m_selectBar->setZ(25.0);
  m_selectBar->setVisible(false);

  m_selectCountLbl = new Label();
  m_selectCountLbl->setFontSize(Tokens::Type::Label);
  m_selectCountLbl->setFontWeight(QFont::DemiBold);
  m_selectCountLbl->setColorRole(ColorRole::Text);
  m_selectBar->addChild(m_selectCountLbl, 0.0);

  auto addSelBtn = [&](IconId ic, const QString& txt, ButtonVariant var, std::function<void()> cb) {
    auto* b = new Button();
    b->setIcon(ic);
    b->setIconSize(13.0);
    b->setText(txt);
    b->setFontSize(Tokens::Type::Label);
    b->setVariant(var);
    b->setRadius(Tokens::Radius::Pill);
    b->setCornerCurve(CornerCurve::Circular);
    b->setControlHeight(Tokens::ControlSize::Sm);
    b->setOnClick(std::move(cb));
    m_selectBar->addChild(b, 0.0);
  };
  addSelBtn(IconId::Heart, QStringLiteral("Favorite"), ButtonVariant::Ghost, [this]() { batchFavoriteSelected(); });
  addSelBtn(IconId::FolderPlus, QStringLiteral("Album"), ButtonVariant::Ghost, [this]() { showBatchAlbumMenu(); });
  addSelBtn(IconId::Trash, QStringLiteral("Trash"), ButtonVariant::Danger, [this]() { batchTrashSelected(); });
  addSelBtn(IconId::Check, QStringLiteral("Done"), ButtonVariant::Primary, [this]() { toggleSelectMode(); });

  connect(m_gallerySheet, &QQuickItem::widthChanged, this, [this]() { positionGalleryOverlays(); });
  connect(m_gallerySheet, &QQuickItem::heightChanged, this, [this]() { positionGalleryOverlays(); });
}

void ViewerApp::positionGalleryOverlays() {
  if (!m_gallerySheet || !m_selectBar) return;
  const bool show = (m_viewMode == 0 && m_selectMode && !m_selectedPaths.empty());
  if (show || m_selectBar->isVisible()) {
    m_selectBar->relayout(true);
    const qreal bw = std::max<qreal>(m_selectBar->implicitWidth(), 360.0);
    const qreal bh = std::max<qreal>(m_selectBar->implicitHeight(), Tokens::ControlSize::HeaderSlim);
    m_selectBar->setSize(QSizeF(bw, bh));
    m_selectBar->setPosition(QPointF(std::round((m_gallerySheet->width() - bw) * 0.5),
                                     std::round(m_gallerySheet->height() - bh - Tokens::Space::Lg)));
  }
  if (show != m_selectBarShown) {
    m_selectBarShown = show;
    Motion::fadeVisible(m_selectBar, show, 150, 0.97);
  }
}

void ViewerApp::openGallerySearch() {
  if (m_searchOpen) {
    if (m_searchField) m_searchField->focusInput();
    return;
  }
  m_searchOpen = true;
  if (m_searchToggleBtn) {
    Motion::stop(m_searchToggleBtn, "motion_fade_in");
    m_searchToggleBtn->setVisibleInLayout(false);
  }
  if (m_searchWrap) m_searchWrap->setVisibleInLayout(true);
  m_win->relayoutIfDirty(true);
  if (m_searchWrap) Motion::fadeIn(m_searchWrap, 150, 0.985);
  if (m_searchField) m_searchField->focusInput();
}

void ViewerApp::closeGallerySearch() {
  if (!m_searchOpen && m_searchQuery.empty()) return;
  m_searchOpen = false;
  m_searchQuery.clear();
  if (m_searchField) m_searchField->setText({});
  if (m_searchWrap) {
    Motion::stop(m_searchWrap, "motion_fade_in");
    m_searchWrap->setVisibleInLayout(false);
  }
  if (m_searchToggleBtn) m_searchToggleBtn->setVisibleInLayout(true);
  refreshGalleryView(true);
  m_win->relayoutIfDirty(true);
  if (m_searchToggleBtn) Motion::fadeIn(m_searchToggleBtn, 150, 0.985);
}

// Sidebar Sections, Library Filtering & Selection

void ViewerApp::setSelectModeActive(bool on) {
  if (m_selectMode == on) return;
  m_selectMode = on;
  m_selectBtn->setActive(m_selectMode);
  m_selectBtn->setVariant(m_selectMode ? ButtonVariant::Subtle : ButtonVariant::Ghost);
  if (!m_selectMode) m_selectedPaths.clear();
  m_galleryCanvas->setSelectMode(m_selectMode);
  m_galleryCanvas->setSelectedPaths(m_selectedPaths);
  syncSelectBar();
}

void ViewerApp::toggleSelectMode() {
  setSelectModeActive(!m_selectMode);
}

void ViewerApp::syncSelectBar() {
  m_selectCountLbl->setText(QStringLiteral("%1 selected").arg(m_selectedPaths.size()));
  positionGalleryOverlays();
}

QString ViewerApp::activeSectionTitle() const {
  switch (m_activeSection) {
    case LibrarySection::AllPhotos:   return QStringLiteral("All Photos");
    case LibrarySection::Favorites:   return QStringLiteral("Favorites");
    case LibrarySection::Screenshots: return QStringLiteral("Screenshots");
    case LibrarySection::Recent:      return QStringLiteral("Recent");
    case LibrarySection::Folder: {
      const auto name = std::filesystem::path(m_activeKey).filename().string();
      return QString::fromStdString(name.empty() ? m_activeKey : name);
    }
    case LibrarySection::Album: {
      for (const auto& alb : m_library.albums()) {
        if (alb.id == m_activeKey) return QString::fromStdString(alb.name);
      }
      return QStringLiteral("Album");
    }
  }
  return QStringLiteral("Photos");
}

QString ViewerApp::activeSidebarId() const {
  switch (m_activeSection) {
    case LibrarySection::AllPhotos:   return QStringLiteral("all");
    case LibrarySection::Favorites:   return QStringLiteral("favorites");
    case LibrarySection::Screenshots: return QStringLiteral("screenshots");
    case LibrarySection::Recent:      return QStringLiteral("recent");
    case LibrarySection::Folder:      return QStringLiteral("folder:") + QString::fromStdString(m_activeKey);
    case LibrarySection::Album:       return QStringLiteral("album:") + QString::fromStdString(m_activeKey);
  }
  return QStringLiteral("all");
}

void ViewerApp::syncGalleryHeader() {
  if (m_viewMode != 0) return;
  m_windowTitle->setTitle(activeSectionTitle());
  const std::size_t n = m_galleryFiltered.size();
  m_windowTitle->setSubtitle(n == 0 ? QString()
                                    : (n == 1 ? QStringLiteral("1 photo")
                                              : QStringLiteral("%1 photos").arg(n)));
  if (m_searchField) {
    m_searchField->setMatchCount(n > 0 ? static_cast<int>(n) : 0,
                                 m_searchQuery.empty() ? 0 : static_cast<int>(m_library.totalCount()));
  }
}

void ViewerApp::onSidebarSelected(const QString& id) {
  if (id == QLatin1String("all")) {
    selectSection(LibrarySection::AllPhotos);
  } else if (id == QLatin1String("favorites")) {
    selectSection(LibrarySection::Favorites);
  } else if (id == QLatin1String("screenshots")) {
    selectSection(LibrarySection::Screenshots);
  } else if (id == QLatin1String("recent")) {
    selectSection(LibrarySection::Recent);
  } else if (id.startsWith(QLatin1String("folder:"))) {
    selectSection(LibrarySection::Folder, id.mid(7).toStdString());
  } else if (id.startsWith(QLatin1String("album:"))) {
    selectSection(LibrarySection::Album, id.mid(6).toStdString());
  }
}

void ViewerApp::selectSection(LibrarySection sec, std::string key) {
  m_activeSection = sec;
  m_activeKey = std::move(key);
  m_sidebar->setSelectedId(activeSidebarId(), false);
  refreshGalleryView(true);
}

void ViewerApp::syncSidebarBadges() {
  if (!m_sidebar) return;
  m_sidebar->setItemBadge(QStringLiteral("all"), badgeCountStr(m_library.totalCount()));
  m_sidebar->setItemBadge(QStringLiteral("favorites"), badgeCountStr(m_library.favoritesCount()));
  m_sidebar->setItemBadge(QStringLiteral("screenshots"), badgeCountStr(m_library.screenshotsCount()));
  m_sidebar->setItemBadge(QStringLiteral("recent"), badgeCountStr(m_library.recentCount()));
  for (const auto& fe : m_library.sidebarFolders()) {
    m_sidebar->setItemBadge(QStringLiteral("folder:") + QString::fromStdString(fe.path),
                            badgeCountStr(fe.count));
  }
  for (const auto& alb : m_library.albums()) {
    m_sidebar->setItemBadge(QStringLiteral("album:") + QString::fromStdString(alb.id),
                            badgeCountStr(m_library.albumPhotoCount(alb.id)));
  }
}

void ViewerApp::rebuildSidebar() {
  m_sidebar->clear();

  m_sidebar->addItem({QStringLiteral("all"), QStringLiteral("All Photos"), IconId::Gallery,
                      badgeCountStr(m_library.totalCount())});
  m_sidebar->addItem({QStringLiteral("favorites"), QStringLiteral("Favorites"), IconId::Heart,
                      badgeCountStr(m_library.favoritesCount())});
  m_sidebar->addItem({QStringLiteral("screenshots"), QStringLiteral("Screenshots"), IconId::Camera,
                      badgeCountStr(m_library.screenshotsCount())});
  m_sidebar->addItem({QStringLiteral("recent"), QStringLiteral("Recent"), IconId::Clock,
                      badgeCountStr(m_library.recentCount())});

  const auto folders = m_library.sidebarFolders();
  if (!folders.empty()) {
    m_sidebar->addSection({});
    for (const auto& fe : folders) {
      m_sidebar->addItem({QStringLiteral("folder:") + QString::fromStdString(fe.path),
                          QString::fromStdString(fe.name), IconId::Folder, badgeCountStr(fe.count)});
    }
  }

  const auto& albums = m_library.albums();
  if (!albums.empty()) {
    m_sidebar->addSection({});
    for (const auto& alb : albums) {
      m_sidebar->addItem({QStringLiteral("album:") + QString::fromStdString(alb.id),
                          QString::fromStdString(alb.name), IconId::Bookmark,
                          badgeCountStr(m_library.albumPhotoCount(alb.id))});
    }
  }

  m_sidebar->setSelectedId(activeSidebarId(), false);
  m_win->relayoutIfDirty(false);
}

void ViewerApp::refreshGalleryView(bool resetScroll) {
  m_galleryFiltered = m_library.filter(m_activeSection, m_activeKey, m_searchQuery);
  auto groups = PhotoLibrary::groupByDate(m_galleryFiltered);
  const bool empty = m_galleryFiltered.empty();
  m_galleryCanvas->setVisible(!empty);
  m_galleryEmpty->setVisibleInLayout(empty);
  m_galleryCanvas->setData(m_galleryFiltered, std::move(groups), resetScroll);
  syncGalleryHeader();
  m_win->relayoutIfDirty(false);
  positionGalleryOverlays();
}

void ViewerApp::openGalleryIndexInLightbox(std::size_t idx) {
  if (idx >= m_galleryFiltered.size()) return;
  std::vector<lerpos::viewer::ImageItem> items;
  items.reserve(m_galleryFiltered.size());
  for (const auto& r : m_galleryFiltered) {
    lerpos::viewer::ImageItem it;
    it.path = r.path;
    it.name = r.name;
    it.sizeBytes = r.sizeBytes;
    it.modifiedEpochSec = r.modifiedEpochSec;
    items.push_back(std::move(it));
  }
  m_col.setItems(std::move(items), idx);
  m_filmstrip->setItems(m_col.items(), m_col.currentIndex());
  syncFilmstripVisibility(false);
  setViewMode(1);
  loadCurrentImage();
}

void ViewerApp::toggleGalleryIndexFavorite(std::size_t idx) {
  if (idx >= m_galleryFiltered.size()) return;
  const std::string p = m_galleryFiltered[idx].pathStr;
  const bool nowFav = m_library.toggleFavorite(p);
  m_library.saveState();
  m_galleryFiltered[idx].isFavorite = nowFav;
  m_galleryCanvas->updateFavoriteFlag(p, nowFav);
  m_sidebar->setItemBadge(QStringLiteral("favorites"), badgeCountStr(m_library.favoritesCount()));
  if (m_activeSection == LibrarySection::Favorites && !nowFav) {
    refreshGalleryView(false);
  }
}

void ViewerApp::toggleGalleryIndexSelect(std::size_t idx) {
  if (idx >= m_galleryFiltered.size()) return;
  if (!m_selectMode) setSelectModeActive(true);
  const std::string& p = m_galleryFiltered[idx].pathStr;
  if (m_selectedPaths.count(p)) m_selectedPaths.erase(p);
  else m_selectedPaths.insert(p);
  m_galleryCanvas->setSelectedPaths(m_selectedPaths);
  syncSelectBar();
}

// Gallery Menus, Batch Actions & Album / Folder Dialogs

void ViewerApp::openAddMenu(Button* anchorBtn) {
  if (!anchorBtn) return;
  const QPointF anchor = anchorBtn->mapToScene(QPointF(0.0, anchorBtn->height() + Tokens::Space::Xs));
  std::vector<MenuItem> items;
  items.push_back({QStringLiteral("New Album…"), {}, IconId::Bookmark, false, false, true, false,
                   [this]() { promptCreateAlbum(); }});
  items.push_back({QStringLiteral("Add Folder…"), {}, IconId::FolderPlus, false, false, true, false,
                   [this]() { promptAddWatchedFolder(); }});
  items.push_back({QStringLiteral("Open Image…"), QStringLiteral("Ctrl+O"), IconId::Gallery,
                   false, false, true, false, [this]() { promptOpenPath(); }});
  showContextMenu(m_win, anchor, items, 196.0);
}

void ViewerApp::openGalleryTileMenu(std::size_t idx, QPointF pos) {
  if (idx >= m_galleryFiltered.size()) return;
  const auto rec = m_galleryFiltered[idx];
  std::vector<MenuItem> items;
  items.push_back({QStringLiteral("Open"), QStringLiteral("Enter"), IconId::Maximize2,
                   false, false, true, false, [this, idx]() { openGalleryIndexInLightbox(idx); }});
  items.push_back({rec.isFavorite ? QStringLiteral("Remove from Favorites") : QStringLiteral("Add to Favorites"),
                   {}, IconId::Heart, rec.isFavorite, false, true, false,
                   [this, idx]() { toggleGalleryIndexFavorite(idx); }});
  if (!m_library.albums().empty()) {
    items.push_back(MenuItem::makeSeparator());
    for (const auto& alb : m_library.albums()) {
      items.push_back({QStringLiteral("Add to \"%1\"").arg(QString::fromStdString(alb.name)),
                       {}, IconId::Bookmark, false, false, true, false,
                       [this, albId = alb.id, path = rec.pathStr, name = alb.name]() {
                         m_library.addToAlbum(albId, {path});
                         m_library.saveState();
                         syncSidebarBadges();
                         m_win->showToast(QStringLiteral("Added to %1").arg(QString::fromStdString(name)),
                                          ToastTone::Success, 1500);
                       }});
    }
  }
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Copy Path"), {}, IconId::Copy, false, false, true, false,
                   [this, path = rec.pathStr]() {
                     copyTextToClipboard(QString::fromStdString(path), QStringLiteral("File path copied"));
                   }});
  items.push_back({QStringLiteral("Move to Trash"), QStringLiteral("Del"), IconId::Trash,
                   false, true, true, false, [this, path = rec.pathStr, name = rec.name]() {
                     if (QFile::moveToTrash(QString::fromStdString(path))) {
                       m_library.removePhotoPath(path);
                       m_library.saveState();
                       syncSidebarBadges();
                       refreshGalleryView(false);
                       m_win->showToast(QStringLiteral("Moved %1 to Trash").arg(QString::fromStdString(name)),
                                        ToastTone::Neutral, 1800);
                     }
                   }});
  showContextMenu(m_win, pos, items, 224.0);
}

void ViewerApp::openGalleryMenu() {
  const QPointF anchor = m_galMenuBtn->mapToScene(QPointF(m_galMenuBtn->width(), m_galMenuBtn->height() + Tokens::Space::Xs));
  std::vector<MenuItem> items;
  items.push_back({QStringLiteral("Open Image…"), QStringLiteral("Ctrl+O"), IconId::Gallery,
                   false, false, true, false, [this]() { promptOpenPath(); }});
  items.push_back({QStringLiteral("Add Watched Folder…"), {}, IconId::FolderPlus,
                   false, false, true, false, [this]() { promptAddWatchedFolder(); }});
  items.push_back({QStringLiteral("New Album…"), {}, IconId::Bookmark,
                   false, false, true, false, [this]() { promptCreateAlbum(); }});
  if (m_activeSection == LibrarySection::Album && !m_activeKey.empty()) {
    const QString albTitle = activeSectionTitle();
    items.push_back({QStringLiteral("Delete Album \"%1\"…").arg(albTitle), {}, IconId::Trash,
                     false, true, true, false, [this, id = m_activeKey, albTitle]() {
                       confirmDestructive(
                           QStringLiteral("Delete Album \"%1\"?").arg(albTitle),
                           QStringLiteral("Photos in this album will remain safely in your library."),
                           QStringLiteral("Delete Album"),
                           [this, id]() {
                             m_library.deleteAlbum(id);
                             m_library.saveState();
                             if (m_activeSection == LibrarySection::Album && m_activeKey == id) {
                               m_activeSection = LibrarySection::AllPhotos;
                               m_activeKey.clear();
                             }
                             rebuildSidebar();
                             refreshGalleryView(true);
                           });
                     }});
  }
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Large Grid"), {}, IconId::Square, m_currentDensity == 0, false, true, false,
                   [this]() { syncDensityButtons(0); m_galleryCanvas->setDensity(0); }});
  items.push_back({QStringLiteral("Medium Grid"), {}, IconId::Grid, m_currentDensity == 1, false, true, false,
                   [this]() { syncDensityButtons(1); m_galleryCanvas->setDensity(1); }});
  items.push_back({QStringLiteral("Compact Grid"), {}, IconId::Columns3, m_currentDensity == 2, false, true, false,
                   [this]() { syncDensityButtons(2); m_galleryCanvas->setDensity(2); }});
  items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("Rescan Library"), QStringLiteral("F5"), IconId::Refresh,
                   false, false, true, false, [this]() { enqueueLibraryScan(); }});
  items.push_back({QStringLiteral("Keyboard Shortcuts"), QStringLiteral("F1"), IconId::Keyboard,
                   false, false, true, false, [this]() { showShortcuts(); }});
  items.push_back({QStringLiteral("About Photos"), {}, IconId::Info,
                   false, false, true, false, [this]() { showAbout(); }});
  showContextMenu(m_win, anchor, items, 224.0);
}

void ViewerApp::batchFavoriteSelected() {
  if (m_selectedPaths.empty()) return;
  for (const auto& p : m_selectedPaths) m_library.setFavorite(p, true);
  m_library.saveState();
  m_sidebar->setItemBadge(QStringLiteral("favorites"), badgeCountStr(m_library.favoritesCount()));
  refreshGalleryView(false);
  m_win->showToast(QStringLiteral("Favorited %1 photos").arg(m_selectedPaths.size()), ToastTone::Success, 1600);
}

void ViewerApp::showBatchAlbumMenu() {
  std::vector<MenuItem> items;
  for (const auto& alb : m_library.albums()) {
    items.push_back({QString::fromStdString(alb.name), {}, IconId::Bookmark, false, false, true, false,
                     [this, id = alb.id, name = alb.name]() {
                       std::vector<std::string> vec(m_selectedPaths.begin(), m_selectedPaths.end());
                       m_library.addToAlbum(id, vec);
                       m_library.saveState();
                       syncSidebarBadges();
                       m_win->showToast(QStringLiteral("Added %1 photos to %2")
                                            .arg(vec.size()).arg(QString::fromStdString(name)),
                                        ToastTone::Success, 1700);
                     }});
  }
  if (!items.empty()) items.push_back(MenuItem::makeSeparator());
  items.push_back({QStringLiteral("New Album…"), {}, IconId::Plus, false, false, true, false,
                   [this]() { promptCreateAlbum(true); }});
  const QPointF pos(std::round(m_win->width() * 0.5), std::max<qreal>(80.0, m_win->height() - 150.0));
  showContextMenu(m_win, pos, items, 200.0);
}

void ViewerApp::batchTrashSelected() {
  if (m_selectedPaths.empty()) return;
  const std::size_t count = m_selectedPaths.size();
  confirmDestructive(
      QStringLiteral("Move %1 Photos to Trash?").arg(count),
      QStringLiteral("Selected files will be moved to your system Trash."),
      QStringLiteral("Move to Trash"),
      [this]() {
        std::size_t moved = 0;
        for (const auto& p : m_selectedPaths) {
          if (QFile::moveToTrash(QString::fromStdString(p))) {
            m_library.removePhotoPath(p);
            ++moved;
          }
        }
        m_library.saveState();
        m_selectedPaths.clear();
        m_galleryCanvas->setSelectedPaths(m_selectedPaths);
        syncSidebarBadges();
        refreshGalleryView(false);
        syncSelectBar();
        if (moved > 0) {
          m_win->showToast(QStringLiteral("Moved %1 photos to Trash").arg(moved), ToastTone::Neutral, 1800);
        }
      });
}

void ViewerApp::promptCreateAlbum(bool addSelected) {
  InputDialogSpec spec;
  spec.title = QStringLiteral("New Album");
  spec.placeholder = QStringLiteral("Album name…");
  spec.confirmLabel = QStringLiteral("Create");
  spec.width = 340.0;
  spec.onAccept = [this, addSelected](const QString& raw) {
    const std::string name = raw.trimmed().toStdString();
    if (name.empty()) return;
    const std::string id = m_library.createAlbum(name);
    if (addSelected && !m_selectedPaths.empty()) {
      std::vector<std::string> vec(m_selectedPaths.begin(), m_selectedPaths.end());
      m_library.addToAlbum(id, vec);
    }
    m_library.saveState();
    rebuildSidebar();
    selectSection(LibrarySection::Album, id);
  };
  showInputDialog(m_win, spec);
}

void ViewerApp::promptAddWatchedFolder() {
  FileChooserSpec spec;
  spec.mode = FileChooserMode::OpenFolder;
  spec.title = QStringLiteral("Add Photo Folder");
  spec.acceptLabel = QStringLiteral("Add Folder");
  spec.currentFolder = QDir::homePath();
  spec.onAccept = [this](const QStringList& paths) {
    if (paths.isEmpty()) return;
    const std::filesystem::path dir(paths.first().toStdString());
    m_library.addWatchedFolder(dir);
    m_library.saveState();
    m_activeSection = LibrarySection::Folder;
    m_activeKey = PhotoLibrary::canonicalFolderKey(dir);
    syncWatchedFoldersWatcher();
    rebuildSidebar();
    enqueueLibraryScan();
  };
  showFileChooser(m_win, spec);
}

} // namespace lerpos::viewer::ui
