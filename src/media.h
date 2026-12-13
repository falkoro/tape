#pragma once

#include <QFile>
#include <QMutex>
#include <QObject>
#include <QThread>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

#include "ffmpeg.h"
#include "pauses.h"

// What ffprobe says about a file's first audio stream.
struct Probe {
    double seconds = 0;
    int rate = 0;
    int channels = 0;
    QString error;
};
// `cancel` stops waiting for a slow ffprobe.
Probe probe(const QString &file, const std::atomic<bool> *cancel = nullptr);
// Empty when ffmpeg and ffprobe are on PATH, otherwise the sentence to show.
QString ffmpegMissing();
QString defaultCacheRoot();

// One opened file: ffmpeg decodes its audio once, as raw 32-bit float at the
// source's rate and channel count, into ~/.cache/tape/<hash>/audio.f32, which
// is then read memory-mapped. A worker thread does the decoding and builds
// the waveform peaks (smallest and largest sample of every 256 frames) as the
// audio arrives, so the waveform fills in while ffmpeg is still going.
//
// Everything slow (probing, decoding, cleaning, finding pauses) runs on its
// own worker thread, and the window never waits for one: opening another
// file only tells the old workers to stop, and drops whatever they send back.
class Media : public QObject {
    Q_OBJECT

public:
    static constexpr int Block = 256;
    static constexpr int KeepFiles = 5;

    explicit Media(const QString &cacheRoot = defaultCacheRoot(), QObject *parent = nullptr);
    ~Media() override;

    void open(const QString &path);
    void close();

    QString path() const { return m_path; }
    int rate() const { return m_rate; }
    int channels() const { return m_channels; }
    // Known from ffprobe before decoding ends; exact once ready.
    qint64 expectedFrames() const { return m_expected; }
    bool isReady() const { return m_data != nullptr; }
    bool fromCache() const { return m_fromCache; }
    const float *data() const { return m_data; }
    qint64 frames() const { return m_frames; }

    // Where this file's decoded copy and saved edits live.
    QString folder() const { return m_folder; }

    // The peaks of the raw audio, or of the cleaned copy once it is ready and
    // shown. Only the GUI thread touches them; the lock stays for the painter.
    QMutex &peakLock() { return m_peakLock; }
    const QVector<float> &peakMin() const { return m_showClean && m_cleanData ? m_cleanMin : m_min; }
    const QVector<float> &peakMax() const { return m_showClean && m_cleanData ? m_cleanMax : m_max; }
    void setShowClean(bool show) { m_showClean = show; }

    // Clean voice: renders a cleaned copy of the decoded audio in the
    // background (noise reduction at the measured floor, low cut, and the
    // gain that brings it to -16 LUFS, held under -1.5 dBFS by a limiter),
    // the same length as the raw audio, kept in the cache.
    void startClean();
    bool cleaning() const { return m_cleaning; }
    const float *cleanData() const { return m_cleanData; }

    // Finds pauses over the cleaned audio, or the raw one; reports pausesFound.
    void findPauses(double longerThan, bool clean);

signals:
    void probed();
    void ready();
    void peaksChanged();
    void decodeProgress(double fraction);
    void failed(const QString &message);
    void cleanProgress(double fraction);
    void cleanReady();
    void cleanFailed(const QString &message);
    // In seconds of the source.
    void pausesFound(const QVector<Pause> &pauses);

private:
    using Cancel = std::shared_ptr<std::atomic<bool>>;
    // Runs `job` on a new worker thread; `post` hands results back to the GUI
    // thread, dropped there once another file is open.
    void spawn(const std::function<void(const std::atomic<bool> &cancel)> &job);
    void post(int generation, const std::function<void()> &fn);
    void work(const QString &path, int generation, const std::atomic<bool> &cancel);
    void stopWorkers();
    void map(const QString &file, bool cached);
    void pruneCache(const QString &keep);

    QString m_cacheRoot, m_path, m_folder;
    int m_rate = 0, m_channels = 0;
    qint64 m_expected = 0, m_frames = 0;
    bool m_fromCache = false;
    QFile m_file;
    const float *m_data = nullptr;
    QList<QPair<QThread *, Cancel>> m_workers;
    int m_generation = 0;
    QMutex m_peakLock;
    QVector<float> m_min, m_max, m_cleanMin, m_cleanMax;
    QFile m_cleanFile;
    const float *m_cleanData = nullptr;
    bool m_cleaning = false, m_showClean = false;
};
