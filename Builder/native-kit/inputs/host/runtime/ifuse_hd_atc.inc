enum { HD_ATC_RGB = 0x8c92, HD_ATC_RGBA = 0x87ee };

static bool hd_atc_supported(Graphics *g) {
    if (!g->hd_atc_checked) {
        g->hd_atc_checked = true;
        g->hd_atc_available = extension_supported((const char *)glGetString(GL_EXTENSIONS),
                                                  "GL_AMD_compressed_ATC_texture");
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD ATC extension=%d", g->hd_atc_available);
    }
    return g->hd_atc_available;
}

static size_t hd_atc_size(unsigned width, unsigned height, GLenum format) {
    return (size_t)((width + 3) / 4) * ((height + 3) / 4) * (format == HD_ATC_RGB ? 8 : 16);
}

static bool hd_atc_level(unsigned width, unsigned height, GLenum format, unsigned level,
                         size_t bytes, const void *blocks) {
    glCompressedTexImage2D(GL_TEXTURE_2D, level, format, width, height, 0, (GLsizei)bytes, blocks);
    const GLenum error = glGetError();
    if (error)
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD ATC fallback format=%04x %ux%u level=%u error=%04x",
                            format, width, height, level, error);
    return error == GL_NO_ERROR;
}

static uint32_t hd_atc_word(const uint8_t *data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

/* Upload a validated KTX v1 container to the currently bound texture.
   Validate the complete mip chain before changing any GL state. */
static bool hd_atc_ktx(const uint8_t *bytes, size_t size, unsigned width, unsigned height, bool mipmaps) {
    static const uint8_t magic[] = {0xab, 'K','T','X',' ','1','1',0xbb,0x0d,0x0a,0x1a,0x0a};
    if (size < 68 || !width || !height || width > 4096 || height > 4096 ||
        memcmp(bytes, magic, sizeof magic) || hd_atc_word(bytes + 12) != 0x04030201u ||
        hd_atc_word(bytes + 16) || hd_atc_word(bytes + 20) != 1 || hd_atc_word(bytes + 24) ||
        hd_atc_word(bytes + 36) != width || hd_atc_word(bytes + 40) != height ||
        hd_atc_word(bytes + 44) || hd_atc_word(bytes + 48) || hd_atc_word(bytes + 52) != 1) return false;
    const GLenum format = hd_atc_word(bytes + 28);
    if (format != HD_ATC_RGB && format != HD_ATC_RGBA) return false;
    if (hd_atc_word(bytes + 32) != (format == HD_ATC_RGB ? GL_RGB : GL_RGBA)) return false;
    const unsigned levels = hd_atc_word(bytes + 56);
    const unsigned full = 32u - (unsigned)__builtin_clz(width > height ? width : height);
    const size_t header = 64u + (size_t)hd_atc_word(bytes + 60);
    if (header > size || (levels != 1 && levels != full) || (mipmaps && levels != full)) return false;
    size_t offset = header;
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned w = width, h = height;
        offset = header;
        for (unsigned level = 0; level < levels; ++level) {
            const size_t expected = hd_atc_size(w, h, format);
            if (size - offset < 4 || expected > size - offset - 4 ||
                hd_atc_word(bytes + offset) != expected) return false;
            if (pass && (level == 0 || mipmaps) &&
                !hd_atc_level(w, h, format, level, expected, bytes + offset + 4)) return false;
            offset += 4 + expected;
            if (w > 1) w /= 2;
            if (h > 1) h /= 2;
        }
        if (offset != size) return false;
    }
    return true;
}

static bool hd_atc_file(Graphics *g, const char *path, unsigned width, unsigned height, bool mipmaps) {
    if (!hd_atc_supported(g)) return false;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat info;
    const size_t limit = (24u << 20);
    void *mapping = MAP_FAILED;
    if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_size >= 68 && (uint64_t)info.st_size <= limit)
        mapping = mmap(NULL, (size_t)info.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (mapping == MAP_FAILED) return false;
    const size_t size = (size_t)info.st_size;
    const bool uploaded = hd_atc_ktx(mapping, size, width, height, mipmaps);
    munmap(mapping, size);
    if (uploaded)
        __android_log_print(ANDROID_LOG_INFO, TAG, "HD ATC image %ux%u mip=%d size=%zu", width, height, mipmaps, size);
    return uploaded;
}
