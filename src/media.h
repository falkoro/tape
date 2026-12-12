#pragma once

#include <QFile>
#include <QMutex>
#include <QObject>
#include <QThread>
#include <QVector>
#include <atomic>

// What ffprobe says about a file's first audio stream.
struct Probe {
    double seconds = 0;
    int rate = 0;
    int channels = 0;
    QString error;
};
Probe probe(const QString &file);
// Empty when ffmpeg and ffprobe are on PATH, otherwise the sentence to show.
QString ffmpegMissing();
QString defaultCacheRoot();

// One opened file: ffmpeg decodes its audio once, as raw 32-bit float at the
// source's rate and channel count, into ~/.cache/tape/<hash>/audio.f32, which
// is then read memory-mapped. A worker thread does the decoding and builds
// the waveform peaks (smallest and largest sample of every 256 frames) as the
// audio arrives, so the waveform fills in while ffmpeg is still going.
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

    // Hold the lock while reading the peaks; the worker appends to them.
    QMutex &peakLock() { return m_peakLock; }
    const QVector<float> &peakMin() const { return m_min; }
    const QVector<float> &peakMax() const { return m_max; }

signals:
    void probed();
    void ready();
    void peaksChanged();
    void decodeProgress(double fraction);
    void failed(const QString &message);

private:
    void work(const QString &path, int generation);
    void stopWorker();
    void map(const QString &file, int generation, bool cached);
    void pruneCache(const QString &keep);

    QString m_cacheRoot, m_path;
    int m_rate = 0, m_channels = 0;
    qint64 m_expected = 0, m_frames = 0;
    bool m_fromCache = false;
    QFile m_file;
    const float *m_data = nullptr;
    QThread *m_thread = nullptr;
    std::atomic<bool> m_cancel{false};
    std::atomic<int> m_generation{0};
    QMutex m_peakLock;
    QVector<float> m_min, m_max;
};
