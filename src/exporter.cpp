#include "exporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

QString filterGraph(const EditList &edits, int rate) {
    const auto &st = edits.stretches;
    QStringList parts;
    for (int i = 0; i < st.size(); ++i) {
        const qint64 before = i > 0 ? edits.fadeFrames(i - 1, rate) : 0;
        const qint64 after = edits.fadeFrames(i, rate);
        const QString volume = st[i].mute ? QStringLiteral("0") : QString::number(st[i].gainDb, 'f', 6) + "dB";
        parts << QStringLiteral("[0:a:0]atrim=start_sample=%1:end_sample=%2,asetpts=PTS-STARTPTS,volume=%3[s%4]")
                     .arg(st[i].start - before)
                     .arg(st[i].end + after)
                     .arg(volume)
                     .arg(i);
    }
    QString previous = "s0";
    for (int i = 1; i < st.size(); ++i) {
        const qint64 fade = edits.fadeFrames(i - 1, rate);
        const QString joined = "j" + QString::number(i);
        if (fade > 0)
            parts << QStringLiteral("[%1][s%2]acrossfade=ns=%3:c1=tri:c2=tri[%4]").arg(previous).arg(i).arg(2 * fade).arg(joined);
        else
            parts << QStringLiteral("[%1][s%2]concat=n=2:v=0:a=1[%3]").arg(previous).arg(i).arg(joined);
        previous = joined;
    }
    // Rename the last label to [out].
    if (!parts.isEmpty())
        parts.last().replace(parts.last().lastIndexOf('[' + previous + ']'), previous.size() + 2, "[out]");
    return parts.join(';');
}

QStringList exportFormats() {
    return {"wav", "flac", "mp3", "opus", "m4a"};
}

QStringList encoderArgs(const QString &format) {
    if (format == "wav")
        return {"-c:a", "pcm_s16le", "-f", "wav"};
    if (format == "flac")
        return {"-c:a", "flac", "-f", "flac"};
    if (format == "mp3")
        return {"-c:a", "libmp3lame", "-q:a", "2", "-f", "mp3"};
    if (format == "opus")
        return {"-c:a", "libopus", "-b:a", "96k", "-f", "opus"};
    if (format == "m4a")
        return {"-c:a", "aac", "-b:a", "192k", "-f", "ipod"};
    return {};
}

QString formatForPath(const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return exportFormats().contains(suffix) ? suffix : QString();
}

QString exportPath(const QString &source, const QString &format) {
    const QFileInfo info(source);
    const QString stem = info.dir().filePath(info.completeBaseName());
    for (int n = 1;; ++n) {
        const QString path = n == 1 ? QStringLiteral("%1 (edited).%2").arg(stem, format)
                                    : QStringLiteral("%1 (edited %2).%3").arg(stem).arg(n).arg(format);
        if (!QFileInfo::exists(path))
            return path;
    }
}

bool placeWithoutOverwrite(const QString &temp, const QString &target) {
    // QFile::rename refuses an existing target, and on Linux moves with
    // renameat2(RENAME_NOREPLACE), so a file appearing meanwhile isn't replaced.
    return QFile::rename(temp, target);
}

Export::Export(QObject *parent) : QObject(parent) {}

Export::~Export() {
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(2000);
        QFile::remove(m_temp);
    }
}

bool Export::running() const {
    return m_process != nullptr;
}

void Export::start(const QString &input, const EditList &edits, int rate, const QString &format,
                   const QString &target, bool countUp) {
    if (m_process)
        return;
    if (edits.length() <= 0) {
        emit failed(tr("Nothing is left to export."));
        return;
    }
    if (encoderArgs(format).isEmpty()) {
        emit failed(tr("Tape exports WAV, FLAC, MP3, Opus or M4A, not \"%1\".").arg(format));
        return;
    }
    m_input = input;
    m_target = target;
    m_format = format;
    m_countUp = countUp;
    m_seconds = double(edits.length()) / rate;
    m_errors.clear();
    const QFileInfo info(target);
    m_temp = info.dir().filePath(QStringLiteral(".%1.tape-%2.part")
                                     .arg(info.fileName())
                                     .arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0')));

    QStringList args{"-nostdin", "-hide_banner", "-loglevel", "error", "-nostats", "-progress", "pipe:1",
                     "-i", input, "-filter_complex", filterGraph(edits, rate), "-map", "[out]", "-vn"};
    args << encoderArgs(format) << "-n" << m_temp;

    m_locker = std::make_unique<QEventLoopLocker>();
    m_process = new QProcess(this);
    connect(m_process, &QProcess::readyReadStandardOutput, this, [this] {
        while (m_process && m_process->canReadLine()) {
            const QByteArray line = m_process->readLine().trimmed();
            if (line.startsWith("out_time_us=") && m_seconds > 0)
                emit progress(std::clamp(line.mid(12).toDouble() / 1e6 / m_seconds, 0.0, 1.0));
        }
    });
    connect(m_process, &QProcess::readyReadStandardError, this, [this] { m_errors += m_process->readAllStandardError(); });
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        done(status == QProcess::NormalExit ? code : -1);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            done(-2);
    });
    m_process->start("ffmpeg", args);
}

void Export::done(int code) {
    m_process->deleteLater();
    m_process = nullptr;
    auto locker = std::move(m_locker);

    if (code == -2) {
        emit failed(tr("Tape needs ffmpeg to export. Install it with: omarchy-pkg-add ffmpeg"));
        return;
    }
    if (code != 0) {
        QFile::remove(m_temp);
        const QString why = QString::fromUtf8(m_errors).trimmed().section('\n', -1);
        emit failed(tr("ffmpeg could not export: %1").arg(why.isEmpty() ? tr("it stopped without saying why") : why));
        return;
    }
    QString target = m_target;
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (placeWithoutOverwrite(m_temp, target)) {
            emit progress(1.0);
            emit finished(target);
            return;
        }
        if (!m_countUp || !QFileInfo::exists(target))
            break;
        target = exportPath(m_input, m_format);
    }
    QFile::remove(m_temp);
    emit failed(QFileInfo::exists(target) ? tr("%1 already exists, and Tape never overwrites a file.").arg(target)
                                          : tr("Could not move the export into place as %1.").arg(target));
}
