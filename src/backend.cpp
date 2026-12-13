#include "backend.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStandardPaths>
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
    : QObject(parent), m_picker(picker), m_media(cacheRoot), m_cacheRoot(cacheRoot),
      m_recordings(QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + "/Tape") {
    if (!m_picker->parent())
        m_picker->setParent(this);
    connect(m_picker, &FilePicker::openSelected, this, [this](const QUrl &url) { open(url.toString()); });
    connect(m_picker, &FilePicker::failed, this, [this](const QString &message) { say(message, true); });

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

    connect(&m_media, &Media::cleanProgress, this, [this](double fraction) {
        m_cleanProgress = fraction;
        emit changed();
    });
    connect(&m_media, &Media::cleanReady, this, [this] {
        useCleanData();
        if (m_edits.clean)
            say(tr("Clean voice on"));
    });
    connect(&m_media, &Media::cleanFailed, this, [this](const QString &message) {
        m_edits.clean = false;
        say(message, true);
    });
    connect(&m_media, &Media::pausesFound, this, [this](const QVector<Pause> &found) {
        m_findingPauses = false;
        m_pauses.clear();
        for (const Pause &p : found)
            m_pauses.append({qint64(std::llround(p.start * rate())), qint64(std::llround(p.end * rate()))});
        const int count = pauseCount();
        say(count ? tr("%n pauses over %1 s marked. P again shortens them to %2 s.", nullptr, count)
                        .arg(QLocale().toString(m_pauseLonger, 'f', 1), QLocale().toString(m_pauseTarget, 'f', 1))
                  : tr("No pauses over %1 s.").arg(QLocale().toString(m_pauseLonger, 'f', 1)));
        emit waveformChanged();
    });

    connect(&m_recorder, &Recorder::levelChanged, this, &Backend::recordLevelChanged);
    connect(&m_recorder, &Recorder::failed, this, [this](const QString &message) {
        say(message, true);
    });
    // The recording stays untouched in ~/Music/Tape and opens like any file.
    connect(&m_recorder, &Recorder::finished, this, [this](const QString &file) {
        QDir().mkpath(m_recordings);
        const QString stem = tr("Recording %1").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss"));
        QString target = m_recordings + "/" + stem + ".wav";
        for (int n = 2; QFileInfo::exists(target); ++n)
            target = m_recordings + "/" + stem + " " + QString::number(n) + ".wav";
        if (!QFile::rename(file, target)) {
            say(tr("Tape could not keep the recording in %1.").arg(m_recordings), true);
            return;
        }
        open(target);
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

void Backend::say(const QString &message, bool problem) {
    m_message = message;
    m_problem = problem;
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
    m_cleanProgress = 0;
    m_pauses.clear();
    m_findingPauses = false;
    m_saved.reset();
    m_media.setShowClean(false);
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
    // Edits kept from an earlier session are offered, never applied unasked.
    if (QFile file(m_media.folder() + "/edits.json"); file.open(QIODevice::ReadOnly)) {
        const auto saved = EditList::fromJson(QJsonDocument::fromJson(file.readAll()).object(), rate(), m_media.frames(), nullptr);
        if (saved && *saved != m_edits)
            m_saved = saved;
    }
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
        say(problem, true);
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
    for (const auto &[a, b] : pauseMarks())
        marks << a << b;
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
    save();
    emit changed();
    emit waveformChanged();
}

// The edit list is kept beside the decoded copy after every change, so a
// crash or a quit without exporting loses nothing.
void Backend::save() {
    if (!ready() || m_media.folder().isEmpty() || m_saved)
        return;
    const QString path = m_media.folder() + "/edits.json";
    if (m_edits == EditList::whole(m_media.frames())) {
        QFile::remove(path);
        return;
    }
    QFile file(path + ".part");
    if (file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(m_edits.toJson(rate())).toJson()) > 0 && file.flush()) {
        file.close();
        QFile::remove(path);
        file.rename(path);
    }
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
    // Clean voice is a way of listening, not an edit: undo leaves it be.
    EditList previous = m_history.undo(m_edits);
    previous.clean = m_edits.clean;
    restore(previous);
    say(tr("Undone"));
}

void Backend::redo() {
    if (!ready() || !m_history.canRedo())
        return;
    EditList next = m_history.redo(m_edits);
    next.clean = m_edits.clean;
    restore(next);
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
        say(message, true);
    });
    m_exportProgress = 0;
    m_export.start(m_media.path(), m_edits, rate(), format, exportPath(m_media.path(), format), true);
    if (m_export.running())
        say(tr("Exporting…"));
}

void Backend::fade() {
    if (!ready() || !needsSelection())
        return;
    const qint64 a = m_selStart, b = m_selEnd;
    const QString message = m_edits.fadesIn(a, b) ? tr("Faded in over %1 s") : tr("Faded out over %1 s");
    apply([=](EditList &e) { e.fade(a, b); }, message.arg(seconds(b - a, rate())));
}

void Backend::toggleClean() {
    if (!ready())
        return;
    m_edits.clean = !m_edits.clean;
    if (m_edits.clean && !m_media.cleanData())
        m_media.startClean();
    useCleanData();
    save();
    say(m_edits.clean ? (m_media.cleanData() ? tr("Clean voice on") : tr("Clean voice on; the raw sound plays until it is ready"))
                      : tr("Clean voice off"));
}

// Plays and shows the cleaned copy while clean voice is on and it is ready.
// Only the samples change, so playback goes on from the same moment.
void Backend::useCleanData() {
    const bool heard = cleanHeard();
    if (EditReader *reader = m_player.reader())
        reader->setData(heard ? m_media.cleanData() : m_media.data());
    {
        QMutexLocker locker(&m_media.peakLock());
        m_media.setShowClean(heard);
    }
    emit changed();
    emit waveformChanged();
}

QVector<QPair<qint64, qint64>> Backend::pauseMarks() const {
    QVector<QPair<qint64, qint64>> marks;
    if (!ready())
        return marks;
    for (const auto &[a, b] : m_pauses) {
        // A pause partly cut away is no longer one pause.
        const qint64 from = m_edits.toOutput(a), to = m_edits.toOutput(b);
        if (to - from == b - a && m_edits.toSource(from) == a)
            marks.append({from, to});
    }
    return marks;
}

void Backend::pauses() {
    if (!ready() || m_findingPauses)
        return;
    if (pauseCount() > 0)
        return shortenPauses();
    m_findingPauses = true;
    m_media.findPauses(m_pauseLonger, cleanHeard());
    say(tr("Finding pauses…"));
}

bool Backend::setPauseRule(double longer, double target) {
    if (!(longer >= 0.2 && longer <= 60 && target >= 0 && target < longer))
        return false;
    m_pauseLonger = longer;
    m_pauseTarget = target;
    m_pauses.clear();
    emit changed();
    emit waveformChanged();
    pauses();
    return true;
}

// Cuts the middle of each marked pause, leaving the target length, as one
// undo step. Working from the end keeps the earlier positions valid.
void Backend::shortenPauses() {
    QVector<QPair<qint64, qint64>> marks = pauseMarks();
    std::sort(marks.begin(), marks.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
    const qint64 keep = qint64(std::llround(m_pauseTarget * rate()));
    qint64 removed = 0;
    int count = 0;
    for (const auto &[a, b] : marks)
        if (b - a > keep) {
            removed += b - a - keep;
            ++count;
        }
    m_pauses.clear();
    if (!count) {
        say(tr("Every pause is already %1 s or shorter.").arg(QLocale().toString(m_pauseTarget, 'f', 1)));
        emit waveformChanged();
        return;
    }
    apply(
        [=](EditList &e) {
            for (const auto &[a, b] : marks)
                if (b - a > keep)
                    e.cut(a + keep / 2, b - (keep - keep / 2));
        },
        tr("%n pauses shortened, %1 s in all", nullptr, count).arg(seconds(removed, rate())));
}

void Backend::record() {
    if (m_recorder.running()) {
        m_recorder.stop();
        say(tr("Saving the recording…"));
        return;
    }
    stop();
    QDir().mkpath(m_cacheRoot);
    const QString problem = m_recorder.start(m_cacheRoot + "/recording.wav.part");
    if (!problem.isEmpty()) {
        if (hasFile())
            say(problem, true);
        else {
            m_error = problem;
            emit changed();
        }
        return;
    }
    if (!hasFile())
        m_error.clear();
    say(tr("Recording. R stops."));
}

void Backend::continueSaved() {
    if (!m_saved)
        return;
    const EditList saved = *m_saved;
    m_saved.reset();
    apply([&](EditList &e) { e = saved; }, tr("Your earlier edits are back"));
    useCleanData();
    if (m_edits.clean)
        m_media.startClean();
}

void Backend::discardSaved() {
    if (!m_saved)
        return;
    m_saved.reset();
    QFile::remove(m_media.folder() + "/edits.json");
    emit changed();
}
