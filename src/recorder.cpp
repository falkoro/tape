#include "recorder.h"

#include <QFileInfo>
#include <QMediaDevices>
#include <QTimer>
#include <QAudioDevice>
#include <algorithm>
#include <cmath>

Recorder::Recorder(QObject *parent) : QObject(parent) {
    connect(&m_process, &QProcess::readyReadStandardOutput, this, [this] {
        m_pending += m_process.readAllStandardOutput();
        const qsizetype count = m_pending.size() / qsizetype(sizeof(float));
        const float *samples = reinterpret_cast<const float *>(m_pending.constData());
        const qsizetype window = MeterRate / 10;
        float peak = 0;
        for (qsizetype i = std::max<qsizetype>(0, count - window); i < count; ++i)
            peak = std::max(peak, std::abs(samples[i]));
        m_frames += count;
        m_level = std::min(1.0f, peak);
        m_pending.remove(0, count * qsizetype(sizeof(float)));
        emit levelChanged();
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const bool stopped = m_stopping;
        m_stopping = false;
        m_level = 0;
        emit levelChanged();
        // ffmpeg ends a file it was asked to stop with code 0, or 255 when it
        // had to be told twice; a file with more than its header is a recording.
        if (stopped && status == QProcess::NormalExit && (code == 0 || code == 255) && QFileInfo(m_file).size() > 44) {
            emit finished(m_file);
            return;
        }
        const QString why = QString::fromUtf8(m_process.readAllStandardError()).trimmed().section('\n', -1);
        emit failed(tr("Tape could not record: %1").arg(why.isEmpty() ? tr("the recording stopped by itself.") : why));
    });
}

Recorder::~Recorder() {
    if (running()) {
        m_process.write("q");
        if (!m_process.waitForFinished(3000))
            m_process.kill();
        m_process.waitForFinished(1000);
    }
}

QString Recorder::start(const QString &file) {
    if (running())
        return {};
    QStringList input = QProcess::splitCommand(qEnvironmentVariable("TAPE_RECORD_INPUT"));
    if (input.isEmpty()) {
        if (QMediaDevices::defaultAudioInput().isNull())
            return tr("No microphone was found. Plug one in or pick an input in the sound settings, then press R again.");
        input = {"-f", "pulse", "-i", "default"};
    }
    m_file = file;
    m_frames = 0;
    m_level = 0;
    m_pending.clear();
    m_stopping = false;
    ++m_run;
    m_process.start("ffmpeg", QStringList{"-hide_banner", "-nostats", "-loglevel", "error"} + input
                                  + QStringList{"-map", "0:a:0", "-c:a", "pcm_s16le", "-f", "wav", "-y", file,
                                                "-map", "0:a:0", "-ac", "1", "-ar", QString::number(MeterRate),
                                                "-f", "f32le", "pipe:1"});
    if (!m_process.waitForStarted(3000))
        return tr("Tape needs ffmpeg to record.");
    emit levelChanged();
    return {};
}

void Recorder::stop() {
    if (!running() || m_stopping)
        return;
    m_stopping = true;
    // q ends the recording cleanly; a stuck ffmpeg gets SIGTERM, then SIGKILL.
    m_process.write("q");
    const int run = m_run;
    QTimer::singleShot(3000, this, [this, run] {
        if (running() && run == m_run)
            m_process.terminate();
    });
    QTimer::singleShot(6000, this, [this, run] {
        if (running() && run == m_run)
            m_process.kill();
    });
}
