/* MediaPlayer compatibility for the original iMediaPlayer IMPs. */

static bool movie_jni_ok(JNIEnv *env) {
    if (!(*env)->ExceptionCheck(env)) return true;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return false;
}

static jmethodID movie_activity_method(Runtime *rt, const char *name, const char *signature) {
    JNIEnv *env = rt->activity->env;
    jclass cls = (*env)->GetObjectClass(env, rt->activity->clazz);
    if (!movie_jni_ok(env) || !cls) return NULL;
    jmethodID method = (*env)->GetMethodID(env, cls, name, signature);
    (*env)->DeleteLocalRef(env, cls);
    return movie_jni_ok(env) ? method : NULL;
}

static bool start_movie(Runtime *rt, const char *path) {
    JNIEnv *env = rt->activity->env;
    jmethodID method = movie_activity_method(rt, "playOriginalMovie", "(Ljava/lang/String;II)Z");
    if (!method) return false;
    jstring value = (*env)->NewStringUTF(env, path);
    if (!movie_jni_ok(env) || !value) return false;
    jboolean accepted = (*env)->CallBooleanMethod(env, rt->activity->clazz, method, value,
                                                 (jint)rt->movie.scaling, (jint)rt->movie.background);
    (*env)->DeleteLocalRef(env, value);
    return movie_jni_ok(env) && accepted;
}

static void skip_movie_on_touch(Runtime *rt) {
    JNIEnv *env = rt->activity->env;
    jmethodID method = movie_activity_method(rt, "skipOriginalMovie", "()Z");
    if (!method) return;
    (*env)->CallBooleanMethod(env, rt->activity->clazz, method);
    movie_jni_ok(env);
}

static bool pump_movie_notification(Runtime *rt) {
    if (!rt->movie.active) return true;
    JNIEnv *env = rt->activity->env;
    jmethodID method = movie_activity_method(rt, "takeOriginalMovieResult", "()I");
    if (!method) return false;
    jint result = (*env)->CallIntMethod(env, rt->activity->clazz, method);
    if (!movie_jni_ok(env)) return false;
    if (!result) return true;
    rt->movie.active = false;
    if (!rt->movie.observer) return true;
    if (!rt->movie.notification) rt->movie.notification = allocate(rt, find_class(GUEST_MOVIE_NOTIFICATION_CLASS));
    if (!rt->movie.notification) return false;
    const uint32_t args[4] = {rt->movie.observer, rt->movie.selector, rt->movie.notification, 0};
    __android_log_print(ANDROID_LOG_INFO, TAG, "original movie notification reason=%d observer=%08x", result, args[0]);
    return invoke_guest_event(rt, GUEST_MOVIE_FINISH_ENTRY, args);
}

static bool dispatch_movie_message(Runtime *rt, uint32_t receiver, uint32_t selector) {
    uint32_t *r = rt->guest.r;
    Object *object = find_object(rt, receiver);
    uint32_t cls = object ? object->cls : receiver;
    if (object && cls == GUEST_MEDIA_CLASS && selector != GUEST_SEL_MOVIE_RELEASE) {
        uint32_t impl;
        switch (selector) {
        case GUEST_SEL_MOVIE_STATUS: impl = GUEST_MOVIE_STATUS_ENTRY; break;
        case GUEST_SEL_MOVIE_STOP: impl = GUEST_MOVIE_STOP_ENTRY; break;
        case GUEST_SEL_MOVIE_FINISH: impl = GUEST_MOVIE_FINISH_ENTRY; break;
        case GUEST_SEL_MOVIE_PLAY: impl = GUEST_MOVIE_PLAY_ENTRY; break;
        default: return false;
        }
        enter(&rt->guest, impl);
        return true;
    }
    Object *argument = find_object(rt, r[2]);
    if (selector == GUEST_SEL_MOVIE_RELEASE && object &&
        (cls == STRING_CLASS || cls == GUEST_MOVIE_URL_CLASS || cls == GUEST_MOVIE_CONTROLLER_CLASS || cls == GUEST_MEDIA_CLASS)) {
        free(object->string);
        word(rt, receiver, 0);
        *object = (Object){0};
    } else if (object && cls == STRING_CLASS && selector == GUEST_SEL_MOVIE_CSTRING) {
        const char *text = vfs_path_argument(rt, r[2]);
        if (object->string || !text || !(object->string = strdup(text))) return false;
    } else if (object && cls == STRING_CLASS && selector == GUEST_SEL_MOVIE_APPEND && argument && argument->string) {
        if (!object->string) return false;
        char path[GUEST_PATH_BUFFER];
        int length = snprintf(path, sizeof path, "%s%s", object->string, argument->string);
        if (length < 0 || (size_t)length >= sizeof path || !(r[0] = make_string(rt, path, (size_t)length))) return false;
    } else if (object && ((cls == GUEST_MOVIE_URL_CLASS && selector == GUEST_SEL_MOVIE_FILE_URL) ||
                          (cls == GUEST_MOVIE_CONTROLLER_CLASS && selector == GUEST_SEL_MOVIE_CONTENT_URL))) {
        uint32_t required_class = cls == GUEST_MOVIE_URL_CLASS ? STRING_CLASS : GUEST_MOVIE_URL_CLASS;
        if (!argument || argument->cls != required_class || !argument->string || object->string ||
            !(object->string = strdup(argument->string))) return false;
    } else if (!object && cls == GUEST_MOVIE_COLOR_CLASS && selector == GUEST_SEL_MOVIE_WHITE) {
        if (!rt->movie.white) rt->movie.white = allocate(rt, find_class(cls));
        if (!(r[0] = rt->movie.white)) return false;
    } else if (!object && cls == GUEST_MOVIE_CENTER_CLASS && selector == GUEST_SEL_MOVIE_DEFAULT_CENTER) {
        if (!rt->movie.center) rt->movie.center = allocate(rt, find_class(cls));
        if (!(r[0] = rt->movie.center)) return false;
    } else if (object && cls == GUEST_MOVIE_CONTROLLER_CLASS && selector == GUEST_SEL_MOVIE_SCALING) {
        if (r[2] != 2) return false;
        rt->movie.scaling = r[2];
    } else if (object && cls == GUEST_MOVIE_CONTROLLER_CLASS && selector == GUEST_SEL_MOVIE_BACKGROUND) {
        if (!rt->movie.white || r[2] != rt->movie.white) return false;
        rt->movie.background = UINT32_MAX;
    } else if (object && cls == GUEST_MOVIE_CENTER_CLASS && selector == GUEST_SEL_MOVIE_ADD_OBSERVER) {
        const uint32_t *stack = guest_memory(rt, r[13], 8);
        Object *controller = stack ? find_object(rt, stack[1]) : NULL;
        if (!stack || stack[0] != rt->movie.name || !controller || controller->cls != GUEST_MOVIE_CONTROLLER_CLASS ||
            !argument || argument->cls != GUEST_MEDIA_CLASS || r[3] != GUEST_SEL_MOVIE_FINISH || rt->movie.observer) return false;
        rt->movie.observer = r[2];
        rt->movie.selector = r[3];
        rt->movie.controller = stack[1];
    } else if (object && cls == GUEST_MOVIE_CENTER_CLASS && selector == GUEST_SEL_MOVIE_REMOVE_OBSERVER) {
        const uint32_t *stack = guest_memory(rt, r[13], 4);
        if (!stack || *stack != rt->movie.controller || r[2] != rt->movie.observer || r[3] != rt->movie.name) return false;
        rt->movie.observer = 0;
        rt->movie.selector = 0;
    } else if (object && cls == GUEST_MOVIE_CONTROLLER_CLASS && selector == GUEST_SEL_MOVIE_PLAY_PLAYER) {
        if (rt->movie.active || receiver != rt->movie.controller || !object->string || !start_movie(rt, object->string)) return false;
        rt->movie.active = true;
        __android_log_print(ANDROID_LOG_INFO, TAG, "original movie started from %s", object->string);
    } else if (object && cls == GUEST_MOVIE_CONTROLLER_CLASS && selector == GUEST_SEL_MOVIE_STOP_PLAYER) {
        JNIEnv *env = rt->activity->env;
        jmethodID method = movie_activity_method(rt, "stopOriginalMovie", "()V");
        if (!method || receiver != rt->movie.controller) return false;
        (*env)->CallVoidMethod(env, rt->activity->clazz, method);
        if (!movie_jni_ok(env)) return false;
    } else {
        return false;
    }
    enter(&rt->guest, r[14]);
    return true;
}
