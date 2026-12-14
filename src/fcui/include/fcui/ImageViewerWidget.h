#pragma once

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QWidget>

#include <memory>

class QMovie;

namespace fc {

// Image display widget for ViewerWindow's Image page: zoom modes
// (Fit/Fill/Actual/Custom, cursor-anchored wheel zoom), bounded pan,
// checkerboard transparency, rotate/flip preview transforms, animated
// playback (QMovie) and multi-frame stepping signals. The decoded
// source image is owned here; rotate/flip produce a transformed copy
// (see transformedImage()) that the owner saves, mirroring the old
// destructive-transform semantics of ViewerWindow.
class ImageViewerWidget final : public QWidget
{
    Q_OBJECT

public:
    enum class ZoomMode
    {
        Fit,    // whole image visible (default)
        Fill,   // image covers the viewport (may crop)
        Actual, // 100%
        Custom, // explicit wheel/button zoom factor
    };

    explicit ImageViewerWidget(QWidget* parent = nullptr);
    ~ImageViewerWidget() override;

    ImageViewerWidget(const ImageViewerWidget&) = delete;
    ImageViewerWidget& operator=(const ImageViewerWidget&) = delete;

    // Replaces the displayed image and resets view + preview transform.
    // keepViewState preserves zoom mode/factor and pan (frame stepping).
    void setImage(const QImage& image, bool keepViewState = false);
    void setErrorText(const QString& text);
    void clearImage();

    // Takes over display with an animated image from disk (GIF/WebP/
    // APNG via QMovie). Returns false when the file is not an animated
    // image with more than one frame.
    bool setAnimatedFile(const QString& path);
    [[nodiscard]] bool isAnimated() const;
    [[nodiscard]] int frameCount() const;
    [[nodiscard]] int currentFrame() const;
    // Movie frames are stepped internally; static multi-frame formats
    // (TIFF/ICO) emit frameStepRequested() for the owner to reload.
    void showNextFrame();
    void showPreviousFrame();

    [[nodiscard]] bool hasImage() const;
    // Decoded source without preview rotate/flip (current movie frame
    // when animated).
    [[nodiscard]] QImage sourceImage() const;
    // Source with preview rotate/flip applied (what Save writes).
    [[nodiscard]] QImage transformedImage() const;
    [[nodiscard]] bool isModified() const;

    // Gates the R/H/V keyboard transforms (view-only hosts disable them;
    // toolbar actions are gated by the owner separately).
    void setTransformsEnabled(bool enabled) { m_transformsEnabled = enabled; }
    [[nodiscard]] bool transformsEnabled() const { return m_transformsEnabled; }

    void resetTransform();
    void rotateClockwise();
    void rotateCounterClockwise();
    void flipHorizontal();
    void flipVertical();

    void setZoomMode(ZoomMode mode);
    [[nodiscard]] ZoomMode zoomMode() const { return m_zoomMode; }
    void zoomStep(bool zoomIn);
    void zoomFit();
    void zoomActual();
    [[nodiscard]] double zoomFactor() const;

signals:
    // Preview rotate/flip state changed (modified relative to source).
    void transformModifiedChanged(bool modified);
    // Image-point under the cursor changed zoom (for status displays).
    void zoomChanged(double factor, ZoomMode mode);
    // Static frame stepping (TIFF/ICO): owner should reload this frame.
    void frameStepRequested(int delta);
    // Alt+click pixel pick in source-image coordinates of the
    // transformed (displayed) image.
    void pixelPicked(const QColor& color, const QPointF& imagePosition);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    [[nodiscard]] QImage displaySourceImage() const; // movie frame or transformed copy
    [[nodiscard]] QSize transformedSize() const;
    [[nodiscard]] double effectiveZoom() const;
    [[nodiscard]] QSizeF displaySize() const;
    // Area the image may occupy: the widget minus m_contentMargin on every
    // side (the full widget when the margin leaves no room).
    [[nodiscard]] QRectF contentRect() const;
    [[nodiscard]] QPointF displayTopLeft() const;
    void clampPan();
    void applyZoomAt(const QPointF& anchorWidgetPos, double factor);
    void applyTransformOp(int quarterTurnsDelta, bool flipHDelta, bool flipVDelta);
    void ensurePixmapCache();
    void invalidateCache();
    void notifyTransformChanged();

    QImage m_original;  // decoded source (static images)
    QImage m_display;   // m_original with preview rotate/flip applied
    std::unique_ptr<QMovie> m_movie;
    QPixmap m_cache;
    QSize m_cacheLogicalSize; // requested size in widget pixels (pre-DPR)
    quint64 m_cacheGeneration = 0;
    quint64 m_generation = 0; // bumped on image/transform/frame change
    QString m_statusText;     // loading/error text when there is no image

    bool m_transformsEnabled = true;
    ZoomMode m_zoomMode = ZoomMode::Fit;
    double m_customZoom = 1.0;
    int m_quarterTurns = 0; // clockwise quarter turns (preview transform)
    bool m_flipH = false;
    bool m_flipV = false;
    QPointF m_pan; // offset of image center from viewport center
    QPointF m_panBeforeShrink; // preserved while Fit temporarily hides overflow
    bool m_dragging = false;
    QPoint m_lastDragPos;
    // Total Commander [Lister] ports, kept live from fc::Settings:
    // ShrinkBitmap, CenterBitmap and the Left/Right/Top/BottomMargin block
    // (collapsed into one pixel value; 0 = no extra margin).
    bool m_shrinkToFit = true;
    bool m_centerImage = true;
    int m_contentMargin = 0;
};

} // namespace fc
