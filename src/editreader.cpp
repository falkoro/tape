#include "editreader.h"

#include <algorithm>

EditReader::EditReader(const float *data, qint64 frames, int channels, int rate)
    : m_data(data), m_frames(frames), m_channels(channels), m_rate(rate) {
    setEdits(EditList::whole(frames));
}

void EditReader::setEdits(const EditList &edits) {
    QMutexLocker locker(&m_lock);
    m_edits = edits;
    m_starts = edits.starts();
    m_length = edits.length();
    m_gains.clear();
    m_fades.clear();
    for (int i = 0; i < edits.stretches.size(); ++i) {
        m_gains.append(edits.stretches[i].gain());
        m_fades.append(edits.fadeFrames(i, m_rate));
    }
    m_position = std::min(m_position, m_length);
}

void EditReader::setData(const float *data) {
    QMutexLocker locker(&m_lock);
    m_data = data;
}

void EditReader::seek(qint64 output) {
    QMutexLocker locker(&m_lock);
    m_position = std::clamp<qint64>(output, 0, m_length);
}

qint64 EditReader::position() const {
    QMutexLocker locker(&m_lock);
    return m_position;
}

void EditReader::setEnd(qint64 output) {
    QMutexLocker locker(&m_lock);
    m_end = output;
}

float EditReader::sample(qint64 frame, int channel) const {
    return frame >= 0 && frame < m_frames ? m_data[frame * m_channels + channel] : 0.0f;
}

qint64 EditReader::read(float *out, qint64 frames) {
    QMutexLocker locker(&m_lock);
    const qint64 end = m_end >= 0 ? std::min(m_end, m_length) : m_length;
    const qint64 count = std::clamp<qint64>(end - m_position, 0, frames);
    if (count == 0)
        return 0;

    // The stretch holding the first frame; later frames walk forward from it.
    int k = int(std::upper_bound(m_starts.begin(), m_starts.end(), m_position) - m_starts.begin()) - 1;
    const auto &st = m_edits.stretches;
    for (qint64 i = 0; i < count; ++i) {
        const qint64 t = m_position + i;
        while (k + 1 < st.size() && t >= m_starts[k + 1])
            ++k;
        const qint64 offset = t - m_starts[k];
        float *frame = out + i * m_channels;

        // Within a fade of the join after this stretch, or of the one before it.
        int left = -1;
        qint64 join = 0, fade = 0;
        if (k + 1 < st.size() && m_fades[k] > 0 && t >= m_starts[k + 1] - m_fades[k]) {
            left = k, join = m_starts[k + 1], fade = m_fades[k];
        } else if (k > 0 && m_fades[k - 1] > 0 && t < m_starts[k] + m_fades[k - 1]) {
            left = k - 1, join = m_starts[k], fade = m_fades[k - 1];
        }

        if (left < 0) {
            for (int c = 0; c < m_channels; ++c)
                frame[c] = m_gains[k] * st[k].envelope(st[k].start + offset) * sample(st[k].start + offset, c);
            continue;
        }
        const float w = float(double(t - (join - fade)) + 0.5) / float(2 * fade);
        const qint64 a = st[left].end + (t - join), b = st[left + 1].start + (t - join);
        const float ga = (1 - w) * m_gains[left] * st[left].envelope(a), gb = w * m_gains[left + 1] * st[left + 1].envelope(b);
        for (int c = 0; c < m_channels; ++c)
            frame[c] = ga * sample(a, c) + gb * sample(b, c);
    }
    m_position += count;
    return count;
}
