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
// lets CameraView keep its texture without a lookup per frame. A stream whose
// camera did not change across a rebuild is *reused* as-is (process, frame and
// signal wiring intact); only new/changed rows get a fresh stream.
class CameraHub : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int liveCount READ liveCount NOTIFY liveCountChanged)
    Q_PROPERTY(QString configPath READ configPath CONSTANT)
    Q_PROPERTY(QString snapshotDirectory READ snapshotDirectory CONSTANT)
    // Why the config file could not be read at startup (empty when it could).
    // Set before the window exists, so it is read as a plain property value
    // rather than expected as a signal.
    Q_PROPERTY(QString configError READ configError NOTIFY configErrorChanged)
    // Why the last snapshotAll() could not save a frame it had; empty when it
    // could (or when nothing was live to save). Cleared at each snapshotAll().
    Q_PROPERTY(QString snapshotError READ snapshotError NOTIFY snapshotErrorChanged)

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
    // Rows that have an address to connect to (an unused blank slot is a row
    // but not a configured camera).
    int configuredCount() const;
    QString configPath() const { return m_store.path(); }
    QString snapshotDirectory() const;
    QString configError() const { return m_configError; }
    QString snapshotError() const { return m_snapshotError; }

    // The row's stream, for the delegate to connect CameraView to. Null for an
    // out-of-range row.
    Q_INVOKABLE QObject *stream(int row) const;

    // Saves `rows` (a list of {name, url, transport}) and restarts the streams
    // whose camera actually changed; untouched cameras keep their picture.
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
    void configErrorChanged();
    void snapshotErrorChanged();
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
    QString m_configError;
    QString m_snapshotError;
    // Whether streams should be running at all (startAll/stopAll). Rebuilds
    // preserve it: an unchanged stream is left entirely alone, and a fresh
    // one is only started when this is set.
    bool m_running = true;
    int m_liveCount = 0;
    int m_lastLiveCount = -1;
};
