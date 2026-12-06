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
    if (stem.isEmpty())
        stem = QStringLiteral("camera");
    return QStringLiteral("%1-%2").arg(row + 1, 2, 10, QLatin1Char('0')).arg(stem);
}

}  // namespace

CameraHub::CameraHub(CameraStore store, QObject *parent)
    : QAbstractListModel(parent), m_store(std::move(store))
{
    rebuild(m_store.load());
    startAll();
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
    if (!saved)
        emit failed(tr("could not write %1 — the cameras are live for this session only")
                        .arg(m_store.path()));

    rebuild(cameras);
    startAll();
    return saved;
}

void CameraHub::startAll()
{
    for (CameraStream *stream : m_streams)
        stream->start();
}

void CameraHub::stopAll()
{
    for (CameraStream *stream : m_streams)
        stream->stop();
}

void CameraHub::restartAll()
{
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
    QStringList paths;
    for (int row = 0; row < m_streams.size(); ++row) {
        if (!m_streams.at(row)->live())
            continue;
        const QString saved = snapshotCamera(row);
        if (!saved.isEmpty())
            paths.append(saved);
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

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString path = QStringLiteral("%1/%2-%3.png")
                             .arg(directory, safeStem(m_cameras.at(row).name, row), stamp);
    if (!frame.save(path, "PNG"))
        return QString();
    return path;
}

void CameraHub::rebuild(const QVector<Camera> &cameras)
{
    beginResetModel();
    qDeleteAll(m_streams);
    m_streams.clear();
    m_cameras = cameras;

    m_streams.reserve(m_cameras.size());
    for (const Camera &camera : m_cameras) {
        auto *stream = new CameraStream(this);
        stream->configure(camera);
        m_streams.append(stream);
    }
    endResetModel();
    emit countChanged();

    for (int row = 0; row < m_streams.size(); ++row)
        wireRow(row);
    updateLiveCount();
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
