#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>
#include <functional>
#include <QTimer>

#include "editlist.h"
#include "exporter.h"
#include "media.h"
#include "player.h"
#include "recorder.h"

class FilePicker;

// The window's state and every action a key or the mouse can take. Positions
// and the selection are in output frames: what is heard after the edits.
class Backend : public QObject {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString fileName READ fileName NOTIFY changed)
    Q_PROPERTY(bool hasFile READ hasFile NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(double loadProgress READ loadProgress NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    // The message says something went wrong, so it is shown as an error.
    Q_PROPERTY(bool messageIsProblem READ messageIsProblem NOTIFY changed)
    Q_PROPERTY(int rate READ rate NOTIFY changed)
    Q_PROPERTY(qint64 length READ length NOTIFY changed)
    Q_PROPERTY(qint64 removed READ removed NOTIFY changed)
    Q_PROPERTY(qint64 position READ position NOTIFY positionChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY changed)
    Q_PROPERTY(qint64 selStart READ selStart NOTIFY changed)
    Q_PROPERTY(qint64 selEnd READ selEnd NOTIFY changed)
    Q_PROPERTY(bool hasSelection READ hasSelection NOTIFY changed)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed)
    Q_PROPERTY(bool unexported READ unexported NOTIFY changed)
    Q_PROPERTY(bool exporting READ exporting NOTIFY changed)
    Q_PROPERTY(double exportProgress READ exportProgress NOTIFY changed)
    Q_PROPERTY(QString defaultFormat READ defaultFormat NOTIFY changed)
    Q_PROPERTY(QStringList formats READ formats CONSTANT)
    Q_PROPERTY(bool clean READ clean NOTIFY changed)
    Q_PROPERTY(bool cleanHeard READ cleanHeard NOTIFY changed)
    Q_PROPERTY(double cleanProgress READ cleanProgress NOTIFY changed)
    Q_PROPERTY(int pauseCount READ pauseCount NOTIFY changed)
    Q_PROPERTY(bool findingPauses READ findingPauses NOTIFY changed)
    Q_PROPERTY(double pauseLonger READ pauseLonger NOTIFY changed)
    Q_PROPERTY(double pauseTarget READ pauseTarget NOTIFY changed)
    Q_PROPERTY(bool recording READ recording NOTIFY changed)
    Q_PROPERTY(double recordLevel READ recordLevel NOTIFY recordLevelChanged)
    Q_PROPERTY(double recordSeconds READ recordSeconds NOTIFY recordLevelChanged)
    Q_PROPERTY(bool canContinue READ canContinue NOTIFY changed)

public:
    explicit Backend(QObject *parent = nullptr);
    Backend(FilePicker *picker, const QString &cacheRoot, QObject *parent = nullptr);

    QString fileName() const;
    bool hasFile() const { return !m_media.path().isEmpty(); }
    bool ready() const { return m_media.isReady(); }
    double loadProgress() const { return m_loadProgress; }
    QString error() const { return m_error; }
    QString message() const { return m_message; }
    bool messageIsProblem() const { return m_problem; }
    int rate() const { return m_media.rate(); }
    qint64 length() const;
    qint64 removed() const;
    qint64 position() const;
    bool playing() const { return m_player.playing(); }
    qint64 selStart() const { return m_selStart; }
    qint64 selEnd() const { return m_selEnd; }
    bool hasSelection() const { return m_selStart >= 0 && m_selEnd > m_selStart; }
    bool canUndo() const { return m_history.canUndo(); }
    bool canRedo() const { return m_history.canRedo(); }
    bool unexported() const { return ready() && m_edits != m_exported; }
    bool exporting() const { return m_export.running(); }
    double exportProgress() const { return m_exportProgress; }
    QString defaultFormat() const;
    QStringList formats() const { return exportFormats(); }
    bool clean() const { return m_edits.clean; }
    // The cleaned copy is what plays and shows.
    bool cleanHeard() const { return m_edits.clean && m_media.cleanData(); }
    double cleanProgress() const { return m_cleanProgress; }
    int pauseCount() const { return int(pauseMarks().size()); }
    bool findingPauses() const { return m_findingPauses; }
    double pauseLonger() const { return m_pauseLonger; }
    double pauseTarget() const { return m_pauseTarget; }
    bool recording() const { return m_recorder.running(); }
    double recordLevel() const { return m_recorder.level(); }
    double recordSeconds() const { return m_recorder.seconds(); }
    // Edits saved for this file in an earlier session, not yet taken up.
    bool canContinue() const { return m_saved.has_value(); }
    // The marked pauses still whole after the edits, in output frames.
    QVector<QPair<qint64, qint64>> pauseMarks() const;
    // Where recordings are kept: ~/Music/Tape.
    void setRecordingsFolder(const QString &folder) { m_recordings = folder; }

    // For the waveform view: the decoded file, and the edits to draw it with
    // (the whole file while it is still decoding).
    Media &media() { return m_media; }
    EditList displayEdits() const;
    const EditList &edits() const { return m_edits; }

    Q_INVOKABLE void open(const QString &pathOrUrl);
    Q_INVOKABLE void openDialog();
    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void shuttle(int direction);
    Q_INVOKABLE void move(double seconds);
    Q_INVOKABLE void extend(double seconds);
    Q_INVOKABLE void jump(int direction);
    Q_INVOKABLE void markIn();
    Q_INVOKABLE void markOut();
    Q_INVOKABLE void clearSelection();
    Q_INVOKABLE void seek(qint64 frame);
    Q_INVOKABLE void select(qint64 a, qint64 b);
    Q_INVOKABLE void cut();
    Q_INVOKABLE void trim();
    Q_INVOKABLE void silence();
    Q_INVOKABLE void volume(int db);
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void exportAs(const QString &format);
    Q_INVOKABLE void fade();
    Q_INVOKABLE void toggleClean();
    // P: marks the pauses; pressed again while they are marked, shortens them.
    Q_INVOKABLE void pauses();
    Q_INVOKABLE bool setPauseRule(double longer, double target);
    Q_INVOKABLE void record();
    Q_INVOKABLE void continueSaved();
    Q_INVOKABLE void discardSaved();

signals:
    void changed();
    void positionChanged();
    void waveformChanged();
    void recordLevelChanged();

private:
    void loaded();
    void setPosition(qint64 frame);
    bool needsSelection();
    void apply(const std::function<void(EditList &)> &edit, const QString &message);
    void restore(const EditList &edits);
    void say(const QString &message, bool problem = false);
    void useCleanData();
    void save();
    void shortenPauses();

    FilePicker *m_picker;
    Media m_media;
    Player m_player;
    Export m_export;
    Recorder m_recorder;
    EditList m_edits, m_exported;
    History m_history;
    QTimer m_tick;
    QString m_error, m_message;
    double m_loadProgress = 0, m_exportProgress = 0, m_cleanProgress = 0;
    double m_pauseLonger = 1.0, m_pauseTarget = 0.5;
    QVector<QPair<qint64, qint64>> m_pauses; // source frames
    bool m_findingPauses = false, m_problem = false;
    std::optional<EditList> m_saved;
    QString m_cacheRoot, m_recordings;
    qint64 m_position = 0, m_selStart = -1, m_selEnd = -1, m_anchor = -1;
    int m_shuttleStep = 0, m_shuttleDirection = 0;
    qint64 m_lastShuttle = 0;
};
