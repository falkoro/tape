#include "ffmpeg.h"

#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

QStringList fileInput(const QString &path) {
    return {"-i", path};
}

QStringList cacheInput(const QString &path, int rate, int channels) {
    return {"-f", "f32le", "-ar", QString::number(rate), "-ac", QString::number(channels), "-i", path};
}

int runFfmpeg(const QStringList &args, QByteArray *errors, const std::function<void(double)> &seconds,
              const std::atomic<bool> *cancel) {
    QProcess ffmpeg;
    QStringList all{"-nostdin", "-hide_banner", "-nostats"};
    if (seconds)
        all << "-progress" << "pipe:1";
    ffmpeg.start("ffmpeg", all + args);
    if (!ffmpeg.waitForStarted())
        return -2;
    QByteArray err, out;
    // Short waits, so a cancel is noticed quickly even when ffmpeg is stuck.
    while (!ffmpeg.waitForFinished(100)) {
        if (cancel && *cancel) {
            ffmpeg.kill();
            ffmpeg.waitForFinished();
            return -1;
        }
        err += ffmpeg.readAllStandardError();
        out += ffmpeg.readAllStandardOutput();
        if (seconds) {
            qsizetype line;
            while ((line = out.indexOf('\n')) >= 0) {
                const QByteArray text = out.left(line).trimmed();
                out.remove(0, line + 1);
                if (text.startsWith("out_time_us="))
                    seconds(text.mid(12).toDouble() / 1e6);
            }
        }
    }
    err += ffmpeg.readAllStandardError();
    if (errors)
        *errors = err;
    return ffmpeg.exitStatus() == QProcess::NormalExit ? ffmpeg.exitCode() : -1;
}

double noiseFloorDb(const QStringList &input, const std::atomic<bool> *cancel) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", QStringList{"-nostdin", "-hide_banner", "-loglevel", "error"} + input
                               + QStringList{"-map", "0:a:0", "-af",
                                             "asetnsamples=n=2400,astats=metadata=1:reset=1:measure_overall=RMS_level:"
                                             "measure_perchannel=none,ametadata=print:key=lavfi.astats.Overall.RMS_level:"
                                             "file=/dev/stdout",
                                             "-f", "null", "-"});
    QByteArray out;
    if (ffmpeg.waitForStarted()) {
        while (!ffmpeg.waitForFinished(100)) {
            if (cancel && *cancel) {
                ffmpeg.kill();
                ffmpeg.waitForFinished();
                return -60;
            }
        }
    }
    out = ffmpeg.readAllStandardOutput();
    QVector<double> levels;
    static const QRegularExpression level("RMS_level=(-?[0-9.]+|-inf)");
    for (auto it = level.globalMatch(QString::fromUtf8(out)); it.hasNext();) {
        const QString value = it.next().captured(1);
        levels << (value == "-inf" ? -120.0 : value.toDouble());
    }
    if (levels.isEmpty())
        return -60;
    std::sort(levels.begin(), levels.end());
    return std::clamp(levels[levels.size() / 10], -90.0, -20.0);
}

QString cleanChain(double noiseFloor) {
    // afftdn's noise floor setting only goes from -80 to -20 dB.
    return QStringLiteral("afftdn=nr=24:nf=%1,highpass=f=80").arg(std::clamp(noiseFloor, -80.0, -20.0), 0, 'f', 1);
}

QJsonObject loudnormJson(const QByteArray &errors) {
    // Only the block loudnorm itself printed, never text from the input's tags.
    const qsizetype from = errors.lastIndexOf("[Parsed_loudnorm");
    if (from < 0)
        return {};
    const qsizetype open = errors.indexOf('{', from), close = errors.indexOf('}', open);
    return open >= 0 && close > open ? QJsonDocument::fromJson(errors.mid(open, close - open + 1)).object() : QJsonObject();
}

QVector<Pause> detectPauses(const QStringList &input, double longerThan, const std::atomic<bool> *cancel, QString *error) {
    const double floor = noiseFloorDb(input, cancel);
    const double threshold = std::clamp(floor + 12, -70.0, -20.0);
    QByteArray errors;
    const int code = runFfmpeg(input + QStringList{"-map", "0:a:0", "-af",
                                                   QStringLiteral("silencedetect=noise=%1dB:d=%2")
                                                       .arg(threshold, 0, 'f', 1)
                                                       .arg(longerThan, 0, 'f', 3),
                                                   "-f", "null", "-"},
                               &errors, {}, cancel);
    QVector<Pause> pauses;
    if (code != 0) {
        if (error)
            *error = QString::fromUtf8(errors).trimmed().section('\n', -1);
        return pauses;
    }
    static const QRegularExpression mark("silence_(start|end): (-?[0-9.e+-]+)");
    for (auto it = mark.globalMatch(QString::fromUtf8(errors)); it.hasNext();) {
        const auto m = it.next();
        if (m.captured(1) == "start")
            pauses.append({std::max(0.0, m.captured(2).toDouble()), -1});
        else if (!pauses.isEmpty() && pauses.last().end < 0)
            pauses.last().end = m.captured(2).toDouble();
    }
    // A pause running to the end of the file has no end line, and isn't one to shorten.
    if (!pauses.isEmpty() && pauses.last().end < 0)
        pauses.removeLast();
    return pauses;
}
