#include "PhotoStageCanvas.hpp"
#include "GalleryWidgets.hpp"

#include <QCursor>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSGImageNode>
#include <QSGNode>
#include <QSGTexture>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerpos::viewer::ui {

using namespace lerp::kit;

namespace {

QImage sanitizeUploadOnGuiThread(QImage img, int maxEdge) {
  if (img.isNull()) return img;
  if (maxEdge > 0 && (img.width() > maxEdge || img.height() > maxEdge)) {
    img = img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  if (img.format() != QImage::Format_ARGB32_Premultiplied &&
      img.format() != QImage::Format_RGB32) {
    img = img.hasAlphaChannel() ? img.convertToFormat(QImage::Format_ARGB32_Premultiplied)
                                : img.convertToFormat(QImage::Format_RGB32);
  }
  return img;
}

} // namespace

// PhotoStageCanvas

PhotoStageCanvas::PhotoStageCanvas(QQuickItem* parent)
    : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setClip(true);
  setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
  setAcceptHoverEvents(true);
  connect(&Theme::instance(), &Theme::changed, this, [this]() {
    m_checkerDirty = true;
    update();
  });
}

void PhotoStageCanvas::setImage(const QImage& img,
                                const QSize& logicalOrigSize,
                                bool isFullRes,
                                bool resetView,
                                bool hasAlpha,
                                bool isVector) {
  // Defensive guard only - worker pipeline already guarantees premultiplied/opaque format & GPU cap
  m_image = sanitizeUploadOnGuiThread(img, kMaxGpuTextureEdge);
  m_origSize = logicalOrigSize.isValid() ? logicalOrigSize : m_image.size();
  m_isFullRes = isFullRes;
  m_isVector = isVector;
  m_hasAlpha = !m_image.isNull() && hasAlpha && m_image.hasAlphaChannel();
  m_texDirty = true;
  if (resetView) {
    m_fitMode = true;
    m_scale = fitScale();
    m_pan = QPointF(0.0, 0.0);
  } else {
    clampPan();
  }
  updateCursorShape();
  emitZoomChanged();
  maybeRequestCrispResolution();
  update();
}

void PhotoStageCanvas::updateAnimationFrame(const QImage& frame) {
  if (frame.isNull()) return;
  m_image = sanitizeUploadOnGuiThread(frame, kMaxGpuTextureEdge);
  m_texDirty = true;
  update();
}

void PhotoStageCanvas::updateVectorImage(const QImage& frame) {
  if (frame.isNull()) return;
  m_image = sanitizeUploadOnGuiThread(frame, kMaxGpuTextureEdge);
  m_texDirty = true;
  update();
}

void PhotoStageCanvas::clear() {
  m_image = QImage();
  m_origSize = QSize();
  m_isFullRes = false;
  m_isVector = false;
  m_hasAlpha = false;
  m_texDirty = true;
  m_fitMode = true;
  m_scale = 1.0;
  m_pan = QPointF(0.0, 0.0);
  updateCursorShape();
  emitZoomChanged();
  update();
}

void PhotoStageCanvas::setShowCheckerboard(bool show) {
  if (m_showCheckerboard == show) return;
  m_showCheckerboard = show;
  update();
}

void PhotoStageCanvas::zoomToFit() {
  m_fitMode = true;
  m_scale = fitScale();
  m_pan = QPointF(0.0, 0.0);
  updateCursorShape();
  emitZoomChanged();
  maybeRequestCrispResolution();
  update();
}

void PhotoStageCanvas::zoomToActual(const QPointF& anchor) {
  if (m_image.isNull() || !m_origSize.isValid()) return;
  const QPointF pt = (anchor.x() >= 0.0) ? anchor : QPointF(width() * 0.5, height() * 0.5);
  // 1.0 physical ratio == 100% Actual Size == 1 image pixel per 1 physical screen pixel (1.0/dpr logical)
  zoomToScale(1.0, pt, false);
}

void PhotoStageCanvas::toggleFitActual(const QPointF& anchor) {
  if (m_image.isNull()) return;
  if (m_fitMode || effectiveScale() < 0.98) {
    zoomToActual(anchor);
  } else {
    zoomToFit();
  }
}

void PhotoStageCanvas::zoomBy(qreal factor, const QPointF& anchor) {
  if (m_image.isNull() || !m_origSize.isValid()) return;
  const QPointF pt = (anchor.x() >= 0.0) ? anchor : QPointF(width() * 0.5, height() * 0.5);
  const qreal cur = effectiveScale();
  zoomToScale(cur * factor, pt, factor < 1.0);
}

void PhotoStageCanvas::itemChange(ItemChange change, const ItemChangeData& value) {
  QQuickItem::itemChange(change, value);
  if (change == ItemDevicePixelRatioHasChanged || change == ItemSceneChange) {
    m_checkerDirty = true;
    if (m_fitMode) {
      m_scale = fitScale();
      m_pan = QPointF(0.0, 0.0);
    } else {
      clampPan();
    }
    updateCursorShape();
    emitZoomChanged();
    maybeRequestCrispResolution();
    update();
  }
}

void PhotoStageCanvas::geometryChange(const QRectF& newGeo, const QRectF& oldGeo) {
  QQuickItem::geometryChange(newGeo, oldGeo);
  if (m_fitMode) {
    m_scale = fitScale();
    m_pan = QPointF(0.0, 0.0);
  } else {
    clampPan();
  }
  updateCursorShape();
  emitZoomChanged();
  maybeRequestCrispResolution();
  update();
}

void PhotoStageCanvas::wheelEvent(QWheelEvent* ev) {
  if (m_image.isNull()) {
    ev->ignore();
    return;
  }
  const QPoint angle = ev->angleDelta();
  const qreal dy = angle.y() != 0 ? angle.y() : angle.x();
  if (std::abs(dy) < 0.01) {
    ev->ignore();
    return;
  }
  const qreal steps = dy / 120.0;
  const qreal factor = std::pow(1.18, steps);
  zoomBy(factor, ev->position());
  ev->accept();
}

void PhotoStageCanvas::mousePressEvent(QMouseEvent* ev) {
  if (ev->button() == Qt::RightButton) {
    if (m_onContextMenu) m_onContextMenu(mapToScene(ev->position()));
    ev->accept();
    return;
  }
  if (ev->button() == Qt::LeftButton && canPan()) {
    m_dragging = true;
    m_dragStartPos = ev->position();
    m_dragStartPan = m_pan;
    updateCursorShape();
    ev->accept();
    return;
  }
  ev->accept();
}

void PhotoStageCanvas::mouseMoveEvent(QMouseEvent* ev) {
  if (m_dragging) {
    m_pan = m_dragStartPan + (ev->position() - m_dragStartPos);
    clampPan();
    update();
    ev->accept();
    return;
  }
  ev->ignore();
}

void PhotoStageCanvas::mouseReleaseEvent(QMouseEvent* ev) {
  if (m_dragging && ev->button() == Qt::LeftButton) {
    m_dragging = false;
    updateCursorShape();
    ev->accept();
    return;
  }
  ev->ignore();
}

void PhotoStageCanvas::mouseDoubleClickEvent(QMouseEvent* ev) {
  if (ev->button() == Qt::LeftButton && !m_image.isNull()) {
    m_dragging = false;
    toggleFitActual(ev->position());
    ev->accept();
    return;
  }
  ev->ignore();
}

QSGNode* PhotoStageCanvas::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
  if (m_image.isNull() || !window() || width() <= 0.0 || height() <= 0.0) {
    delete oldNode;
    return nullptr;
  }

  struct StageNode final : QSGNode {
    QSGImageNode* checker = nullptr;
    QSGImageNode* photo = nullptr;
  };

  auto* root = static_cast<StageNode*>(oldNode);
  if (!root) {
    root = new StageNode();
    root->photo = window()->createImageNode();
    root->photo->setOwnsTexture(true);
    root->photo->setFiltering(QSGTexture::Linear);
    root->photo->setMipmapFiltering(QSGTexture::Linear);
    root->appendChildNode(root->photo);
    m_texDirty = true;
    m_checkerDirty = true;
  }

  const qreal dpr = devicePixelRatioSafe();
  const QRectF rawDst = imageScreenRect();
  const qreal dx = snapPhys(rawDst.x(), dpr);
  const qreal dy = snapPhys(rawDst.y(), dpr);
  const qreal dw = std::max<qreal>(1.0, snapPhys(rawDst.right(), dpr) - dx);
  const qreal dh = std::max<qreal>(1.0, snapPhys(rawDst.bottom(), dpr) - dy);
  const QRectF dst(dx, dy, dw, dh);
  const bool wantChecker = m_showCheckerboard && m_hasAlpha && dst.width() > 2.0 && dst.height() > 2.0;

  // Neutral achromatic transparency checkerboard behind alpha images
  if (wantChecker) {
    if (!root->checker) {
      root->checker = window()->createImageNode();
      root->checker->setOwnsTexture(true);
      root->checker->setFiltering(QSGTexture::Nearest);
      root->insertChildNodeBefore(root->checker, root->photo);
      m_checkerDirty = true;
    }
    if (m_checkerDirty || !root->checker->texture()) {
      m_checkerDirty = false;
      const bool dark = Theme::instance().isDark();
      QImage tile(32, 32, QImage::Format_RGB32);
      const QColor c1 = dark ? QColor(30, 30, 30) : QColor(226, 226, 226);
      const QColor c2 = dark ? QColor(42, 42, 42) : QColor(242, 242, 242);
      tile.fill(c1);
      QPainter tp(&tile);
      tp.fillRect(0, 0, 16, 16, c2);
      tp.fillRect(16, 16, 16, 16, c2);
      tp.end();
      QSGTexture* ctex = window()->createTextureFromImage(tile, QQuickWindow::TextureIsOpaque);
      ctex->setHorizontalWrapMode(QSGTexture::Repeat);
      ctex->setVerticalWrapMode(QSGTexture::Repeat);
      root->checker->setTexture(ctex);
    }
    root->checker->setRect(dst);
    root->checker->setSourceRect(QRectF(0.0, 0.0, dst.width(), dst.height()));
  } else if (root->checker) {
    root->removeChildNode(root->checker);
    delete root->checker;
    root->checker = nullptr;
  }

  if (m_texDirty || !root->photo->texture()) {
    m_texDirty = false;
    // Zero CPU format conversion on render thread: m_image is already Format_ARGB32_Premultiplied
    // or Format_RGB32 (premultiplied alpha eliminates dark/colored mipmap halos on transparent PNGs).
    QQuickWindow::CreateTextureOptions opts = QQuickWindow::TextureHasMipmaps;
    opts |= m_hasAlpha ? QQuickWindow::TextureHasAlphaChannel : QQuickWindow::TextureIsOpaque;
    QSGTexture* tex = window()->createTextureFromImage(m_image, opts);
    root->photo->setTexture(tex);
  }

  const qreal sc = effectiveScale();
  if (!m_isVector && sc >= 4.0) {
    root->photo->setFiltering(QSGTexture::Nearest);
    root->photo->setMipmapFiltering(QSGTexture::None);
  } else {
    root->photo->setFiltering(QSGTexture::Linear);
    root->photo->setMipmapFiltering(QSGTexture::Linear);
  }
  root->photo->setRect(dst);
  root->photo->setSourceRect(QRectF(0.0, 0.0, m_image.width(), m_image.height()));

  return root;
}

qreal PhotoStageCanvas::devicePixelRatioSafe() const noexcept {
  const qreal dpr = window() ? window()->devicePixelRatio() : 1.0;
  return (dpr > 0.0) ? dpr : 1.0;
}

qreal PhotoStageCanvas::fitScale() const noexcept {
  if (!m_origSize.isValid() || m_origSize.width() <= 0 || m_origSize.height() <= 0) return 1.0;
  const qreal dpr = devicePixelRatioSafe();
  const qreal availPhysW = std::max<qreal>(32.0, width() - Tokens::Space::Xl * 2.0) * dpr;
  const qreal availPhysH = std::max<qreal>(32.0, height() - 82.0) * dpr;
  const qreal raw = std::min(availPhysW / m_origSize.width(), availPhysH / m_origSize.height());
  return std::clamp<qreal>(std::min<qreal>(raw, 1.0), 0.02, 1.0);
}

qreal PhotoStageCanvas::fitCenterY() const noexcept {
  return Tokens::Space::Lg + std::max<qreal>(32.0, height() - 82.0) * 0.5;
}

QRectF PhotoStageCanvas::imageScreenRect() const noexcept {
  const qreal lsc = logicalScale();
  const qreal rw = m_origSize.width() * lsc;
  const qreal rh = m_origSize.height() * lsc;
  const qreal cx = width() * 0.5 + m_pan.x();
  const qreal cy = (m_fitMode ? fitCenterY() : (height() * 0.5)) + m_pan.y();
  return QRectF(cx - rw * 0.5, cy - rh * 0.5, rw, rh);
}

bool PhotoStageCanvas::canPan() const noexcept {
  if (m_image.isNull()) return false;
  const qreal lsc = logicalScale();
  return (m_origSize.width() * lsc > width() + 1.0) || (m_origSize.height() * lsc > height() + 1.0);
}

void PhotoStageCanvas::clampPan() noexcept {
  if (m_fitMode || !m_origSize.isValid()) {
    m_pan = QPointF(0.0, 0.0);
    return;
  }
  const qreal lsc = logicalScale();
  const qreal rw = m_origSize.width() * lsc;
  const qreal rh = m_origSize.height() * lsc;
  const qreal maxX = std::max<qreal>(0.0, (rw - width()) * 0.5 + Tokens::Space::Hero);
  const qreal maxY = std::max<qreal>(0.0, (rh - height()) * 0.5 + Tokens::Space::Hero);
  if (rw <= width()) m_pan.setX(0.0);
  else m_pan.setX(std::clamp(m_pan.x(), -maxX, maxX));
  if (rh <= height()) m_pan.setY(0.0);
  else m_pan.setY(std::clamp(m_pan.y(), -maxY, maxY));
}

void PhotoStageCanvas::zoomToScale(qreal targetScale, const QPointF& anchor, bool snapFitWhenNear) {
  const qreal fScale = fitScale();
  const qreal minScale = std::min<qreal>(fScale * 0.5, 0.1);
  const qreal clamped = std::clamp<qreal>(targetScale, minScale, 16.0);

  if (snapFitWhenNear && std::abs(clamped - fScale) / std::max<qreal>(fScale, 0.01) < 0.06) {
    zoomToFit();
    return;
  }

  const qreal dpr = devicePixelRatioSafe();
  const qreal oldLogical = effectiveScale() / dpr;
  const qreal newLogical = clamped / dpr;
  const QPointF oldCenter(width() * 0.5, m_fitMode ? fitCenterY() : (height() * 0.5));
  const QPointF newCenter(width() * 0.5, height() * 0.5);
  const QPointF imgPt = (anchor - oldCenter - m_pan) / std::max<qreal>(oldLogical, 1e-4);

  m_fitMode = false;
  m_scale = clamped;
  m_pan = anchor - newCenter - imgPt * newLogical;
  clampPan();
  updateCursorShape();
  emitZoomChanged();
  maybeRequestCrispResolution();
  update();
}

void PhotoStageCanvas::maybeRequestCrispResolution() {
  if (m_image.isNull() || !m_origSize.isValid()) return;
  const qreal sc = effectiveScale();

  if (m_isVector) {
    const int reqW = std::clamp(static_cast<int>(std::ceil(m_origSize.width() * sc)),
                                64, kMaxVectorRasterEdge);
    const int reqH = std::clamp(static_cast<int>(std::ceil(m_origSize.height() * sc)),
                                64, kMaxVectorRasterEdge);
    const int curW = m_image.width();
    const int curH = m_image.height();
    const bool needSharper =
        (reqW > static_cast<int>(curW * 1.2) || reqH > static_cast<int>(curH * 1.2)) &&
        (curW < kMaxVectorRasterEdge && curH < kMaxVectorRasterEdge);
    if (needSharper && m_onNeedVectorReraster) {
      m_onNeedVectorReraster(reqW, reqH);
    }
    return;
  }

  if (!m_isFullRes && m_origSize.width() > m_image.width()) {
    const qreal decodedScale = static_cast<qreal>(m_image.width()) / std::max(1, m_origSize.width());
    if (sc > decodedScale * 1.15 && m_onNeedFullRes) {
      m_onNeedFullRes();
    }
  }
}

void PhotoStageCanvas::updateCursorShape() {
  if (m_dragging) setCursor(Qt::ClosedHandCursor);
  else if (canPan()) setCursor(Qt::OpenHandCursor);
  else setCursor(Qt::ArrowCursor);
}

void PhotoStageCanvas::emitZoomChanged() {
  if (m_onZoomChanged) m_onZoomChanged(m_fitMode, effectiveScale());
}

// HistogramCanvas

HistogramCanvas::HistogramCanvas(QQuickItem* parent)
    : QQuickPaintedItem(parent) {
  setAntialiasing(true);
  setImplicitHeight(72.0);
  setHeight(72.0);
  connect(&Theme::instance(), &Theme::changed, this, [this]() { update(); });
}

void HistogramCanvas::setHistogram(const lerpos::viewer::HistogramData& h) {
  m_hist = h;
  update();
}

void HistogramCanvas::paint(QPainter* p) {
  const qreal dpr = window() ? window()->devicePixelRatio() : 1.0;
  const QRectF r(0.0, 0.0, snapPhys(std::max<qreal>(0.0, width()), dpr),
                 snapPhys(std::max<qreal>(0.0, height()), dpr));
  const auto& pal = Theme::instance().palette();
  p->setRenderHint(QPainter::Antialiasing, true);

  p->setBrush(pal.surfaceSunken);
  p->setPen(Qt::NoPen);
  p->drawRoundedRect(r, Tokens::Radius::Md, Tokens::Radius::Md);

  // Subtle quarter gridlines
  QColor gridCol = pal.border;
  gridCol.setAlpha(std::max(8, gridCol.alpha() / 2));
  p->setPen(QPen(gridCol, Tokens::Border::Hairline));
  for (int i = 1; i <= 3; ++i) {
    const qreal gx = snapPhys(r.left() + r.width() * (i / 4.0), dpr);
    p->drawLine(QPointF(gx, r.top() + Tokens::Space::Xs), QPointF(gx, r.bottom() - Tokens::Space::Xs));
  }

  if (!m_hist.valid) return;

  const QRectF plot = r.adjusted(Tokens::Space::Xs, Tokens::Space::Sm, -Tokens::Space::Xs, -Tokens::Space::Xs);
  auto drawChannel = [&](const auto& bins, const QColor& fill, const QColor& stroke) {
    QPainterPath path;
    path.moveTo(plot.left(), plot.bottom());
    constexpr int N = static_cast<int>(lerpos::viewer::HistogramData::kBins);
    for (int i = 0; i < N; ++i) {
      const qreal x = plot.left() + plot.width() * (static_cast<qreal>(i) / (N - 1));
      const qreal y = plot.bottom() - plot.height() * std::clamp<qreal>(bins[static_cast<std::size_t>(i)], 0.0, 1.0);
      path.lineTo(x, y);
    }
    path.lineTo(plot.right(), plot.bottom());
    path.closeSubpath();
    p->setPen(Qt::NoPen);
    p->setBrush(fill);
    p->drawPath(path);

    if (stroke.alpha() > 0) {
      QPainterPath line;
      for (int i = 0; i < N; ++i) {
        const qreal x = plot.left() + plot.width() * (static_cast<qreal>(i) / (N - 1));
        const qreal y = plot.bottom() - plot.height() * std::clamp<qreal>(bins[static_cast<std::size_t>(i)], 0.0, 1.0);
        if (i == 0) line.moveTo(x, y);
        else line.lineTo(x, y);
      }
      p->setBrush(Qt::NoBrush);
      p->setPen(QPen(stroke, Tokens::Border::Hairline));
      p->drawPath(line);
    }
  };

  // RGB + Luma channel series (domain chart data)
  drawChannel(m_hist.r, QColor(248, 113, 113, 62), QColor(248, 113, 113, 120));
  drawChannel(m_hist.g, QColor(74, 222, 128, 56), QColor(74, 222, 128, 110));
  drawChannel(m_hist.b, QColor(96, 165, 250, 62), QColor(96, 165, 250, 120));
  QColor lumaFill = pal.text;
  lumaFill.setAlpha(24);
  QColor lumaStroke = pal.textMuted;
  lumaStroke.setAlpha(140);
  drawChannel(m_hist.luma, lumaFill, lumaStroke);
}

void HistogramCanvas::itemChange(ItemChange change, const ItemChangeData& value) {
  QQuickPaintedItem::itemChange(change, value);
  if (change == ItemDevicePixelRatioHasChanged || change == ItemSceneChange) update();
}

// FilmstripCanvas

FilmstripCanvas::FilmstripCanvas(QQuickItem* parent)
    : QQuickPaintedItem(parent) {
  setAntialiasing(true);
  setAcceptedMouseButtons(Qt::LeftButton);
  setAcceptHoverEvents(true);
  setImplicitHeight(74.0);
  setHeight(74.0);
  connect(&Theme::instance(), &Theme::changed, this, [this]() { update(); });
}

FilmstripCanvas::~FilmstripCanvas() {
  ThumbnailPool::instance().cancelFor(this);
}

void FilmstripCanvas::setItems(const std::vector<lerpos::viewer::ImageItem>& items, std::size_t activeIdx) {
  ThumbnailPool::instance().cancelFor(this);
  m_paths.clear();
  m_paths.reserve(items.size());
  for (const auto& it : items) {
    m_paths.push_back(QString::fromStdString(it.path.string()));
  }
  m_pending.clear();
  m_active = activeIdx;
  centerActive();
  update();
}

void FilmstripCanvas::setActiveIndex(std::size_t idx) {
  m_active = idx;
  centerActive();
  update();
}

void FilmstripCanvas::paint(QPainter* p) {
  p->setRenderHint(QPainter::Antialiasing, true);
  p->setRenderHint(QPainter::SmoothPixmapTransform, true);

  const auto& pal = Theme::instance().palette();
  const qreal dpr = window() ? window()->devicePixelRatio() : 1.0;
  p->fillRect(boundingRect(), pal.sidebarBg);

  if (m_paths.empty()) return;

  const qreal cellW = kThumbW + kGap;
  const qreal totalW = static_cast<qreal>(m_paths.size()) * cellW - kGap + kPadH * 2.0;
  const qreal baseOffset = (totalW < width()) ? (width() - totalW) * 0.5 : -m_scrollX;
  const qreal y = snapPhys((height() - kThumbH) * 0.5, dpr);

  const int firstIdx = std::max(0, static_cast<int>(std::floor((-baseOffset - kPadH) / cellW)) - 1);
  const int lastIdx = std::min(static_cast<int>(m_paths.size()) - 1,
                               static_cast<int>(std::ceil((width() - baseOffset - kPadH) / cellW)) + 1);

  for (int i = firstIdx; i <= lastIdx; ++i) {
    const qreal x = snapPhys(baseOffset + kPadH + static_cast<qreal>(i) * cellW, dpr);
    const QRectF tile(x, y, snapPhys(kThumbW, dpr), snapPhys(kThumbH, dpr));
    const bool isActive = (static_cast<std::size_t>(i) == m_active);
    const bool isHover = (i == m_hoverIdx);

    QPainterPath clip;
    clip.addRoundedRect(tile, Tokens::Radius::Md, Tokens::Radius::Md);
    p->save();
    p->setClipPath(clip);
    p->fillRect(tile, pal.surfaceHigh);

    const QString& path = m_paths[static_cast<std::size_t>(i)];
    QImage img;
    const bool haveThumb = ThumbnailPool::instance().tryGet(path, 128, img) && !img.isNull();
    if (!haveThumb && !ThumbnailPool::instance().isKnownFailed(path) && !m_pending.contains(i)) {
      m_pending.insert(i);
      const bool prio = (std::abs(i - static_cast<int>(m_active)) <= 3);
      ThumbnailPool::instance().request(this, path, 160, prio, [this, i](const QImage&) {
        m_pending.erase(i);
        update();
      });
    }

    if (haveThumb) {
      const qreal sc = std::max(tile.width() / img.width(), tile.height() / img.height());
      const qreal dw = img.width() * sc;
      const qreal dh = img.height() * sc;
      const QRectF dst(tile.center().x() - dw * 0.5, tile.center().y() - dh * 0.5, dw, dh);
      p->setOpacity(isActive ? 1.0 : (isHover ? 0.92 : 0.68));
      p->drawImage(dst, img);
      p->setOpacity(1.0);
    }
    p->restore();

    if (isActive) {
      p->setBrush(Qt::NoBrush);
      p->setPen(QPen(pal.accent, Tokens::Border::Ring));
      p->drawRoundedRect(tile.adjusted(1.0, 1.0, -1.0, -1.0), Tokens::Radius::Md, Tokens::Radius::Md);
    }
  }
}

void FilmstripCanvas::itemChange(ItemChange change, const ItemChangeData& value) {
  QQuickPaintedItem::itemChange(change, value);
  if (change == ItemDevicePixelRatioHasChanged || change == ItemSceneChange) update();
}

void FilmstripCanvas::geometryChange(const QRectF& newGeo, const QRectF& oldGeo) {
  QQuickPaintedItem::geometryChange(newGeo, oldGeo);
  centerActive();
  update();
}

void FilmstripCanvas::wheelEvent(QWheelEvent* ev) {
  const qreal d = ev->angleDelta().y() != 0 ? -ev->angleDelta().y() : -ev->angleDelta().x();
  m_scrollX = clampScroll(m_scrollX + d * 0.75);
  update();
  ev->accept();
}

void FilmstripCanvas::hoverMoveEvent(QHoverEvent* ev) {
  const int idx = indexAt(ev->position());
  if (idx != m_hoverIdx) {
    m_hoverIdx = idx;
    setCursor(idx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
  }
}

void FilmstripCanvas::hoverLeaveEvent(QHoverEvent*) {
  if (m_hoverIdx != -1) {
    m_hoverIdx = -1;
    setCursor(Qt::ArrowCursor);
    update();
  }
}

void FilmstripCanvas::mousePressEvent(QMouseEvent* ev) {
  if (ev->button() == Qt::LeftButton) {
    const int idx = indexAt(ev->position());
    if (idx >= 0 && m_onSelect) {
      m_onSelect(static_cast<std::size_t>(idx));
    }
    ev->accept();
    return;
  }
  ev->ignore();
}

qreal FilmstripCanvas::maxScroll() const noexcept {
  const qreal totalW = static_cast<qreal>(m_paths.size()) * (kThumbW + kGap) - kGap + kPadH * 2.0;
  return std::max<qreal>(0.0, totalW - width());
}

qreal FilmstripCanvas::clampScroll(qreal s) const noexcept {
  return std::clamp<qreal>(s, 0.0, maxScroll());
}

void FilmstripCanvas::centerActive() noexcept {
  if (m_paths.empty() || width() <= 0.0) {
    m_scrollX = 0.0;
    return;
  }
  const qreal cellW = kThumbW + kGap;
  const qreal targetCenter = kPadH + static_cast<qreal>(m_active) * cellW + kThumbW * 0.5;
  m_scrollX = clampScroll(targetCenter - width() * 0.5);
}

int FilmstripCanvas::indexAt(const QPointF& pos) const noexcept {
  if (m_paths.empty()) return -1;
  const qreal cellW = kThumbW + kGap;
  const qreal totalW = static_cast<qreal>(m_paths.size()) * cellW - kGap + kPadH * 2.0;
  const qreal baseOffset = (totalW < width()) ? (width() - totalW) * 0.5 : -m_scrollX;
  const qreal relX = pos.x() - baseOffset - kPadH;
  if (relX < 0.0) return -1;
  const int idx = static_cast<int>(std::floor(relX / cellW));
  if (idx < 0 || idx >= static_cast<int>(m_paths.size())) return -1;
  const qreal within = relX - static_cast<qreal>(idx) * cellW;
  return (within <= kThumbW) ? idx : -1;
}

} // namespace lerpos::viewer::ui
