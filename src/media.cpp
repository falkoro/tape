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
#include <cmath>
#include <cstring>

QString defaultCacheRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/tape";
}

QString ffmpegMissing() {
    if (QStandardPaths::findExecutable("ffmpeg").isEmpty() || QStandardPaths::findExecutable("ffprobe").isEmpty())
        return Media::tr("Tape needs ffmpeg to open audio. Install it with: omarchy-pkg-add ffmpeg");
    return {};
}

Probe probe(const QString &file, const std::atomic<bool> *cancel) {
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
    // Short waits, so a cancelled open stops waiting for a slow disk.
    QElapsedTimer waited;
    waited.start();
    while (!ffprobe.waitForFinished(100) && ffprobe.state() != QProcess::NotRunning) {
        if ((cancel && *cancel) || waited.elapsed() > 30000) {
            ffprobe.kill();
            ffprobe.waitForFinished();
            result.error = Media::tr("Tape can't read “%1”: it isn't an audio or video file ffmpeg understands.").arg(info.fileName());
            return result;
        }
    }
    if (ffprobe.exitStatus() != QProcess::NormalExit || ffprobe.exitCode() != 0) {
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
    // Only here does anything wait: every worker checks its cancel flag at
    // least every 100 ms, and must be gone before `this` is.
    for (auto &[thread, cancel] : m_workers) {
        *cancel = true;
        thread->wait();
        delete thread;
    }
}

void Media::spawn(const std::function<void(const std::atomic<bool> &)> &job) {
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    QThread *thread = QThread::create([job, cancel] { job(*cancel); });
    m_workers.append({thread, cancel});
    connect(thread, &QThread::finished, this, [this, thread] {
        m_workers.removeIf([thread](const auto &w) { return w.first == thread; });
        thread->deleteLater();
    });
    thread->start();
}

void Media::post(int generation, const std::function<void()> &fn) {
    QMetaObject::invokeMethod(this, [this, generation, fn] {
        if (generation == m_generation)
            fn();
    }, Qt::QueuedConnection);
}

void Media::stopWorkers() {
    ++m_generation;
    for (auto &[thread, cancel] : m_workers)
        *cancel = true;
}

void Media::close() {
    stopWorkers();
    if (m_data)
        m_file.unmap(reinterpret_cast<uchar *>(const_cast<float *>(m_data)));
    if (m_cleanData)
        m_cleanFile.unmap(reinterpret_cast<uchar *>(const_cast<float *>(m_cleanData)));
    m_data = m_cleanData = nullptr;
    m_file.close();
    m_cleanFile.close();
    m_frames = m_expected = 0;
    m_rate = m_channels = 0;
    m_fromCache = m_cleaning = false;
    m_path.clear();
    m_folder.clear();
    QMutexLocker locker(&m_peakLock);
    m_min.clear();
    m_max.clear();
    m_cleanMin.clear();
    m_cleanMax.clear();
}

void Media::open(const QString &path) {
    close();
    m_path = QFileInfo(path).absoluteFilePath();
    const int generation = m_generation;
    spawn([this, path = m_path, generation](const std::atomic<bool> &cancel) { work(path, generation, cancel); });
}

void Media::map(const QString &file, bool cached) {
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
    // A cleaned copy from an earlier session is ready at once.
    if (QFileInfo::exists(m_folder + "/clean.f32"))
        startClean();
}

namespace {
// Smallest and largest sample of every Block frames of a raw float file.
void filePeaks(const QString &file, int channels, QVector<float> *mins, QVector<float> *maxs) {
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly))
        return;
    const qint64 blockBytes = qint64(sizeof(float)) * channels * Media::Block;
    while (true) {
        const QByteArray chunk = in.read(blockBytes * 1024);
        if (chunk.isEmpty())
            break;
        const float *samples = reinterpret_cast<const float *>(chunk.constData());
        const qint64 count = chunk.size() / qint64(sizeof(float));
        for (qint64 i = 0; i < count; i += qint64(channels) * Media::Block) {
            const auto [lo, hi] = std::minmax_element(samples + i, samples + std::min(count, i + qint64(channels) * Media::Block));
            mins->append(*lo);
            maxs->append(*hi);
        }
    }
}
} // namespace

void Media::startClean() {
    if (!m_data || m_cleanData || m_cleaning)
        return;
    m_cleaning = true;
    const int generation = m_generation, rate = m_rate, channels = m_channels;
    const qint64 frames = m_frames;
    const QString raw = m_file.fileName(), clean = m_folder + "/clean.f32";
    spawn([=, this](const std::atomic<bool> &cancel) {
        auto fail = [&](const QString &why) {
            post(generation, [this, why] {
                m_cleaning = false;
                emit cleanFailed(why);
            });
        };
        if (!QFileInfo::exists(clean)) {
            const QStringList input = cacheInput(raw, rate, channels);
            const double seconds = double(frames) / rate;
            auto progress = [&](double from) {
                return [=, this](double at) {
                    const double f = std::clamp(from + at / seconds / 2, 0.0, 1.0);
                    post(generation, [this, f] { emit cleanProgress(f); });
                };
            };
            const QString chain = cleanChain(noiseFloorDb(input, &cancel));
            QByteArray errors;
            int code = runFfmpeg(input + QStringList{"-af", chain + ",loudnorm=I=-16:TP=-1.5:print_format=json", "-f", "null", "-"},
                                 &errors, progress(0), &cancel);
            const QJsonObject measured = loudnormJson(errors);
            if (cancel)
                return;
            if (code != 0 || measured.isEmpty())
                return fail(tr("Tape could not clean the voice: %1").arg(QString::fromUtf8(errors).trimmed().section('\n', -1)));
            // Silence measures as -inf; then there is nothing to bring up.
            bool ok = false;
            const double loudness = measured["input_i"].toString().toDouble(&ok);
            const double gain = ok && std::isfinite(loudness) ? std::clamp(-16.0 - loudness, -30.0, 30.0) : 0.0;
            // Padded and trimmed to the raw length, so both copies line up frame for frame.
            code = runFfmpeg(input + QStringList{"-af", QStringLiteral("%1,volume=%2dB,alimiter=limit=0.84:level=0:latency=1,apad,atrim=end_sample=%3")
                                                            .arg(chain).arg(gain, 0, 'f', 2).arg(frames),
                                                 "-f", "f32le", "-c:a", "pcm_f32le", "-y", clean + ".part"},
                             &errors, progress(0.5), &cancel);
            if (cancel || code != 0) {
                QFile::remove(clean + ".part");
                if (!cancel)
                    fail(tr("Tape could not clean the voice: %1").arg(QString::fromUtf8(errors).trimmed().section('\n', -1)));
                return;
            }
            if (!QFile::rename(clean + ".part", clean))
                return fail(tr("Tape could not write its working copy in %1.").arg(m_cacheRoot));
        }
        QVector<float> mins, maxs;
        filePeaks(clean, channels, &mins, &maxs);
        post(generation, [this, clean, mins, maxs, frames] {
            m_cleaning = false;
            m_cleanFile.setFileName(clean);
            uchar *bytes = m_cleanFile.open(QIODevice::ReadOnly) && m_cleanFile.size() == frames * m_channels * qint64(sizeof(float))
                               ? m_cleanFile.map(0, m_cleanFile.size())
                               : nullptr;
            if (!bytes) {
                m_cleanFile.close();
                QFile::remove(clean);
                emit cleanFailed(tr("Tape could not read its cleaned copy of “%1”.").arg(QFileInfo(m_path).fileName()));
                return;
            }
            m_cleanData = reinterpret_cast<const float *>(bytes);
            {
                QMutexLocker locker(&m_peakLock);
                m_cleanMin = mins;
                m_cleanMax = maxs;
            }
            emit cleanProgress(1.0);
            emit cleanReady();
            emit peaksChanged();
        });
    });
}

void Media::findPauses(double longerThan, bool clean) {
    if (!m_data)
        return;
    const int generation = m_generation, rate = m_rate, channels = m_channels;
    const QString file = clean && m_cleanData ? m_cleanFile.fileName() : m_file.fileName();
    // The worker maps the file itself: the window may close its own mapping
    // at any time without waiting.
    spawn([=, this](const std::atomic<bool> &cancel) {
        QFile in(file);
        const uchar *bytes = in.open(QIODevice::ReadOnly) ? in.map(0, in.size()) : nullptr;
        if (!bytes)
            return post(generation, [this] { emit pausesFound({}); });
        const float *data = reinterpret_cast<const float *>(bytes);
        const qint64 frames = in.size() / (qint64(sizeof(float)) * channels), step = 1 << 16;
        PauseFinder finder(rate, channels);
        for (qint64 at = 0; at < frames && !cancel; at += step)
            finder.add(data + at * channels, std::min(step, frames - at));
        if (cancel)
            return;
        const QVector<Pause> pauses = finder.pauses(longerThan);
        post(generation, [this, pauses] { emit pausesFound(pauses); });
    });
}

// Runs on the worker thread. Everything it reports goes back to the GUI
// thread queued, and is dropped there if another file was opened meanwhile.
void Media::work(const QString &path, int generation, const std::atomic<bool> &cancel) {
    auto fail = [&](const QString &message) { post(generation, [this, message] { emit failed(message); }); };

    const Probe info = probe(path, &cancel);
    if (cancel)
        return;
    if (!info.error.isEmpty())
        return fail(info.error);

    // The cache (and the saved edits) are keyed by where the file is and what
    // is in it: its size and a hash of its first and last megabyte.
    const QFileInfo source(path);
    QCryptographicHash key(QCryptographicHash::Sha1);
    key.addData((source.canonicalFilePath() + '\n' + QString::number(source.size()) + '\n').toUtf8());
    if (QFile content(path); content.open(QIODevice::ReadOnly)) {
        key.addData(content.read(1 << 20));
        if (content.size() > 2 << 20 && content.seek(content.size() - (1 << 20)))
            key.addData(content.read(1 << 20));
    }
    const QString folder = m_cacheRoot + '/' + key.result().toHex().left(20);
    post(generation, [this, info, folder] {
        m_rate = info.rate;
        m_channels = info.channels;
        m_expected = qint64(info.seconds * info.rate);
        m_folder = folder;
        emit probed();
    });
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
        post(generation, [this, audio] { map(audio, true); });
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
        ffmpeg.start("ffmpeg", decodeArgs(path));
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
        const double fraction = info.seconds > 0 ? std::min(1.0, framesRead / (info.seconds * info.rate)) : 0;
        post(generation, [this, fraction, newMin, newMax] {
            {
                QMutexLocker locker(&m_peakLock);
                m_min += newMin;
                m_max += newMax;
            }
            emit peaksChanged();
            emit decodeProgress(fraction);
        });
        newMin.clear();
        newMax.clear();
    };

    while (!cancel) {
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

    if (cancel) {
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
    post(generation, [this, audio] { map(audio, false); });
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
