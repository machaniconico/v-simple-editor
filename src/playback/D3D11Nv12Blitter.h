#pragma once

#include <cstdint>
#include <memory>
#include <functional>

struct AVFrame;

namespace playback {

struct Nv12Color {
    bool bt709 = false;
    bool full = false;
};

// All pointers borrowed only for the synchronous call. frames is an
// AVHWFramesContext, absent only for standalone processor probes.
struct Nv12Input {
    void *texture = nullptr;
    std::intptr_t slice = 0;
    int width = 0, height = 0;
    Nv12Color color;
    void *frames = nullptr;
    std::function<void(int, int)> lockObserver;
};

class D3D11Nv12Blitter {
public:
    using LockObserver = std::function<void(int, int)>;
    // Independent presentation copy, never allocated from the decoder pool.
    static AVFrame *copyForRestore(const AVFrame *);
    bool withOutputContext(const std::function<bool()> &);
    static int deviceStatus(void *device);
    static int withContext(void *frames, const LockObserver &, const std::function<int()> &);
    D3D11Nv12Blitter();
    ~D3D11Nv12Blitter();
    enum class Match { Invalid, Rebuild, Resize, Ready };
    Match inspect(const Nv12Input &input) const;
    // A changed binding requires explicit retirement by the WGL owner first.
    bool blit(const Nv12Input &input, bool flush = true, bool probeBgra = false);
    bool unsupportedConversion() const { return unsupported; }
    void *output() const;
    void *device() const;
    void reset();

private:
    bool unsupported = false;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace playback
