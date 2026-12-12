#pragma once

#include <QIODevice>
#include <QObject>
#include <memory>

#include "editreader.h"

class QAudioSink;

// Plays the edit list through Qt's audio output. The QAudioSink is made on
// the first play, never at start-up: making one starts Qt Multimedia's
// backend, which would slow the window opening.
class Player : public QObject {
    Q_OBJECT

public:
    explicit Player(QObject *parent = nullptr);
    ~Player() override;

    void setSource(const float *data, qint64 frames, int channels, int rate);
    void clear();
    void setEdits(const EditList &edits);
    // Plays [from, end) of the edit list; end -1 plays to its end. Returns an
    // error sentence when there is no audio output to play on.
    QString play(qint64 from, qint64 end);
    void stop();
    // Moves the playhead while playing, so a jump or an edit is heard at once.
    void seek(qint64 output);
    bool playing() const { return m_playing; }
    qint64 position() const;
    bool hasSink() const { return m_sink != nullptr; }
    EditReader *reader() const { return m_reader.get(); }

signals:
    void finished();

private:
    class Device : public QIODevice {
    public:
        explicit Device(Player *player) : m_player(player) {}
        bool isSequential() const override { return true; }

    protected:
        qint64 readData(char *data, qint64 maxSize) override;
        qint64 writeData(const char *, qint64) override { return -1; }

    private:
        Player *m_player;
    };

    qint64 playedFrames() const;

    std::unique_ptr<EditReader> m_reader;
    QAudioSink *m_sink = nullptr;
    Device m_device{this};
    bool m_playing = false;
    // The output frame that processedUSecs() == 0 corresponds to.
    qint64 m_origin = 0;
};
