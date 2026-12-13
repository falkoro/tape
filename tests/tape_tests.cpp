#include <QDir>
#include <QPainter>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>
#include <QProcess>

#include "backend.h"
#include "filepicker.h"
#include "theme.h"
#include "translator.h"
#include "waveformview.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// The portal can't be reached in a test; the window never needs it here.
class FakePicker : public FilePicker {
    Q_OBJECT

public:
    using FilePicker::FilePicker;
    void openAudio() override { ++opened; }
    int opened = 0;
};

bool generate(const QString &path, const QString &lavfi) {
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", lavfi, path});
    return ffmpeg.waitForFinished(30000) && ffmpeg.exitCode() == 0;
}

// A backend with a generated 5-second tone open, its cache in `dir`.
bool openTone(Backend &backend, const QTemporaryDir &dir) {
    if (!generate(dir.filePath("tone.wav"), "sine=frequency=300:sample_rate=48000:duration=5"))
        return false;
    QSignalSpy changed(&backend, &Backend::changed);
    backend.open(dir.filePath("tone.wav"));
    return QTest::qWaitFor([&] { return backend.ready() || !backend.error().isEmpty(); }, 10000) && backend.ready();
}

// 6.5 s: tone, a 2 s pause, tone, a 1.5 s pause, tone, with a little noise.
bool openPauses(Backend &backend, const QTemporaryDir &dir) {
    const QString path = dir.filePath("pauses.wav");
    if (!QFileInfo::exists(path)
        && !generate(path, "aevalsrc='0.4*sin(2*PI*300*t)*(lt(t,1)+between(t,3,4)+between(t,5.5,6.5))"
                           "+0.002*(random(0)*2-1)':s=48000:d=6.5"))
        return false;
    backend.open(path);
    return QTest::qWaitFor([&] { return backend.ready() || !backend.error().isEmpty(); }, 10000) && backend.ready();
}

} // namespace

void qml_register_types_Tape();

class TapeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        qml_register_types_Tape();
    }

    void backendEditsWithUndo() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openTone(backend, dir));
        QCOMPARE(backend.length(), 5 * 48000);
        QVERIFY(!backend.unexported());

        backend.move(1);
        backend.markIn();
        backend.move(1);
        backend.markOut();
        QCOMPARE(backend.selStart(), 48000);
        QCOMPARE(backend.selEnd(), 96000);
        backend.cut();
        QCOMPARE(backend.length(), 4 * 48000);
        QCOMPARE(backend.removed(), 48000);
        QCOMPARE(backend.position(), 48000);
        QVERIFY(!backend.hasSelection());
        QVERIFY(backend.unexported());

        backend.extend(0.5);
        QCOMPARE(backend.selStart(), 48000);
        QCOMPARE(backend.selEnd(), 72000);
        backend.silence();
        backend.volume(1);
        QVERIFY(backend.canUndo());
        backend.undo();
        backend.undo();
        backend.undo();
        QCOMPARE(backend.length(), 5 * 48000);
        // Undoing back to the file as it was leaves nothing to export.
        QVERIFY(!backend.unexported());
        backend.redo();
        QVERIFY(backend.unexported());

        // Without a selection, an edit that needs one says so.
        backend.clearSelection();
        backend.cut();
        QVERIFY(backend.message().contains("Select a part first"));

        backend.seek(0);
        backend.jump(1);
        QCOMPARE(backend.position(), 48000); // the cut
        backend.jump(1);
        QCOMPARE(backend.position(), backend.length());
    }

    void backendExportsNextToTheSource() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openTone(backend, dir));
        backend.select(0, 48000);
        backend.cut();
        QVERIFY(backend.unexported());
        backend.exportAs("flac");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir.filePath("tone (edited).flac")), 10000);
        QTRY_VERIFY(!backend.unexported());
        QVERIFY(backend.message().contains("tone (edited).flac"));
        backend.exportAs("flac");
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir.filePath("tone (edited 2).flac")), 10000);
    }

    void backendPlaysOrSaysWhy() {
        // This machine may have no audio output; then the window must say so.
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openTone(backend, dir));
        backend.togglePlay();
        QVERIFY2(backend.playing() || backend.message().contains("audio output"), qPrintable(backend.message()));
        if (backend.playing()) {
            // An edit while playing keeps playing, on the same moment.
            backend.select(3 * 48000, 4 * 48000);
            backend.cut();
            QVERIFY(backend.playing());
            backend.stop();
            QVERIFY(!backend.playing());
        }
    }

    void backendSaysWhenItCantRead() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QFile junk(dir.filePath("junk.wav"));
        QVERIFY(junk.open(QIODevice::WriteOnly) && junk.write(QByteArray(2048, 'x')) == 2048);
        junk.close();
        backend.open(junk.fileName());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.error().isEmpty(), 10000);
        QVERIFY(backend.error().contains("can't read"));
        QVERIFY(!backend.ready());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowEditsFromTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        auto *picker = new FakePicker;
        Backend backend(picker, dir.filePath("cache"));
        QVERIFY(openTone(backend, dir));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *time = item(window->contentItem(), "time");
        QVERIFY(time);
        QCOMPARE(time->property("text").toString(), QString("0:00.0 / 0:05"));

        // Select the third second and cut it.
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_I);
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_O);
        QVERIFY(backend.hasSelection());
        QVERIFY(item(window->contentItem(), "selection")->isVisible());
        QTest::keyClick(window, Qt::Key_X);
        QCOMPARE(backend.length(), 4 * 48000);
        QCOMPARE(time->property("text").toString(), QString("0:02.0 / 0:04"));
        QCOMPARE(item(window->contentItem(), "removed")->property("text").toString(), QString("−0:01 cut"));

        // Shift+arrows select; S silences, + and − change the volume.
        QTest::keyClick(window, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(backend.selEnd() - backend.selStart(), 4800);
        QTest::keyClick(window, Qt::Key_S);
        QTest::keyClick(window, Qt::Key_Plus);
        QVERIFY(backend.message().contains("1 dB louder"));
        QTest::keyClick(window, Qt::Key_Minus);
        QVERIFY(backend.message().contains("1 dB quieter"));
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!backend.hasSelection());

        // Undo all four edits, then redo one.
        for (int i = 0; i < 4; ++i)
            QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.length(), 5 * 48000);
        QVERIFY(!backend.unexported());
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(backend.length(), 4 * 48000);

        // Q asks first when there is unexported work; Escape keeps working.
        auto *quitDialog = window->findChild<QObject *>("quitDialog");
        QVERIFY(quitDialog);
        QTest::keyClick(window, Qt::Key_Q);
        QTRY_VERIFY(quitDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!quitDialog->property("visible").toBool());
        QVERIFY(window->isVisible());

        // Ctrl+O asks the same before dropping the edits; "Open anyway" goes on to the portal.
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QTRY_VERIFY(quitDialog->property("opened").toBool());
        QCOMPARE(picker->opened, 0);
        QMetaObject::invokeMethod(window->findChild<QObject *>("quitAnyway"), "clicked");
        QCOMPARE(picker->opened, 1);
        QTRY_VERIFY(!quitDialog->property("visible").toBool());
        QVERIFY(window->isVisible());

        // Ctrl+E picks a format and exports next to the original.
        auto *exportPopup = window->findChild<QObject *>("exportPopup");
        QTest::keyClick(window, Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(exportPopup->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Down); // wav, then flac
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir.filePath("tone (edited).flac")), 10000);
        QTRY_VERIFY(!backend.unexported());

        // Ctrl+O asks the portal (once the popup has animated away).
        QTRY_VERIFY(!exportPopup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QCOMPARE(picker->opened, 2);

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // While the shortcuts show, keys don't edit behind them.
        QTest::keyClick(window, Qt::Key_X);
        QCOMPARE(backend.length(), 4 * 48000);
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowSaysWhatIsWrong() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(new FakePicker, dir.filePath("cache"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QVERIFY(item(window->contentItem(), "empty")->isVisible());

        backend.open(dir.filePath("missing.wav"));
        auto *problem = item(window->contentItem(), "problem");
        QTRY_VERIFY_WITH_TIMEOUT(problem->isVisible(), 10000);
        QVERIFY(problem->property("text").toString().contains("doesn't exist"));
        QVERIFY(!item(window->contentItem(), "wave")->isVisible());
        QCoreApplication::removeTranslator(&translator);
    }
    void backendShortensPausesAsOneStep() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openPauses(backend, dir));
        const qint64 whole = backend.length();
        backend.pauses();
        QVERIFY(backend.findingPauses());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.findingPauses(), 10000);
        QCOMPARE(backend.pauseCount(), 2);
        QVERIFY(backend.message().contains("P again"));
        const auto marks = backend.pauseMarks();
        QVERIFY(std::abs(marks[0].first - 48000) < 2400 && std::abs(marks[0].second - 3 * 48000) < 2400);

        // Ctrl+arrows stop at the pauses too.
        backend.seek(0);
        backend.jump(1);
        QCOMPARE(backend.position(), marks[0].first);

        backend.pauses();
        QCOMPARE(backend.pauseCount(), 0);
        // 2 s and 1.5 s become 0.5 s each: 2.5 s shorter.
        QVERIFY2(std::abs(whole - backend.length() - qint64(2.5 * 48000)) < 4800,
                 qPrintable(QString::number(double(whole - backend.length()) / 48000)));
        backend.undo();
        QCOMPARE(backend.length(), whole);

        // Shift+P's two values.
        QVERIFY(!backend.setPauseRule(1.0, 1.0));
        QVERIFY(backend.setPauseRule(1.8, 0.3));
        QTRY_VERIFY_WITH_TIMEOUT(!backend.findingPauses(), 10000);
        QCOMPARE(backend.pauseCount(), 1);
        backend.pauses();
        QVERIFY(std::abs(whole - backend.length() - qint64(1.7 * 48000)) < 4800);
    }

    void backendFadesAndCleans() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openPauses(backend, dir));
        backend.fade();
        QVERIFY(backend.message().contains("Select a part first"));
        backend.select(0, 48000);
        backend.fade();
        QVERIFY(backend.message().startsWith("Faded in"));
        QCOMPARE(backend.edits().stretches.first().fadeFrom, 0.0);
        backend.select(backend.length() - 48000, backend.length());
        backend.fade();
        QVERIFY(backend.message().startsWith("Faded out"));

        // The raw sound plays until the cleaned copy is ready, then the
        // cleaned one from the same moment.
        backend.seek(2 * 48000);
        backend.toggleClean();
        QVERIFY(backend.clean());
        QVERIFY(!backend.cleanHeard());
        QTRY_VERIFY_WITH_TIMEOUT(backend.cleanHeard(), 30000);
        QCOMPARE(backend.position(), 2 * 48000);
        QCOMPARE(backend.media().peakMin().size(), backend.media().frames() / Media::Block + 1);
        // Undo takes back the fade, not clean voice.
        backend.undo();
        QVERIFY(backend.clean());
        backend.toggleClean();
        QVERIFY(!backend.cleanHeard());
        backend.toggleClean();
        QVERIFY(backend.cleanHeard()); // at once, the copy is kept

        // The edits are kept in the cache, and offered again on reopening.
        QVERIFY(QFileInfo::exists(backend.media().folder() + "/edits.json"));
        const EditList kept = backend.edits();
        Backend again(new FakePicker, dir.filePath("cache"));
        QVERIFY(openPauses(again, dir));
        QVERIFY(again.canContinue());
        QCOMPARE(again.length(), backend.media().frames());
        again.continueSaved();
        QVERIFY(!again.canContinue());
        QVERIFY(again.edits() == kept);
        QTRY_VERIFY_WITH_TIMEOUT(again.cleanHeard(), 10000);
        again.undo();
        QCOMPARE(again.length(), backend.media().frames());

        Backend third(new FakePicker, dir.filePath("cache"));
        QVERIFY(openPauses(third, dir));
        QVERIFY(third.canContinue());
        third.discardSaved();
        QVERIFY(!QFileInfo::exists(third.media().folder() + "/edits.json"));
    }

    void backendRecordsAFakeSource() {
        QTemporaryDir dir;
        Backend backend(new FakePicker, dir.filePath("cache"));
        backend.setRecordingsFolder(dir.filePath("Music/Tape"));
        qputenv("TAPE_RECORD_INPUT", "-re -f lavfi -i sine=frequency=440:sample_rate=48000");
        backend.record();
        QVERIFY(backend.recording());
        QTRY_VERIFY_WITH_TIMEOUT(backend.recordSeconds() > 1.5, 10000);
        QVERIFY2(backend.recordLevel() > 0.05, qPrintable(QString::number(backend.recordLevel())));
        backend.record();
        QTRY_VERIFY_WITH_TIMEOUT(backend.ready(), 10000);
        QVERIFY(backend.fileName().startsWith("Recording "));
        QVERIFY(backend.media().path().startsWith(dir.filePath("Music/Tape/")));
        QVERIFY(backend.length() > 48000 * 3 / 2);
        QVERIFY(!QFileInfo::exists(dir.filePath("cache/recording.wav.part")));

        // A source that can't be opened is said plainly, not hidden.
        qputenv("TAPE_RECORD_INPUT", "-f pulse -i tape-no-such-source");
        backend.record();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.recording(), 10000);
        QVERIFY2(backend.message().startsWith("Tape could not record"), qPrintable(backend.message()));
        QVERIFY(backend.messageIsProblem());
        qunsetenv("TAPE_RECORD_INPUT");
    }

    // 2,000 separate cuts, each its own undo step: how long a cut, a redraw
    // and an undo take at the end, and what the history costs in memory.
    void backendStaysQuickWithLongEditLists() {
        QTemporaryDir dir;
        QVERIFY(generate(dir.filePath("long.wav"), "sine=frequency=300:sample_rate=48000:duration=300"));
        Backend backend(new FakePicker, dir.filePath("cache"));
        backend.open(dir.filePath("long.wav"));
        QTRY_VERIFY_WITH_TIMEOUT(backend.ready(), 30000);
        auto rss = [] {
            QFile status("/proc/self/status");
            if (!status.open(QIODevice::ReadOnly))
                return qint64(0);
            const QString text = QString::fromUtf8(status.readAll());
            return text.section("VmRSS:", 1).trimmed().section(' ', 0, 0).toLongLong() / 1024;
        };
        const qint64 before = rss();
        QElapsedTimer all, one;
        all.start();
        qint64 slowest = 0;
        for (int i = 2000; i >= 1; --i) {
            backend.select(i * 6000, i * 6000 + 480);
            one.start();
            backend.cut();
            slowest = std::max(slowest, one.elapsed());
        }
        const qint64 cutting = all.elapsed();
        QCOMPARE(backend.edits().stretches.size(), 2001);

        WaveformView view;
        view.setBackend(&backend);
        view.setSize(QSizeF(1060, 420));
        QImage image(1060, 420, QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&image);
        one.start();
        view.paint(&painter);
        const qint64 painting = one.elapsed();
        one.start();
        backend.undo();
        const qint64 undoing = one.elapsed();
        qInfo("2000 cuts: %lld ms in all, slowest %lld ms; redraw %lld ms; undo %lld ms; history +%lld MB",
              cutting, slowest, painting, undoing, rss() - before);
        QVERIFY(slowest < 100);
        QVERIFY(painting < 100);
    }

    void windowMarksPausesAndCleans() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(new FakePicker, dir.filePath("cache"));
        QVERIFY(openPauses(backend, dir));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QTest::keyClick(window, Qt::Key_P);
        auto *pauses = item(window->contentItem(), "pauses");
        QTRY_COMPARE_WITH_TIMEOUT(pauses->property("text").toString(), QString("2 pauses marked"), 10000);
        QTest::keyClick(window, Qt::Key_P);
        QVERIFY(!pauses->isVisible());
        QVERIFY(backend.canUndo());

        QTest::keyClick(window, Qt::Key_C);
        auto *clean = item(window->contentItem(), "cleanState");
        QVERIFY(clean->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(clean->property("text").toString(), QString("Clean voice"), 30000);

        QTest::keyClick(window, Qt::Key_I);
        QTest::keyClick(window, Qt::Key_Right);
        QTest::keyClick(window, Qt::Key_O);
        QTest::keyClick(window, Qt::Key_F);
        QVERIFY(backend.message().startsWith("Faded"));

        auto *rule = window->findChild<QObject *>("pauseRule");
        QTest::keyClick(window, Qt::Key_P, Qt::ShiftModifier);
        QTRY_VERIFY(rule->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!rule->property("opened").toBool());
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(TapeTests)
#include "tape_tests.moc"
