#include "exporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>
#include <algorithm>
#include <cmath>

#include "ffmpeg.h"

QString filterGraph(const EditList &edits, int rate, const QString &tail) {
    const auto &st = edits.stretches;
    if (st.isEmpty())
        return {};
    // The input is cut into pieces once, by asegment, so each sample goes to
    // one stretch only: an atrim per stretch would send the whole file through
    // every one of them. Neighbours overlap by their crossfade, so the even
    // stretches come from one copy of the input and the odd ones from another.
    QStringList parts;
    const int copies = st.size() > 1 ? 2 : 1;
    parts << (copies == 2 ? QStringLiteral("[0:a:0]asplit=2[c0][c1]") : QStringLiteral("[0:a:0]anull[c0]"));
    for (int copy = 0; copy < copies; ++copy) {
        QStringList points, outputs;
        qint64 at = 0;
        for (int i = copy; i < st.size(); i += 2) {
            const qint64 from = st[i].start - (i > 0 ? edits.fadeFrames(i - 1, rate) : 0);
            const qint64 to = st[i].end + edits.fadeFrames(i, rate);
            if (from > at) {
                points << QString::number(from);
                outputs << QString();
            }
            points << QString::number(to);
            outputs << QString::number(i);
            at = to;
        }
        outputs << QString();
        QString labels;
        for (int k = 0; k < outputs.size(); ++k)
            labels += QStringLiteral("[p%1_%2]").arg(copy).arg(k);
        parts << QStringLiteral("[c%1]asegment=samples=%2%3").arg(copy).arg(points.join('|'), labels);
        for (int k = 0; k < outputs.size(); ++k) {
            if (outputs[k].isEmpty()) {
                parts << QStringLiteral("[p%1_%2]anullsink").arg(copy).arg(k);
                continue;
            }
            const Stretch &s = st[outputs[k].toInt()];
            const qint64 before = outputs[k].toInt() > 0 ? edits.fadeFrames(outputs[k].toInt() - 1, rate) : 0;
            QString volume = "volume=" + (s.mute ? QStringLiteral("0") : QString::number(s.gainDb, 'f', 6) + "dB");
            // A fade follows the reader's line from fadeFrom to fadeTo, in steps
            // of 64 samples, each taken at its middle.
            if (!s.mute && s.faded())
                volume = QStringLiteral("asetnsamples=n=64:p=0,volume='%1*(%2+(%3)*clip((t*%4+32-%5)/%6,0,1))':eval=frame")
                             .arg(double(s.gain()), 0, 'g', 9)
                             .arg(s.fadeFrom, 0, 'g', 9)
                             .arg(s.fadeTo - s.fadeFrom, 0, 'g', 9)
                             .arg(rate)
                             .arg(before)
                             .arg(s.length());
            parts << QStringLiteral("[p%1_%2]asetpts=PTS-STARTPTS,%3[s%4]").arg(copy).arg(k).arg(volume, outputs[k]);
        }
    }
    // Joined in pairs, then pairs of pairs, so each sample passes about
    // log2(n) crossfades rather than all of them. A join meets the last
    // stretch of its left side and the first of its right.
    struct Node {
        QString label;
        int first, last;
    };
    QVector<Node> nodes;
    for (int i = 0; i < st.size(); ++i)
        nodes.append({"s" + QString::number(i), i, i});
    int joins = 0;
    while (nodes.size() > 1) {
        QVector<Node> next;
        for (int k = 0; k + 1 < nodes.size(); k += 2) {
            const Node &left = nodes[k], &right = nodes[k + 1];
            const qint64 fade = edits.fadeFrames(left.last, rate);
            const QString joined = "j" + QString::number(++joins);
            if (fade > 0)
                parts << QStringLiteral("[%1][%2]acrossfade=ns=%3:c1=tri:c2=tri[%4]").arg(left.label, right.label).arg(2 * fade).arg(joined);
            else
                parts << QStringLiteral("[%1][%2]concat=n=2:v=0:a=1[%3]").arg(left.label, right.label, joined);
            next.append({joined, left.first, right.last});
        }
        if (nodes.size() % 2)
            next.append(nodes.last());
        nodes = next;
    }
    const QString previous = nodes.first().label;
    if (!tail.isEmpty()) {
        parts << QStringLiteral("[%1]%2[out]").arg(previous, tail);
        return parts.join(';');
    }
    // The last label is only ever written, never read: it becomes [out].
    return parts.join(';').replace('[' + previous + ']', "[out]");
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

QString runExport(const ExportRequest &job, const std::function<void(double)> &progress, const std::atomic<bool> *cancel,
                  QString *error) {
    auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return QString();
    };
    if (job.edits.length() <= 0)
        return fail(Export::tr("Nothing is left to export."));
    if (encoderArgs(job.format).isEmpty())
        return fail(Export::tr("Tape exports WAV, FLAC, MP3, Opus or M4A, not \"%1\".").arg(job.format));
    if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
        return fail(Export::tr("Tape needs ffmpeg to export. Install it with: omarchy-pkg-add ffmpeg"));

    const double seconds = double(job.edits.length()) / job.rate;
    // Clean voice takes two passes over the edit (measure, then render) after
    // a quick one for the noise floor; each reports its share of the bar.
    const int passes = job.edits.clean ? 2 : 1;
    int pass = 0;
    auto report = [&](double at) {
        if (progress && seconds > 0)
            progress(std::clamp((pass + at / seconds) / passes, 0.0, 1.0));
    };
    auto why = [](const QByteArray &errors) {
        const QString last = QString::fromUtf8(errors).trimmed().section('\n', -1);
        return Export::tr("ffmpeg could not export: %1").arg(last.isEmpty() ? Export::tr("it stopped without saying why") : last);
    };

    // The graph goes to ffmpeg as a file: a long edit list is too long for one argument.
    QTemporaryFile script(QDir::tempPath() + "/tape-graph-XXXXXX.txt");
    auto run = [&](const QString &tail, const QStringList &output, QByteArray *errors) {
        if ((!script.isOpen() && !script.open()) || !script.resize(0) || !script.seek(0)
            || script.write(filterGraph(job.edits, job.rate, tail).toUtf8()) < 0 || !script.flush())
            return -3;
        return runFfmpeg(QStringList{"-i", job.input, "-/filter_complex", script.fileName(), "-map", "[out]", "-vn"} + output,
                         errors, report, cancel);
    };

    QString tail;
    QByteArray errors;
    if (job.edits.clean) {
        const QString chain = cleanChain(noiseFloorDb(fileInput(job.input), cancel));
        const QString target = QStringLiteral("I=%1:TP=-1.5:LRA=11").arg(job.loudness, 0, 'f', 1);
        const int code = run(chain + ",loudnorm=" + target + ":print_format=json", {"-f", "null", "-"}, &errors);
        if (cancel && *cancel)
            return fail(Export::tr("The export was stopped."));
        const QJsonObject measured = loudnormJson(errors);
        if (code != 0 || measured.isEmpty())
            return fail(why(errors));
        ++pass;
        // The measured values go into the next graph, so only finite numbers
        // written by Tape itself are accepted.
        QStringList values;
        for (const char *key : {"input_i", "input_tp", "input_lra", "input_thresh", "target_offset"}) {
            bool ok = false;
            const double value = measured[key].toString().toDouble(&ok);
            if (!ok || !std::isfinite(value))
                return fail(Export::tr("Tape could not measure the loudness of this recording."));
            values << QString::number(value, 'f', 2);
        }
        tail = QStringLiteral("%1,loudnorm=%2:measured_I=%3:measured_TP=%4:measured_LRA=%5:measured_thresh=%6:offset=%7:"
                              "linear=true,aresample=%8")
                   .arg(chain, target, values[0], values[1], values[2], values[3], values[4])
                   .arg(job.rate);
    }

    const QFileInfo info(job.target);
    const QString temp = info.dir().filePath(QStringLiteral(".%1.tape-%2.part")
                                                 .arg(info.fileName())
                                                 .arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0')));
    const int code = run(tail, encoderArgs(job.format) << "-n" << temp, &errors);
    if (code != 0) {
        QFile::remove(temp);
        if (cancel && *cancel)
            return fail(Export::tr("The export was stopped."));
        return fail(code == -2 ? Export::tr("Tape needs ffmpeg to export. Install it with: omarchy-pkg-add ffmpeg")
                               : why(errors));
    }
    QString target = job.target;
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (placeWithoutOverwrite(temp, target)) {
            if (progress)
                progress(1.0);
            return target;
        }
        if (!job.countUp || !QFileInfo::exists(target))
            break;
        target = exportPath(job.input, job.format);
    }
    QFile::remove(temp);
    return fail(QFileInfo::exists(target) ? Export::tr("%1 already exists, and Tape never overwrites a file.").arg(target)
                                          : Export::tr("Could not move the export into place as %1.").arg(target));
}

Export::Export(QObject *parent) : QObject(parent) {}

Export::~Export() {
    if (m_thread) {
        m_cancel = true;
        m_thread->wait();
    }
}

bool Export::running() const {
    return m_thread != nullptr;
}

void Export::start(const QString &input, const EditList &edits, int rate, const QString &format, const QString &target,
                   bool countUp, double loudness) {
    if (m_thread)
        return;
    m_cancel = false;
    m_locker = std::make_unique<QEventLoopLocker>();
    const ExportRequest job{input, edits, rate, format, target, countUp, loudness};
    m_thread.reset(QThread::create([this, job] {
        QString error;
        const QString path = runExport(job, [this](double f) {
            QMetaObject::invokeMethod(this, [this, f] { emit progress(f); }, Qt::QueuedConnection);
        }, &m_cancel, &error);
        QMetaObject::invokeMethod(this, [this, path, error] {
            m_thread->wait();
            m_thread.reset();
            auto locker = std::move(m_locker);
            if (path.isEmpty())
                emit failed(error);
            else
                emit finished(path);
        }, Qt::QueuedConnection);
    }));
    m_thread->start();
}
