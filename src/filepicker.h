// Copied from Omacut (https://github.com/omacom/omacut, src/filepicker.h at d222d31),
// Copyright (c) 2026 David Heinemeier Hansson, under the MIT License.
// Tape's changes: it opens audio (and video, for its sound) and has no export
// dialog, since Tape exports next to the source.

#pragma once

#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void openAudio() = 0;

signals:
    void openSelected(const QUrl &url);
    void failed(const QString &message);
};
