/* Core Foundation timer and AudioQueue services used by the original WaveOut backend. */

#define AUDIO_RUN_LOOP (GUEST_BASE + 0x3b00u)
#define AUDIO_TIMER (GUEST_BASE + 0x3b08u)

static bool cf_absolute_time(double *result) {
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return false;
    *result = (double)now.tv_sec - 978307200.0 + (double)now.tv_nsec / 1000000000.0;
    return true;
}

static uint32_t create_audio_timer(Runtime *rt, const uint32_t *r) {
    const uint32_t *stack = guest_memory(rt, r[13], 5 * sizeof *stack);
    if (!stack || r[0] || rt->audio.timer_created || stack[1] || stack[2] || stack[3] != GUEST_AUDIO_TIMER_CALLBACK) return 0;
    const uint32_t *context = guest_memory(rt, stack[4], 5 * sizeof *context);
    if (!context || context[0] || context[1] != rt->audio.user_data || context[2] || context[3] || context[4]) return 0;
    uint32_t interval_words[] = {r[3], stack[0]};
    double fire_date, interval;
    memcpy(&fire_date, &r[1], sizeof fire_date);
    memcpy(&interval, interval_words, sizeof interval);
    if (!isfinite(fire_date) || !isfinite(interval) || interval < 0 || interval > 60) return 0;
    rt->audio.fire_date = fire_date;
    rt->audio.interval = interval;
    rt->audio.timer_data = context[1];
    rt->audio.timer_created = true;
    return AUDIO_TIMER;
}

// The guest still owns playing, pending, sample cursors, callbacks and mixing.
// Only the main looper accesses this output gate. No parallel mixer or replay.
static bool audio_permitted(Runtime *rt) {
    if (!rt->session.foreground) return false;
    JNIEnv *env = rt->activity->env;
    if (!rt->audio.permission) {
        jclass cls = (*env)->GetObjectClass(env, rt->activity->clazz);
        if (cls) {
            rt->audio.permission = (*env)->GetMethodID(env, cls, "gameAudioAllowed", "()Z");
            (*env)->DeleteLocalRef(env, cls);
        }
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (!rt->audio.permission) return false;
    }
    jboolean ok = (*env)->CallBooleanMethod(env, rt->activity->clazz, rt->audio.permission);
    if (!(*env)->ExceptionCheck(env)) return ok;
    (*env)->ExceptionClear(env);
    return false;
}

static void pause_output(AudioQueue *audio) {
    aaudio_stream_state_t state = AAudioStream_getState(audio->stream);
    if (state == AAUDIO_STREAM_STATE_STARTING || state == AAUDIO_STREAM_STATE_STARTED) {
        aaudio_result_t result = AAudioStream_requestPause(audio->stream);
        if (result != AAUDIO_OK && result != AAUDIO_ERROR_DISCONNECTED)
            __android_log_print(ANDROID_LOG_WARN, TAG, "AAudio pause status=%d", result);
    }
}

static int start_audio_stream(Runtime *rt, uint32_t queue, uint32_t start_time) {
    if (queue != AUDIO_QUEUE_ADDRESS || start_time || !rt->audio.stream) return -50;
    if (audio_permitted(rt)) {
        aaudio_result_t result = AAudioStream_requestStart(rt->audio.stream);
        if (result != AAUDIO_OK) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "AAudio start failed: %s", AAudio_convertResultToText(result));
            return -66680;
        }
    }
    rt->audio.playing = true;
    return 0;
}

static int enqueue_audio_buffer(Runtime *rt, const uint32_t *r) {
    AudioQueue *audio = &rt->audio;
    if (!audio->stream || r[0] != AUDIO_QUEUE_ADDRESS || r[2] || r[3] || audio->count >= 3) return -50;
    for (unsigned i = 0; i < audio->count; ++i)
        if (audio->samples[audio->pending[(audio->head + i) % 3]].header == r[1]) return -50;
    unsigned index = 0;
    while (index < audio->buffers && audio->samples[index].header != r[1]) ++index;
    if (index == audio->buffers) return -50;
    AudioBuffer *buffer = &audio->samples[index];
    const uint32_t *header = guest_memory(rt, buffer->header, 12);
    unsigned frame_bytes = 2u * AAudioStream_getChannelCount(audio->stream);
    if (!header || header[0] != buffer->capacity || header[1] != buffer->header + 32u ||
        header[2] < frame_bytes || header[2] > buffer->capacity ||
        !guest_memory(rt, header[1], header[2])) return -50;
    /* The original WaveOut producer can append a partial PCM frame. */
    buffer->frames = header[2] / frame_bytes;
    buffer->written = 0;
    buffer->end_frame = 0;
    audio->pending[(audio->head + audio->count++) % 3] = index;
    return 0;
}

static bool dispatch_playback(Runtime *rt, uint32_t pc) {
    uint32_t *r = rt->guest.r;
    if (pc == GUEST_AUDIO_CF_TIME) {
        double absolute;
        if (!cf_absolute_time(&absolute)) return false;
        memcpy(r, &absolute, sizeof absolute);
    } else if (pc == GUEST_AUDIO_ADD_DOUBLE) {
        double args[2];
        memcpy(args, r, sizeof args);
        double result = args[0] + args[1];
        memcpy(r, &result, sizeof result);
    } else if (pc == GUEST_AUDIO_CF_RUN_LOOP) {
        r[0] = ALooper_forThread() == rt->frame_looper ? AUDIO_RUN_LOOP : 0;
    } else if (pc == GUEST_AUDIO_CF_TIMER_CREATE) {
        r[0] = create_audio_timer(rt, r);
        if (r[0]) __android_log_print(ANDROID_LOG_INFO, TAG, "AudioQueue original timer interval=%.3f", rt->audio.interval);
    } else if (pc == GUEST_AUDIO_CF_TIMER_ADD) {
        if (r[0] != AUDIO_RUN_LOOP || r[1] != AUDIO_TIMER || r[2] != rt->audio.common_mode || !rt->audio.timer_created) return false;
        rt->audio.timer_active = true;
    } else if (pc == GUEST_AUDIO_CF_TIMER_INVALIDATE) {
        if (r[0] != AUDIO_TIMER || !rt->audio.timer_created) return false;
        rt->audio.timer_active = rt->audio.timer_created = false;
    } else if (pc == GUEST_QUEUE_START) {
        r[0] = (uint32_t)start_audio_stream(rt, r[0], r[1]);
    } else if (pc == GUEST_QUEUE_ENQUEUE) {
        int status = enqueue_audio_buffer(rt, r);
        if (status || !rt->audio.submitted) {
            const uint32_t *header = guest_memory(rt, r[1], 3 * sizeof *header);
            __android_log_print(status ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG,
                                "AudioQueue original enqueue status=%d queue=%08x header=%08x bytes=%u pending=%u",
                                status, r[0], r[1], header ? header[2] : 0, rt->audio.count);
        }
        r[0] = (uint32_t)status;
    } else {
        return false;
    }
    enter(&rt->guest, r[14]);
    return true;
}

static bool pump_audio_playback(Runtime *rt) {
    AudioQueue *audio = &rt->audio;
    if (audio->playing && audio->stream && !audio_permitted(rt)) {
        pause_output(audio);
        return true;
    }
    if (audio->timer_active) {
        double now;
        if (!cf_absolute_time(&now)) return false;
        if (now >= audio->fire_date) {
            if (audio->interval) audio->fire_date = now + audio->interval;
            else audio->timer_active = false;
            const uint32_t args[4] = {AUDIO_TIMER, audio->timer_data, 0, 0};
            if (!invoke_guest_event(rt, GUEST_AUDIO_TIMER_CALLBACK, args)) return false;
        }
    }
    if (!audio->playing || !audio->stream) return true;
    aaudio_stream_state_t state = AAudioStream_getState(audio->stream);
    // A pause request is asynchronous. Sample its completion without blocking
    // rendering, including the case of a rapid Home/return.
    if (state == AAUDIO_STREAM_STATE_PAUSING)
        AAudioStream_waitForStateChange(audio->stream, state, &state, 0);
    if (state == AAUDIO_STREAM_STATE_PAUSED || state == AAUDIO_STREAM_STATE_OPEN) {
        // A timer callback above can request its first start while focus is pending.
        if (state == AAUDIO_STREAM_STATE_OPEN && !audio_permitted(rt)) return true;
        if (AAudioStream_requestStart(audio->stream) != AAUDIO_OK) return true;
        state = AAudioStream_getState(audio->stream);
    }
    /* AudioTrack may need the first pending PCM frames to complete its start. */
    if (state != AAUDIO_STREAM_STATE_STARTING && state != AAUDIO_STREAM_STATE_STARTED) return true;
    unsigned frame_bytes = 2u * AAudioStream_getChannelCount(audio->stream);
    for (unsigned i = 0; i < audio->count; ++i) {
        AudioBuffer *buffer = &audio->samples[audio->pending[(audio->head + i) % 3]];
        if (buffer->written == buffer->frames) continue;
        unsigned remaining = buffer->frames - buffer->written;
        const int16_t *samples = guest_memory(rt, buffer->header + 32u + buffer->written * frame_bytes,
                                              remaining * frame_bytes);
        if (!samples) return false;
        aaudio_result_t result = AAudioStream_write(audio->stream, samples, (int32_t)remaining, 0);
        if (result == AAUDIO_ERROR_WOULD_BLOCK || result == 0) break;
        if (result < 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "AudioQueue AAudio write failed: %s", AAudio_convertResultToText(result));
            return result == AAUDIO_ERROR_DISCONNECTED;
        }
        buffer->written += (unsigned)result;
        if (buffer->written != buffer->frames) break;
        buffer->end_frame = AAudioStream_getFramesWritten(audio->stream);
        if (++audio->submitted <= 5) {
            const int16_t *data = guest_memory(rt, buffer->header + 32u, buffer->frames * frame_bytes);
            unsigned nonzero = 0;
            for (unsigned sample = 0; sample < buffer->frames * frame_bytes / 2; ++sample)
                if (data[sample]) ++nonzero;
            __android_log_print(ANDROID_LOG_INFO, TAG, "AAudio original PCM frames=%u nonzero=%u end=%lld",
                                buffer->frames, nonzero, (long long)buffer->end_frame);
        }
    }
    int64_t consumed = AAudioStream_getFramesRead(audio->stream);
    for (unsigned i = 0; i < 3 && audio->count; ++i) {
        AudioBuffer *buffer = &audio->samples[audio->pending[audio->head]];
        if (!buffer->end_frame || buffer->end_frame > consumed) break;
        audio->head = (audio->head + 1) % 3;
        --audio->count;
        const uint32_t args[4] = {audio->user_data, AUDIO_QUEUE_ADDRESS, buffer->header, 0};
        if (!invoke_guest_event(rt, audio->callback, args)) return false;
    }
    return true;
}
