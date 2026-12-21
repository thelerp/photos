#pragma once

#include "ImageCore.h"
#include "lerp/kit/LerpKit.hpp"

#include <QImage>
#include <QPointF>
#include <QQuickItem>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QSize>
#include <QString>

#include <cstddef>
#include <functional>
#include <unordered_set>
#include <vector>

namespace lerpos::viewer::ui {

// GPU Mipmapped Zoom / Pan / Checkerboard Photo Stage
class PhotoStageCanvas final : public QQuickItem {
public:
  static constexpr int kMaxGpuTextureEdge = 8192;
  static constexpr int kMaxVectorRasterEdge = 4096;

  explicit PhotoStageCanvas(QQuickItem* parent = nullptr);

  // Expects worker-normalized QImage::Format_ARGB32_Premultiplied or Format_RGB32.
  void setImage(const QImage& img,
                const QSize& logicalOrigSize,
                bool isFullRes,
                bool resetView,
                bool hasAlpha = true,
                bool isVector = false);
  void updateAnimationFrame(const QImage& frame);
  void updateVectorImage(const QImage& frame);
  void clear();

  void setShowCheckerboard(bool show);
  [[nodiscard]] bool showCheckerboard() const noexcept { return m_showCheckerboard; }
  [[nodiscard]] bool isFitMode() const noexcept { return m_fitMode; }
  // Physical zoom ratio (1.0 == 100% Actual Size == 1 image pixel per 1 physical screen pixel)
  [[nodiscard]] qreal effectiveScale() const noexcept { return m_fitMode ? fitScale() : m_scale; }
  // Logical scale in Qt Quick coordinates (1.0 / dpr at 100% Actual Size)
  [[nodiscard]] qreal logicalScale() const noexcept { return effectiveScale() / devicePixelRatioSafe(); }

  void zoomToFit();
  void zoomToActual(const QPointF& anchor = QPointF(-1.0, -1.0));
  void toggleFitActual(const QPointF& anchor = QPointF(-1.0, -1.0));
  void zoomBy(qreal factor, const QPointF& anchor = QPointF(-1.0, -1.0));

  void setOnZoomChanged(std::function<void(bool fitMode, qreal scale)> cb) {
    m_onZoomChanged = std::move(cb);
  }
  void setOnNeedFullRes(std::function<void()> cb) {
    m_onNeedFullRes = std::move(cb);
  }
  void setOnNeedVectorReraster(std::function<void(int targetW, int targetH)> cb) {
    m_onNeedVectorReraster = std::move(cb);
  }
  void setOnContextMenu(std::function<void(QPointF windowPos)> cb) {
    m_onContextMenu = std::move(cb);
  }

protected:
  void itemChange(ItemChange change, const ItemChangeData& value) override;
  void geometryChange(const QRectF& newGeo, const QRectF& oldGeo) override;
  void wheelEvent(QWheelEvent* ev) override;
  void mousePressEvent(QMouseEvent* ev) override;
  void mouseMoveEvent(QMouseEvent* ev) override;
  void mouseReleaseEvent(QMouseEvent* ev) override;
  void mouseDoubleClickEvent(QMouseEvent* ev) override;
  QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;

private:
  [[nodiscard]] qreal devicePixelRatioSafe() const noexcept;
  [[nodiscard]] qreal fitScale() const noexcept;
  [[nodiscard]] qreal fitCenterY() const noexcept;
  [[nodiscard]] QRectF imageScreenRect() const noexcept;
  [[nodiscard]] bool canPan() const noexcept;
  void clampPan() noexcept;
  void zoomToScale(qreal targetScale, const QPointF& anchor, bool snapFitWhenNear);
  void maybeRequestCrispResolution();
  void updateCursorShape();
  void emitZoomChanged();

  QImage m_image;
  QSize m_origSize;
  bool m_isFullRes = false;
  bool m_isVector = false;
  bool m_hasAlpha = false;
  bool m_showCheckerboard = true;
  bool m_texDirty = true;
  bool m_checkerDirty = true;

  bool m_fitMode = true;
  qreal m_scale = 1.0; // Physical pixel ratio: 1.0 == 100% actual size (1.0/dpr logical scale)
  QPointF m_pan{0.0, 0.0};
  bool m_dragging = false;
  QPointF m_dragStartPos;
  QPointF m_dragStartPan;

  std::function<void(bool, qreal)> m_onZoomChanged;
  std::function<void()> m_onNeedFullRes;
  std::function<void(int, int)> m_onNeedVectorReraster;
  std::function<void(QPointF)> m_onContextMenu;
};

// Live Darkroom RGB + Luminance Histogram Widget
class HistogramCanvas final : public QQuickPaintedItem {
public:
  explicit HistogramCanvas(QQuickItem* parent = nullptr);

  void setHistogram(const lerpos::viewer::HistogramData& h);
  void paint(QPainter* p) override;

protected:
  void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
  lerpos::viewer::HistogramData m_hist;
};

// Collapsible Horizontal Thumbnail Filmstrip (Backed by ThumbnailPool)
class FilmstripCanvas final : public QQuickPaintedItem {
public:
  explicit FilmstripCanvas(QQuickItem* parent = nullptr);
  ~FilmstripCanvas() override;

  void setItems(const std::vector<lerpos::viewer::ImageItem>& items, std::size_t activeIdx);
  void setActiveIndex(std::size_t idx);
  void setOnSelect(std::function<void(std::size_t)> cb) { m_onSelect = std::move(cb); }

  void paint(QPainter* p) override;

protected:
  void itemChange(ItemChange change, const ItemChangeData& value) override;
  void geometryChange(const QRectF& newGeo, const QRectF& oldGeo) override;
  void wheelEvent(QWheelEvent* ev) override;
  void hoverMoveEvent(QHoverEvent* ev) override;
  void hoverLeaveEvent(QHoverEvent*) override;
  void mousePressEvent(QMouseEvent* ev) override;

private:
  static constexpr qreal kThumbW = 54.0;
  static constexpr qreal kThumbH = 54.0;
  static constexpr qreal kGap = lerp::kit::Tokens::Space::Sm;
  static constexpr qreal kPadH = lerp::kit::Tokens::Space::Md;

  [[nodiscard]] qreal maxScroll() const noexcept;
  [[nodiscard]] qreal clampScroll(qreal s) const noexcept;
  void centerActive() noexcept;
  [[nodiscard]] int indexAt(const QPointF& pos) const noexcept;

  std::vector<QString> m_paths;
  std::unordered_set<int> m_pending;
  std::size_t m_active = 0;
  int m_hoverIdx = -1;
  qreal m_scrollX = 0.0;
  std::function<void(std::size_t)> m_onSelect;
};

} // namespace lerpos::viewer::ui
