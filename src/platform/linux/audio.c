// PipeWire's Pulse server handles device selection, downmixing and resampling.
// A private non-blocking mainloop keeps Stop responsive even on a suspended mic.
#include <pulse/pulseaudio.h>
#include <glib.h>
#include <string.h>

int dh_capture(void *context, int (*stopped)(void *),
               int (*emit)(void *, const unsigned char *, size_t)) {
    pa_mainloop *loop = pa_mainloop_new();
    if (!loop) return 1;
    pa_context *client = pa_context_new(pa_mainloop_get_api(loop), "Dictation Hotkey");
    pa_stream *stream = NULL;
    int result = 1;
    unsigned char frame[3200]; // 100 ms of mono PCM16
    size_t used = 0;
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    if (!client || pa_context_connect(client, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0)
        goto done;
    while (!stopped(context)) {
        if (g_get_monotonic_time() > deadline || pa_mainloop_prepare(loop, 20000) < 0 ||
            pa_mainloop_poll(loop) < 0 || pa_mainloop_dispatch(loop) < 0) goto done;
        pa_context_state_t state = pa_context_get_state(client);
        if (!PA_CONTEXT_IS_GOOD(state)) goto done;
        if (state != PA_CONTEXT_READY) continue;
        if (!stream) {
            pa_sample_spec spec = { PA_SAMPLE_S16LE, 16000, 1 };
            pa_buffer_attr attr = { 64000, UINT32_MAX, UINT32_MAX, UINT32_MAX, 640 };
            stream = pa_stream_new(client, "Dictation", &spec, NULL);
            if (!stream || pa_stream_connect_record(stream, NULL, &attr, PA_STREAM_ADJUST_LATENCY) < 0)
                goto done;
        }
        pa_stream_state_t recording = pa_stream_get_state(stream);
        if (!PA_STREAM_IS_GOOD(recording)) goto done;
        if (recording != PA_STREAM_READY) continue;
        while (pa_stream_readable_size(stream) > 0) {
            const void *data;
            size_t size;
            if (pa_stream_peek(stream, &data, &size) < 0 || size % 2) goto done;
            if (!size) break;
            deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
            for (size_t pos = 0; pos < size;) {
                size_t count = MIN(sizeof(frame) - used, size - pos);
                if (data) memcpy(frame + used, (const unsigned char *)data + pos, count);
                else memset(frame + used, 0, count); // timed hole
                used += count;
                pos += count;
                if (used == sizeof(frame)) {
                    if (!emit(context, frame, used)) goto done;
                    used = 0;
                }
            }
            if (pa_stream_drop(stream) < 0) goto done;
        }
    }
    if (!used || emit(context, frame, used)) result = 0;
done:
    if (stream) { pa_stream_disconnect(stream); pa_stream_unref(stream); }
    if (client) { pa_context_disconnect(client); pa_context_unref(client); }
    pa_mainloop_free(loop);
    return result;
}
