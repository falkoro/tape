#include "media.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QStorageInfo>
#include <algorithm>
#include <cstring>

QString defaultCacheRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/tape";
}

QString ffmpegMissing() {
    if (QStandardPaths::findExecutable("ffmpeg").isEmpty() || QStandardPaths::findExecutable("ffprobe").isEmpty())
        return Media::tr("Tape needs ffmpeg to open audio. Install it with: omarchy-pkg-add ffmpeg");
    return {};
}

Probe probe(const QString &file) {
    Probe result;
    const QFileInfo info(file);
    if (!info.exists()) {
        result.error = Media::tr("“%1” doesn't exist.").arg(file);
        return result;
    }
    if (!info.isFile() || !info.isReadable()) {
        result.error = Media::tr("Tape can't read “%1”: it isn't a file you may open.").arg(info.fileName());
        return result;
    }
    if (const QString missing = ffmpegMissing(); !missing.isEmpty()) {
        result.error = missing;
        return result;
    }
    QProcess ffprobe;
    ffprobe.start("ffprobe", {"-v", "error", "-select_streams", "a:0", "-show_entries",
                              "stream=sample_rate,channels:format=duration", "-of", "json", file});
    if (!ffprobe.waitForFinished(30000) || ffprobe.exitCode() != 0) {
        result.error = Media::tr("Tape can't read “%1”: it isn't an audio or video file ffmpeg understands.").arg(info.fileName());
        return result;
    }
    const QJsonObject json = QJsonDocument::fromJson(ffprobe.readAllStandardOutput()).object();
    const QJsonArray streams = json.value("streams").toArray();
    if (streams.isEmpty()) {
        result.error = Media::tr("“%1” has no audio.").arg(info.fileName());
        return result;
    }
    const QJsonObject stream = streams.first().toObject();
    result.rate = stream.value("sample_rate").toString().toInt();
    result.channels = stream.value("channels").toInt();
    result.seconds = json.value("format").toObject().value("duration").toString().toDouble();
    if (result.rate <= 0 || result.channels <= 0)
        result.error = Media::tr("“%1” has no audio.").arg(info.fileName());
    return result;
}

Media::Media(const QString &cacheRoot, QObject *parent) : QObject(parent), m_cacheRoot(cacheRoot) {}

Media::~Media() {
    stopWorker();
}

void Media::stopWorker() {
    ++m_generation;
    if (!m_thread)
        return;
    m_cancel = true;
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
    m_cancel = false;
}

void Media::close() {
    stopWorker();
    if (m_data)
        m_file.unmap(reinterpret_cast<uchar *>(const_cast<float *>(m_data)));
    m_data = nullptr;
    m_file.close();
    m_frames = m_expected = 0;
    m_rate = m_channels = 0;
    m_fromCache = false;
    m_path.clear();
    QMutexLocker locker(&m_peakLock);
    m_min.clear();
    m_max.clear();
}

void Media::open(const QString &path) {
    close();
    m_path = QFileInfo(path).absoluteFilePath();
    const int generation = m_generation;
    m_thread = QThread::create([this, path = m_path, generation] { work(path, generation); });
    m_thread->start();
}

void Media::map(const QString &file, int generation, bool cached) {
    if (generation != m_generation)
        return;
    m_file.setFileName(file);
    uchar *bytes = m_file.open(QIODevice::ReadOnly) ? m_file.map(0, m_file.size()) : nullptr;
    if (!bytes || m_file.size() < qint64(sizeof(float)) * m_channels) {
        m_file.close();
        emit failed(tr("Tape could not read its decoded copy of “%1”.").arg(QFileInfo(m_path).fileName()));
        return;
    }
    m_data = reinterpret_cast<const float *>(bytes);
    m_frames = m_file.size() / (qint64(sizeof(float)) * m_channels);
    m_fromCache = cached;
    emit ready();
}

// Runs on the worker thread. Everything it reports goes back to the GUI
// thread queued, and is dropped there if another file was opened meanwhile.
void Media::work(const QString &path, int generation) {
    auto post = [this, generation](auto fn) {
        QMetaObject::invokeMethod(this, [this, generation, fn] {
            if (generation == m_generation)
                fn();
        }, Qt::QueuedConnection);
    };
    auto fail = [&](const QString &message) { post([this, message] { emit failed(message); }); };

    const Probe info = probe(path);
    if (!info.error.isEmpty())
        return fail(info.error);
    post([this, info] {
        m_rate = info.rate;
        m_channels = info.channels;
        m_expected = qint64(info.seconds * info.rate);
        emit probed();
    });

    // The cache is keyed by where the file is and which version of it this is.
    const QFileInfo source(path);
    const QByteArray key = (source.canonicalFilePath() + '\n' + QString::number(source.size()) + '\n'
                            + QString::number(source.lastModified().toMSecsSinceEpoch())).toUtf8();
    const QString folder = m_cacheRoot + '/' + QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(20);
    const QString audio = folder + "/audio.f32";
    const bool cached = QFileInfo::exists(audio);
    const QString name = source.fileName();

    QFile in;
    QProcess ffmpeg;
    QFile out(audio + ".part");
    if (cached) {
        // Mark it as used, so the cache keeps it among the newest.
        QFile touch(audio);
        if (touch.open(QIODevice::ReadWrite))
            touch.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        post([this, audio, generation] { map(audio, generation, true); });
        in.setFileName(audio);
        if (!in.open(QIODevice::ReadOnly))
            return fail(tr("Tape could not read its decoded copy of “%1”.").arg(name));
    } else {
        const qint64 needed = qint64(info.seconds * info.rate) * info.channels * 4;
        if (!QDir().mkpath(folder) || !out.open(QIODevice::WriteOnly))
            return fail(tr("Tape could not write its working copy in %1.").arg(m_cacheRoot));
        const QStorageInfo disk(folder);
        if (disk.bytesAvailable() < needed + needed / 10) {
            out.remove();
            return fail(tr("Not enough free disk space to open “%1”: it needs %2 MB in %3.")
                            .arg(name).arg(needed / 1000000 + 1).arg(m_cacheRoot));
        }
        ffmpeg.start("ffmpeg", {"-nostdin", "-hide_banner", "-loglevel", "error", "-i", path, "-map", "0:a:0",
                                "-vn", "-f", "f32le", "-acodec", "pcm_f32le", "-"});
        if (!ffmpeg.waitForStarted())
            return fail(ffmpegMissing().isEmpty() ? tr("ffmpeg could not start.") : ffmpegMissing());
    }
    QIODevice &input = cached ? static_cast<QIODevice &>(in) : ffmpeg;

    const qint64 frameBytes = qint64(sizeof(float)) * info.channels;
    QByteArray pending;
    qint64 framesRead = 0, inBlock = 0;
    float lo = 0, hi = 0;
    QVector<float> newMin, newMax;
    QElapsedTimer sincePost;
    sincePost.start();
    auto publish = [&](bool force) {
        if (!force && sincePost.elapsed() < 50)
            return;
        sincePost.restart();
        {
            QMutexLocker locker(&m_peakLock);
            m_min += newMin;
            m_max += newMax;
        }
        newMin.clear();
        newMax.clear();
        const double fraction = info.seconds > 0 ? std::min(1.0, framesRead / (info.seconds * info.rate)) : 0;
        post([this, fraction] {
            emit peaksChanged();
            emit decodeProgress(fraction);
        });
    };

    while (!m_cancel) {
        if (!cached && ffmpeg.bytesAvailable() == 0 && !ffmpeg.waitForReadyRead(100)) {
            if (ffmpeg.state() == QProcess::NotRunning)
                break;
            continue;
        }
        const QByteArray chunk = input.read(1 << 20);
        if (chunk.isEmpty() && (cached || ffmpeg.state() == QProcess::NotRunning))
            break;
        if (!cached && out.write(chunk) != chunk.size()) {
            ffmpeg.kill();
            ffmpeg.waitForFinished();
            out.remove();
            return fail(tr("Tape ran out of room writing its working copy of “%1”.").arg(name));
        }
        pending += chunk;
        const qint64 whole = pending.size() / frameBytes;
        const float *samples = reinterpret_cast<const float *>(pending.constData());
        for (qint64 f = 0; f < whole; ++f) {
            for (int c = 0; c < info.channels; ++c) {
                const float s = samples[f * info.channels + c];
                if (inBlock == 0 && c == 0)
                    lo = hi = s;
                lo = std::min(lo, s);
                hi = std::max(hi, s);
            }
            if (++inBlock == Block) {
                newMin.append(lo);
                newMax.append(hi);
                inBlock = 0;
            }
        }
        framesRead += whole;
        pending.remove(0, whole * frameBytes);
        publish(false);
    }

    if (m_cancel) {
        if (!cached) {
            ffmpeg.kill();
            ffmpeg.waitForFinished();
            out.remove();
        }
        return;
    }
    if (inBlock > 0) {
        newMin.append(lo);
        newMax.append(hi);
    }
    publish(true);
    if (cached)
        return;

    ffmpeg.waitForFinished();
    out.close();
    if (ffmpeg.exitStatus() != QProcess::NormalExit || ffmpeg.exitCode() != 0 || framesRead == 0) {
        out.remove();
        const QString why = QString::fromUtf8(ffmpeg.readAllStandardError()).trimmed().section('\n', -1);
        return fail(framesRead == 0 && why.isEmpty() ? tr("“%1” has no audio.").arg(name)
                                                     : tr("ffmpeg could not decode “%1”: %2").arg(name, why));
    }
    QFile::remove(audio);
    if (!out.rename(audio))
        return fail(tr("Tape could not write its working copy in %1.").arg(m_cacheRoot));
    pruneCache(folder);
    post([this, audio, generation] { map(audio, generation, false); });
}

// Keeps the newest few decoded files and the one just opened.
void Media::pruneCache(const QString &keep) {
    QFileInfoList folders = QDir(m_cacheRoot).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(folders.begin(), folders.end(), [](const QFileInfo &a, const QFileInfo &b) {
        return QFileInfo(a.filePath() + "/audio.f32").lastModified() > QFileInfo(b.filePath() + "/audio.f32").lastModified();
    });
    int kept = 0;
    for (const QFileInfo &folder : folders) {
        if (folder.filePath() == keep || ++kept <= KeepFiles - 1)
            continue;
        QDir(folder.filePath()).removeRecursively();
    }
}
