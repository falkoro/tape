#include "cli.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <cmath>
#include <cstdio>

#include "editlist.h"
#include "exporter.h"
#include "media.h"

namespace {

const char *usage =
    "Usage:\n"
    "  tape [open] [file]                          Open the window\n"
    "  tape info <file> [--json]                   Duration, rate, channels, loudness and peak\n"
    "  tape export <in> --edits <edits.json> -o <out> [--json]\n"
    "                                              Apply an edit list; the format follows <out>'s\n"
    "                                              extension (wav, flac, mp3, opus, m4a)\n"
    "  tape --help | --version\n";

void out(const QString &text) {
    fputs(qPrintable(text + '\n'), stdout);
}

int fail(const QString &message) {
    fputs(qPrintable("tape: " + message + '\n'), stderr);
    return 1;
}

QString option(const QStringList &args, const QString &name) {
    const qsizetype at = args.indexOf(name);
    return at >= 0 && at + 1 < args.size() ? args[at + 1] : QString();
}

QJsonValue number(const QJsonObject &json, const char *key) {
    bool ok = false;
    const double value = json.value(key).toString().toDouble(&ok);
    return ok && std::isfinite(value) ? QJsonValue(value) : QJsonValue();
}

int info(const QStringList &args) {
    if (args.size() < 2)
        return fail("info needs a file.");
    const QString file = args[1];
    const Probe p = probe(file);
    if (!p.error.isEmpty())
        return fail(p.error);

    // loudnorm's measuring pass reports integrated loudness and true peak.
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-hide_banner", "-nostats", "-i", file, "-map", "0:a:0",
                            "-af", "loudnorm=print_format=json", "-f", "null", "-"});
    ffmpeg.waitForFinished(-1);
    const QByteArray log = ffmpeg.readAllStandardError();
    const qsizetype open = log.lastIndexOf('{'), close = log.lastIndexOf('}');
    const QJsonObject loud = open >= 0 && close > open ? QJsonDocument::fromJson(log.mid(open, close - open + 1)).object() : QJsonObject();
    if (ffmpeg.exitCode() != 0 || loud.isEmpty())
        return fail(QString("ffmpeg could not measure “%1”.").arg(QFileInfo(file).fileName()));

    const QJsonObject result{{"file", QFileInfo(file).absoluteFilePath()},
                             {"duration", p.seconds},
                             {"rate", p.rate},
                             {"channels", p.channels},
                             {"loudness_lufs", number(loud, "input_i")},
                             {"true_peak_dbtp", number(loud, "input_tp")}};
    if (args.contains("--json")) {
        out(QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
    } else {
        out(QString("%1\n  duration  %2 s\n  rate      %3 Hz\n  channels  %4\n  loudness  %5 LUFS\n  peak      %6 dBTP")
                .arg(result["file"].toString())
                .arg(p.seconds, 0, 'f', 2)
                .arg(p.rate)
                .arg(p.channels)
                .arg(result["loudness_lufs"].isNull() ? "-inf" : QString::number(result["loudness_lufs"].toDouble(), 'f', 1))
                .arg(result["true_peak_dbtp"].isNull() ? "-inf" : QString::number(result["true_peak_dbtp"].toDouble(), 'f', 1)));
    }
    return 0;
}

int exportCommand(const QStringList &args) {
    const QString input = args.value(1), editsPath = option(args, "--edits"), output = option(args, "-o");
    if (input.isEmpty() || input.startsWith('-') || editsPath.isEmpty() || output.isEmpty())
        return fail("export needs <in>, --edits <edits.json> and -o <out>.");
    const QString format = formatForPath(output);
    if (format.isEmpty())
        return fail("The output must end in .wav, .flac, .mp3, .opus or .m4a.");
    if (QFileInfo::exists(output))
        return fail(QString("%1 already exists, and Tape never overwrites a file.").arg(output));
    const Probe p = probe(input);
    if (!p.error.isEmpty())
        return fail(p.error);

    QFile file(editsPath);
    if (!file.open(QIODevice::ReadOnly))
        return fail(QString("Can't read %1.").arg(editsPath));
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!doc.isObject())
        return fail(QString("%1 isn't a JSON edit list: %2").arg(editsPath, parseError.errorString()));
    QString error;
    const auto edits = EditList::fromJson(doc.object(), p.rate, qint64(std::ceil(p.seconds * p.rate)), &error);
    if (!edits)
        return fail(error);

    Export job;
    QEventLoop loop;
    QString result;
    bool ok = false;
    QObject::connect(&job, &Export::finished, &loop, [&](const QString &path) { result = path, ok = true, loop.quit(); });
    QObject::connect(&job, &Export::failed, &loop, [&](const QString &message) { result = message, loop.quit(); });
    job.start(input, *edits, p.rate, format, QFileInfo(output).absoluteFilePath(), false);
    if (job.running())
        loop.exec();
    if (!ok)
        return fail(result);

    const double seconds = double(edits->length()) / p.rate;
    if (args.contains("--json"))
        out(QString::fromUtf8(QJsonDocument(QJsonObject{{"output", result}, {"duration", seconds}}).toJson(QJsonDocument::Compact)));
    else
        out(QString("Exported %1 (%2 s)").arg(result).arg(seconds, 0, 'f', 2));
    return 0;
}

} // namespace

bool isCommand(const QStringList &args) {
    static const QStringList commands{"info", "export", "--help", "-h", "help", "--version", "-v"};
    if (args.isEmpty())
        return false;
    // Anything that isn't `open` or a file to open is answered offscreen,
    // unknown words included, so a typo prints the usage instead of a window.
    return commands.contains(args.first()) || (args.first() != "open" && !QFileInfo::exists(args.first()));
}

int runCli(const QStringList &args) {
    const QString command = args.value(0);
    if (command == "info")
        return info(args);
    if (command == "export")
        return exportCommand(args);
    if (command == "--version" || command == "-v") {
        out("tape " + QCoreApplication::applicationVersion());
        return 0;
    }
    if (command == "--help" || command == "-h" || command == "help") {
        fputs(usage, stdout);
        return 0;
    }
    fputs(usage, stderr);
    return fail(QString("unknown command or missing file: %1").arg(command));
}

QString fileToOpen(const QStringList &args) {
    if (args.value(0) == "open")
        return args.value(1);
    return args.value(0);
}
