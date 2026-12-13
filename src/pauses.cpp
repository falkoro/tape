#include "pauses.h"

#include <QProcess>
#include <algorithm>
#include <cmath>

#include "ffmpeg.h"

PauseFinder::PauseFinder(int rate, int channels)
    : m_rate(rate), m_channels(std::max(1, channels)), m_block(std::max<qint64>(1, rate / 100)) {}

void PauseFinder::add(const float *samples, qint64 frames) {
    for (qint64 f = 0; f < frames; ++f) {
        double mono = 0;
        for (int c = 0; c < m_channels; ++c)
            mono += samples[f * m_channels + c];
        mono /= m_channels;
        m_sum += mono * mono;
        if (++m_count == m_block) {
            m_energy.append(m_sum / m_count);
            m_sum = 0;
            m_count = 0;
        }
    }
    m_frames += frames;
}

QVector<Pause> PauseFinder::pauses(double longerThan) const {
    QVector<double> energy = m_energy;
    if (m_count > 0)
        energy.append(m_sum / m_count);
    const qsizetype n = energy.size();
    if (n < 3)
        return {};
    QVector<double> db(n);
    for (qsizetype i = 0; i < n; ++i) {
        const qsizetype a = std::max<qsizetype>(0, i - 1), b = std::min(n - 1, i + 1);
        double sum = 0;
        for (qsizetype j = a; j <= b; ++j)
            sum += energy[j];
        db[i] = 10 * std::log10(std::max(sum / double(b - a + 1), 1e-12));
    }
    QVector<double> sorted = db;
    std::sort(sorted.begin(), sorted.end());
    const double floor = std::max(-100.0, sorted[n / 10]), loud = sorted[std::min(n - 1, n * 99 / 100)];
    if (loud - floor < 6)
        return {}; // one level throughout: nothing stands out as a pause
    const double threshold = floor + std::clamp((loud - floor) / 3, 6.0, 12.0);

    QVector<bool> quiet(n);
    for (qsizetype i = 0; i < n; ++i)
        quiet[i] = db[i] < threshold;
    // Bridge loud blips shorter than 60 ms between quiet stretches.
    for (qsizetype i = 0; i < n;) {
        if (quiet[i]) {
            ++i;
            continue;
        }
        qsizetype j = i;
        while (j < n && !quiet[j])
            ++j;
        if (i > 0 && j < n && j - i < 6)
            std::fill(quiet.begin() + i, quiet.begin() + j, true);
        i = j;
    }

    QVector<Pause> found;
    const double block = double(m_block) / m_rate, total = double(m_frames) / m_rate;
    for (qsizetype i = 0; i < n;) {
        if (!quiet[i]) {
            ++i;
            continue;
        }
        qsizetype j = i;
        while (j < n && quiet[j])
            ++j;
        const Pause pause{i * block, std::min(total, j * block)};
        if (pause.end - pause.start >= longerThan)
            found.append(pause);
        i = j;
    }
    return found;
}

QVector<Pause> pausesInFile(const QString &path, int rate, int channels, double longerThan, QString *error) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", decodeArgs(path));
    if (!ffmpeg.waitForStarted()) {
        if (error)
            *error = "ffmpeg could not start.";
        return {};
    }
    PauseFinder finder(rate, channels);
    QByteArray pending;
    const qsizetype frameBytes = qsizetype(sizeof(float)) * channels;
    auto feed = [&] {
        pending += ffmpeg.readAllStandardOutput();
        const qsizetype frames = pending.size() / frameBytes;
        finder.add(reinterpret_cast<const float *>(pending.constData()), frames);
        pending.remove(0, frames * frameBytes);
    };
    while (ffmpeg.state() != QProcess::NotRunning) {
        ffmpeg.waitForReadyRead(100);
        feed();
    }
    feed();
    if (ffmpeg.exitStatus() != QProcess::NormalExit || ffmpeg.exitCode() != 0) {
        if (error)
            *error = QString::fromUtf8(ffmpeg.readAllStandardError()).trimmed().section('\n', -1);
        return {};
    }
    return finder.pauses(longerThan);
}
