#pragma once

#include <QString>
#include <QVector>
#include <atomic>

struct Pause {
    double start = 0, end = 0; // seconds
};

// Finds pauses by loudness over short windows, not sample by sample, so the
// peaks of hiss don't break a pause apart. The audio is fed in as it comes
// (interleaved floats); it is kept only as the mean square of every 10 ms.
//
// Each 10 ms block is judged on the RMS of the 30 ms around it. Quiet is up
// to 6–12 dB above the floor (the quietest tenth of windows), a third of the
// way to the loud end (the loudest hundredth), so speech stays well above it.
// A loud blip under 60 ms inside a pause doesn't end it.
class PauseFinder {
public:
    PauseFinder(int rate, int channels);
    void add(const float *samples, qint64 frames);
    QVector<Pause> pauses(double longerThan) const;

private:
    int m_rate, m_channels;
    qint64 m_block, m_frames = 0;
    QVector<double> m_energy;
    double m_sum = 0;
    qint64 m_count = 0;
};

// The pauses in a file, decoded by ffmpeg exactly as the window decodes it.
QVector<Pause> pausesInFile(const QString &path, int rate, int channels, double longerThan, QString *error);
