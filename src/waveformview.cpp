#include "waveformview.h"

#include <QLocale>
#include <QPainter>
#include <algorithm>
#include <cmath>

WaveformView::WaveformView(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAntialiasing(false);
    connect(this, &WaveformView::viewChanged, this, [this] { update(); });
    connect(this, &WaveformView::colorsChanged, this, [this] { update(); });
}

void WaveformView::setBackend(Backend *backend) {
    if (m_backend == backend)
        return;
    if (m_backend)
        m_backend->disconnect(this);
    m_backend = backend;
    if (m_backend) {
        connect(m_backend, &Backend::changed, this, [this] { update(); });
        connect(m_backend, &Backend::positionChanged, this, [this] { update(); });
        connect(m_backend, &Backend::waveformChanged, this, [this] { update(); });
    }
    emit backendChanged();
    update();
}

namespace {
// m:ss, or h:mm:ss, in the language's digits.
QString clock(qint64 seconds) {
    const QLocale locale;
    auto two = [&](qint64 n) { return locale.toString(n).rightJustified(2, locale.zeroDigit().at(0)); };
    if (seconds >= 3600)
        return locale.toString(seconds / 3600) + ':' + two(seconds / 60 % 60) + ':' + two(seconds % 60);
    return locale.toString(seconds / 60) + ':' + two(seconds % 60);
}
} // namespace

void WaveformView::paint(QPainter *painter) {
    if (!m_backend)
        return;
    const EditList edits = m_backend->displayEdits();
    const qint64 total = edits.length();
    const int rate = std::max(1, m_backend->rate());
    const double w = width(), h = height() - RulerHeight;
    if (total <= 0 || w < 2 || h < 4)
        return;
    const double viewLength = m_viewLength > 0 ? m_viewLength : double(total);
    const double perPixel = viewLength / w;
    const auto x = [&](double frame) { return (frame - m_viewStart) / perPixel; };
    const double mid = h / 2, half = h / 2 - 2;

    if (m_backend->hasSelection()) {
        const double a = std::max(0.0, x(m_backend->selStart())), b = std::min(w, x(m_backend->selEnd()));
        if (b > a)
            painter->fillRect(QRectF(a, 0, std::max(1.0, b - a), h), m_selection);
    }

    // Marked pauses: diagonal hatching with a bar along the bottom, so they
    // never read as a selection (a flat fill), whatever the accent colour.
    for (const auto &[from, to] : m_backend->pauseMarks()) {
        const double a = std::max(0.0, x(from)), b = std::min(w, x(to));
        if (b <= a)
            continue;
        const QRectF band(a, 0, std::max(1.0, b - a), h);
        painter->save();
        painter->setClipRect(band);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(m_pause, 1.5));
        // Lines run up to the right; they start at the same 10 px grid in
        // every mark, so scrolling and neighbouring marks keep one pattern.
        for (double at = std::floor((a - h) / 10) * 10; at < b; at += 10)
            painter->drawLine(QPointF(at, h), QPointF(at + h, 0));
        painter->restore();
        QColor bar = m_pause;
        bar.setAlphaF(std::min(1.0, bar.alphaF() * 2.5));
        painter->fillRect(QRectF(a, h - 4, band.width(), 4), bar);
    }

    // Each pixel column shows the smallest and largest sample of the output
    // frames it covers, taken from the peaks of the source stretches there.
    const QVector<qint64> starts = edits.starts();
    const auto &st = edits.stretches;
    QVector<QLineF> wave, muted;
    {
        Media &media = m_backend->media();
        QMutexLocker locker(&media.peakLock());
        const QVector<float> &mins = media.peakMin(), &maxs = media.peakMax();
        const qint64 blocks = mins.size();
        int k = 0;
        for (int px = 0; px < int(w); ++px) {
            const qint64 a = qint64(m_viewStart + px * perPixel);
            const qint64 b = std::max(a + 1, qint64(m_viewStart + (px + 1) * perPixel));
            if (a >= total)
                break;
            if (a < 0)
                continue;
            while (k + 1 < st.size() && starts[k + 1] <= a)
                ++k;
            float lo = 1, hi = -1;
            bool silent = false;
            for (int j = k; j < st.size() && starts[j] < b; ++j) {
                if (st[j].mute) {
                    silent = true;
                    continue;
                }
                const qint64 from = st[j].start + std::max<qint64>(0, a - starts[j]);
                const qint64 to = st[j].start + std::min(st[j].length(), b - starts[j]);
                const qint64 first = from / Media::Block, last = std::min(blocks - 1, std::max(first, (to - 1) / Media::Block));
                const float gain = st[j].gain();
                for (qint64 i = first; i <= last; ++i) {
                    const float g = gain * st[j].envelope(i * Media::Block);
                    lo = std::min(lo, mins[i] * g);
                    hi = std::max(hi, maxs[i] * g);
                }
            }
            if (hi >= lo) {
                const double top = mid - std::clamp(hi, -1.0f, 1.0f) * half, bottom = mid - std::clamp(lo, -1.0f, 1.0f) * half;
                wave.append(QLineF(px + 0.5, top, px + 0.5, std::max(bottom, top + 1)));
            } else if (silent) {
                muted.append(QLineF(px + 0.5, mid - 0.5, px + 0.5, mid + 0.5));
            }
        }
    }
    painter->setPen(QPen(m_wave, 1));
    painter->drawLines(wave);
    painter->setPen(QPen(m_muted, 1));
    painter->drawLines(muted);

    // The joins, where something was cut.
    painter->setPen(QPen(m_muted, 1, Qt::DashLine));
    for (int j = 0; j + 1 < st.size(); ++j) {
        if (st[j].end == st[j + 1].start)
            continue; // only a volume change, nothing removed
        const double at = x(starts[j + 1]);
        if (at >= 0 && at <= w)
            painter->drawLine(QPointF(at, 0), QPointF(at, h));
    }

    // The ruler: a label every so many seconds, at least 90 pixels apart.
    static const double steps[] = {0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600};
    double step = steps[std::size(steps) - 1];
    for (double s : steps)
        if (s * rate / perPixel >= 90) {
            step = s;
            break;
        }
    QFont font = painter->font();
    font.setPixelSize(11);
    painter->setFont(font);
    painter->setPen(QPen(m_ruler, 1));
    painter->drawLine(QPointF(0, h + 0.5), QPointF(w, h + 0.5));
    const double firstSecond = std::ceil(m_viewStart / rate / step) * step;
    for (double s = firstSecond; s * rate <= m_viewStart + viewLength; s += step) {
        const double at = std::round(x(s * rate)) + 0.5;
        painter->drawLine(QPointF(at, h), QPointF(at, h + 5));
        const QString label = step < 1 ? QLocale().toString(s, 'f', 1) : clock(qint64(s));
        painter->drawText(QRectF(at + 3, h + 3, 120, RulerHeight - 4), Qt::AlignLeft | Qt::AlignTop, label);
    }

    const double head = x(m_backend->position());
    if (head >= -1 && head <= w + 1) {
        painter->setPen(QPen(m_playhead, 2));
        painter->drawLine(QPointF(head, 0), QPointF(head, h));
    }
}
