#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QThread>
#include <atomic>
#include <functional>
#include <memory>

#include "editlist.h"

// The ffmpeg filter graph that renders the edit list from input 0: each
// stretch trimmed (widened by its crossfades), set to its volume and fade, and
// joined to the next with the same linear crossfade the reader plays. `tail`
// is a filter chain run over the joined result, labelled [out].
QString filterGraph(const EditList &edits, int rate, const QString &tail = {});
// The five export formats: wav, flac, mp3, opus, m4a.
QStringList exportFormats();
QStringList encoderArgs(const QString &format);
QString formatForPath(const QString &path);
// `<name> (edited).<ext>` next to the source, or the first free `(edited N)`.
QString exportPath(const QString &source, const QString &format);
// Moves a finished temp file to `target` only if nothing is there; never replaces.
bool placeWithoutOverwrite(const QString &temp, const QString &target);

struct ExportRequest {
    QString input;
    EditList edits;
    int rate = 0;
    QString format, target;
    // With `countUp`, an existing target moves on to the next `(edited N)`
    // name; without it, an existing target fails the export.
    bool countUp = false;
    // Clean voice's loudness target, in LUFS; the true peak stays under -1.5 dBTP.
    double loudness = -16;
};
// Renders the edit with ffmpeg into a temp file beside the target and moves it
// into place, never over an existing file. Blocking. With clean voice, the
// loudness is measured over the edited result first (two-pass loudnorm).
// Returns the path written, or an empty string and the reason in `error`.
QString runExport(const ExportRequest &job, const std::function<void(double)> &progress = {},
                  const std::atomic<bool> *cancel = nullptr, QString *error = nullptr);

// One export on a worker thread. It holds the event loop open until it is
// done, so closing the window doesn't cut it short.
class Export : public QObject {
    Q_OBJECT

public:
    explicit Export(QObject *parent = nullptr);
    ~Export() override;

    void start(const QString &input, const EditList &edits, int rate, const QString &format, const QString &target,
               bool countUp, double loudness = -16);
    bool running() const;

signals:
    void progress(double fraction);
    void finished(const QString &path);
    void failed(const QString &message);

private:
    std::unique_ptr<QThread> m_thread;
    std::unique_ptr<QEventLoopLocker> m_locker;
    std::atomic<bool> m_cancel{false};
};
