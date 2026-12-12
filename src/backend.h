#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>
#include <functional>
#include <QTimer>

#include "editlist.h"
#include "exporter.h"
#include "media.h"
#include "player.h"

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

public:
    explicit Backend(QObject *parent = nullptr);
    Backend(FilePicker *picker, const QString &cacheRoot, QObject *parent = nullptr);

    QString fileName() const;
    bool hasFile() const { return !m_media.path().isEmpty(); }
    bool ready() const { return m_media.isReady(); }
    double loadProgress() const { return m_loadProgress; }
    QString error() const { return m_error; }
    QString message() const { return m_message; }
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

signals:
    void changed();
    void positionChanged();
    void waveformChanged();

private:
    void loaded();
    void setPosition(qint64 frame);
    bool needsSelection();
    void apply(const std::function<void(EditList &)> &edit, const QString &message);
    void restore(const EditList &edits);
    void say(const QString &message);

    FilePicker *m_picker;
    Media m_media;
    Player m_player;
    Export m_export;
    EditList m_edits, m_exported;
    History m_history;
    QTimer m_tick;
    QString m_error, m_message;
    double m_loadProgress = 0, m_exportProgress = 0;
    qint64 m_position = 0, m_selStart = -1, m_selEnd = -1, m_anchor = -1;
    int m_shuttleStep = 0, m_shuttleDirection = 0;
    qint64 m_lastShuttle = 0;
};
