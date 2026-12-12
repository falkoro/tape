#include "backend.h"

#include <QDateTime>
#include <QFileInfo>
#include <QLocale>
#include <QUrl>
#include <algorithm>
#include <cmath>

#include "portalfilepicker.h"

namespace {
QString seconds(qint64 frames, int rate) {
    return QLocale().toString(rate > 0 ? double(frames) / rate : 0.0, 'f', 1);
}
} // namespace

Backend::Backend(QObject *parent) : Backend(new PortalFilePicker(), defaultCacheRoot(), parent) {}

Backend::Backend(FilePicker *picker, const QString &cacheRoot, QObject *parent)
    : QObject(parent), m_picker(picker), m_media(cacheRoot) {
    if (!m_picker->parent())
        m_picker->setParent(this);
    connect(m_picker, &FilePicker::openSelected, this, [this](const QUrl &url) { open(url.toString()); });
    connect(m_picker, &FilePicker::failed, this, &Backend::say);

    connect(&m_media, &Media::probed, this, &Backend::changed);
    connect(&m_media, &Media::peaksChanged, this, &Backend::waveformChanged);
    connect(&m_media, &Media::decodeProgress, this, [this](double fraction) {
        m_loadProgress = fraction;
        emit changed();
    });
    connect(&m_media, &Media::ready, this, &Backend::loaded);
    connect(&m_media, &Media::failed, this, [this](const QString &message) {
        m_player.clear();
        m_error = message;
        emit changed();
        emit waveformChanged();
    });

    // The playhead follows playback only while something plays.
    m_tick.setInterval(30);
    connect(&m_tick, &QTimer::timeout, this, [this] {
        m_position = m_player.position();
        emit positionChanged();
    });
    connect(&m_player, &Player::finished, this, [this] {
        m_tick.stop();
        m_position = m_player.position();
        emit positionChanged();
        emit changed();
    });

    connect(&m_export, &Export::progress, this, [this](double fraction) {
        m_exportProgress = fraction;
        emit changed();
    });

    m_error = ffmpegMissing();
}

QString Backend::fileName() const {
    return QFileInfo(m_media.path()).fileName();
}

qint64 Backend::length() const {
    return ready() ? m_edits.length() : m_media.expectedFrames();
}

qint64 Backend::removed() const {
    return ready() ? m_media.frames() - m_edits.length() : 0;
}

qint64 Backend::position() const {
    return m_position;
}

QString Backend::defaultFormat() const {
    const QString format = formatForPath(m_media.path());
    return format.isEmpty() ? "flac" : format;
}

EditList Backend::displayEdits() const {
    return ready() ? m_edits : EditList::whole(m_media.expectedFrames());
}

void Backend::say(const QString &message) {
    m_message = message;
    emit changed();
}

void Backend::open(const QString &pathOrUrl) {
    const QUrl url(pathOrUrl);
    const QString path = url.isLocalFile() ? url.toLocalFile() : pathOrUrl;
    if (path.isEmpty())
        return;
    m_tick.stop();
    m_player.clear();
    m_edits = m_exported = EditList();
    m_history.clear();
    m_position = 0;
    m_selStart = m_selEnd = m_anchor = -1;
    m_loadProgress = 0;
    m_message.clear();
    m_error = ffmpegMissing();
    if (m_error.isEmpty())
        m_media.open(path);
    emit positionChanged();
    emit changed();
    emit waveformChanged();
}

void Backend::openDialog() {
    m_picker->openAudio();
}

void Backend::loaded() {
    m_edits = m_exported = EditList::whole(m_media.frames());
    m_history.clear();
    m_player.setSource(m_media.data(), m_media.frames(), m_media.channels(), m_media.rate());
    m_loadProgress = 1;
    setPosition(0);
    emit changed();
    emit waveformChanged();
}

void Backend::setPosition(qint64 frame) {
    m_position = std::clamp<qint64>(frame, 0, std::max<qint64>(0, length()));
    m_player.seek(m_position);
    emit positionChanged();
}

void Backend::seek(qint64 frame) {
    m_anchor = -1;
    setPosition(frame);
}

void Backend::togglePlay() {
    if (!ready())
        return;
    if (playing()) {
        stop();
        return;
    }
    QString problem;
    if (hasSelection()) {
        problem = m_player.play(m_selStart, m_selEnd);
    } else {
        if (m_position >= length())
            m_position = 0;
        problem = m_player.play(m_position, -1);
    }
    if (!problem.isEmpty()) {
        say(problem);
        return;
    }
    m_tick.start();
    emit changed();
}

void Backend::stop() {
    if (!playing())
        return;
    m_player.stop();
    m_tick.stop();
    m_position = m_player.position();
    emit positionChanged();
    emit changed();
}

// J and L jump back or forward while playing (L starts playback when
// stopped), in steps that grow when the key is pressed again soon.
void Backend::shuttle(int direction) {
    static const int steps[] = {5, 10, 20, 40, 60};
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool repeat = direction == m_shuttleDirection && now - m_lastShuttle < 1500;
    m_shuttleDirection = direction;
    m_lastShuttle = now;
    if (direction > 0 && !playing()) {
        togglePlay();
        m_shuttleStep = -1;
        return;
    }
    m_shuttleStep = repeat ? std::min(m_shuttleStep + 1, 4) : 0;
    move(direction * steps[m_shuttleStep]);
}

void Backend::move(double seconds) {
    if (!ready())
        return;
    seek(m_position + qint64(std::llround(seconds * rate())));
}

void Backend::extend(double seconds) {
    if (!ready())
        return;
    if (!hasSelection())
        m_anchor = m_position;
    else if (m_anchor < 0)
        m_anchor = std::abs(m_position - m_selStart) < std::abs(m_position - m_selEnd) ? m_selEnd : m_selStart;
    const qint64 anchor = m_anchor;
    setPosition(m_position + qint64(std::llround(seconds * rate())));
    m_anchor = anchor;
    m_selStart = std::min(anchor, m_position);
    m_selEnd = std::max(anchor, m_position);
    if (m_selStart == m_selEnd)
        m_selStart = m_selEnd = -1;
    emit changed();
}

void Backend::jump(int direction) {
    if (!ready())
        return;
    QVector<qint64> marks = m_edits.joins();
    marks << 0 << length();
    std::sort(marks.begin(), marks.end());
    qint64 target = direction > 0 ? length() : 0;
    for (qint64 mark : marks) {
        if (direction > 0 && mark > m_position) {
            target = mark;
            break;
        }
        if (direction < 0 && mark < m_position)
            target = mark;
    }
    seek(target);
}

void Backend::markIn() {
    if (!ready())
        return;
    m_anchor = -1;
    m_selStart = m_position;
    if (m_selEnd <= m_selStart)
        m_selEnd = length();
    if (m_selEnd <= m_selStart)
        m_selStart = m_selEnd = -1;
    emit changed();
}

void Backend::markOut() {
    if (!ready())
        return;
    m_anchor = -1;
    m_selEnd = m_position;
    if (m_selStart < 0 || m_selStart >= m_selEnd)
        m_selStart = 0;
    if (m_selEnd <= m_selStart)
        m_selStart = m_selEnd = -1;
    emit changed();
}

void Backend::clearSelection() {
    m_selStart = m_selEnd = m_anchor = -1;
    emit changed();
}

void Backend::select(qint64 a, qint64 b) {
    if (!ready())
        return;
    m_anchor = -1;
    m_selStart = std::clamp<qint64>(std::min(a, b), 0, length());
    m_selEnd = std::clamp<qint64>(std::max(a, b), 0, length());
    if (m_selEnd <= m_selStart)
        m_selStart = m_selEnd = -1;
    emit changed();
}

bool Backend::needsSelection() {
    if (hasSelection())
        return true;
    say(tr("Select a part first: I and O mark where it starts and ends."));
    return false;
}

// Every edit is one undo step: the list before it is kept whole.
void Backend::apply(const std::function<void(EditList &)> &edit, const QString &message) {
    if (!ready())
        return;
    EditList next = m_edits;
    edit(next);
    if (next == m_edits)
        return;
    m_history.push(m_edits);
    restore(next);
    say(message);
}

// Takes a new edit list, keeping the playhead on the same moment of the
// source and the selection inside the file. While playing, the change is
// heard at once.
void Backend::restore(const EditList &edits) {
    const qint64 source = m_edits.toSource(playing() ? m_player.position() : m_position);
    m_edits = edits;
    m_player.setEdits(edits);
    // A selection being played may no longer exist; play on to the end.
    if (playing())
        m_player.reader()->setEnd(-1);
    const qint64 total = edits.length();
    m_selStart = std::min(m_selStart, total);
    m_selEnd = std::min(m_selEnd, total);
    if (m_selEnd <= m_selStart)
        m_selStart = m_selEnd = -1;
    setPosition(edits.toOutput(source));
    emit changed();
    emit waveformChanged();
}

void Backend::cut() {
    if (!ready() || !needsSelection())
        return;
    const qint64 a = m_selStart, b = m_selEnd;
    apply([=](EditList &e) { e.cut(a, b); }, tr("Cut %1 s").arg(seconds(b - a, rate())));
    m_selStart = m_selEnd = m_anchor = -1;
    setPosition(a);
    emit changed();
}

void Backend::trim() {
    if (!ready() || !needsSelection())
        return;
    const qint64 a = m_selStart, b = m_selEnd;
    apply([=](EditList &e) { e.trim(a, b); }, tr("Trimmed to %1 s").arg(seconds(b - a, rate())));
    m_selStart = m_selEnd = m_anchor = -1;
    setPosition(0);
    emit changed();
}

void Backend::silence() {
    if (!ready() || !needsSelection())
        return;
    const qint64 a = m_selStart, b = m_selEnd;
    apply([=](EditList &e) { e.silence(a, b); }, tr("Silenced %1 s").arg(seconds(b - a, rate())));
}

void Backend::volume(int db) {
    if (!ready() || db == 0)
        return;
    const bool part = hasSelection();
    const qint64 a = part ? m_selStart : 0, b = part ? m_selEnd : length();
    const QString message = part ? (db > 0 ? tr("Selection %1 dB louder") : tr("Selection %1 dB quieter"))
                                 : (db > 0 ? tr("Everything %1 dB louder") : tr("Everything %1 dB quieter"));
    apply([=](EditList &e) { e.changeGain(a, b, db); }, message.arg(std::abs(db)));
}

void Backend::undo() {
    if (!ready() || !m_history.canUndo())
        return;
    restore(m_history.undo(m_edits));
    say(tr("Undone"));
}

void Backend::redo() {
    if (!ready() || !m_history.canRedo())
        return;
    restore(m_history.redo(m_edits));
    say(tr("Redone"));
}

void Backend::exportAs(const QString &format) {
    if (!ready() || m_export.running())
        return;
    const EditList exporting = m_edits;
    // One connection per export, so a finished export marks exactly the
    // edits it wrote as exported.
    auto *context = new QObject(this);
    connect(&m_export, &Export::finished, context, [this, context, exporting](const QString &path) {
        context->deleteLater();
        m_exported = exporting;
        say(tr("Exported to %1").arg(QFileInfo(path).fileName()));
    });
    connect(&m_export, &Export::failed, context, [this, context](const QString &message) {
        context->deleteLater();
        say(message);
    });
    m_exportProgress = 0;
    m_export.start(m_media.path(), m_edits, rate(), format, exportPath(m_media.path(), format), true);
    if (m_export.running())
        say(tr("Exporting…"));
}
