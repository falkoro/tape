#pragma once

#include <QJsonObject>
#include <QVector>
#include <optional>

// One kept stretch of the source, in source frames (end exclusive), with its
// own volume. A silenced stretch is muted rather than turned down to -inf dB,
// so turning it up again leaves it silent. A fade is a straight line from
// `fadeFrom` at the start to `fadeTo` at the end (1 is full volume).
struct Stretch {
    qint64 start = 0;
    qint64 end = 0;
    double gainDb = 0;
    bool mute = false;
    double fadeFrom = 1, fadeTo = 1;

    qint64 length() const { return end - start; }
    float gain() const;
    bool faded() const { return fadeFrom != 1 || fadeTo != 1; }
    // The fade at a source frame, held at its ends outside the stretch.
    float envelope(qint64 source) const;
    bool operator==(const Stretch &) const = default;
};

// The whole edit: the stretches of the source that are kept, in play order.
// Every editing action takes a range of output frames (what is heard), so the
// window never has to know where in the source a selection lies. Stretches
// always stay in source order, which the reader and the export rely on.
class EditList {
public:
    QVector<Stretch> stretches;
    // Clean voice for the whole file: noise reduction, low cut and loudness.
    bool clean = false;

    static EditList whole(qint64 frames);
    qint64 length() const;

    void cut(qint64 a, qint64 b);
    void trim(qint64 a, qint64 b);
    void silence(qint64 a, qint64 b);
    void changeGain(qint64 a, qint64 b, double db);
    // Fades the range in (silent at a, full at b) when it lies in the first
    // half of the output, otherwise out (full at a, silent at b).
    void fade(qint64 a, qint64 b);
    bool fadesIn(qint64 a, qint64 b) const { return a + b < length(); }

    // Where each stretch starts in the output, and the output position of a
    // source frame (a removed frame maps to where its cut is now).
    QVector<qint64> starts() const;
    qint64 toOutput(qint64 source) const;
    qint64 toSource(qint64 output) const;
    // The output positions where one stretch meets the next.
    QVector<qint64> joins() const;
    // The crossfade on each side of the join after stretch `index`: about
    // 5 ms, but never more than half of either stretch.
    qint64 fadeFrames(int index, int rate) const;

    QJsonObject toJson(int rate) const;
    static std::optional<EditList> fromJson(const QJsonObject &json, int rate, qint64 frames, QString *error);

    bool operator==(const EditList &) const = default;

private:
    int split(qint64 output);
    void merge();
};

// Undo and redo keep whole snapshots of the edit list: it is small, and a
// snapshot can never drift from the edit it undoes.
class History {
public:
    void push(const EditList &before);
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    EditList undo(const EditList &now);
    EditList redo(const EditList &now);
    void clear();

private:
    QVector<EditList> m_undo, m_redo;
};
