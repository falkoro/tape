#pragma once

#include <QMutex>

#include "editlist.h"

// Renders the edit list over the decoded source, frame by frame: what
// playback hears. Each join gets a short linear crossfade centred on it, read
// from the audio just past the cut on one side and just before it on the
// other, so the output has exactly the edit list's length and never clicks.
// The export builds the same crossfades in ffmpeg (see exporter.cpp).
//
// The audio output may pull from another thread while the window edits, so
// every call takes the lock.
class EditReader {
public:
    EditReader(const float *data, qint64 frames, int channels, int rate);

    void setEdits(const EditList &edits);
    // Swaps in another copy of the same audio (the cleaned one), same length.
    void setData(const float *data);
    void seek(qint64 output);
    qint64 position() const;
    // Stop at this output frame; -1 plays to the end of the edit list.
    void setEnd(qint64 output);
    // Writes up to `frames` interleaved frames into `out`; 0 at the end.
    qint64 read(float *out, qint64 frames);

    int channels() const { return m_channels; }
    int rate() const { return m_rate; }

private:
    float sample(qint64 frame, int channel) const;

    mutable QMutex m_lock;
    const float *m_data;
    qint64 m_frames;
    int m_channels, m_rate;
    EditList m_edits;
    QVector<qint64> m_starts;
    QVector<float> m_gains;
    QVector<qint64> m_fades;
    qint64 m_length = 0, m_position = 0, m_end = -1;
};
