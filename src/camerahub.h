#pragma once

#include <QAbstractListModel>
#include <QString>
#include <QVector>

#include <memory>

#include "camerastore.h"

class CameraStream;

// The list the window binds to: one row per camera, each row backed by its own
// CameraStream. Rows are rebuilt (model reset) when the camera list changes, so a
// delegate's stream pointer is stable for the life of the row -- which is what
// lets CameraView keep its texture without a lookup per frame.
class CameraHub : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int liveCount READ liveCount NOTIFY liveCountChanged)
    Q_PROPERTY(int configuredCount READ configuredCount NOTIFY liveCountChanged)
    Q_PROPERTY(QString configPath READ configPath CONSTANT)
    Q_PROPERTY(QString snapshotDirectory READ snapshotDirectory CONSTANT)

public:
    enum Roles {
        NameRole = Qt::UserRole + 1,
        UrlRole,
        TransportRole,
        StateRole,
        DetailRole,
        FpsRole,
        ResolutionRole,
    };

    explicit CameraHub(CameraStore store, QObject *parent = nullptr);
    ~CameraHub() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int liveCount() const;
    int configuredCount() const;
    QString configPath() const { return m_store.path(); }
    QString snapshotDirectory() const;

    // The row's stream, for the delegate to connect CameraView to. Null for an
    // out-of-range row.
    Q_INVOKABLE QObject *stream(int row) const;

    // Saves `rows` (a list of {name, url, transport}) and restarts every stream.
    // Returns false only when the file could not be written; the cameras still
    // switch in memory so a read-only config never makes the app unusable.
    Q_INVOKABLE bool apply(const QVariantList &rows);

    Q_INVOKABLE void startAll();
    Q_INVOKABLE void stopAll();
    Q_INVOKABLE void restartAll();
    Q_INVOKABLE void restartCamera(int row);

    // The camera list as plain maps, for the editor pane: a QAbstractListModel
    // cannot be read row-by-row from QML.
    Q_INVOKABLE QVariantList cameraList() const;

    // Saves every live camera's latest frame as a PNG. Returns the paths written;
    // an empty list means nothing had a picture yet. Snapshots never invent a
    // frame -- a camera with no signal is skipped rather than saved as black.
    Q_INVOKABLE QStringList snapshotAll();
    Q_INVOKABLE QString snapshotCamera(int row);

signals:
    void countChanged();
    void liveCountChanged();
    void snapshotSaved(const QStringList &paths);
    void failed(const QString &message);

private:
    void rebuild(const QVector<Camera> &cameras);
    void wireRow(int row);
    void updateLiveCount();

    CameraStore m_store;
    QVector<Camera> m_cameras;
    QVector<CameraStream *> m_streams;
    int m_liveCount = 0;
    int m_lastLiveCount = -1;
};
