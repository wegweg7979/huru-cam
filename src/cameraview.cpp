#include "cameraview.h"

#include <QPainter>
#include <cstdio>

CameraView::CameraView(QQuickItem *parent)
    : QQuickPaintedItem(parent)
{
    // The tile behind this is black and the frame covers the whole item, so
    // marking the painting opaque saves the compositor clearing it every frame.
    setOpaquePainting(true);
}

void CameraView::setFrame(const QImage &frame)
{
    const bool hadFrame = !m_image.isNull();
    m_image = frame;
    update();
    // 15 frames a second per camera: a notify per frame would wake every binding
    // that asked, for a value that only ever flips between "picture" and "none".
    if (hadFrame != !m_image.isNull())
        emit hasFrameChanged();
}

void CameraView::clear()
{
    if (m_image.isNull())
        return;
    m_image = QImage();
    update();
    emit hasFrameChanged();
}

void CameraView::paint(QPainter *painter)
{
    if (m_image.isNull())
        return;

    // Letterbox rather than stretch: a 16:9 camera in a 4:3 tile must keep its
    // proportions, and the bars read as part of a monitoring wall.
    const QRectF available = boundingRect();
    const QSizeF source = QSizeF(m_image.size());
    QRectF target = available;
    if (source.width() > 0 && source.height() > 0) {
        const qreal scale = qMin(available.width() / source.width(),
                                 available.height() / source.height());
        const QSizeF scaled(source.width() * scale, source.height() * scale);
        target = QRectF(available.center() - QPointF(scaled.width() / 2.0, scaled.height() / 2.0),
                        scaled);
    }

    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->drawImage(target, m_image);
}
