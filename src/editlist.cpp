#include "editlist.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <algorithm>
#include <cmath>

float Stretch::gain() const {
    return mute ? 0.0f : float(std::pow(10.0, gainDb / 20.0));
}

float Stretch::envelope(qint64 source) const {
    if (!faded() || length() <= 0)
        return 1.0f;
    const double x = std::clamp(double(source - start) / double(length()), 0.0, 1.0);
    return float(fadeFrom + (fadeTo - fadeFrom) * x);
}

EditList EditList::whole(qint64 frames) {
    EditList list;
    if (frames > 0)
        list.stretches.append({0, frames});
    return list;
}

qint64 EditList::length() const {
    qint64 total = 0;
    for (const Stretch &s : stretches)
        total += s.length();
    return total;
}

QVector<qint64> EditList::starts() const {
    QVector<qint64> result;
    result.reserve(stretches.size());
    qint64 at = 0;
    for (const Stretch &s : stretches) {
        result.append(at);
        at += s.length();
    }
    return result;
}

// Makes a stretch begin exactly at `output` and returns its index, or the
// number of stretches when `output` is at or past the end.
int EditList::split(qint64 output) {
    qint64 at = 0;
    for (int i = 0; i < stretches.size(); ++i) {
        const qint64 length = stretches[i].length();
        if (output <= at)
            return i;
        if (output < at + length) {
            Stretch tail = stretches[i];
            tail.start += output - at;
            // The fade goes on through the split: both halves meet at the same level.
            const double middle = tail.fadeFrom + (tail.fadeTo - tail.fadeFrom) * double(output - at) / double(length);
            tail.fadeFrom = stretches[i].fadeTo = middle;
            stretches[i].end = tail.start;
            stretches.insert(i + 1, tail);
            return i + 1;
        }
        at += length;
    }
    return int(stretches.size());
}

// Joins neighbours that are one piece of the source again, so +1 dB and -1 dB
// on the same range leave the list as it was.
void EditList::merge() {
    for (int i = int(stretches.size()) - 1; i > 0; --i) {
        Stretch &prev = stretches[i - 1];
        const Stretch &next = stretches[i];
        if (prev.end == next.start && prev.mute == next.mute && std::abs(prev.gainDb - next.gainDb) < 1e-9
            && !prev.faded() && !next.faded()) {
            prev.end = next.end;
            stretches.removeAt(i);
        }
    }
    stretches.removeIf([](const Stretch &s) { return s.length() <= 0; });
}

void EditList::cut(qint64 a, qint64 b) {
    if (a >= b)
        return;
    const int first = split(a), last = split(b);
    stretches.remove(first, last - first);
    merge();
}

void EditList::trim(qint64 a, qint64 b) {
    if (a >= b)
        return;
    const int first = split(a), last = split(b);
    stretches = stretches.mid(first, last - first);
    merge();
}

void EditList::silence(qint64 a, qint64 b) {
    const int first = split(a), last = split(b);
    for (int i = first; i < last; ++i)
        stretches[i].mute = true;
    merge();
}

void EditList::changeGain(qint64 a, qint64 b, double db) {
    const int first = split(a), last = split(b);
    for (int i = first; i < last; ++i)
        stretches[i].gainDb += db;
    merge();
}

void EditList::fade(qint64 a, qint64 b) {
    if (a >= b)
        return;
    const bool in = fadesIn(a, b);
    auto level = [&](qint64 t) { return in ? double(t - a) / double(b - a) : double(b - t) / double(b - a); };
    const int first = split(a), last = split(b);
    qint64 at = a;
    for (int i = first; i < last; ++i) {
        stretches[i].fadeFrom *= level(at);
        at += stretches[i].length();
        stretches[i].fadeTo *= level(at);
    }
    merge();
}

qint64 EditList::toOutput(qint64 source) const {
    qint64 at = 0;
    for (const Stretch &s : stretches) {
        if (source < s.start)
            return at;
        if (source < s.end)
            return at + source - s.start;
        at += s.length();
    }
    return at;
}

qint64 EditList::toSource(qint64 output) const {
    qint64 at = 0;
    for (const Stretch &s : stretches) {
        if (output < at + s.length())
            return s.start + std::max<qint64>(0, output - at);
        at += s.length();
    }
    return stretches.isEmpty() ? 0 : stretches.last().end;
}

QVector<qint64> EditList::joins() const {
    QVector<qint64> result = starts();
    if (!result.isEmpty())
        result.removeFirst();
    return result;
}

qint64 EditList::fadeFrames(int index, int rate) const {
    if (index < 0 || index + 1 >= stretches.size())
        return 0;
    const qint64 fade = std::max(1, rate / 200);
    return std::min({fade, stretches[index].length() / 2, stretches[index + 1].length() / 2});
}

QJsonObject EditList::toJson(int rate) const {
    QJsonArray list;
    for (const Stretch &s : stretches) {
        QJsonObject o{{"start", double(s.start) / rate}, {"end", double(s.end) / rate}, {"gain_db", s.gainDb}, {"mute", s.mute}};
        if (s.faded()) {
            o["fade_from"] = s.fadeFrom;
            o["fade_to"] = s.fadeTo;
        }
        list.append(o);
    }
    return {{"version", 1}, {"clean", clean}, {"stretches", list}};
}

std::optional<EditList> EditList::fromJson(const QJsonObject &json, int rate, qint64 frames, QString *error) {
    auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return std::nullopt;
    };
    if (json.value("version").toInt() != 1 || !json.value("stretches").isArray())
        return fail(QCoreApplication::translate("EditList", "The edit list needs \"version\": 1 and a \"stretches\" list."));
    EditList list;
    list.clean = json.value("clean").toBool(false);
    qint64 previousEnd = 0;
    for (const QJsonValue &value : json.value("stretches").toArray()) {
        const QJsonObject o = value.toObject();
        Stretch s;
        s.start = std::llround(o.value("start").toDouble(-1) * rate);
        s.end = std::llround(o.value("end").toDouble(-1) * rate);
        s.gainDb = o.value("gain_db").toDouble(0);
        s.mute = o.value("mute").toBool(false);
        s.fadeFrom = std::clamp(o.value("fade_from").toDouble(1), 0.0, 1.0);
        s.fadeTo = std::clamp(o.value("fade_to").toDouble(1), 0.0, 1.0);
        if (s.start < previousEnd || s.end <= s.start || s.end > frames)
            return fail(QCoreApplication::translate("EditList", "Each stretch needs a start before its end, inside the file, after the stretch before it."));
        previousEnd = s.end;
        list.stretches.append(s);
    }
    list.merge();
    return list;
}

void History::push(const EditList &before) {
    m_undo.append(before);
    m_redo.clear();
}

EditList History::undo(const EditList &now) {
    m_redo.append(now);
    return m_undo.takeLast();
}

EditList History::redo(const EditList &now) {
    m_undo.append(now);
    return m_redo.takeLast();
}

void History::clear() {
    m_undo.clear();
    m_redo.clear();
}
