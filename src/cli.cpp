#include "cli.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <cmath>
#include <cstdio>

#include "editlist.h"
#include "exporter.h"
#include "ffmpeg.h"
#include <QRegularExpression>
#include "media.h"

namespace {

const char *usage =
    "Usage:\n"
    "  tape [open] [file]                          Open the window\n"
    "  tape info <file> [--json]                   Duration, rate, channels, loudness and peak\n"
    "  tape clean <in> -o <out> [--loudness -16] [--json]\n"
    "                                              Clean voice on the whole file: noise reduction,\n"
    "                                              low cut, loudness (true peak under -1.5 dBTP)\n"
    "  tape pauses <in> [--longer-than 1.0] [--json]\n"
    "                                              List the pauses longer than this many seconds\n"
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

// The exact number of frames ffmpeg decodes, which a VBR file's stated duration can miss.
qint64 decodedFrames(const QString &file) {
    QByteArray errors;
    if (runFfmpeg({"-i", file, "-map", "0:a:0", "-af", "astats=measure_perchannel=none:measure_overall=Number_of_samples",
                   "-f", "null", "-"},
                  &errors) != 0)
        return 0;
    static const QRegularExpression count("Number of samples: ([0-9]+)");
    const auto m = count.match(QString::fromUtf8(errors));
    return m.hasMatch() ? m.captured(1).toLongLong() : 0;
}

// Runs the export, printing where it went; `seconds` is its length.
int writeExport(const ExportRequest &job, const QStringList &args) {
    QString error;
    const QString result = runExport(job, {}, nullptr, &error);
    if (result.isEmpty())
        return fail(error);
    const double seconds = probe(result).seconds;
    if (args.contains("--json"))
        out(QString::fromUtf8(QJsonDocument(QJsonObject{{"output", result}, {"duration", seconds}}).toJson(QJsonDocument::Compact)));
    else
        out(QString("Exported %1 (%2 s)").arg(result).arg(seconds, 0, 'f', 2));
    return 0;
}

// Checks <in> and -o <out>, and fills in the request's input, rate, format and target.
int prepare(const QStringList &args, const char *command, ExportRequest *job, Probe *p) {
    const QString input = args.value(1), output = option(args, "-o");
    if (input.isEmpty() || input.startsWith('-') || output.isEmpty())
        return fail(QString("%1 needs <in> and -o <out>.").arg(command));
    job->format = formatForPath(output);
    if (job->format.isEmpty())
        return fail("The output must end in .wav, .flac, .mp3, .opus or .m4a.");
    if (QFileInfo::exists(output))
        return fail(QString("%1 already exists, and Tape never overwrites a file.").arg(output));
    *p = probe(input);
    if (!p->error.isEmpty())
        return fail(p->error);
    job->input = input;
    job->rate = p->rate;
    job->target = QFileInfo(output).absoluteFilePath();
    return 0;
}

int exportCommand(const QStringList &args) {
    const QString editsPath = option(args, "--edits");
    if (editsPath.isEmpty())
        return fail("export needs <in>, --edits <edits.json> and -o <out>.");
    ExportRequest job;
    Probe p;
    if (const int code = prepare(args, "export", &job, &p))
        return code;

    QFile file(editsPath);
    if (!file.open(QIODevice::ReadOnly))
        return fail(QString("Can't read %1.").arg(editsPath));
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!doc.isObject())
        return fail(QString("%1 isn't a JSON edit list: %2").arg(editsPath, parseError.errorString()));
    QString error;
    auto edits = EditList::fromJson(doc.object(), p.rate, qint64(std::ceil(p.seconds * p.rate)), &error);
    // The stated duration can fall short of what decodes; then count the frames.
    if (!edits)
        edits = EditList::fromJson(doc.object(), p.rate, decodedFrames(job.input), &error);
    if (!edits)
        return fail(error);
    job.edits = *edits;
    return writeExport(job, args);
}

int cleanCommand(const QStringList &args) {
    ExportRequest job;
    Probe p;
    if (const int code = prepare(args, "clean", &job, &p))
        return code;
    if (const QString loudness = option(args, "--loudness"); !loudness.isEmpty()) {
        bool ok = false;
        job.loudness = loudness.toDouble(&ok);
        if (!ok || job.loudness < -70 || job.loudness > -5)
            return fail("--loudness takes LUFS between -70 and -5, like -16.");
    }
    job.edits = EditList::whole(decodedFrames(job.input));
    job.edits.clean = true;
    return writeExport(job, args);
}

int pausesCommand(const QStringList &args) {
    const QString input = args.value(1);
    if (input.isEmpty() || input.startsWith('-'))
        return fail("pauses needs a file.");
    double longerThan = 1.0;
    if (const QString value = option(args, "--longer-than"); !value.isEmpty()) {
        bool ok = false;
        longerThan = value.toDouble(&ok);
        if (!ok || longerThan <= 0)
            return fail("--longer-than takes seconds, like 1.0.");
    }
    const Probe p = probe(input);
    if (!p.error.isEmpty())
        return fail(p.error);
    QString error;
    const QVector<Pause> pauses = detectPauses(fileInput(input), longerThan, nullptr, &error);
    if (!error.isEmpty())
        return fail(QString("ffmpeg could not read “%1”: %2").arg(QFileInfo(input).fileName(), error));
    QJsonArray list;
    for (const Pause &pause : pauses)
        list.append(QJsonObject{{"start", pause.start}, {"end", pause.end}, {"length", pause.end - pause.start}});
    if (args.contains("--json")) {
        out(QString::fromUtf8(QJsonDocument(QJsonObject{{"file", QFileInfo(input).absoluteFilePath()},
                                                        {"longer_than", longerThan},
                                                        {"pauses", list}})
                                  .toJson(QJsonDocument::Compact)));
    } else {
        out(QString("%1 pauses longer than %2 s in %3").arg(pauses.size()).arg(longerThan).arg(QFileInfo(input).fileName()));
        for (const Pause &pause : pauses)
            out(QString("  %1 – %2  (%3 s)").arg(pause.start, 8, 'f', 2).arg(pause.end, 8, 'f', 2).arg(pause.end - pause.start, 0, 'f', 2));
    }
    return 0;
}

} // namespace

bool isCommand(const QStringList &args) {
    static const QStringList commands{"info", "export", "clean", "pauses", "--help", "-h", "help", "--version", "-v"};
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
    if (command == "clean")
        return cleanCommand(args);
    if (command == "pauses")
        return pausesCommand(args);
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
