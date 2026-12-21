#pragma once

#include "PhotoLibrary.h"
#include "lerp/kit/LerpKit.hpp"

#include <QCursor>
#include <QElapsedTimer>
#include <QFont>
#include <QFontMetricsF>
#include <QHoverEvent>
#include <QImage>
#include <QInputDevice>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointF>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace lerpos::viewer::ui {

using namespace lerp::kit;

inline qreal snapPhys(qreal v, qreal dpr) noexcept {
  return (dpr > 0.0) ? (std::round(v * dpr) / dpr) : std::round(v);
}

// Crisp Vector Heart Path Helper
inline QPainterPath makeHeartPath(const QRectF& box) {
  const qreal x = box.x();
  const qreal y = box.y();
  const qreal w = box.width();
  const qreal h = box.height();
  QPainterPath p;
  p.moveTo(x + w * 0.50, y + h * 0.86);
  p.cubicTo(x + w * 0.14, y + h * 0.62, x + w * 0.04, y + h * 0.34, x + w * 0.22, y + h * 0.18);
  p.cubicTo(x + w * 0.34, y + h * 0.08, x + w * 0.46, y + h * 0.16, x + w * 0.50, y + h * 0.27);
  p.cubicTo(x + w * 0.54, y + h * 0.16, x + w * 0.66, y + h * 0.08, x + w * 0.78, y + h * 0.18);
  p.cubicTo(x + w * 0.96, y + h * 0.34, x + w * 0.86, y + h * 0.62, x + w * 0.50, y + h * 0.86);
  p.closeSubpath();
  return p;
}

// Virtualized 60 FPS Date-Grouped Photo Mosaic Gallery Canvas
class PhotoGalleryCanvas final : public QQuickPaintedItem {
public:
  explicit PhotoGalleryCanvas(QQuickItem* parent = nullptr) : QQuickPaintedItem(parent) {
    setOpaquePainting(false);
    setClip(true);
    setAntialiasing(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
    setAcceptHoverEvents(true);
    connect(&Theme::instance(), &Theme::changed, this, [this]() { update(); });
    connect(this, &QQuickItem::widthChanged, this, [this]() { rebuildLayout(); });
    connect(this, &QQuickItem::heightChanged, this, [this]() { clampScroll(); update(); });

    m_scrollHideTimer = new QTimer(this);
    m_scrollHideTimer->setSingleShot(true);
    m_scrollHideTimer->setInterval(850);
    connect(m_scrollHideTimer, &QTimer::timeout, this, [this]() {
      if (!m_draggingScroll && !m_hoveringScroll) {
        setScrollbarVisible(false);
      }
    });
  }

  ~PhotoGalleryCanvas() override {
    Motion::stop(this, "gallery_scroll_fade");
    ThumbnailPool::instance().cancelFor(this);
  }

  void setData(std::vector<PhotoRecord> items, std::vector<DateGroup> groups, bool resetScroll = true) {
    ThumbnailPool::instance().cancelFor(this);
    m_items = std::move(items);
    m_groups = std::move(groups);
    m_hoveredTile = -1;
    if (resetScroll) m_scrollY = 0.0;
    rebuildLayout();
  }

  void setDensity(int d) {
    const int c = std::clamp(d, 0, 2);
    static constexpr qreal kPresetWidths[3] = {256.0, 172.0, 114.0};
    m_density = c;
    setTileWidthInternal(kPresetWidths[c], false);
  }

  void zoomTilesBy(qreal factor) {
    setTileWidthInternal(m_tileWidth * factor, true);
  }

  void resetTileZoom() {
    setTileWidthInternal(172.0, true);
  }

  void setOnDensitySynced(std::function<void(int)> cb) { m_onDensitySynced = std::move(cb); }

  void setSelectMode(bool on) {
    m_selectMode = on;
    if (!on) m_selectedPaths.clear();
    update();
  }

  void setSelectedPaths(std::unordered_set<std::string> paths) {
    m_selectedPaths = std::move(paths);
    update();
  }

  void updateFavoriteFlag(const std::string& pathStr, bool fav) {
    for (auto& it : m_items) {
      if (it.pathStr == pathStr) it.isFavorite = fav;
    }
    update();
  }

  void scrollToTop() {
    m_scrollY = 0.0;
    update();
  }

  void setOnOpenPhoto(std::function<void(std::size_t)> cb) { m_onOpenPhoto = std::move(cb); }
  void setOnToggleFavorite(std::function<void(std::size_t)> cb) { m_onToggleFavorite = std::move(cb); }
  void setOnToggleSelect(std::function<void(std::size_t)> cb) { m_onToggleSelect = std::move(cb); }
  void setOnContextMenu(std::function<void(std::size_t, QPointF)> cb) { m_onContextMenu = std::move(cb); }

  void paint(QPainter* p) override {
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
    p->setRenderHint(QPainter::TextAntialiasing, true);

    const auto& pal = Theme::instance().palette();
    const qreal dpr = window() ? window()->devicePixelRatio() : 1.0;
    const qreal viewH = height();
    const qreal viewTop = m_scrollY;
    const qreal viewBot = m_scrollY + viewH;

    // 1. Paint visible Date Section Headers (binary-searched, system sans-serif font)
    QFont dateFont(Theme::instance().fontFamily());
    dateFont.setPixelSize(Tokens::Type::Body);
    dateFont.setWeight(QFont::DemiBold);
    QFont countFont(Theme::instance().fontFamily());
    countFont.setPixelSize(Tokens::Type::Label);
    countFont.setWeight(QFont::Normal);
    const QFontMetricsF dateFm(dateFont);

    auto hdrIt = std::lower_bound(m_headers.begin(), m_headers.end(), viewTop - 34.0,
                                  [](const HeaderBox& h, qreal y) { return h.y < y; });
    for (; hdrIt != m_headers.end(); ++hdrIt) {
      const auto& hdr = *hdrIt;
      if (hdr.y > viewBot) break;
      const qreal drawY = snapPhys(hdr.y - m_scrollY, dpr);
      p->setFont(dateFont);
      p->setPen(pal.text);
      p->drawText(QRectF(kPadX, drawY, width() - kPadX * 2.0, Tokens::ControlSize::Xs),
                  Qt::AlignVCenter | Qt::AlignLeft, hdr.label);

      const qreal dateW = dateFm.horizontalAdvance(hdr.label);
      p->setFont(countFont);
      p->setPen(pal.textMuted);
      p->drawText(QRectF(kPadX + dateW + Tokens::Space::Sm, drawY + 1.0, 160.0, Tokens::ControlSize::Xs),
                  Qt::AlignVCenter | Qt::AlignLeft, hdr.countText);
    }

    // 2. Paint visible Photo Tiles (binary-searched + sandboxed ThumbnailPool, borderless)
    const QColor placeholderBg = pal.surface;
    QColor photoScrimStrong = pal.scrim;
    photoScrimStrong.setAlpha(115);
    QColor photoScrimSoft = pal.scrim;
    photoScrimSoft.setAlpha(68);
    QColor photoScrimClear = pal.scrim;
    photoScrimClear.setAlpha(0);
    QColor photoBadgeBg = pal.scrim;
    photoBadgeBg.setAlpha(160);
    QColor photoBadgeLight = pal.scrim;
    photoBadgeLight.setAlpha(120);
    QColor overlayWhite(Qt::white);
    overlayWhite.setAlpha(225);

    const qreal prefetchTop = viewTop - 160.0;
    const qreal prefetchBot = viewBot + 160.0;
    const qreal minTop = prefetchTop - m_maxTileHeight;
    auto tileStart = std::lower_bound(m_tiles.begin(), m_tiles.end(), minTop,
                                      [](const TileBox& t, qreal y) { return t.rect.top() < y; });
    const int startIdx = static_cast<int>(tileStart - m_tiles.begin());

    for (int ti = startIdx; ti < static_cast<int>(m_tiles.size()); ++ti) {
      const auto& tb = m_tiles[static_cast<std::size_t>(ti)];
      if (tb.rect.top() > prefetchBot) break;
      if (tb.rect.bottom() < prefetchTop) continue;

      const auto& rec = m_items[tb.itemIndex];
      const QString qPath = QString::fromStdString(rec.pathStr);
      const int thumbDim = tb.featured ? 512 : (m_density == 0 ? 440 : (m_density == 1 ? 320 : 220));

      QImage thumb;
      const bool haveThumb = ThumbnailPool::instance().tryGet(qPath, thumbDim, thumb);
      if (!haveThumb && !ThumbnailPool::instance().isKnownFailed(qPath)) {
        ThumbnailPool::instance().request(this, qPath, thumbDim,
                                          tb.rect.bottom() >= viewTop && tb.rect.top() <= viewBot,
                                          [this](const QImage&) { update(); });
      }

      if (tb.rect.bottom() < viewTop || tb.rect.top() > viewBot) continue;

      const qreal rx = snapPhys(tb.rect.x(), dpr);
      const qreal ry = snapPhys(tb.rect.y() - m_scrollY, dpr);
      const qreal rw = snapPhys(tb.rect.right(), dpr) - rx;
      const qreal rh = snapPhys(tb.rect.bottom() - m_scrollY, dpr) - ry;
      const QRectF r(rx, ry, std::max<qreal>(1.0, rw), std::max<qreal>(1.0, rh));
      const qreal radius = (m_density == 2) ? Tokens::Radius::Sm : Tokens::Radius::Lg;
      const bool hovered = (ti == m_hoveredTile);
      const bool selected = m_selectedPaths.count(rec.pathStr) > 0;

      QPainterPath clip;
      clip.addRoundedRect(r, radius, radius);
      p->save();
      p->setClipPath(clip);
      p->fillRect(r, placeholderBg);

      if (haveThumb && !thumb.isNull()) {
        // Aspect-Fill center crop so every mosaic tile fills cleanly
        const qreal tw = thumb.width();
        const qreal th = thumb.height();
        if (tw > 0 && th > 0) {
          const qreal scale = std::max(r.width() / tw, r.height() / th);
          const qreal sw = r.width() / scale;
          const qreal sh = r.height() / scale;
          const QRectF src((tw - sw) * 0.5, (th - sh) * 0.5, sw, sh);
          p->drawImage(r, thumb, src);
        }
      }

      // Subtle hover / selected top scrim for crisp badge contrast over photo pixels
      if (hovered || selected || rec.isFavorite || m_selectMode) {
        QLinearGradient scrim(r.topLeft(), QPointF(r.left(), r.top() + 42.0));
        scrim.setColorAt(0.0, (hovered || selected) ? photoScrimStrong : photoScrimSoft);
        scrim.setColorAt(1.0, photoScrimClear);
        p->fillRect(QRectF(r.left(), r.top(), r.width(), 42.0), scrim);
      }

      // Selected tint wash
      if (selected) {
        QColor wash = pal.accent;
        wash.setAlpha(36);
        p->fillRect(r, wash);
      }
      p->restore();

      // Selection ring only when selected (borderless tiles at rest!)
      if (selected) {
        p->setPen(QPen(pal.accent, Tokens::Border::Ring));
        p->setBrush(Qt::NoBrush);
        p->drawRoundedRect(r.adjusted(1.0, 1.0, -1.0, -1.0), radius, radius);
      }

      // Top-Right Favorite Heart Badge (visible when favorited or hovered)
      if (rec.isFavorite || hovered) {
        const QRectF hr = heartRectFor(r);
        p->setPen(Qt::NoPen);
        p->setBrush(photoBadgeBg);
        p->drawEllipse(hr);
        const QPainterPath hp = makeHeartPath(hr.adjusted(5.5, 5.5, -5.5, -5.5));
        if (rec.isFavorite) {
          p->setPen(Qt::NoPen);
          p->setBrush(pal.danger);
          p->drawPath(hp);
        } else {
          p->setPen(QPen(overlayWhite, Tokens::Border::Focus, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p->setBrush(Qt::NoBrush);
          p->drawPath(hp);
        }
      }

      // Top-Left Multi-Select Check Circle (visible in Select mode or on hover)
      if (m_selectMode || hovered || selected) {
        const QRectF sr = selectRectFor(r);
        if (selected) {
          p->setPen(QPen(Qt::white, Tokens::Border::Focus));
          p->setBrush(pal.accent);
          p->drawEllipse(sr);
          p->setPen(QPen(pal.accentText, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p->drawLine(sr.center() + QPointF(-3.8, 0.2), sr.center() + QPointF(-1.0, 3.0));
          p->drawLine(sr.center() + QPointF(-1.0, 3.0), sr.center() + QPointF(4.2, -2.8));
        } else {
          p->setPen(QPen(overlayWhite, Tokens::Border::Focus));
          p->setBrush(photoBadgeLight);
          p->drawEllipse(sr);
        }
      }
    }

    // 3. Auto-hiding Slim Tokenized Overlay Scrollbar (appears on scroll or edge hover)
    const qreal sbOpacity = (m_draggingScroll || m_hoveringScroll) ? 1.0 : m_scrollOpacity;
    if (m_contentHeight > viewH + 2.0 && sbOpacity > 0.005) {
      const QRectF rawTrack = scrollbarThumbRect();
      const QRectF track(snapPhys(rawTrack.x(), dpr), snapPhys(rawTrack.y(), dpr),
                         snapPhys(rawTrack.width(), dpr), snapPhys(rawTrack.height(), dpr));
      QColor thumbCol = (m_draggingScroll || m_hoveringScroll) ? pal.textMuted : pal.scrollThumb;
      thumbCol.setAlphaF(thumbCol.alphaF() * sbOpacity);
      p->setPen(Qt::NoPen);
      p->setBrush(thumbCol);
      p->drawRoundedRect(track, track.width() * 0.5, track.width() * 0.5);
    }

    p->restore();
  }

protected:
  void itemChange(ItemChange change, const ItemChangeData& value) override {
    QQuickPaintedItem::itemChange(change, value);
    if (change == ItemDevicePixelRatioHasChanged || change == ItemSceneChange) update();
  }

  void wheelEvent(QWheelEvent* ev) override {
    const QPoint angle = ev->angleDelta();
    const qreal angleDy = (angle.y() != 0) ? angle.y() : angle.x();

    // Ctrl + Scroll Wheel smoothly zooms gallery tile size (anchored proportionally in scroll)
    if (ev->modifiers().testFlag(Qt::ControlModifier)) {
      const qreal steps = (std::abs(angleDy) >= 1.0)
          ? (angleDy / 120.0)
          : (ev->pixelDelta().y() / 60.0);
      if (std::abs(steps) > 0.001) {
        const qreal factor = std::pow(1.14, steps);
        setTileWidthInternal(m_tileWidth * factor, true);
        ev->accept();
        return;
      }
      ev->accept();
      return;
    }

    if (m_contentHeight <= height()) {
      ev->ignore();
      return;
    }
    const bool isTouchpad =
        (ev->deviceType() == QInputDevice::DeviceType::TouchPad) ||
        (ev->phase() != Qt::NoScrollPhase);
    qreal dy = 0.0;
    if (isTouchpad && !ev->pixelDelta().isNull() && ev->pixelDelta().y() != 0) {
      dy = static_cast<qreal>(ev->pixelDelta().y()) * 2.5;
    } else if (std::abs(angleDy) >= 1.0) {
      const int dir = (angleDy > 0.0) ? 1 : -1;
      if (m_wheelTimer.isValid() && m_wheelTimer.elapsed() < 155 && dir == m_lastWheelDir) {
        m_wheelStreak = std::min(m_wheelStreak + 1, 6);
      } else {
        m_wheelStreak = 0;
      }
      m_lastWheelDir = dir;
      m_wheelTimer.restart();
      const qreal accel = 1.0 + static_cast<qreal>(m_wheelStreak) * 0.22;
      dy = (angleDy / 120.0) * 340.0 * accel;
    } else if (!ev->pixelDelta().isNull()) {
      dy = static_cast<qreal>(ev->pixelDelta().y()) * 8.0;
    }
    m_scrollY -= dy;
    clampScroll();
    setScrollbarVisible(true);
    if (m_scrollHideTimer) m_scrollHideTimer->start();
    update();
    ev->accept();
  }

  void hoverMoveEvent(QHoverEvent* ev) override {
    const bool onEdge = (m_contentHeight > height() + 2.0) &&
                        (ev->position().x() >= width() - Tokens::Space::Md - Tokens::Space::Xs);
    bool dirty = false;
    if (onEdge != m_hoveringScroll) {
      m_hoveringScroll = onEdge;
      if (onEdge) {
        setScrollbarVisible(true);
        if (m_scrollHideTimer) m_scrollHideTimer->stop();
      } else if (!m_draggingScroll && m_scrollHideTimer) {
        m_scrollHideTimer->start();
      }
      dirty = true;
    }
    const int idx = onEdge ? -1 : hitTestTile(ev->position());
    if (idx != m_hoveredTile) {
      m_hoveredTile = idx;
      dirty = true;
    }
    setCursor((onEdge || idx >= 0) ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (dirty) update();
  }

  void hoverLeaveEvent(QHoverEvent*) override {
    bool dirty = false;
    if (m_hoveredTile != -1) {
      m_hoveredTile = -1;
      dirty = true;
    }
    if (m_hoveringScroll) {
      m_hoveringScroll = false;
      if (!m_draggingScroll && m_scrollHideTimer) m_scrollHideTimer->start();
      dirty = true;
    }
    setCursor(Qt::ArrowCursor);
    if (dirty) update();
  }

  void mousePressEvent(QMouseEvent* ev) override {
    const QPointF pt = ev->position();
    if (ev->button() == Qt::LeftButton && m_contentHeight > height()) {
      const QRectF thumb = scrollbarThumbRect();
      if (pt.x() >= width() - Tokens::Space::Md - Tokens::Space::Xxs) {
        m_draggingScroll = true;
        setScrollbarVisible(true);
        if (m_scrollHideTimer) m_scrollHideTimer->stop();
        m_dragStartY = pt.y();
        m_dragStartScroll = m_scrollY;
        if (!thumb.contains(pt)) {
          const qreal ratio = std::clamp(pt.y() / std::max<qreal>(1.0, height()), 0.0, 1.0);
          m_scrollY = ratio * (m_contentHeight - height());
          clampScroll();
          m_dragStartScroll = m_scrollY;
        }
        update();
        ev->accept();
        return;
      }
    }

    const int ti = hitTestTile(pt);
    if (ti < 0) {
      ev->ignore();
      return;
    }

    const auto& tb = m_tiles[static_cast<std::size_t>(ti)];
    const QRectF r = tb.rect.translated(0.0, -m_scrollY);

    if (ev->button() == Qt::RightButton) {
      if (m_onContextMenu) m_onContextMenu(tb.itemIndex, mapToScene(pt));
      ev->accept();
      return;
    }

    if (ev->button() == Qt::LeftButton) {
      // Check Favorite Heart hit first
      if (heartRectFor(r).adjusted(-Tokens::Space::Xs, -Tokens::Space::Xs, Tokens::Space::Xs, Tokens::Space::Xs).contains(pt)) {
        if (m_onToggleFavorite) m_onToggleFavorite(tb.itemIndex);
        ev->accept();
        return;
      }
      // Check Select Circle hit or active Select Mode or Ctrl-click
      if (m_selectMode || ev->modifiers().testFlag(Qt::ControlModifier) ||
          selectRectFor(r).adjusted(-Tokens::Space::Xs, -Tokens::Space::Xs, Tokens::Space::Xs, Tokens::Space::Xs).contains(pt)) {
        if (m_onToggleSelect) m_onToggleSelect(tb.itemIndex);
        ev->accept();
        return;
      }
      // Open photo straight in Lightbox!
      if (m_onOpenPhoto) m_onOpenPhoto(tb.itemIndex);
      ev->accept();
      return;
    }
    ev->ignore();
  }

  void mouseMoveEvent(QMouseEvent* ev) override {
    if (m_draggingScroll) {
      const qreal trackH = std::max<qreal>(1.0, height() - scrollbarThumbRect().height() - Tokens::Space::Lg);
      const qreal dy = ev->position().y() - m_dragStartY;
      m_scrollY = m_dragStartScroll + (dy / trackH) * (m_contentHeight - height());
      clampScroll();
      update();
      ev->accept();
      return;
    }
    ev->ignore();
  }

  void mouseReleaseEvent(QMouseEvent* ev) override {
    if (m_draggingScroll && ev->button() == Qt::LeftButton) {
      m_draggingScroll = false;
      if (!m_hoveringScroll && m_scrollHideTimer) m_scrollHideTimer->start();
      update();
      ev->accept();
      return;
    }
    ev->ignore();
  }

private:
  struct HeaderBox {
    qreal y = 0.0;
    QString label;
    QString countText;
  };
  struct TileBox {
    QRectF rect;
    std::size_t itemIndex = 0;
    bool featured = false;
  };

  static constexpr qreal kPadX = Tokens::Space::Xl;
  static constexpr qreal kPadTop = Tokens::Space::Lg;
  static constexpr qreal kPadBottom = 84.0;

  static QRectF heartRectFor(const QRectF& tile) {
    return QRectF(tile.right() - Tokens::ControlSize::Xs - Tokens::Space::Sm,
                  tile.top() + Tokens::Space::Sm,
                  Tokens::ControlSize::Xs, Tokens::ControlSize::Xs);
  }
  static QRectF selectRectFor(const QRectF& tile) {
    return QRectF(tile.left() + Tokens::Space::Sm, tile.top() + Tokens::Space::Sm, 22.0, 22.0);
  }

  void setScrollbarVisible(bool visible) {
    if (m_scrollVisible == visible) return;
    m_scrollVisible = visible;
    const qreal target = visible ? 1.0 : 0.0;
    if (qFuzzyCompare(m_scrollOpacity, target)) return;
    const int dur = visible ? 90 : 260;
    QPointer<PhotoGalleryCanvas> self(this);
    Motion::animateScalar(
        this, "gallery_scroll_fade", m_scrollOpacity, target, dur,
        visible ? QEasingCurve::OutCubic : QEasingCurve::InOutQuad,
        [self](qreal v) {
          if (!self) return;
          self->m_scrollOpacity = std::clamp<qreal>(v, 0.0, 1.0);
          self->update();
        });
  }

  QRectF scrollbarThumbRect() const {
    const qreal vh = height();
    const qreal margin = Tokens::Space::Sm;
    const qreal ratio = std::clamp(vh / std::max<qreal>(1.0, m_contentHeight), 0.06, 1.0);
    const qreal thumbH = std::max<qreal>(Tokens::Scrollbar::MinThumb, (vh - margin * 2.0) * ratio);
    const qreal maxScroll = std::max<qreal>(1.0, m_contentHeight - vh);
    const qreal y = margin + (m_scrollY / maxScroll) * std::max<qreal>(0.0, vh - margin * 2.0 - thumbH);
    const qreal pw = (m_draggingScroll || m_hoveringScroll) ? 7.0 : Tokens::Scrollbar::Width;
    return QRectF(width() - pw - Tokens::Scrollbar::Margin, y, pw, thumbH);
  }

  void clampScroll() {
    const qreal maxY = std::max<qreal>(0.0, m_contentHeight - height());
    m_scrollY = std::clamp(m_scrollY, 0.0, maxY);
  }

  int hitTestTile(const QPointF& pt) const {
    const QPointF docPt(pt.x(), pt.y() + m_scrollY);
    const qreal minTop = docPt.y() - m_maxTileHeight;
    auto it = std::lower_bound(m_tiles.begin(), m_tiles.end(), minTop,
                               [](const TileBox& t, qreal y) { return t.rect.top() < y; });
    for (; it != m_tiles.end(); ++it) {
      if (it->rect.top() > docPt.y()) break;
      if (it->rect.contains(docPt)) return static_cast<int>(it - m_tiles.begin());
    }
    return -1;
  }

  void setTileWidthInternal(qreal w, bool notifyDensity) {
    const qreal clamped = std::clamp(w, 84.0, 360.0);
    const qreal prevRatio = (m_contentHeight > height() + 1.0)
        ? std::clamp(m_scrollY / (m_contentHeight - height()), 0.0, 1.0)
        : 0.0;
    m_tileWidth = clamped;
    const int nextDensity = (m_tileWidth >= 220.0) ? 0 : (m_tileWidth >= 140.0 ? 1 : 2);
    const bool densityChanged = (nextDensity != m_density);
    m_density = nextDensity;
    rebuildLayout();
    if (m_contentHeight > height() + 1.0) {
      m_scrollY = prevRatio * (m_contentHeight - height());
      clampScroll();
      update();
    }
    if (notifyDensity && densityChanged && m_onDensitySynced) {
      m_onDensitySynced(m_density);
    }
  }

  void rebuildLayout() {
    m_headers.clear();
    m_tiles.clear();

    const qreal availW = std::max<qreal>(240.0, width() - kPadX * 2.0 - Tokens::Space::Sm);
    const qreal gap = (m_tileWidth < 130.0) ? Tokens::Space::Xs : Tokens::Space::Sm;
    const int cols = std::max(2, static_cast<int>(std::floor((availW + gap) / (m_tileWidth + gap))));
    const qreal cellW = (availW - gap * (cols - 1)) / cols;
    const qreal cellH = std::round(cellW * (m_tileWidth < 130.0 ? 0.92 : 0.78));

    qreal curY = kPadTop;
    for (const auto& grp : m_groups) {
      if (grp.indices.empty()) continue;

      HeaderBox hb;
      hb.y = curY;
      hb.label = QString::fromStdString(grp.label);
      hb.countText = grp.indices.size() == 1
          ? QStringLiteral("1 image")
          : QStringLiteral("%1 images").arg(grp.indices.size());
      m_headers.push_back(std::move(hb));
      curY += Tokens::ControlSize::Md;

      const std::size_t count = grp.indices.size();
      std::size_t k = 0;

      // Editorial 2x2 featured hero tile on large groups in Medium density
      const bool useHeroMosaic = (m_density == 1 && cols >= 5 && count >= static_cast<std::size_t>(cols * 2 + 2));
      if (useHeroMosaic) {
        for (int row = 0; row < 2 && k < count; ++row) {
          for (int col = 0; col < cols && k < count; ++col, ++k) {
            const qreal x = kPadX + col * (cellW + gap);
            m_tiles.push_back(TileBox{QRectF(x, curY, cellW, cellH), grp.indices[k], false});
          }
          curY += cellH + gap;
        }
        const int leftCols = cols - 2;
        const std::size_t need = static_cast<std::size_t>(leftCols * 2 + 1);
        if (count - k >= need) {
          const qreal blockY = curY;
          for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < leftCols; ++col, ++k) {
              const qreal x = kPadX + col * (cellW + gap);
              m_tiles.push_back(TileBox{QRectF(x, blockY + row * (cellH + gap), cellW, cellH), grp.indices[k], false});
            }
          }
          const qreal heroX = kPadX + leftCols * (cellW + gap);
          const qreal heroW = cellW * 2.0 + gap;
          const qreal heroH = cellH * 2.0 + gap;
          m_tiles.push_back(TileBox{QRectF(heroX, blockY, heroW, heroH), grp.indices[k++], true});
          curY += heroH + gap;
        }
      }

      while (k < count) {
        for (int col = 0; col < cols && k < count; ++col, ++k) {
          const qreal x = kPadX + col * (cellW + gap);
          m_tiles.push_back(TileBox{QRectF(x, curY, cellW, cellH), grp.indices[k], false});
        }
        curY += cellH + gap;
      }
      curY += Tokens::Space::Xl;
    }

    std::sort(m_tiles.begin(), m_tiles.end(), [](const TileBox& a, const TileBox& b) {
      if (a.rect.top() != b.rect.top()) return a.rect.top() < b.rect.top();
      return a.rect.left() < b.rect.left();
    });
    m_maxTileHeight = 0.0;
    for (const auto& tb : m_tiles) {
      if (tb.rect.height() > m_maxTileHeight) m_maxTileHeight = tb.rect.height();
    }

    m_contentHeight = curY + kPadBottom;
    clampScroll();
    update();
  }

  std::vector<PhotoRecord> m_items;
  std::vector<DateGroup> m_groups;
  std::vector<HeaderBox> m_headers;
  std::vector<TileBox> m_tiles;
  qreal m_maxTileHeight = 0.0;
  std::unordered_set<std::string> m_selectedPaths;

  int m_density = 1;
  qreal m_tileWidth = 172.0;
  bool m_selectMode = false;
  qreal m_scrollY = 0.0;
  qreal m_contentHeight = 0.0;
  int m_hoveredTile = -1;
  bool m_draggingScroll = false;
  bool m_hoveringScroll = false;
  bool m_scrollVisible = false;
  qreal m_scrollOpacity = 0.0;
  QTimer* m_scrollHideTimer = nullptr;
  QElapsedTimer m_wheelTimer;
  int m_wheelStreak = 0;
  int m_lastWheelDir = 0;
  qreal m_dragStartY = 0.0;
  qreal m_dragStartScroll = 0.0;

  std::function<void(std::size_t)> m_onOpenPhoto;
  std::function<void(std::size_t)> m_onToggleFavorite;
  std::function<void(std::size_t)> m_onToggleSelect;
  std::function<void(std::size_t, QPointF)> m_onContextMenu;
  std::function<void(int)> m_onDensitySynced;
};

} // namespace lerpos::viewer::ui
