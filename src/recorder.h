#pragma once

#include <QObject>
#include <QProcess>

// Records the default PipeWire source through ffmpeg's pulse input into one
// WAV file, untouched, and reads a second, small copy (mono, 8 kHz) as it
// arrives to drive the level meter. TAPE_RECORD_INPUT replaces the input
// options, so tests record a generated source instead of a microphone.
class Recorder : public QObject {
    Q_OBJECT

public:
    explicit Recorder(QObject *parent = nullptr);
    ~Recorder() override;

    // Starts recording into `file`. Returns the sentence to show when it can't.
    QString start(const QString &file);
    // Asks ffmpeg to finish the file; then finished() or failed().
    void stop();
    bool running() const { return m_process.state() != QProcess::NotRunning; }
    // The loudest sample of the last tenth of a second, 0 to 1.
    double level() const { return m_level; }
    double seconds() const { return m_frames / double(MeterRate); }

signals:
    void levelChanged();
    void finished(const QString &file);
    void failed(const QString &message);

private:
    static constexpr int MeterRate = 8000;
    QProcess m_process;
    QString m_file;
    QByteArray m_pending;
    qint64 m_frames = 0;
    double m_level = 0;
    bool m_stopping = false;
    int m_run = 0;
};
