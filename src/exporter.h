#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <memory>

#include "editlist.h"

// The ffmpeg filter graph that renders the edit list from input 0: each
// stretch trimmed (widened by its crossfades), set to its volume, and joined
// to the next with the same linear crossfade the reader plays.
QString filterGraph(const EditList &edits, int rate);
// The five export formats: wav, flac, mp3, opus, m4a.
QStringList exportFormats();
QStringList encoderArgs(const QString &format);
QString formatForPath(const QString &path);
// `<name> (edited).<ext>` next to the source, or the first free `(edited N)`.
QString exportPath(const QString &source, const QString &format);
// Moves a finished temp file to `target` only if nothing is there; never replaces.
bool placeWithoutOverwrite(const QString &temp, const QString &target);

// One export, run by ffmpeg in the background into a temp file beside the
// target, renamed into place only when ffmpeg succeeds. It holds the event
// loop open until it is done, so closing the window doesn't cut it short.
class Export : public QObject {
    Q_OBJECT

public:
    explicit Export(QObject *parent = nullptr);
    ~Export() override;

    // With `countUp`, an existing target moves on to the next `(edited N)`
    // name; without it, an existing target fails the export.
    void start(const QString &input, const EditList &edits, int rate, const QString &format,
               const QString &target, bool countUp);
    bool running() const;

signals:
    void progress(double fraction);
    void finished(const QString &path);
    void failed(const QString &message);

private:
    void done(int code);

    QPointer<QProcess> m_process;
    std::unique_ptr<QEventLoopLocker> m_locker;
    QString m_input, m_temp, m_target, m_format;
    bool m_countUp = false;
    double m_seconds = 0;
    QByteArray m_errors;
};
