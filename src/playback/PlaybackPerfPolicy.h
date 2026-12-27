#pragma once

#include <QSize>

namespace playback {

struct PlaybackPerfPolicy {
    struct Canvas {
        bool playback = false;
        bool text = false;
        bool matte = false;
        bool hdr = false;
        bool pixelDependent = false;
    };

    static int divisor(Canvas c, int proxy, int adaptive)
    {
        if (!c.playback || c.text || c.matte || c.hdr || c.pixelDependent
            || (proxy != 1 && proxy != 2 && proxy != 4 && proxy != 8)
            || (adaptive != 1 && adaptive != 2 && adaptive != 4))
            return 1;
        return proxy * adaptive;
    }

    static bool sameAspect(QSize a, QSize b)
    {
        return !a.isEmpty() && !b.isEmpty()
            && qint64(a.width()) * b.height() == qint64(a.height()) * b.width();
    }

    struct Raster {
        QSize size;
        int divisor;
    };

    // Multi-track playback keeps its existing integer raster. The newly reduced
    // single-image path also requires exact aspect parity to avoid moving bars.
    static Raster canvas(QSize output, Canvas c, int proxy, int adaptive,
                         const QSize *conformedSource = nullptr)
    {
        if (output.isEmpty() || !c.playback)
            return {output, 1};
        const int d = divisor(c, proxy, adaptive);
        const QSize size(qMax(2, output.width() / d), qMax(2, output.height() / d));
        if (conformedSource && (!sameAspect(size, output) || !sameAspect(*conformedSource, output)))
            return {output.expandedTo(QSize(2, 2)), 1};
        return {size, d};
    }

    struct Direct {
        Canvas canvas;
        QSize source, decoded, output, target;
        int activeCount = 0;
        bool forward = false;
        bool primaryV1 = false;
        bool opaqueRgb = false;
        bool squarePixels = false;
        bool identity = false;
        bool transition = false;
        bool keyed = false;
        bool effects = false;
        bool fitContain = false;
        bool fitCover = false;
    };

    static bool canDirect(const Direct &d)
    {
        return d.canvas.playback && !d.canvas.text && !d.canvas.matte
            && !d.canvas.hdr && !d.canvas.pixelDependent
            && d.forward && d.activeCount == 1 && d.primaryV1 && d.opaqueRgb
            && d.squarePixels && d.identity && !d.transition && !d.keyed
            && !d.effects && !d.fitContain && !d.fitCover
            && d.decoded == d.target && sameAspect(d.source, d.decoded)
            && sameAspect(d.decoded, d.output);
    }
};

} // namespace playback
