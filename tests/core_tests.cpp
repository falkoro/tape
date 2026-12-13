// The engine without a window: the edit list and undo, the playback reader
// (checked on its samples), the export graph and files, and decoding.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>
#include <random>
#include <cmath>

#include "editlist.h"
#include "editreader.h"
#include "exporter.h"
#include "ffmpeg.h"
#include "media.h"
#include "pauses.h"

namespace {

// Test audio is always generated: ffmpeg's lavfi sources, never recordings.
bool generate(const QString &path, const QString &lavfi, const QStringList &extra = {}) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", QStringList{"-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", lavfi} + extra + QStringList{path});
    return ffmpeg.waitForFinished(30000) && ffmpeg.exitCode() == 0;
}

// The file's first audio stream, as interleaved float samples.
QVector<float> decode(const QString &path) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-loglevel", "error", "-i", path, "-map", "0:a:0", "-f", "f32le", "-"});
    ffmpeg.waitForFinished(30000);
    const QByteArray bytes = ffmpeg.readAllStandardOutput();
    QVector<float> samples(bytes.size() / 4);
    memcpy(samples.data(), bytes.constData(), samples.size() * 4);
    return samples;
}

double probeSeconds(const QString &path) {
    QProcess ffprobe;
    ffprobe.start("ffprobe", {"-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", path});
    ffprobe.waitForFinished(30000);
    return ffprobe.readAllStandardOutput().trimmed().toDouble();
}

QVector<float> readAll(EditReader &reader, qint64 chunk) {
    QVector<float> out;
    QVector<float> buffer(chunk * reader.channels());
    while (qint64 n = reader.read(buffer.data(), chunk))
        out += buffer.mid(0, n * reader.channels());
    return out;
}

bool exportAndWait(Export &job, const QString &input, const EditList &edits, int rate, const QString &format,
                   const QString &target, bool countUp, QString *result) {
    bool ok = false;
    QEventLoop loop;
    QObject::connect(&job, &Export::finished, &loop, [&](const QString &path) { *result = path; ok = true; loop.quit(); });
    QObject::connect(&job, &Export::failed, &loop, [&](const QString &message) { *result = message; loop.quit(); });
    job.start(input, edits, rate, format, target, countUp);
    if (job.running())
        loop.exec();
    return ok;
}

// Voice-like test audio: a 140 Hz buzz with harmonics in syllable-like bursts,
// with pauses where gate(t) is false, and a steady white noise floor under it.
const char *speechLike =
    "aevalsrc='(0.35*sin(2*PI*(140+20*sin(2*PI*0.7*t))*t)+0.2*sin(4*PI*(140+20*sin(2*PI*0.7*t))*t)"
    "+0.1*sin(6*PI*150*t))*pow(max(0,sin(2*PI*3.1*t)),2)*gt(sin(2*PI*0.23*t)+0.3*sin(2*PI*0.71*t),-0.4)'"
    ":s=48000:d=30";
bool speaking(double t) {
    return std::sin(2 * M_PI * 0.23 * t) + 0.3 * std::sin(2 * M_PI * 0.71 * t) > -0.4;
}
bool generateNoisySpeech(const QString &path) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", speechLike, "-f", "lavfi", "-i",
                            "anoisesrc=c=white:a=0.01:d=30:r=48000:seed=7", "-filter_complex",
                            "[0][1]amix=inputs=2:normalize=0", "-ac", "1", path});
    return ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0;
}
// The hiss tests' voice: pauses here, and a 0.6 s gap at 13.0–13.6 too short to count.
const QVector<Pause> hissPauses{{2.5, 4.0}, {7.0, 9.2}, {11.0, 12.3}};
bool hissTalking(double t) {
    for (const Pause &p : hissPauses)
        if (t >= p.start && t < p.end)
            return false;
    return !(t >= 13.0 && t < 13.6);
}
// 15 s of a speech-like voice at 48 kHz over white or pink noise at exactly noiseDb RMS.
QVector<float> voiceInNoise(const char *colour, double noiseDb, int seed) {
    const int rate = 48000;
    const qint64 frames = 15 * rate;
    std::mt19937 random(seed);
    std::normal_distribution<double> gauss;
    QVector<double> noise(frames);
    double b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0, energy = 0;
    for (qint64 i = 0; i < frames; ++i) {
        const double w = gauss(random);
        if (QByteArray(colour) == "pink") { // Paul Kellet's pink filter
            b0 = 0.99886 * b0 + w * 0.0555179; b1 = 0.99332 * b1 + w * 0.0750759;
            b2 = 0.96900 * b2 + w * 0.1538520; b3 = 0.86650 * b3 + w * 0.3104856;
            b4 = 0.55000 * b4 + w * 0.5329522; b5 = -0.7616 * b5 - w * 0.0168980;
            noise[i] = b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362;
            b6 = w * 0.115926;
        } else {
            noise[i] = w;
        }
        energy += noise[i] * noise[i];
    }
    const double scale = std::pow(10, noiseDb / 20) / std::sqrt(energy / frames);
    QVector<float> mono(frames);
    for (qint64 i = 0; i < frames; ++i) {
        const double t = double(i) / rate, f = 140 + 20 * std::sin(2 * M_PI * 0.7 * t);
        const double voice = hissTalking(t) ? 0.3 * (0.3 + 0.7 * std::pow(std::sin(M_PI * 3.1 * t), 2))
                                                  * (0.6 * std::sin(2 * M_PI * f * t) + 0.3 * std::sin(4 * M_PI * f * t)
                                                     + 0.1 * std::sin(6 * M_PI * 150 * t))
                                            : 0.0;
        mono[i] = float(voice + noise[i] * scale);
    }
    return mono;
}
bool writeWav(const QVector<float> &mono, const QString &wav) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-loglevel", "error", "-y", "-f", "f32le", "-ar", "48000", "-ac", "1",
                            "-i", "-", "-c:a", "pcm_f32le", wav});
    ffmpeg.write(reinterpret_cast<const char *>(mono.constData()), mono.size() * 4);
    ffmpeg.closeWriteChannel();
    return ffmpeg.waitForFinished(30000) && ffmpeg.exitCode() == 0;
}
// Mean power (dB) over the given stretches of a 48 kHz mono signal.
double powerDb(const QVector<float> &mono, const QVector<Pause> &spans) {
    double energy = 0;
    qint64 n = 0;
    for (const Pause &s : spans)
        for (qint64 i = qint64(s.start * 48000); i < qint64(s.end * 48000) && i < mono.size(); ++i, ++n)
            energy += double(mono[i]) * mono[i];
    return 10 * std::log10(energy / std::max<qint64>(n, 1) + 1e-24);
}
// Mean level (dB) of the 100 ms windows lying wholly in pauses, or wholly in speech.
double level(const float *mono, qint64 frames, bool inSpeech) {
    double sum = 0;
    int windows = 0;
    for (qint64 at = 48000; at + 4800 <= frames; at += 4800) {
        bool whole = true;
        for (int d = -20; d <= 30 && whole; d += 5)
            whole = speaking(at / 48000.0 + d / 100.0) == inSpeech;
        if (!whole)
            continue;
        double energy = 0;
        for (qint64 i = at; i < at + 4800; ++i)
            energy += double(mono[i]) * mono[i];
        sum += 10 * std::log10(energy / 4800 + 1e-24);
        ++windows;
    }
    return windows ? sum / windows : 0;
}
// Integrated loudness (LUFS) and true peak (dBTP) of a file, from loudnorm's measuring pass.
QPair<double, double> loudness(const QString &path) {
    QByteArray errors;
    runFfmpeg({"-i", path, "-af", "loudnorm=print_format=json", "-f", "null", "-"}, &errors);
    const QJsonObject json = loudnormJson(errors);
    return {json["input_i"].toString().toDouble(), json["input_tp"].toString().toDouble()};
}

} // namespace

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    // The edit list and undo.

    void cutMiddle() {
        EditList list = EditList::whole(10000);
        list.cut(2000, 3000);
        QCOMPARE(list.length(), 9000);
        QCOMPARE(list.stretches.size(), 2);
        QCOMPARE(list.stretches[0], (Stretch{0, 2000}));
        QCOMPARE(list.stretches[1], (Stretch{3000, 10000}));
        QCOMPARE(list.joins(), QVector<qint64>{2000});
        // A second cut is in output frames: what is heard after the first.
        list.cut(1500, 2500);
        QCOMPARE(list.stretches[0], (Stretch{0, 1500}));
        QCOMPARE(list.stretches[1], (Stretch{3500, 10000}));
    }

    void cutAll() {
        EditList list = EditList::whole(10000);
        list.cut(0, 10000);
        QCOMPARE(list.length(), 0);
        QVERIFY(list.stretches.isEmpty());
        QCOMPARE(list.toSource(0), 0);
    }

    void trimKeepsSelection() {
        EditList list = EditList::whole(10000);
        list.cut(1000, 2000);
        list.trim(500, 4000);
        QCOMPARE(list.length(), 3500);
        QCOMPARE(list.stretches[0], (Stretch{500, 1000}));
        QCOMPARE(list.stretches[1], (Stretch{2000, 5000}));
    }

    void silenceMutesRange() {
        EditList list = EditList::whole(10000);
        list.silence(100, 200);
        QCOMPARE(list.length(), 10000);
        QCOMPARE(list.stretches.size(), 3);
        QVERIFY(list.stretches[1].mute);
        QCOMPARE(list.stretches[1].gain(), 0.0f);
        // Louder silence is still silence.
        list.changeGain(0, 10000, 1);
        QCOMPARE(list.stretches[1].gain(), 0.0f);
    }

    void gainSplitsAndMerges() {
        EditList list = EditList::whole(10000);
        list.changeGain(100, 200, 1);
        QCOMPARE(list.stretches.size(), 3);
        QCOMPARE(list.stretches[1].gainDb, 1.0);
        QVERIFY(std::abs(list.stretches[1].gain() - 1.12202f) < 1e-4);
        list.changeGain(100, 200, -1);
        QCOMPARE(list, EditList::whole(10000));
    }

    void mapsBetweenOutputAndSource() {
        EditList list = EditList::whole(10000);
        list.cut(2000, 3000);
        QCOMPARE(list.toSource(2500), 3500);
        QCOMPARE(list.toOutput(3500), 2500);
        QCOMPARE(list.toOutput(2500), 2000); // a cut frame lands on the cut
    }

    void undoRedoSnapshots() {
        EditList list = EditList::whole(10000);
        History history;
        QVERIFY(!history.canUndo());
        history.push(list);
        list.cut(0, 1000);
        history.push(list);
        list.cut(0, 1000);
        QCOMPARE(list.length(), 8000);
        list = history.undo(list);
        list = history.undo(list);
        QCOMPARE(list, EditList::whole(10000));
        QVERIFY(!history.canUndo());
        list = history.redo(list);
        QCOMPARE(list.length(), 9000);
        // A new edit forgets what could be redone.
        history.push(list);
        list.silence(0, 10);
        QVERIFY(!history.canRedo());
    }

    void jsonRoundTrip() {
        EditList list = EditList::whole(48000);
        list.cut(4800, 9600);
        list.silence(0, 480);
        list.changeGain(20000, 30000, -3);
        const QJsonObject json = list.toJson(48000);
        QString error;
        const auto back = EditList::fromJson(QJsonDocument::fromJson(QJsonDocument(json).toJson()).object(), 48000, 48000, &error);
        QVERIFY2(back, qPrintable(error));
        QCOMPARE(*back, list);
    }

    void jsonRejectsOutOfRange() {
        QString error;
        const QJsonObject past{{"version", 1}, {"stretches", QJsonArray{QJsonObject{{"start", 0.5}, {"end", 2.0}}}}};
        QVERIFY(!EditList::fromJson(past, 48000, 48000, &error));
        QVERIFY(!error.isEmpty());
        const QJsonObject backwards{{"version", 1}, {"stretches", QJsonArray{QJsonObject{{"start", 0.5}, {"end", 0.6}},
                                                                             QJsonObject{{"start", 0.1}, {"end", 0.2}}}}};
        QVERIFY(!EditList::fromJson(backwards, 48000, 48000, &error));
        QVERIFY(!EditList::fromJson(QJsonObject{{"stretches", 3}}, 48000, 48000, &error));
    }

    // The playback reader, on its samples.

    void readerCountsFrames() {
        QVector<float> data(2 * 10000);
        for (int i = 0; i < data.size(); ++i)
            data[i] = float(std::sin(i * 0.01));
        EditList list = EditList::whole(10000);
        list.cut(2000, 3000);
        list.silence(5000, 5100);
        list.cut(7000, 7003);
        for (qint64 chunk : {1, 7, 4096}) {
            EditReader reader(data.constData(), 10000, 2, 48000);
            reader.setEdits(list);
            QCOMPARE(readAll(reader, chunk).size(), 2 * list.length());
        }
    }

    void readerCrossfadeOnDc() {
        // A constant signal crossfaded with itself stays constant: no dip
        // and no click at the cut.
        QVector<float> data(48000, 0.5f);
        EditList list = EditList::whole(48000);
        list.cut(10000, 20000);
        list.cut(15000, 16000);
        EditReader reader(data.constData(), 48000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> out = readAll(reader, 1000);
        QCOMPARE(out.size(), list.length());
        for (float s : out)
            QVERIFY(std::abs(s - 0.5f) < 1e-6);
    }

    void readerRampAtSilence() {
        const int rate = 48000, fade = rate / 200;
        QVector<float> data(rate, 1.0f);
        EditList list = EditList::whole(rate);
        list.silence(10000, 20000);
        EditReader reader(data.constData(), rate, 1, rate);
        reader.setEdits(list);
        const QVector<float> out = readAll(reader, 512);
        QCOMPARE(out.size(), rate);
        for (int i = 0; i < 10000 - fade; ++i)
            QCOMPARE(out[i], 1.0f);
        for (int i = 10000 - fade + 1; i < 10000 + fade; ++i)
            QVERIFY(out[i] < out[i - 1]); // falls smoothly to silence
        QVERIFY(out[10000 - fade] < 1.0f && out[10000 + fade - 1] > 0.0f);
        for (int i = 10000 + fade; i < 20000 - fade; ++i)
            QCOMPARE(out[i], 0.0f);
        for (int i = 20000 - fade + 1; i < 20000 + fade; ++i)
            QVERIFY(out[i] > out[i - 1]); // and rises out of it
        for (int i = 20000 + fade; i < rate; ++i)
            QCOMPARE(out[i], 1.0f);
    }

    void readerShortStretch() {
        // Four frames left between two cuts: the fades shrink to fit, and
        // nothing is read from outside the source.
        QVector<float> data(1000, 0.25f);
        EditList list = EditList::whole(1000);
        list.cut(500, 900);
        list.cut(504, 590);
        QCOMPARE(list.stretches[1].length(), 4);
        QCOMPARE(list.fadeFrames(0, 48000), 2);
        EditReader reader(data.constData(), 1000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> out = readAll(reader, 3);
        QCOMPARE(out.size(), list.length());
        for (float s : out)
            QVERIFY(std::abs(s - 0.25f) < 1e-6);
    }

    void readerGain() {
        QVector<float> data(1000, 0.1f);
        EditList list = EditList::whole(1000);
        list.changeGain(0, 1000, 6);
        EditReader reader(data.constData(), 1000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> out = readAll(reader, 100);
        QVERIFY(std::abs(out[500] - 0.1995f) < 1e-4);
    }

    void readerSeekAndEnd() {
        QVector<float> data(1000);
        for (int i = 0; i < 1000; ++i)
            data[i] = float(i);
        EditReader reader(data.constData(), 1000, 1, 48000);
        reader.seek(100);
        reader.setEnd(110);
        const QVector<float> out = readAll(reader, 64);
        QCOMPARE(out.size(), 10);
        QCOMPARE(out[0], 100.0f);
        QCOMPARE(reader.position(), 110);
        // A new edit list keeps the position inside it.
        reader.setEnd(-1);
        reader.seek(900);
        reader.setEdits([] { EditList l = EditList::whole(1000); l.cut(0, 500); return l; }());
        QCOMPARE(reader.position(), 500);
    }

    // The export.

    void graphSingleStretch() {
        QCOMPARE(filterGraph(EditList::whole(48000), 48000),
                 QString("[0:a:0]anull[c0];[c0]asegment=samples=48000[p0_0][p0_1];"
                         "[p0_0]asetpts=PTS-STARTPTS,volume=0.000000dB[out];[p0_1]anullsink"));
    }

    void graphCutHasCrossfade() {
        EditList list = EditList::whole(48000);
        list.cut(10000, 20000);
        list.silence(0, 1000);
        // Even stretches from copy 0, odd from copy 1, each piece widened by its crossfades.
        QCOMPARE(filterGraph(list, 48000),
                 QString("[0:a:0]asplit=2[c0][c1];"
                         "[c0]asegment=samples=1240|19760|48000[p0_0][p0_1][p0_2][p0_3];"
                         "[p0_0]asetpts=PTS-STARTPTS,volume=0[s0];[p0_1]anullsink;"
                         "[p0_2]asetpts=PTS-STARTPTS,volume=0.000000dB[s2];[p0_3]anullsink;"
                         "[c1]asegment=samples=760|10240[p1_0][p1_1][p1_2];"
                         "[p1_0]anullsink;[p1_1]asetpts=PTS-STARTPTS,volume=0.000000dB[s1];[p1_2]anullsink;"
                         "[s0][s1]acrossfade=ns=480:c1=tri:c2=tri[j1];"
                         "[j1][s2]acrossfade=ns=480:c1=tri:c2=tri[out]"));
    }

    void exportPathCountsUp() {
        QTemporaryDir dir;
        const QString source = dir.filePath("talk.m4a");
        QCOMPARE(exportPath(source, "wav"), dir.filePath("talk (edited).wav"));
        QVERIFY(QFile(dir.filePath("talk (edited).wav")).open(QIODevice::WriteOnly));
        QCOMPARE(exportPath(source, "wav"), dir.filePath("talk (edited 2).wav"));
        QVERIFY(QFile(dir.filePath("talk (edited 2).wav")).open(QIODevice::WriteOnly));
        QCOMPARE(exportPath(source, "wav"), dir.filePath("talk (edited 3).wav"));
        QCOMPARE(exportPath(source, "mp3"), dir.filePath("talk (edited).mp3"));
    }

    void placeRefusesExisting() {
        QTemporaryDir dir;
        QFile a(dir.filePath("a")), b(dir.filePath("b"));
        QVERIFY(a.open(QIODevice::WriteOnly) && a.write("new") == 3);
        QVERIFY(b.open(QIODevice::WriteOnly) && b.write("old") == 3);
        a.close(), b.close();
        QVERIFY(!placeWithoutOverwrite(a.fileName(), b.fileName()));
        QVERIFY(b.open(QIODevice::ReadOnly));
        QCOMPARE(b.readAll(), QByteArray("old"));
        QVERIFY(placeWithoutOverwrite(a.fileName(), dir.filePath("c")));
    }

    void exportMatchesReader() {
        QTemporaryDir dir;
        const QString source = dir.filePath("tone.wav");
        QVERIFY(generate(source, "sine=frequency=440:sample_rate=48000:duration=1", {"-c:a", "pcm_f32le"}));
        const QVector<float> input = decode(source);
        QCOMPARE(input.size(), 48000);

        EditList list = EditList::whole(48000);
        list.cut(14400, 24000);
        list.changeGain(30000, 36000, -6);
        QString result;
        Export job;
        QVERIFY2(exportAndWait(job, source, list, 48000, "wav", exportPath(source, "wav"), true, &result), qPrintable(result));
        QCOMPARE(result, dir.filePath("tone (edited).wav"));
        const QVector<float> exported = decode(result);
        QCOMPARE(exported.size(), list.length());

        EditReader reader(input.constData(), 48000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> played = readAll(reader, 4096);
        float worst = 0;
        for (int i = 0; i < played.size(); ++i)
            worst = std::max(worst, std::abs(played[i] - exported[i]));
        // 16-bit WAV, and ffmpeg's crossfade steps a half sample differently.
        QVERIFY2(worst < 0.01f, qPrintable(QString::number(worst)));
        // The source is untouched, and a second export counts up.
        QCOMPARE(decode(source), input);
        QVERIFY(exportAndWait(job, source, list, 48000, "wav", exportPath(source, "wav"), true, &result));
        QCOMPARE(result, dir.filePath("tone (edited 2).wav"));
        // No temp files are left behind.
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 3);
    }

    void exportAllFormats() {
        QTemporaryDir dir;
        const QString source = dir.filePath("voice.flac");
        QVERIFY(generate(source, "sine=frequency=220:sample_rate=44100:duration=3"));
        EditList list = EditList::whole(3 * 44100);
        list.cut(44100, 2 * 44100);
        Export job;
        for (const QString &format : exportFormats()) {
            QString result;
            QVERIFY2(exportAndWait(job, source, list, 44100, format, exportPath(source, format), true, &result), qPrintable(format + ": " + result));
            QVERIFY2(std::abs(probeSeconds(result) - 2.0) < 0.06, qPrintable(format + ": " + QString::number(probeSeconds(result))));
        }
    }

    void exportRefusesExistingTarget() {
        QTemporaryDir dir;
        const QString source = dir.filePath("tone.wav");
        QVERIFY(generate(source, "sine=duration=0.5"));
        QFile taken(dir.filePath("out.wav"));
        QVERIFY(taken.open(QIODevice::WriteOnly) && taken.write("keep") == 4);
        taken.close();
        Export job;
        QString result;
        QVERIFY(!exportAndWait(job, source, EditList::whole(22050), 44100, "wav", taken.fileName(), false, &result));
        QVERIFY(result.contains("never overwrites"));
        QVERIFY(taken.open(QIODevice::ReadOnly));
        QCOMPARE(taken.readAll(), QByteArray("keep"));
    }

    void exportEmptyListFails() {
        Export job;
        QString result;
        QVERIFY(!exportAndWait(job, "x.wav", EditList(), 48000, "wav", "/tmp/never.wav", false, &result));
        QVERIFY(result.contains("Nothing"));
    }
    // Decoding into the cache.

    // Fades.

    void fadeInFirstHalfOutSecond() {
        EditList list = EditList::whole(48000);
        QVERIFY(list.fadesIn(0, 12000));
        list.fade(0, 12000);
        QCOMPARE(list.stretches.size(), 2);
        QCOMPARE(list.stretches[0].fadeFrom, 0.0);
        QCOMPARE(list.stretches[0].fadeTo, 1.0);
        QVERIFY(!list.stretches[1].faded());
        QVERIFY(!list.fadesIn(36000, 48000));
        list.fade(36000, 48000);
        QCOMPARE(list.stretches.size(), 3);
        QCOMPARE(list.stretches[2].fadeFrom, 1.0);
        QCOMPARE(list.stretches[2].fadeTo, 0.0);
        // A cut inside a fade keeps both halves on the same line.
        list.cut(3000, 6000);
        QCOMPARE(list.stretches[0].fadeTo, 0.25);
        QCOMPARE(list.stretches[1].fadeFrom, 0.5);
        QCOMPARE(list.stretches[1].fadeTo, 1.0);
        // Fades and clean voice survive the JSON the window keeps.
        list.clean = true;
        QString error;
        const auto back = EditList::fromJson(list.toJson(48000), 48000, 48000, &error);
        QVERIFY2(back, qPrintable(error));
        QCOMPARE(*back, list);
    }

    void fadeSpanningACut() {
        EditList list = EditList::whole(48000);
        list.cut(10000, 20000); // output 0..38000, join at 10000
        list.fade(5000, 15000);  // in: 0 at 5000, 1 at 15000
        QCOMPARE(list.stretches.size(), 4);
        QCOMPARE(list.stretches[1].fadeFrom, 0.0);
        QCOMPARE(list.stretches[1].fadeTo, 0.5);
        QCOMPARE(list.stretches[2].fadeFrom, 0.5);
        QCOMPARE(list.stretches[2].fadeTo, 1.0);
    }

    void readerFadeOnDc() {
        QVector<float> dc(48000, 0.8f);
        EditList list = EditList::whole(48000);
        list.fade(0, 4800);
        EditReader reader(dc.constData(), 48000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> out = readAll(reader, 1000);
        QCOMPARE(out.size(), 48000);
        QCOMPARE(out[0], 0.0f);
        QVERIFY(std::abs(out[2400] - 0.4f) < 1e-3);
        QVERIFY(std::abs(out[4799] - 0.8f) < 1e-3);
        QCOMPARE(out[10000], 0.8f);
        for (int i = 1; i < 4800; ++i)
            QVERIFY(out[i] >= out[i - 1]);
    }

    void exportFadeMatchesReader() {
        QTemporaryDir dir;
        const QString source = dir.filePath("tone.wav");
        QVERIFY(generate(source, "sine=frequency=440:sample_rate=48000:duration=2", {"-c:a", "pcm_f32le"}));
        const QVector<float> input = decode(source);
        EditList list = EditList::whole(96000);
        list.fade(0, 24000);
        list.cut(30000, 40000);
        list.fade(70000, 86000);
        QString error;
        const QString result = runExport({source, list, 48000, "wav", dir.filePath("out.wav")}, {}, nullptr, &error);
        QVERIFY2(!result.isEmpty(), qPrintable(error));
        const QVector<float> exported = decode(result);
        QCOMPARE(exported.size(), list.length());
        EditReader reader(input.constData(), 96000, 1, 48000);
        reader.setEdits(list);
        const QVector<float> played = readAll(reader, 4096);
        float worst = 0;
        for (int i = 0; i < played.size(); ++i)
            worst = std::max(worst, std::abs(played[i] - exported[i]));
        QVERIFY2(worst < 0.01f, qPrintable(QString::number(worst)));
    }

    // 2,000 cuts: the graph is longer than one command-line argument may be.
    void exportLongEditList() {
        QTemporaryDir dir;
        const QString source = dir.filePath("long.wav");
        QVERIFY(generate(source, "sine=frequency=220:sample_rate=48000:duration=600"));
        EditList list;
        for (int i = 0; i < 2000; ++i)
            list.stretches.append({i * 14400, i * 14400 + 9600});
        QVERIFY(filterGraph(list, 48000).size() > 131072);
        QElapsedTimer timer;
        timer.start();
        QString error;
        const QString result = runExport({source, list, 48000, "wav", dir.filePath("out.wav")}, {}, nullptr, &error);
        QVERIFY2(!result.isEmpty(), qPrintable(error));
        qInfo("2,000 stretches (400 s of output) exported in %lld ms", timer.elapsed());
        QCOMPARE(decode(result).size(), list.length());
    }

    // Clean voice and pauses, on generated voice-like audio with noise.

    void cleanLowersTheNoiseFloor() {
        QTemporaryDir dir;
        const QString source = dir.filePath("noisy.wav");
        QVERIFY(generateNoisySpeech(source));
        Media media(dir.filePath("cache"));
        QSignalSpy ready(&media, &Media::ready), cleaned(&media, &Media::cleanReady), failed(&media, &Media::cleanFailed);
        media.open(source);
        QVERIFY(ready.wait(30000));
        media.startClean();
        QVERIFY(media.cleaning());
        QVERIFY2(cleaned.wait(60000), failed.isEmpty() ? "timeout" : qPrintable(failed.first().first().toString()));
        // The cleaned copy lines up with the raw one, frame for frame.
        QCOMPARE(QFileInfo(media.folder() + "/clean.f32").size(), media.frames() * 4);
        const double rawGap = level(media.data(), media.frames(), false), rawSpeech = level(media.data(), media.frames(), true);
        const double gap = level(media.cleanData(), media.frames(), false), speech = level(media.cleanData(), media.frames(), true);
        qInfo("raw: pauses %.1f dB, speech %.1f dB; clean: pauses %.1f dB, speech %.1f dB; noise %.1f dB further under the voice",
              rawGap, rawSpeech, gap, speech, (speech - gap) - (rawSpeech - rawGap));
        QVERIFY((speech - gap) - (rawSpeech - rawGap) >= 10);
        // Loudness brings the voice up, so the floor drops less in absolute terms, but still drops.
        QVERIFY(gap < rawGap - 3);
    }

    // The clean chain alone (no loudness step) on white and pink noise at
    // -50 dB RMS: the pauses drop at least 10 dB further than the voice, and
    // the voice itself moves 1 dB or less.
    void cleanDropsHissNotVoice() {
        QTemporaryDir dir;
        const QVector<Pause> gaps{{2.8, 3.7}, {7.3, 8.9}, {11.3, 12.0}}, talk{{0.3, 2.2}, {4.3, 6.7}, {9.5, 10.7}};
        for (const char *colour : {"white", "pink"}) {
            const QVector<float> raw = voiceInNoise(colour, -50, 3);
            const QString wav = dir.filePath(QString("%1.wav").arg(colour));
            QVERIFY(writeWav(raw, wav));
            const QString chain = cleanChain(noiseFloorDb(fileInput(wav)));
            QProcess ffmpeg;
            ffmpeg.start("ffmpeg", {"-nostdin", "-loglevel", "error", "-i", wav, "-af", chain, "-f", "f32le", "-c:a", "pcm_f32le", "-"});
            QVERIFY(ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0);
            const QByteArray out = ffmpeg.readAllStandardOutput();
            QVector<float> clean(out.size() / 4);
            memcpy(clean.data(), out.constData(), clean.size() * 4);
            const double voice = powerDb(clean, talk) - powerDb(raw, talk);
            const double relative = powerDb(raw, gaps) - powerDb(clean, gaps) + voice;
            qInfo("%s noise at -50 dB with %s: pauses %.1f -> %.1f dB, voice %+.2f dB, %.1f dB relative drop", colour,
                  qPrintable(chain), powerDb(raw, gaps), powerDb(clean, gaps), voice, relative);
            QVERIFY(std::abs(voice) <= 1);
            QVERIFY(relative >= 10);
        }
    }

    void cleanExportMeetsLoudness() {
        QTemporaryDir dir;
        const QString source = dir.filePath("noisy.wav");
        QVERIFY(generateNoisySpeech(source));
        EditList list = EditList::whole(30 * 48000);
        list.cut(48000, 96000);
        list.clean = true;
        QString error;
        QVector<double> steps;
        const QString result = runExport({source, list, 48000, "flac", dir.filePath("clean.flac")},
                                         [&](double f) { steps << f; }, nullptr, &error);
        QVERIFY2(!result.isEmpty(), qPrintable(error));
        QCOMPARE(probeSeconds(result), 29.0);
        const auto [lufs, peak] = loudness(result);
        qInfo("clean export: %.2f LUFS, true peak %.2f dBTP", lufs, peak);
        QVERIFY(std::abs(lufs + 16) <= 1);
        QVERIFY(peak <= -1.5);
        QVERIFY(!steps.isEmpty() && steps.last() == 1.0);
    }

    void pausesFoundOnGeneratedAudio() {
        QTemporaryDir dir;
        const QString source = dir.filePath("gaps.wav");
        // Tone 2 s, quiet 1.6 s, tone 2 s, quiet 0.6 s (too short), tone 2 s.
        QVERIFY(generate(source, "aevalsrc='0.4*sin(2*PI*220*t)*not(between(t,2,3.6))*not(between(t,5.6,6.2))+0.001*random(0)'"
                                 ":s=48000:d=8.2"));
        const QVector<Pause> pauses = pausesInFile(source, 48000, 1, 1.0, nullptr);
        QCOMPARE(pauses.size(), 1);
        QVERIFY(std::abs(pauses[0].start - 2.0) < 0.05);
        QVERIFY(std::abs(pauses[0].end - 3.6) < 0.05);
        QCOMPARE(pausesInFile(source, 48000, 1, 0.5, nullptr).size(), 2);
    }

    // Speech-like sound with three pauses over 1 s and a 0.6 s gap, under
    // white or pink noise at an exact RMS, ten seeds each. Every pause is
    // found with its edges within 50 ms, nothing else is, and the window's
    // finder (fed the samples) and `tape pauses` (decoding the file) agree.
    void pausesFoundUnderHiss() {
        QTemporaryDir dir;
        const int rate = 48000;
        const QVector<Pause> truth = hissPauses;
        const qint64 frames = qint64(15.0 * rate);
        int worst = 0;
        double worstEdge = 0;
        for (const char *colour : {"white", "pink"}) {
            for (double noiseDb : {-60.0, -50.0, -45.0}) {
                for (int seed = 1; seed <= 10; ++seed) {
                    const QVector<float> mono = voiceInNoise(colour, noiseDb, seed);
                    PauseFinder finder(rate, 1);
                    finder.add(mono.constData(), frames);
                    const QVector<Pause> found = finder.pauses(1.0);
                    const QString name = QString("%1 noise at %2 dB, seed %3").arg(colour).arg(noiseDb).arg(seed);
                    QString got;
                    for (const Pause &p : found)
                        got += QString(" %1–%2").arg(p.start, 0, 'f', 2).arg(p.end, 0, 'f', 2);
                    QVERIFY2(found.size() == truth.size(), qPrintable(name + ":" + got));
                    for (int k = 0; k < truth.size(); ++k) {
                        const double edge = std::max(std::abs(found[k].start - truth[k].start), std::abs(found[k].end - truth[k].end));
                        worstEdge = std::max(worstEdge, edge);
                        QVERIFY2(edge <= 0.05, qPrintable(name + ":" + got));
                    }
                    // The same file through ffmpeg, as `tape pauses` reads it.
                    if (seed <= 3) {
                        const QString wav = dir.filePath("noisy.wav");
                        QVERIFY(writeWav(mono, wav));
                        QString error;
                        const QVector<Pause> cli = pausesInFile(wav, rate, 1, 1.0, &error);
                        QVERIFY2(error.isEmpty(), qPrintable(error));
                        QCOMPARE(cli.size(), found.size());
                        for (int k = 0; k < cli.size(); ++k)
                            QVERIFY(cli[k].start == found[k].start && cli[k].end == found[k].end);
                    }
                    ++worst;
                }
            }
        }
        qInfo("%d noisy files: every pause found, edges at most %.0f ms off", worst, worstEdge * 1000);
    }

    // A file on a stalled disk: ffprobe hangs, and the window must not wait.
    void openNeverWaitsForASlowProbe() {
        QTemporaryDir dir;
        QFile fake(dir.filePath("ffprobe"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\nexec sleep 20\n");
        fake.close();
        fake.setPermissions(QFileDevice::ExeOwner | QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8() + ':' + path);
        const QString source = dir.filePath("tone.wav");
        QVERIFY(generate(source, "sine=d=1"));
        {
            Media media(dir.filePath("cache"));
            media.open(source);
            QTest::qWait(300); // ffprobe is running now
            QElapsedTimer timer;
            timer.start();
            media.open(source);
            media.close();
            QVERIFY2(timer.elapsed() < 50, qPrintable(QString::number(timer.elapsed())));
            timer.restart();
        }
        qputenv("PATH", path);
    }

    // A file that would decode to more than the disk holds is refused before
    // decoding, with the reason (ffprobe here claims it lasts 30 years).
    void openSaysWhenTheDiskIsShort() {
        QTemporaryDir dir;
        QFile fake(dir.filePath("ffprobe"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("#!/bin/sh\necho '{\"streams\":[{\"sample_rate\":\"48000\",\"channels\":2}],"
                   "\"format\":{\"duration\":\"1000000000\"}}'\n");
        fake.close();
        fake.setPermissions(QFileDevice::ExeOwner | QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8() + ':' + path);
        QVERIFY(generate(dir.filePath("tone.wav"), "sine=d=1"));
        Media media(dir.filePath("cache"));
        QSignalSpy failed(&media, &Media::failed);
        media.open(dir.filePath("tone.wav"));
        QVERIFY(failed.wait(10000));
        qputenv("PATH", path);
        QVERIFY2(failed.first().first().toString().startsWith("Not enough free disk space"),
                 qPrintable(failed.first().first().toString()));
        QVERIFY(!QFileInfo::exists(media.folder() + "/audio.f32"));
    }

    // The cache keeps the decoded copies of the last five files.
    void cacheKeepsTheLastFiveFiles() {
        QTemporaryDir dir;
        Media media(dir.filePath("cache"));
        for (int i = 0; i < 7; ++i) {
            const QString file = dir.filePath(QString("tone%1.wav").arg(i));
            QVERIFY(generate(file, QString("sine=frequency=%1:d=0.5").arg(200 + i * 50)));
            QSignalSpy ready(&media, &Media::ready);
            media.open(file);
            QVERIFY(ready.wait(10000));
            QTest::qWait(50); // a newer modification time for each
        }
        QCOMPARE(QDir(dir.filePath("cache")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), Media::KeepFiles);
    }

    void probeTone() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("a.wav"), "sine=sample_rate=44100:duration=2", {"-ac", "2"}));
        const Probe p = probe(dir.filePath("a.wav"));
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.rate, 44100);
        QCOMPARE(p.channels, 2);
        QVERIFY(std::abs(p.seconds - 2.0) < 0.01);
    }

    void decodeToneFramesAndPeaks() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("a.flac"), "aevalsrc=0.5*sin(2*PI*100*t)|0.5*sin(2*PI*100*t):s=44100:d=2"));
        Media media(dir.filePath("cache"));
        QSignalSpy ready(&media, &Media::ready);
        media.open(dir.filePath("a.flac"));
        QVERIFY(ready.wait(10000));
        QCOMPARE(media.frames(), 88200);
        QCOMPARE(media.channels(), 2);
        QVERIFY(!media.fromCache());
        QMutexLocker locker(&media.peakLock());
        QCOMPARE(media.peakMax().size(), (88200 + Media::Block - 1) / Media::Block);
        const float top = *std::max_element(media.peakMax().begin(), media.peakMax().end());
        QVERIFY2(std::abs(top - 0.5f) < 0.01f, qPrintable(QString::number(top)));
        QVERIFY(*std::min_element(media.peakMin().begin(), media.peakMin().end()) < 0);
        QVERIFY(QFileInfo::exists(dir.filePath("cache")));
    }

    void decodeVideoAudio() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("v.mp4"), "testsrc=duration=1:size=160x120:rate=10",
                         {"-f", "lavfi", "-i", "sine=sample_rate=48000:duration=1", "-c:v", "libx264", "-c:a", "aac", "-shortest"}));
        Media media(dir.filePath("cache"));
        QSignalSpy ready(&media, &Media::ready), failed(&media, &Media::failed);
        media.open(dir.filePath("v.mp4"));
        QVERIFY2(ready.wait(10000), failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        QVERIFY(std::abs(media.frames() - 48000) < 2048);
        QCOMPARE(media.rate(), 48000);
    }

    void noAudioStream() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("v.mp4"), "testsrc=duration=1:size=160x120:rate=10", {"-c:v", "libx264"}));
        Media media(dir.filePath("cache"));
        QSignalSpy failed(&media, &Media::failed);
        media.open(dir.filePath("v.mp4"));
        QVERIFY(failed.wait(10000));
        QCOMPARE(failed.first().first().toString(), QString("“v.mp4” has no audio."));
    }

    void unreadableFile() {
        QTemporaryDir dir;
        QFile junk(dir.filePath("junk.mp3"));
        QVERIFY(junk.open(QIODevice::WriteOnly));
        junk.write(QByteArray(4096, '\x7f'));
        junk.close();
        Media media(dir.filePath("cache"));
        QSignalSpy failed(&media, &Media::failed);
        media.open(junk.fileName());
        QVERIFY(failed.wait(10000));
        QVERIFY2(failed.first().first().toString().contains("can't read"), qPrintable(failed.first().first().toString()));
        media.open(dir.filePath("missing.wav"));
        QVERIFY(failed.wait(10000));
        QVERIFY(failed.last().first().toString().contains("doesn't exist"));
    }

    void missingFfmpeg() {
        QTemporaryDir dir;
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8());
        const QString missing = ffmpegMissing();
        const Probe p = probe(QCoreApplication::applicationFilePath());
        qputenv("PATH", path);
        QVERIFY(missing.contains("needs ffmpeg"));
        QCOMPARE(p.error, missing);
    }

    void cacheReused() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("a.wav"), "sine=duration=1"));
        for (bool second : {false, true}) {
            Media media(dir.filePath("cache"));
            QSignalSpy ready(&media, &Media::ready), peaks(&media, &Media::peaksChanged);
            media.open(dir.filePath("a.wav"));
            QVERIFY(ready.wait(10000));
            QCOMPARE(media.fromCache(), second);
            QCOMPARE(media.frames(), 44100);
            QTRY_VERIFY(!peaks.isEmpty());
            QMutexLocker locker(&media.peakLock());
            QTRY_COMPARE(media.peakMax().size(), (44100 + Media::Block - 1) / Media::Block);
        }
    }

    void cacheKeepsFive() {
        QTemporaryDir dir;
        for (int i = 0; i < 7; ++i) {
            const QString file = dir.filePath(QString("t%1.wav").arg(i));
            QVERIFY(generate(file, QString("sine=frequency=%1:duration=0.1").arg(200 + i)));
            Media media(dir.filePath("cache"));
            QSignalSpy ready(&media, &Media::ready);
            media.open(file);
            QVERIFY(ready.wait(10000));
        }
        QCOMPARE(QDir(dir.filePath("cache")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), Media::KeepFiles);
    }
};

QTEST_GUILESS_MAIN(CoreTests)
#include "core_tests.moc"
