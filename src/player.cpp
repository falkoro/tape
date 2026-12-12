#include "player.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>
#include <QTimer>

Player::Player(QObject *parent) : QObject(parent) {}

Player::~Player() {
    stop();
}

void Player::setSource(const float *data, qint64 frames, int channels, int rate) {
    stop();
    // A sink made for another rate or channel count can't play this file.
    delete m_sink;
    m_sink = nullptr;
    m_reader = std::make_unique<EditReader>(data, frames, channels, rate);
}

void Player::clear() {
    stop();
    m_reader.reset();
}

void Player::setEdits(const EditList &edits) {
    if (m_reader)
        m_reader->setEdits(edits);
}

qint64 Player::Device::readData(char *data, qint64 maxSize) {
    EditReader *reader = m_player->m_reader.get();
    if (!reader)
        return 0;
    const qint64 frameBytes = qint64(sizeof(float)) * reader->channels();
    return reader->read(reinterpret_cast<float *>(data), maxSize / frameBytes) * frameBytes;
}

QString Player::play(qint64 from, qint64 end) {
    if (!m_reader)
        return {};
    stop();
    if (!m_sink) {
        const QAudioDevice device = QMediaDevices::defaultAudioOutput();
        if (device.isNull())
            return tr("There is no audio output to play on.");
        QAudioFormat format;
        format.setSampleRate(m_reader->rate());
        format.setChannelCount(m_reader->channels());
        format.setSampleFormat(QAudioFormat::Float);
        if (!device.isFormatSupported(format))
            return tr("The audio output can't play this file's format (%1 Hz).").arg(m_reader->rate());
        m_sink = new QAudioSink(device, format, this);
        // A short buffer keeps edits and jumps close to what is heard.
        m_sink->setBufferSize(m_reader->rate() / 10 * m_reader->channels() * int(sizeof(float)));
        connect(m_sink, &QAudioSink::stateChanged, this, [this](QtAudio::State state) {
            // Idle means the reader ran out; what is still buffered plays out before stopping.
            if (state == QtAudio::IdleState && m_playing)
                QTimer::singleShot(150, this, [this] {
                    if (m_playing && m_sink->state() == QtAudio::IdleState) {
                        stop();
                        emit finished();
                    }
                });
        });
    }
    m_reader->setEnd(end);
    m_reader->seek(from);
    m_origin = from;
    m_device.open(QIODevice::ReadOnly);
    m_playing = true;
    m_sink->start(&m_device);
    if (m_sink->error() != QtAudio::NoError) {
        stop();
        return tr("The audio output would not start.");
    }
    return {};
}

void Player::stop() {
    if (!m_playing)
        return;
    const qint64 at = position();
    m_playing = false;
    if (m_sink)
        m_sink->stop();
    m_device.close();
    if (m_reader) {
        m_reader->setEnd(-1);
        m_reader->seek(at);
    }
}

void Player::seek(qint64 output) {
    if (!m_reader)
        return;
    m_reader->seek(output);
    if (m_playing)
        m_origin = m_reader->position() - playedFrames();
}

qint64 Player::playedFrames() const {
    return m_sink && m_reader ? m_sink->processedUSecs() * m_reader->rate() / 1000000 : 0;
}

qint64 Player::position() const {
    if (!m_reader)
        return 0;
    if (!m_playing)
        return m_reader->position();
    // What has been handed to the output, never ahead of what was read.
    return std::min(m_origin + playedFrames(), m_reader->position());
}
