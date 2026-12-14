#include "fcui/ImageViewerWidget.h"

#include "fccore/Settings.h"

#include <QCursor>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMovie>
#include <QPainter>
#include <QResizeEvent>
#include <QTransform>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace fc {
namespace {

QImage buildTransformed(const QImage& source, int quarterTurns, bool flipH, bool flipV)
{
    QImage result = source;
    if (flipH)
    {
        result = result.mirrored(true, false);
    }
    if (flipV)
    {
        result = result.mirrored(false, true);
    }
    if (quarterTurns != 0)
    {
        result = result.transformed(QTransform().rotate(90.0 * quarterTurns));
    }
    return result;
}

QPixmap makeCheckerboardTile()
{
    QPixmap tile(24, 24);
    tile.fill(QColor(200, 200, 200));
    QPainter painter(&tile);
    painter.fillRect(0, 0, 12, 12, QColor(140, 140, 140));
    painter.fillRect(12, 12, 12, 12, QColor(140, 140, 140));
    return tile;
}

} // namespace

ImageViewerWidget::ImageViewerWidget(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    // Total Commander [Lister] ports: ShrinkBitmap, CenterBitmap and the
    // Left/Right/Top/BottomMargin block (one shared pixel value). Unset keys
    // keep the widget's historical behaviour.
    m_shrinkToFit = Settings::instance().value(QStringLiteral("viewer/shrinkToFit"), true).toBool();
    m_centerImage = Settings::instance().value(QStringLiteral("viewer/centerImage"), true).toBool();
    m_contentMargin = qMax(0, Settings::instance().value(QStringLiteral("viewer/marginsPx"), 0).toInt());
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("viewer/shrinkToFit"))
        {
            const bool shrink = Settings::instance().value(key, true).toBool();
            if (shrink == m_shrinkToFit)
            {
                return;
            }
            if (m_zoomMode == ZoomMode::Fit)
            {
                if (shrink)
                {
                    m_panBeforeShrink = m_pan;
                }
                else
                {
                    m_pan = m_panBeforeShrink;
                    m_panBeforeShrink = {};
                }
            }
            m_shrinkToFit = shrink;
        }
        else if (key == QStringLiteral("viewer/centerImage"))
        {
            m_centerImage = Settings::instance().value(key, true).toBool();
        }
        else if (key == QStringLiteral("viewer/marginsPx"))
        {
            m_contentMargin = qMax(0, Settings::instance().value(key, 0).toInt());
        }
        else
        {
            return;
        }
        clampPan();
        invalidateCache();
        emit zoomChanged(effectiveZoom(), m_zoomMode);
        update();
    });
}

ImageViewerWidget::~ImageViewerWidget() = default;

void ImageViewerWidget::setImage(const QImage& image, bool keepViewState)
{
    m_movie.reset();
    m_original = image;
    m_display = image;
    m_quarterTurns = 0;
    m_flipH = false;
    m_flipV = false;
    m_statusText.clear();
    if (!keepViewState)
    {
        m_zoomMode = ZoomMode::Fit;
        m_customZoom = 1.0;
        m_pan = {};
        m_panBeforeShrink = {};
    }
    ++m_generation;
    invalidateCache();
    clampPan();
    emit transformModifiedChanged(false);
    update();
}

void ImageViewerWidget::setErrorText(const QString& text)
{
    m_statusText = text;
    update();
}

void ImageViewerWidget::clearImage()
{
    m_panBeforeShrink = {};
    m_pan = {};
    m_movie.reset();
    m_original = QImage();
    m_display = QImage();
    m_quarterTurns = 0;
    m_flipH = false;
    m_flipV = false;
    m_statusText.clear();
    ++m_generation;
    invalidateCache();
    emit transformModifiedChanged(false);
    update();
}

bool ImageViewerWidget::setAnimatedFile(const QString& path)
{
    auto movie = std::make_unique<QMovie>(path);
    if (!movie->isValid() || movie->frameCount() <= 1)
    {
        return false;
    }
    m_movie = std::move(movie);
    m_original = QImage();
    m_display = QImage();
    m_quarterTurns = 0;
    m_flipH = false;
    m_flipV = false;
    m_statusText.clear();
    m_zoomMode = ZoomMode::Fit;
    m_customZoom = 1.0;
    m_pan = {};
    m_panBeforeShrink = {};
    ++m_generation;
    invalidateCache();
    connect(m_movie.get(), &QMovie::frameChanged, this, [this] {
        ++m_generation;
        invalidateCache();
        update();
    });
    connect(m_movie.get(), &QMovie::stateChanged, this, [this](QMovie::MovieState) { update(); });
    emit transformModifiedChanged(false);
    m_movie->start();
    update();
    return true;
}

bool ImageViewerWidget::isAnimated() const
{
    return m_movie != nullptr && m_movie->isValid();
}

int ImageViewerWidget::frameCount() const
{
    if (isAnimated())
    {
        return m_movie->frameCount();
    }
    return hasImage() ? 1 : 0;
}

int ImageViewerWidget::currentFrame() const
{
    return isAnimated() ? m_movie->currentFrameNumber() : 0;
}

void ImageViewerWidget::showNextFrame()
{
    if (isAnimated())
    {
        m_movie->setPaused(true);
        const int next = m_movie->currentFrameNumber() + 1;
        if (next < m_movie->frameCount())
        {
            m_movie->jumpToFrame(next);
        }
        return;
    }
    emit frameStepRequested(1);
}

void ImageViewerWidget::showPreviousFrame()
{
    if (isAnimated())
    {
        m_movie->setPaused(true);
        const int prev = m_movie->currentFrameNumber() - 1;
        if (prev >= 0)
        {
            m_movie->jumpToFrame(prev);
        }
        return;
    }
    emit frameStepRequested(-1);
}

bool ImageViewerWidget::hasImage() const
{
    return isAnimated() || !m_display.isNull();
}

QImage ImageViewerWidget::sourceImage() const
{
    if (isAnimated())
    {
        return m_movie->currentPixmap().toImage();
    }
    return m_original;
}

QImage ImageViewerWidget::transformedImage() const
{
    if (isAnimated())
    {
        return m_movie->currentPixmap().toImage();
    }
    return m_display;
}

bool ImageViewerWidget::isModified() const
{
    return m_quarterTurns != 0 || m_flipH || m_flipV;
}

void ImageViewerWidget::resetTransform()
{
    if (!isModified())
    {
        return;
    }
    m_quarterTurns = 0;
    m_flipH = false;
    m_flipV = false;
    m_display = m_original;
    ++m_generation;
    invalidateCache();
    clampPan();
    notifyTransformChanged();
    update();
}

void ImageViewerWidget::rotateClockwise()
{
    applyTransformOp(1, false, false);
}

void ImageViewerWidget::rotateCounterClockwise()
{
    applyTransformOp(3, false, false);
}

void ImageViewerWidget::flipHorizontal()
{
    applyTransformOp(0, true, false);
}

void ImageViewerWidget::flipVertical()
{
    applyTransformOp(0, false, true);
}

void ImageViewerWidget::applyTransformOp(int quarterTurnsDelta, bool flipHDelta, bool flipVDelta)
{
    if (!hasImage())
    {
        return;
    }
    if (isAnimated())
    {
        // Materialize the current frame so transforms have a stable source.
        m_original = m_movie->currentPixmap().toImage();
        m_movie.reset();
    }
    m_quarterTurns = (m_quarterTurns + quarterTurnsDelta) % 4;
    m_flipH = m_flipH != flipHDelta;
    m_flipV = m_flipV != flipVDelta;
    m_display = buildTransformed(m_original, m_quarterTurns, m_flipH, m_flipV);
    ++m_generation;
    invalidateCache();
    clampPan();
    notifyTransformChanged();
    update();
}

void ImageViewerWidget::notifyTransformChanged()
{
    emit transformModifiedChanged(isModified());
    const double factor = effectiveZoom();
    emit zoomChanged(factor, m_zoomMode);
}

void ImageViewerWidget::setZoomMode(ZoomMode mode)
{
    if (m_zoomMode == mode)
    {
        return;
    }
    m_panBeforeShrink = {};
    m_zoomMode = mode;
    if (mode == ZoomMode::Custom)
    {
        m_customZoom = effectiveZoom();
    }
    clampPan();
    invalidateCache();
    emit zoomChanged(effectiveZoom(), m_zoomMode);
    update();
}

void ImageViewerWidget::zoomStep(bool zoomIn)
{
    const double current = effectiveZoom();
    const double next = zoomIn ? current * 1.25 : current / 1.25;
    applyZoomAt(contentRect().center(), next / current);
}

void ImageViewerWidget::zoomFit()
{
    setZoomMode(ZoomMode::Fit);
}

void ImageViewerWidget::zoomActual()
{
    setZoomMode(ZoomMode::Actual);
}

double ImageViewerWidget::zoomFactor() const
{
    return effectiveZoom();
}

double ImageViewerWidget::effectiveZoom() const
{
    const QSize imageSize = transformedSize();
    const QSizeF area = contentRect().size();
    if (imageSize.isEmpty() || area.width() <= 0.0 || area.height() <= 0.0)
    {
        return m_zoomMode == ZoomMode::Custom ? m_customZoom : 1.0;
    }
    switch (m_zoomMode)
    {
    case ZoomMode::Fit: {
        const double fit = std::min(area.width() / imageSize.width(), area.height() / imageSize.height());
        // ShrinkBitmap=0 in TC: large images stay at 100% (and can be
        // panned) instead of being scaled down; smaller images still fill
        // the view exactly as before.
        return m_shrinkToFit ? fit : std::max(1.0, fit);
    }
    case ZoomMode::Fill:
        return std::max(area.width() / imageSize.width(), area.height() / imageSize.height());
    case ZoomMode::Actual:
        return 1.0;
    case ZoomMode::Custom:
        return m_customZoom;
    }
    return 1.0;
}

QSize ImageViewerWidget::transformedSize() const
{
    if (isAnimated())
    {
        return m_movie->currentPixmap().size();
    }
    return m_display.size();
}

QSizeF ImageViewerWidget::displaySize() const
{
    const QSize imageSize = transformedSize();
    const double zoom = effectiveZoom();
    return QSizeF(imageSize.width() * zoom, imageSize.height() * zoom);
}

QRectF ImageViewerWidget::contentRect() const
{
    const int availableWidth = width() - 2 * m_contentMargin;
    const int availableHeight = height() - 2 * m_contentMargin;
    if (m_contentMargin <= 0 || availableWidth <= 0 || availableHeight <= 0)
    {
        return QRectF(rect()); // no margin configured, or it leaves no room
    }
    return QRectF(m_contentMargin, m_contentMargin, availableWidth, availableHeight);
}

QPointF ImageViewerWidget::displayTopLeft() const
{
    const QSizeF shown = displaySize();
    const QRectF area = contentRect();
    const auto axis = [](double shownSize, double areaStart, double areaSize, double pan, bool center) {
        // Overflowing content keeps the centered pan origin (clampPan
        // bounds the pan to the overflow); content that fits is centered
        // or, with CenterBitmap off, aligned to the top-left corner.
        if (shownSize > areaSize)
        {
            return areaStart + (areaSize - shownSize) / 2.0 + pan;
        }
        return areaStart + (center ? (areaSize - shownSize) / 2.0 : 0.0);
    };
    return QPointF(axis(shown.width(), area.left(), area.width(), m_pan.x(), m_centerImage),
                   axis(shown.height(), area.top(), area.height(), m_pan.y(), m_centerImage));
}

void ImageViewerWidget::clampPan()
{
    const QSizeF shown = displaySize();
    const QSizeF area = contentRect().size();
    const auto clampAxis = [](double pan, double shownSize, double viewSize) {
        if (shownSize <= viewSize)
        {
            return 0.0;
        }
        const double limit = (shownSize - viewSize) / 2.0;
        return std::clamp(pan, -limit, limit);
    };
    m_pan.setX(clampAxis(m_pan.x(), shown.width(), area.width()));
    m_pan.setY(clampAxis(m_pan.y(), shown.height(), area.height()));
}

void ImageViewerWidget::applyZoomAt(const QPointF& anchorWidgetPos, double factor)
{
    if (!hasImage() || factor <= 0.0 || !std::isfinite(factor))
    {
        return;
    }
    const double oldZoom = effectiveZoom();
    const QPointF oldTopLeft = displayTopLeft();
    const QSizeF oldShown = displaySize();
    double newCustom = std::clamp(oldZoom * factor, 0.01, 32.0);
    const double appliedFactor = newCustom / oldZoom;
    if (appliedFactor <= 0.0 || appliedFactor == 1.0)
    {
        return;
    }
    // Keep the image point under the anchor fixed on screen.
    const QPointF relative((anchorWidgetPos.x() - oldTopLeft.x()) / oldShown.width(),
                           (anchorWidgetPos.y() - oldTopLeft.y()) / oldShown.height());
    m_panBeforeShrink = {};
    m_zoomMode = ZoomMode::Custom;
    m_customZoom = newCustom;
    const QSizeF newShown = displaySize();
    const QPointF newTopLeft(anchorWidgetPos.x() - relative.x() * newShown.width(),
                             anchorWidgetPos.y() - relative.y() * newShown.height());
    const QRectF area = contentRect();
    m_pan = newTopLeft - QPointF(area.left() + (area.width() - newShown.width()) / 2.0,
                                 area.top() + (area.height() - newShown.height()) / 2.0);
    clampPan();
    invalidateCache();
    emit zoomChanged(m_customZoom, m_zoomMode);
    update();
}

QImage ImageViewerWidget::displaySourceImage() const
{
    if (isAnimated())
    {
        return m_movie->currentPixmap().toImage();
    }
    return m_display;
}

void ImageViewerWidget::ensurePixmapCache()
{
    const QImage source = displaySourceImage();
    if (source.isNull())
    {
        m_cache = QPixmap();
        return;
    }
    const QSizeF shown = displaySize();
    const QSize logicalSize(qMax(1, qRound(shown.width())), qMax(1, qRound(shown.height())));
    if (!m_cache.isNull() && m_cacheGeneration == m_generation && m_cacheLogicalSize == logicalSize)
    {
        return;
    }
    const qreal dpr = devicePixelRatioF();
    const QSize physicalSize(qMax(1, qRound(logicalSize.width() * dpr)),
                             qMax(1, qRound(logicalSize.height() * dpr)));
    QImage scaled = source;
    if (source.size() != physicalSize)
    {
        scaled = source.scaled(physicalSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    m_cache = QPixmap::fromImage(scaled);
    m_cache.setDevicePixelRatio(dpr);
    m_cacheLogicalSize = logicalSize;
    m_cacheGeneration = m_generation;
}

void ImageViewerWidget::invalidateCache()
{
    m_cache = QPixmap();
    m_cacheLogicalSize = {};
    m_cacheGeneration = 0;
}

void ImageViewerWidget::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.fillRect(rect(), palette().base());

    const QRectF content = contentRect();
    painter.setClipRect(content);

    if (!hasImage())
    {
        if (!m_statusText.isEmpty())
        {
            const QRectF textRect = content.adjusted(24, 24, -24, -24);
            painter.drawText(textRect.isValid() ? textRect : content,
                             Qt::AlignCenter | Qt::TextWordWrap, m_statusText);
        }
        return;
    }

    const QImage source = displaySourceImage();
    if (source.hasAlphaChannel())
    {
        static const QPixmap checker = makeCheckerboardTile();
        painter.fillRect(content, QBrush(checker));
    }

    ensurePixmapCache();
    if (m_cache.isNull())
    {
        return;
    }
    const QSizeF shown = displaySize();
    const QRectF target(displayTopLeft(), shown);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawPixmap(target.toRect(), m_cache);
}

void ImageViewerWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_zoomMode == ZoomMode::Fit || m_zoomMode == ZoomMode::Fill)
    {
        m_pan = {};
    }
    clampPan();
    update();
}

void ImageViewerWidget::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    if (event->button() != Qt::LeftButton || !hasImage())
    {
        return;
    }
    if ((event->modifiers() & Qt::AltModifier) != 0)
    {
        // Color picker: sample the transformed image at the cursor.
        const QImage source = displaySourceImage();
        const QPointF topLeft = displayTopLeft();
        const QSizeF shown = displaySize();
        const QPointF relative((event->position().x() - topLeft.x()) / shown.width(),
                               (event->position().y() - topLeft.y()) / shown.height());
        if (relative.x() >= 0.0 && relative.x() < 1.0 && relative.y() >= 0.0 && relative.y() < 1.0)
        {
            const QPoint pixel(qMin(source.width() - 1, static_cast<int>(relative.x() * source.width())),
                               qMin(source.height() - 1, static_cast<int>(relative.y() * source.height())));
            emit pixelPicked(QColor::fromRgba(source.pixel(pixel)), QPointF(pixel));
        }
        event->accept();
        return;
    }
    m_dragging = true;
    m_lastDragPos = event->pos();
    setCursor(Qt::ClosedHandCursor);
    event->accept();
}

void ImageViewerWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_dragging)
    {
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QPoint delta = event->pos() - m_lastDragPos;
    m_lastDragPos = event->pos();
    m_pan += QPointF(delta);
    clampPan();
    update();
    event->accept();
}

void ImageViewerWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
        unsetCursor();
    }
    QWidget::mouseReleaseEvent(event);
}

void ImageViewerWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (!hasImage())
    {
        return;
    }
    if (m_zoomMode == ZoomMode::Actual)
    {
        setZoomMode(ZoomMode::Fit);
    }
    else
    {
        setZoomMode(ZoomMode::Actual);
    }
    event->accept();
}

void ImageViewerWidget::wheelEvent(QWheelEvent* event)
{
    if (!hasImage())
    {
        QWidget::wheelEvent(event);
        return;
    }
    const double steps = event->angleDelta().y() / 120.0;
    if (steps == 0.0)
    {
        QWidget::wheelEvent(event);
        return;
    }
    const double factor = std::pow(1.2, steps);
    applyZoomAt(event->position(), factor);
    event->accept();
}

void ImageViewerWidget::keyPressEvent(QKeyEvent* event)
{
    switch (event->key())
    {
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        zoomStep(true);
        event->accept();
        return;
    case Qt::Key_Minus:
        zoomStep(false);
        event->accept();
        return;
    case Qt::Key_0:
        zoomFit();
        event->accept();
        return;
    case Qt::Key_1:
        zoomActual();
        event->accept();
        return;
    case Qt::Key_R:
        if (m_transformsEnabled)
        {
            rotateClockwise();
            event->accept();
        }
        return;
    case Qt::Key_H:
        if (m_transformsEnabled)
        {
            flipHorizontal();
            event->accept();
        }
        return;
    case Qt::Key_V:
        if (m_transformsEnabled)
        {
            flipVertical();
            event->accept();
        }
        return;
    default:
        QWidget::keyPressEvent(event);
    }
}

} // namespace fc
