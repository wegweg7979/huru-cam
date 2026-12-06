#pragma once

#include <QImage>
#include <QQuickPaintedItem>

// The picture itself: one decoded frame, painted letterboxed into the tile.
//
// A QML Image cannot take frames pushed from C++ without a URL hack, and a raw
// scene-graph texture node made the software renderer dereference a null texture
// (measured crash). QQuickPaintedItem is the supported route: QPainter draws into
// an image the item owns, Qt uploads it, and the whole thing works under both the
// real and the software renderer -- which is also what lets the layout be
// screenshotted offscreen with no window on the user's screen.
class CameraView : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY hasFrameChanged)

public:
    explicit CameraView(QQuickItem *parent = nullptr);

    bool hasFrame() const { return !m_image.isNull(); }

    Q_INVOKABLE void setFrame(const QImage &frame);
    Q_INVOKABLE void clear();

    void paint(QPainter *painter) override;

signals:
    void hasFrameChanged();

private:
    QImage m_image;
};
