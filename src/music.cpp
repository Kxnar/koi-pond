// Optional process: libpulse is linked with NODELETE, so loading it in the
// wallpaper would permanently retain its libraries after turning music off.
// Send only band levels and rises to the parent. Never use the default recording source.
#include "spectrum.hpp"
#include <pulse/pulseaudio.h>
#include <cstdio>
#include <cstring>
#include <sys/prctl.h>
#include <unistd.h>
#include <csignal>
#include <cerrno>

namespace {
struct OutputMeter {
    SpectrumAnalyser analyser;
    pa_mainloop *loop = pa_mainloop_new();
    pa_context *context = nullptr;
    pa_stream *stream = nullptr;
    char monitor[256]{};
    bool failed = false;

    void stop() {
        if (stream) {
            pa_stream_disconnect(stream);
            pa_stream_unref(stream);
            stream = nullptr;
        }
    }
    ~OutputMeter() {
        stop();
        if (context) {
            pa_context_disconnect(context);
            pa_context_unref(context);
        }
        if (loop)
            pa_mainloop_free(loop);
    }

    void watch(const char *name) {
        if (stream && std::strcmp(monitor, name) == 0)
            return;
        stop();
        std::snprintf(monitor, sizeof monitor, "%s", name);
        pa_sample_spec spec{PA_SAMPLE_S16NE, Spectrum::rate, 1};
        stream = pa_stream_new(context, "Pond ripples", &spec, nullptr);
        // Bound the queue to 250 ms, request one analysis hop per fragment.
        pa_buffer_attr attr{4000, ~0u, ~0u, ~0u, Spectrum::hop * sizeof(int16_t)};
        auto flags = pa_stream_flags_t(PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY);
        if (!stream || pa_stream_connect_record(stream, name, &attr, flags) < 0)
            failed = true;
    }

    void selectOutput() {
        auto *op = pa_context_get_sink_info_by_name(context, "@DEFAULT_SINK@",
            [](pa_context *, const pa_sink_info *info, int end, void *data) {
                auto &self = *static_cast<OutputMeter *>(data);
                if (end < 0)
                    self.failed = true;
                if (info && info->monitor_source_name && *info->monitor_source_name)
                    self.watch(info->monitor_source_name);
            }, this);
        if (op)
            pa_operation_unref(op);
        else
            failed = true;
    }

    OutputMeter() {
        if (loop)
            context = pa_context_new(pa_mainloop_get_api(loop), "Koi Pond");
        if (!context) {
            failed = true;
            return;
        }
        pa_context_set_state_callback(context, [](pa_context *c, void *data) {
            auto &self = *static_cast<OutputMeter *>(data);
            auto state = pa_context_get_state(c);
            if (!PA_CONTEXT_IS_GOOD(state))
                self.failed = true;
            if (state != PA_CONTEXT_READY)
                return;
            pa_context_set_subscribe_callback(c, [](pa_context *, pa_subscription_event_type_t,
                                                      uint32_t, void *data) {
                static_cast<OutputMeter *>(data)->selectOutput();
            }, data);
            if (auto *op = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SERVER, nullptr, nullptr))
                pa_operation_unref(op);
            self.selectOutput();
        }, this);
        if (pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
            failed = true;
    }

    bool listen() {
        if (failed || pa_mainloop_iterate(loop, 1, nullptr) < 0 || failed ||
            (stream && !PA_STREAM_IS_GOOD(pa_stream_get_state(stream))))
            return false;
        if (!stream || pa_stream_get_state(stream) != PA_STREAM_READY)
            return true;
        const char *device = pa_stream_get_device_name(stream);
        if (!device || std::strcmp(monitor, device) != 0)
            return false;
        for (int i = 0; i < 32; i++) {
            const void *data = nullptr;
            size_t bytes = 0;
            if (pa_stream_peek(stream, &data, &bytes) < 0)
                return false;
            if (!bytes)
                break;
            auto *samples = static_cast<const int16_t *>(data);
            analyser.push(samples, bytes / sizeof(int16_t), [&](const Spectrum &s) {
                if (write(STDOUT_FILENO, &s, sizeof s) < 0 && errno != EAGAIN)
                    failed = true;
            });
            pa_stream_drop(stream);
        }
        return true;
    }
};
} // namespace

int main() {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() == 1)
        return 1;
    OutputMeter meter;
    while (meter.listen()) {}
    return 1;
}
