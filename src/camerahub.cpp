#include "camerahub.h"

#include "camerastream.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVariantMap>

#include <utility>

namespace {

QString safeStem(const QString &name, int row)
{
    QString stem = name.trimmed();
    for (QChar &c : stem) {
        if (!(c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_')
              || c == QLatin1Char('.')))
            c = QLatin1Char('-');
    }
    stem = stem.remove(QRegularExpression(QStringLiteral("\\.{2,}")));
    while (stem.startsWith(QLatin1Char('.')) || stem.startsWith(QLatin1Char('-')))
        stem.remove(0, 1);
    // A pasted essay for a camera name must not blow past NAME_MAX and make
    // the snapshot silently unsavable. 48 chars leaves room for the row
    // prefix, stamp and extension even in multibyte scripts.
    if (stem.size() > 48) {
        stem = stem.left(48);
        while (stem.endsWith(QLatin1Char('-')) || stem.endsWith(QLatin1Char('.')))
            stem.chop(1);
    }
    if (stem.isEmpty())
        stem = QStringLiteral("camera");
    return QStringLiteral("%1-%2").arg(row + 1, 2, 10, QLatin1Char('0')).arg(stem);
}

}  // namespace

CameraHub::CameraHub(CameraStore store, QObject *parent)
    : QAbstractListModel(parent), m_store(std::move(store))
{
    const QVector<Camera> cameras = m_store.load();
    m_configError = m_store.lastError();
    rebuild(cameras);  // starts the fresh streams (m_running starts true)
}

CameraHub::~CameraHub()
{
    qDeleteAll(m_streams);
}

int CameraHub::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_cameras.size());
}

QVariant CameraHub::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_cameras.size())
        return QVariant();

    const Camera &camera = m_cameras.at(index.row());
    CameraStream *stream = m_streams.value(index.row());
    switch (role) {
    case NameRole:
        return camera.name;
    case UrlRole:
        return camera.url;
    case TransportRole:
        return camera.transport;
    case StateRole:
        return stream ? stream->state() : QStringLiteral("idle");
    case DetailRole:
        return stream ? stream->detail() : QString();
    case FpsRole:
        return stream ? stream->fps() : 0.0;
    case ResolutionRole:
        return stream ? stream->resolution() : QString();
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> CameraHub::roleNames() const
{
    return {
        {NameRole, QByteArrayLiteral("name")},
        {UrlRole, QByteArrayLiteral("url")},
        {TransportRole, QByteArrayLiteral("transport")},
        {StateRole, QByteArrayLiteral("state")},
        {DetailRole, QByteArrayLiteral("detail")},
        {FpsRole, QByteArrayLiteral("fps")},
        {ResolutionRole, QByteArrayLiteral("resolution")},
    };
}

int CameraHub::liveCount() const
{
    int count = 0;
    for (const CameraStream *stream : m_streams) {
        if (stream->live())
            ++count;
    }
    return count;
}

int CameraHub::configuredCount() const
{
    int count = 0;
    for (const Camera &camera : m_cameras) {
        if (camera.configured())
            ++count;
    }
    return count;
}

QString CameraHub::snapshotDirectory() const
{
    QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (pictures.isEmpty())
        pictures = QDir::homePath() + QStringLiteral("/Pictures");
    return pictures + QStringLiteral("/HuruCam");
}

QObject *CameraHub::stream(int row) const
{
    if (row < 0 || row >= m_streams.size())
        return nullptr;
    return m_streams.at(row);
}

bool CameraHub::apply(const QVariantList &rows)
{
    QVector<Camera> cameras;
    cameras.reserve(rows.size());
    for (const QVariant &entry : rows) {
        const QVariantMap map = entry.toMap();
        Camera camera;
        camera.name = map.value(QStringLiteral("name")).toString().trimmed();
        if (camera.name.isEmpty())
            camera.name = tr("Camera %1").arg(cameras.size() + 1);
        camera.url = map.value(QStringLiteral("url")).toString().trimmed();
        const QString transport = map.value(QStringLiteral("transport")).toString();
        camera.transport = transport.compare(QLatin1String("udp"), Qt::CaseInsensitive) == 0
            ? QStringLiteral("udp")
            : QStringLiteral("tcp");
        cameras.append(camera);
    }

    const bool saved = m_store.save(cameras);
    if (!saved) {
        emit failed(tr("could not write %1 — the cameras are live for this session only")
                        .arg(m_store.path()));
    } else if (!m_configError.isEmpty()) {
        // A successful save means the config file is readable/writable again;
        // the startup error it caused should not linger in the footer.
        m_configError.clear();
        emit configErrorChanged();
    }

    rebuild(cameras);
    return saved;
}

void CameraHub::startAll()
{
    m_running = true;
    for (CameraStream *stream : m_streams)
        stream->start();
}

void CameraHub::stopAll()
{
    m_running = false;
    for (CameraStream *stream : m_streams)
        stream->stop();
}

void CameraHub::restartAll()
{
    m_running = true;
    for (CameraStream *stream : m_streams)
        stream->restart();
}

void CameraHub::restartCamera(int row)
{
    if (row >= 0 && row < m_streams.size())
        m_streams.at(row)->restart();
}

QVariantList CameraHub::cameraList() const
{
    QVariantList list;
    list.reserve(m_cameras.size());
    for (const Camera &camera : m_cameras) {
        QVariantMap entry;
        entry.insert(QStringLiteral("name"), camera.name);
        entry.insert(QStringLiteral("url"), camera.url);
        entry.insert(QStringLiteral("transport"), camera.transport);
        list.append(entry);
    }
    return list;
}

QStringList CameraHub::snapshotAll()
{
    if (!m_snapshotError.isEmpty()) {
        m_snapshotError.clear();
        emit snapshotErrorChanged();
    }

    QStringList paths;
    bool saveFailed = false;
    for (int row = 0; row < m_streams.size(); ++row) {
        if (!m_streams.at(row)->live())
            continue;
        const QString saved = snapshotCamera(row);
        if (!saved.isEmpty())
            paths.append(saved);
        else
            saveFailed = true;
    }

    if (saveFailed) {
        // Distinct from "nothing was live": the caller used to report a disk
        // or permission failure as "no live picture", which sends the user
        // off debugging their cameras instead of their filesystem.
        m_snapshotError = tr("could not save a snapshot to %1").arg(snapshotDirectory());
        emit snapshotErrorChanged();
    }
    if (!paths.isEmpty())
        emit snapshotSaved(paths);
    return paths;
}

QString CameraHub::snapshotCamera(int row)
{
    if (row < 0 || row >= m_streams.size())
        return QString();
    const QImage frame = m_streams.at(row)->lastFrame();
    if (frame.isNull())
        return QString();

    const QString directory = snapshotDirectory();
    if (!QDir().mkpath(directory))
        return QString();
    // Snapshots are pictures of the inside of a house. The config file gets
    // 0600 for exactly that reason; the snapshots and their containing
    // directory (ours alone, inside ~/Pictures) get the same treatment
    // instead of the umask default.
    QFile::setPermissions(directory,
                          QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    // Millisecond stamp, plus a numeric suffix if it somehow collides: two
    // snapshots of the same camera in the same second used to overwrite.
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmsszzz"));
    const QString base = QStringLiteral("%1/%2-%3")
                             .arg(directory, safeStem(m_cameras.at(row).name, row), stamp);
    QString path = base + QStringLiteral(".png");
    for (int suffix = 1; QFileInfo::exists(path); ++suffix)
        path = QStringLiteral("%1-%2.png").arg(base).arg(suffix);

    if (!frame.save(path, "PNG"))
        return QString();
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    return path;
}

void CameraHub::rebuild(const QVector<Camera> &cameras)
{
    beginResetModel();

    // Reuse by row: a camera that did not change keeps its stream object --
    // its ffmpeg child, its last frame, its signal wiring and its retry
    // ladder all stay exactly as they were, so saving the pane no longer
    // blinks every camera on the wall. Changed (or brand new) rows get a
    // fresh stream; replaced and surplus rows are deleted.
    const QVector<CameraStream *> oldStreams = m_streams;
    const QVector<Camera> oldCameras = m_cameras;
    QVector<CameraStream *> obsolete;
    QVector<int> freshRows;

    m_streams.clear();
    m_cameras = cameras;
    m_streams.reserve(m_cameras.size());

    for (int row = 0; row < m_cameras.size(); ++row) {
        const Camera &camera = m_cameras.at(row);
        CameraStream *stream = nullptr;
        if (row < oldStreams.size()) {
            const Camera &old = oldCameras.at(row);
            if (old.name == camera.name && old.url == camera.url
                && old.transport == camera.transport)
                stream = oldStreams.at(row);
            else
                obsolete.append(oldStreams.at(row));
        }
        if (!stream) {
            stream = new CameraStream(this);
            stream->configure(camera);
            freshRows.append(row);
        }
        m_streams.append(stream);
    }
    for (int row = m_cameras.size(); row < oldStreams.size(); ++row)
        obsolete.append(oldStreams.at(row));

    endResetModel();
    emit countChanged();

    // Destroy the replaced and surplus streams only now: ~CameraStream terminates
    // its ffmpeg child and waits for the exit, and doing that between
    // beginResetModel and endResetModel left the model mid-reset -- with the view
    // still holding its row data -- for as long as that wait took.
    qDeleteAll(obsolete);
    obsolete.clear();

    for (const int row : freshRows)
        wireRow(row);
    updateLiveCount();

    if (m_running) {
        for (const int row : freshRows)
            m_streams.at(row)->start();
    }
}

void CameraHub::wireRow(int row)
{
    CameraStream *stream = m_streams.at(row);
    const QModelIndex rowIndex = index(row);

    connect(stream, &CameraStream::stateChanged, this, [this, rowIndex] {
        emit dataChanged(rowIndex, rowIndex, {StateRole, DetailRole});
        updateLiveCount();
    });
    connect(stream, &CameraStream::detailChanged, this, [this, rowIndex] {
        emit dataChanged(rowIndex, rowIndex, {DetailRole});
    });
    connect(stream, &CameraStream::statsChanged, this, [this, rowIndex] {
        emit dataChanged(rowIndex, rowIndex, {FpsRole, ResolutionRole});
    });
    connect(stream, &CameraStream::nameChanged, this, [this, rowIndex] {
        emit dataChanged(rowIndex, rowIndex, {NameRole});
    });
    // The URL can only change through apply(), which resets the model, so no
    // role update is needed for it.
}

void CameraHub::updateLiveCount()
{
    const int live = liveCount();
    if (live == m_lastLiveCount)
        return;
    m_lastLiveCount = live;
    emit liveCountChanged();
}
