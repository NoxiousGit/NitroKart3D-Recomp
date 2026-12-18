typedef void (GL_APIENTRY *HdSampleStorage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void (GL_APIENTRY *HdSampleAttachment)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);

static void hd_release_msaa(Graphics *g) {
    const PFNGLDELETEFRAMEBUFFERSOESPROC delete_fbo =
        (PFNGLDELETEFRAMEBUFFERSOESPROC)eglGetProcAddress("glDeleteFramebuffersOES");
    const PFNGLDELETERENDERBUFFERSOESPROC delete_rbo =
        (PFNGLDELETERENDERBUFFERSOESPROC)eglGetProcAddress("glDeleteRenderbuffersOES");
    g->attach_rbo(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, g->color_rbo);
    g->attach_rbo(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, g->depth_rbo);
    if (g->hd_msaa_resolve) delete_fbo(1, &g->hd_msaa_resolve);
    if (g->hd_msaa_depth) delete_rbo(1, &g->hd_msaa_depth);
    if (g->hd_msaa_color) glDeleteTextures(1, &g->hd_msaa_color);
    g->hd_msaa_color = g->hd_msaa_depth = g->hd_msaa_resolve = 0;
}

// Configure the bound game drawable and keep its ordinary attachments for fallback.
static void hd_configure_msaa(Graphics *g, GLsizei height) {
    const GLsizei samples = (GLsizei)g->hd_samples_requested;
    if (!samples || g->hd_msaa_resolve || !g->color_rbo || !g->depth_rbo || !g->depth_format) return;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    const bool ext = extension_supported(extensions, "GL_EXT_multisampled_render_to_texture");
    const bool img = extension_supported(extensions, "GL_IMG_multisampled_render_to_texture");
    const HdSampleStorage storage = (!ext && !img) ? NULL : (HdSampleStorage)eglGetProcAddress(
        ext ? "glRenderbufferStorageMultisampleEXT" : "glRenderbufferStorageMultisampleIMG");
    const HdSampleAttachment attach = (!ext && !img) ? NULL : (HdSampleAttachment)eglGetProcAddress(
        ext ? "glFramebufferTexture2DMultisampleEXT" : "glFramebufferTexture2DMultisampleIMG");
    const PFNGLFRAMEBUFFERTEXTURE2DOESPROC attach_plain =
        (PFNGLFRAMEBUFFERTEXTURE2DOESPROC)eglGetProcAddress("glFramebufferTexture2DOES");
    GLint maximum = 0, old_texture = 0, actual = 0;
    GLenum status = 0, resolved = 0, error = GL_NO_ERROR;
    if (storage && attach && attach_plain && eglGetProcAddress("glDeleteFramebuffersOES") &&
        eglGetProcAddress("glDeleteRenderbuffersOES")) {
        glGetIntegerv(ext ? 0x8d57 : 0x9135, &maximum);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
        error = glGetError();
        if (!error && maximum >= samples) {
            const GLsizei width = g->width * drawable_scale(g);
            height *= drawable_scale(g);
            glGenTextures(1, &g->hd_msaa_color);
            glBindTexture(GL_TEXTURE_2D, g->hd_msaa_color);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            g->gen_rbo(1, &g->hd_msaa_depth);
            g->bind_rbo(GL_RENDERBUFFER_OES, g->hd_msaa_depth);
            storage(GL_RENDERBUFFER_OES, samples, g->depth_format, width, height);
            g->get_rbo(GL_RENDERBUFFER_OES, ext ? 0x8cab : 0x9133, &actual);
            attach(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, g->hd_msaa_color, 0, samples);
            g->attach_rbo(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, g->hd_msaa_depth);
            status = g->status_fbo(GL_FRAMEBUFFER_OES);
            g->gen_fbo(1, &g->hd_msaa_resolve);
            if (g->hd_msaa_resolve) {
                g->bind_fbo(GL_FRAMEBUFFER_OES, g->hd_msaa_resolve);
                attach_plain(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, g->hd_msaa_color, 0);
                resolved = g->status_fbo(GL_FRAMEBUFFER_OES);
            }
            g->bind_fbo(GL_FRAMEBUFFER_OES, g->drawable_fbo);
            g->bind_rbo(GL_RENDERBUFFER_OES, g->bound_rbo);
            glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
            error = glGetError();
            if (error || actual != samples || status != GL_FRAMEBUFFER_COMPLETE_OES ||
                resolved != GL_FRAMEBUFFER_COMPLETE_OES || !g->hd_msaa_color || !g->hd_msaa_depth) {
                hd_release_msaa(g);
                if (glGetError() != GL_NO_ERROR || g->status_fbo(GL_FRAMEBUFFER_OES) != GL_FRAMEBUFFER_COMPLETE_OES)
                    __android_log_print(ANDROID_LOG_ERROR, TAG, "HD MSAA fallback framebuffer incomplete");
            }
        }
    }
    __android_log_print(ANDROID_LOG_INFO, TAG,
        "HD drawable MSAA requested=%d active=%d extension=%s max=%d reported=%d draw=%04x resolve=%04x error=%04x",
        samples, g->hd_msaa_resolve ? actual : 0, ext ? "EXT" : img ? "IMG" : "none", maximum, actual,
        status, resolved, error);
}
