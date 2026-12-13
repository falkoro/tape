#pragma once

#include <QColor>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include "backend.h"

// The waveform as it will sound after the edits, with the time ruler, the
// selection, the joins and the playhead. Time runs left to right in every
// language, like a ruler, so nothing here mirrors.
class WaveformView : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Backend *tape READ backend WRITE setBackend NOTIFY backendChanged)
    // The visible part, in output frames; a viewLength of 0 shows everything.
    Q_PROPERTY(double viewStart MEMBER m_viewStart NOTIFY viewChanged)
    Q_PROPERTY(double viewLength MEMBER m_viewLength NOTIFY viewChanged)
    Q_PROPERTY(QColor waveColor MEMBER m_wave NOTIFY colorsChanged)
    Q_PROPERTY(QColor mutedColor MEMBER m_muted NOTIFY colorsChanged)
    Q_PROPERTY(QColor selectionColor MEMBER m_selection NOTIFY colorsChanged)
    Q_PROPERTY(QColor playheadColor MEMBER m_playhead NOTIFY colorsChanged)
    Q_PROPERTY(QColor rulerColor MEMBER m_ruler NOTIFY colorsChanged)
    Q_PROPERTY(QColor pauseColor MEMBER m_pause NOTIFY colorsChanged)

public:
    explicit WaveformView(QQuickItem *parent = nullptr);

    Backend *backend() const { return m_backend; }
    void setBackend(Backend *backend);
    void paint(QPainter *painter) override;

    static constexpr int RulerHeight = 22;

signals:
    void backendChanged();
    void viewChanged();
    void colorsChanged();

private:
    QPointer<Backend> m_backend;
    double m_viewStart = 0, m_viewLength = 0;
    QColor m_wave, m_muted, m_selection, m_playhead, m_ruler, m_pause;
};
