/* Darwin libc bridge for the original PFile startup path. */

static const char *vfs_path_argument(Runtime *rt, uint32_t address) {
    if (address == GUEST_VFS_FILENAME) return "data.vfs";
#if GUEST_HAS_VFS_FONTS
    static const struct { uint32_t address; const char *name; } startup_paths[] = GUEST_STARTUP_RESOURCE_PATHS;
    for (size_t i = 0; i < sizeof startup_paths / sizeof *startup_paths; ++i)
        if (address == startup_paths[i].address) return startup_paths[i].name;
#elif GUEST_HAS_VFS_MEMBERS
    if (address == GUEST_FONT_FILENAME) return "data\\fonts\\font1.fnt";
#endif
    return guest_c_string(rt, address);
}

static int open_vfs_archive(Runtime *rt) {
    if (rt->archive_fd >= 0) return -1;
    int fd = openat(rt->bundle_fd, "data.vfs", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != 6858192) {
            close(fd);
            return -1;
        }
        rt->archive_fd = fd;
        __android_log_print(ANDROID_LOG_INFO, TAG, "PFile original open data.vfs fd=%d bytes=%lld", fd,
                            (long long)st.st_size);
    }
    return fd;
}

#if GUEST_HAS_VFS_MEMBERS
static int open_loose_resource(int root, const char *relative) {
    char path[GUEST_PATH_BUFFER];
    size_t length = strlen(relative);
    if (length >= sizeof path) { errno = ENAMETOOLONG; return -1; }
    memcpy(path, relative, length + 1);
    int parent = root;
    int fd;
    for (char *part = path;;) {
        char *slash = strchr(part, '/');
        if (slash) *slash = 0;
        if (!*part || !strcmp(part, ".") || !strcmp(part, "..")) {
            errno = EINVAL;
            fd = -1;
        } else {
            fd = openat(parent, part, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | (slash ? O_DIRECTORY : O_NONBLOCK));
        }
        int error = errno;
        if (parent != root) close(parent);
        if (fd < 0) { errno = error; return -1; }
        if (!slash) break;
        parent = fd;
        part = slash + 1;
    }
    struct stat status;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) { close(fd); errno = EINVAL; return -1; }
    return fd;
}

#ifdef IFUSE_HD_MODERN
/* AudioManager sample 28 is it006.psn. Keep Fuse's own load/play path and timing. */
static int open_hd_shield_spawn(const Runtime *rt, const char *relative) {
    if (!rt->hd_enabled || !rt->hd_managed_packs || strcmp(relative, "data/audio/sfx/it006.psn"))
        return -1;
    const char *root = hd_pack_root(rt, true);
    if (!root) return -1;
    const int dir = open(root, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (dir < 0) return -1;
    const int fd = open_loose_resource(dir, "hd-effects/shield-spawn.psn");
    close(dir);
    if (fd < 0) return -1;
    static const uint8_t expected[16] = {
        'P','S','N','D', 0x10,0x84,0x01,0x00, 0x06,0x00,0x03,0x00, 0x44,0xac,0x02,0x10
    };
    uint8_t header[sizeof expected];
    struct stat metadata;
    if (fstat(fd, &metadata) != 0 || metadata.st_size != 99352 ||
        pread(fd, header, sizeof header, 0) != sizeof header || memcmp(header, expected, sizeof header)) {
        close(fd);
        __android_log_print(ANDROID_LOG_WARN, TAG, "HD shield activation rejected; using original audio");
        return -1;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "HD shield activation mapped sample=28 PSND stereo 44100");
    return fd;
}
#endif
#endif

#ifdef GUEST_VFS_REMOVE_GHOST
static int remove_original_ghost(Runtime *rt, const char *path) {
    const char *base = getenv("FUSEAPP_SAVEPATH");
    if (!base || !path || strncmp(path, base, strlen(base))) return -1;
    const char *relative = path + strlen(base);
    // GhostCart::CreateFileName emits saves/gst%02d.dat for the original reset loop.
    if (strlen(relative) != 15 || memcmp(relative, "saves/gst", 9) ||
        relative[9] < '0' || relative[9] > '9' || relative[10] < '0' || relative[10] > '9' ||
        strcmp(relative + 11, ".dat")) return -1;
    int documents = openat(rt->bundle_fd, "../Documents", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (documents < 0) return -1;
    int saves = openat(documents, "saves", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    close(documents);
    if (saves < 0) return -1;
    struct stat status;
    const char *name = relative + sizeof "saves/" - 1;
    int result = fstatat(saves, name, &status, AT_SYMLINK_NOFOLLOW);
    if (!result) result = S_ISREG(status.st_mode) ? unlinkat(saves, name, 0) : -1;
    close(saves);
    return result;
}
#endif

#if GUEST_HAS_VFS_SETTINGS
#if GUEST_HAS_RECORD_PERSISTENCE
static bool is_record_save(const char *relative) {
    if (strncmp(relative, "saves/", 6)) return false;
    const char *name = relative + 6;
    const char *number = !strncmp(name, "gst", 3) ? name + 3 : *name == 't' ? name + 1 : NULL;
    if (!number || strlen(name) != 9 || strcmp(name + 5, ".dat")) return false;
    while (number != name + 5) {
        if (*number < '0' || *number > '9') return false;
        ++number;
    }
    return true;
}
#endif

static const char *saved_relative_path(const char *path) {
    const char *base = getenv("FUSEAPP_SAVEPATH");
    return base && path && !strncmp(path, base, strlen(base)) ? path + strlen(base) : NULL;
}

static int open_saved_resource(Runtime *rt, const char *path) {
    const char *relative = saved_relative_path(path);
    if (!relative) return -1;
    const bool settings = !strcmp(relative, "settings.dat");
    if (!settings
#if GUEST_HAS_VFS_MENU_INIT_TAIL
        && strcmp(relative, "saves/state.sav")
#endif
#if GUEST_HAS_RECORD_PERSISTENCE
        && !is_record_save(relative)
#endif
    ) return -1;
    const int dir = openat(rt->bundle_fd, "../Documents", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    const int fd = dir < 0 ? -1 : open_loose_resource(dir, relative);
    const int error = fd < 0 ? errno : 0;
    if (dir >= 0) close(dir);
    if (fd >= 0) {
        rt->loose_font_fd = fd;
        snprintf(rt->loose_resource_path, sizeof rt->loose_resource_path, "Documents/%s", relative);
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "original %s open Documents/%s fd=%d errno=%d",
                        settings ? "settings" : "game state", relative, fd, error);
    return fd;
}
#endif

#if GUEST_HAS_VFS_PREFERENCES
enum { SETTINGS_PAYLOAD = 208, SETTINGS_CHECKSUM = 4 };

static int open_settings_write(Runtime *rt, const char *path, uint32_t mode) {
    const char *relative = saved_relative_path(path);
    if (rt->settings_write_fd >= 0 || !relative || mode != 0644) return -1;
    const bool settings = !strcmp(relative, "settings.dat");
    if (!settings
#if GUEST_HAS_RECORD_PERSISTENCE
        && !is_record_save(relative)
#endif
    ) return -1;
    int dir = openat(rt->bundle_fd, "../Documents", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (dir < 0) return -1;
    const char *name = relative;
#if GUEST_HAS_RECORD_PERSISTENCE
    if (!settings) {
        const int saves = openat(dir, "saves", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
        close(dir);
        if (saves < 0) return -1;
        dir = saves;
        name += 6;
    }
#endif
    struct stat existing;
    const int lookup = fstatat(dir, name, &existing, AT_SYMLINK_NOFOLLOW);
    if ((lookup == 0 && !S_ISREG(existing.st_mode)) || (lookup < 0 && errno != ENOENT)) {
        close(dir);
        return -1;
    }
    int fd = -1;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        snprintf(rt->settings_temporary, sizeof rt->settings_temporary,
                 ".settings-aot-%ld-%u", (long)getpid(), attempt);
        const int access = settings ? O_WRONLY : O_RDWR;
        fd = openat(dir, rt->settings_temporary, access | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    const int error = fd < 0 ? errno : 0;
    __android_log_print(ANDROID_LOG_INFO, TAG, "original save create Documents/%s fd=%d errno=%d", relative, fd, error);
    if (fd < 0) {
        close(dir);
        return -1;
    }
    rt->settings_directory = dir;
    rt->settings_write_fd = fd;
    rt->settings_written = 0;
#if GUEST_HAS_RECORD_PERSISTENCE
    snprintf(rt->record_file, sizeof rt->record_file, "%s", settings ? "" : name);
#endif
    return fd;
}

static bool has_record_write(const Runtime *rt) {
#if GUEST_HAS_RECORD_PERSISTENCE
    return rt->record_file[0] != '\0';
#else
    (void)rt;
    return false;
#endif
}

#if GUEST_HAS_RECORD_PERSISTENCE
static bool publish_record_write(Runtime *rt) {
    uint32_t header[3];
    struct stat status;
    const int fd = rt->settings_write_fd;
    if (pread(fd, header, sizeof header, 0) != sizeof header || fstat(fd, &status) != 0) return false;
    // The guest PZStream finalizes PLZP by backpatching both sizes before PFile closes.
    const uint32_t original_size = header[1];
    const bool ghost = rt->record_file[0] == 'g';
    const bool size_valid = ghost ? original_size >= 48 && (original_size - 48) % 10 == 0 : original_size == 112;
    if (memcmp(header, "PLZP", 4) || !size_valid || !header[2] ||
        (off_t)header[2] + (off_t)sizeof header != status.st_size) return false;
    const int dir = rt->settings_directory;
    if (fsync(fd) != 0 || renameat(dir, rt->settings_temporary, dir, rt->record_file) != 0) return false;
    rt->settings_temporary[0] = '\0';
    if (fsync(dir) != 0) return false;
    __android_log_print(ANDROID_LOG_INFO, TAG, "original save published Documents/saves/%s bytes=%lld",
                        rt->record_file, (long long)status.st_size);
    return true;
}
#endif

static int close_settings_write(Runtime *rt, bool commit) {
    bool published = true;
#if GUEST_HAS_RECORD_PERSISTENCE
    if (has_record_write(rt)) {
        published = commit && publish_record_write(rt);
        if (commit && !published)
            __android_log_print(ANDROID_LOG_ERROR, TAG, "original save publish failed for %s", rt->record_file);
        rt->record_file[0] = '\0';
    }
#else
    (void)commit;
#endif
    int result = close(rt->settings_write_fd);
    if (rt->settings_temporary[0]) {
        unlinkat(rt->settings_directory, rt->settings_temporary, 0);
        result = -1;
    }
    close(rt->settings_directory);
    rt->settings_directory = -1;
    rt->settings_write_fd = -1;
    return published ? result : -1;
}

static bool preserve_original_settings(int dir, const char *transaction) {
    const char *backup = "settings.dat.pre-recomp";
    struct stat status;
    if (fstatat(dir, backup, &status, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISREG(status.st_mode)) return true;
        errno = EINVAL;
        return false;
    }
    if (errno != ENOENT) return false;
    int source = openat(dir, "settings.dat", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (source < 0) return errno == ENOENT;
    char pending[64];
    snprintf(pending, sizeof pending, "%s.backup", transaction);
    int destination = -1;
    int error = 0;
    if (fstat(source, &status) != 0) error = errno;
    else if (!S_ISREG(status.st_mode)) error = EINVAL;
    if (!error) {
        destination = openat(dir, pending, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (destination < 0) error = errno;
    }
    off_t copied = 0;
    while (!error && copied < status.st_size) {
        size_t count = status.st_size - copied > 65536 ? 65536 : (size_t)(status.st_size - copied);
        ssize_t result = sendfile(destination, source, &copied, count);
        if (result < 0 && errno != EINTR) error = errno;
        else if (result == 0) error = EIO;
    }
    close(source);
    if (destination >= 0) {
        if (!error && fsync(destination) != 0) error = errno;
        if (close(destination) != 0 && !error) error = errno;
        if (!error && syscall(SYS_renameat2, dir, pending, dir, backup, RENAME_NOREPLACE) != 0) error = errno;
        if (error) unlinkat(dir, pending, 0);
    }
    if (error) {
        errno = error;
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "original settings backup preserved bytes=%lld", (long long)copied);
    return true;
}

static uint32_t write_settings_original(Runtime *rt, uint32_t fd, uint32_t address, uint32_t count) {
    const uint32_t offset = rt->settings_written;
    if (rt->settings_write_fd < 0 || fd != (uint32_t)rt->settings_write_fd) return UINT32_MAX;
    const bool record = has_record_write(rt);
    const void *bytes = guest_memory(rt, address, count);
#if GUEST_HAS_RECORD_PERSISTENCE
    // Original PZStream writes its PLZP magic from Mach-O's read-only string section.
    if (record && !bytes) bytes = guest_readable_memory(rt, address, count);
#endif
    if (!bytes) return UINT32_MAX;
    if (!record && !((offset == 0 && count == SETTINGS_PAYLOAD) ||
                     (offset == SETTINGS_PAYLOAD && count == SETTINGS_CHECKSUM))) return UINT32_MAX;
    ssize_t written;
    do {
        written = write((int)fd, bytes, count);
    } while (written < 0 && errno == EINTR);
    if (record) return (uint32_t)written;
    if (written > 0) rt->settings_written += (uint32_t)written;
    __android_log_print(ANDROID_LOG_INFO, TAG, "PFile original write settings.dat offset=%u request=%u result=%zd",
                        offset, count, written);
    if (rt->settings_written == SETTINGS_PAYLOAD + SETTINGS_CHECKSUM) {
        int dir = rt->settings_directory;
        if (fsync((int)fd) < 0 || !preserve_original_settings(dir, rt->settings_temporary) ||
            renameat(dir, rt->settings_temporary, dir, "settings.dat") != 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "original settings publish failed errno=%d", errno);
            return UINT32_MAX;
        }
        rt->settings_temporary[0] = '\0';
        if (fsync(dir) != 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "original settings directory sync failed errno=%d", errno);
            return UINT32_MAX;
        }
        __android_log_print(ANDROID_LOG_INFO, TAG, "original settings published bytes=%u", rt->settings_written);
    }
    return (uint32_t)written;
}
#endif

static int open_vfs_path(Runtime *rt, const char *path, uint32_t flags) {
    if (!path || flags != 0 || rt->bundle_fd < 0) return -1;
    const size_t prefix = strlen(rt->resource_path);
    if (strncmp(path, rt->resource_path, prefix) || path[prefix] != '/') {
#if GUEST_HAS_VFS_SETTINGS
        return rt->loose_font_fd < 0 ? open_saved_resource(rt, path) : -1;
#else
        return -1;
#endif
    }
    const char *relative = path + prefix + 1;
    if (!strcmp(relative, "data.vfs")) return open_vfs_archive(rt);
#if GUEST_HAS_VFS_MEMBERS
    if ((!strncmp(relative, "data/", 5) || (GUEST_HAS_VFS_SETTINGS && !strcmp(relative, "settings.dat")) ||
         (GUEST_HAS_VFS_MESH && !strcmp(relative, "config.txt"))) &&
        rt->loose_font_fd < 0) {
        int fd = -1;
#ifdef IFUSE_HD_MODERN
        fd = open_hd_shield_spawn(rt, relative);
#endif
        if (fd < 0) fd = open_loose_resource(rt->bundle_fd, relative);
        const int error = fd < 0 ? errno : 0;
        rt->loose_font_fd = fd;
        if (fd >= 0) memcpy(rt->loose_resource_path, relative, strlen(relative) + 1);
        __android_log_print(ANDROID_LOG_INFO, TAG, "PFile original loose %s open path=%s fd=%d errno=%d",
                            !strncmp(relative, "data/fonts/", 11) ? "font" : "resource", relative, fd, error);
        return fd;
    }
#endif
    return -1;
}

static const char *vfs_open_name(Runtime *rt, uint32_t fd) {
    if (rt->archive_fd >= 0 && fd == (uint32_t)rt->archive_fd) return "data.vfs";
#if GUEST_HAS_VFS_MEMBERS
    if (rt->loose_font_fd >= 0 && fd == (uint32_t)rt->loose_font_fd) return rt->loose_resource_path;
#endif
    return NULL;
}

static uint32_t vfs_read_original(Runtime *rt, uint32_t fd, uint32_t address, uint32_t count) {
    void *buffer = guest_memory(rt, address, count);
    const char *name = vfs_open_name(rt, fd);
    if (!buffer || !name) return UINT32_MAX;
    off_t start = GUEST_RELEASE ? 0 : lseek((int)fd, 0, SEEK_CUR);
    ssize_t received;
    do {
        received = read((int)fd, buffer, count);
    } while (received < 0 && errno == EINTR);
    if (!GUEST_RELEASE && received >= 0) {
        uint32_t fnv = 2166136261u;
        for (size_t i = 0; i < (size_t)received; ++i)
            fnv = (fnv ^ ((const uint8_t *)buffer)[i]) * 16777619u;
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "PFile original read %s offset=%lld request=%u result=%zd fnv1a=%08x",
                            name, (long long)start, count, received, fnv);
    }
    return (uint32_t)received;
}

static bool dispatch_vfs_import(Runtime *rt, uint32_t pc) {
    uint32_t *r = rt->guest.r;
#if GUEST_MESH_SYSCTL
    if (pc == GUEST_MESH_SYSCTL) {
        const uint32_t *new_size = guest_memory(rt, r[13], sizeof(uint32_t));
        uint32_t *old_size = guest_memory(rt, r[2], sizeof(uint32_t));
        if (r[0] != GUEST_MESH_HW_MACHINE || !old_size || !new_size || r[3] || *new_size)
            return false;
        char model[PROP_VALUE_MAX];
        int length = __system_property_get("ro.product.model", model);
        uint32_t capacity = *old_size;
        *old_size = length > 0 ? (uint32_t)length + 1 : 0;
        char *destination = r[1] ? guest_memory(rt, r[1], *old_size) : NULL;
        if (length <= 0 || (r[1] && (!destination || capacity < *old_size))) {
            r[0] = UINT32_MAX;
        } else {
            if (destination) memcpy(destination, model, *old_size);
            __android_log_print(ANDROID_LOG_INFO, TAG, "Darwin hw.machine via Android model=%s bytes=%u copied=%d",
                                model, *old_size, destination != NULL);
            r[0] = 0;
        }
    } else
#endif
    if (pc == GUEST_VFS_GETENV) {
        const bool app = r[0] == GUEST_APP_ENV;
        if (!app && r[0] != GUEST_SAVE_ENV) return false;
        const char *value = getenv(app ? "FUSEAPPPATH" : "FUSEAPP_SAVEPATH");
        r[0] = 0;
        if (value) {
            size_t count = strlen(value) + 1;
            uint32_t offset = app ? GUEST_VFS_ENV_OFFSET : GUEST_VFS_SAVE_ENV_OFFSET;
            if (count > GUEST_PATH_BUFFER) return false;
            memcpy(guest_memory(rt, GUEST_BASE + offset, count), value, count);
            r[0] = GUEST_BASE + offset;
        }
    } else if (pc == GUEST_VFS_SPRINTF || pc == GUEST_VFS_STRCPY) {
        const bool format = pc == GUEST_VFS_SPRINTF;
        char *output = guest_memory(rt, r[0], GUEST_PATH_BUFFER);
        if (!output || (format && r[1] != GUEST_VFS_PATH_FORMAT)) return false;
        const char *first = vfs_path_argument(rt, format ? r[2] : r[1]);
        const char *second = format ? vfs_path_argument(rt, r[3]) : "";
        char result[GUEST_PATH_BUFFER];
        if (!first || !second) return false;
        int length = snprintf(result, sizeof result, "%s%s", first, second);
        if (length < 0 || (size_t)length >= sizeof result) return false;
        memcpy(output, result, (size_t)length + 1);
        if (format) r[0] = (uint32_t)length;
    } else if (pc == GUEST_VFS_OPEN) {
#if GUEST_HAS_VFS_PREFERENCES
        const char *path = guest_c_string(rt, r[0]);
        if (path && r[1] == 0x601 && ((r[14] & ~1u) - 4u) == 0x7d938)
            r[0] = (uint32_t)open_settings_write(rt, path, r[2]);
        else
#endif
        r[0] = (uint32_t)open_vfs_path(rt, guest_c_string(rt, r[0]), r[1]);
    } else if (pc == GUEST_VFS_READ) {
        r[0] = vfs_read_original(rt, r[0], r[1], r[2]);
#ifdef GUEST_VFS_REMOVE_GHOST
    } else if (pc == GUEST_VFS_REMOVE_GHOST) {
        if ((r[14] & ~1u) != 0x7d788u) return false;
        r[0] = (uint32_t)remove_original_ghost(rt, guest_c_string(rt, r[0]));
#endif
#if GUEST_HAS_VFS_SETTINGS
    } else if (pc == GUEST_VFS_FSTAT) {
        struct stat metadata;
        if (!guest_memory(rt, r[1], 0x6c)) return false;
        if (!vfs_open_name(rt, r[0]) || fstat((int)r[0], &metadata) != 0 ||
            metadata.st_size < 0 || metadata.st_size > INT32_MAX) r[0] = UINT32_MAX;
        else {
            word(rt, r[1] + 0x3c, (uint32_t)metadata.st_size);
            r[0] = 0;
        }
#endif
#if GUEST_HAS_VFS_PREFERENCES
    } else if (pc == GUEST_VFS_MKDIR) {
        const char *path = guest_c_string(rt, r[0]);
        const char *base = getenv("FUSEAPP_SAVEPATH");
        const uint32_t site = (r[14] & ~1u) - 4u;
        if (!path || !base) return false;
        if (site == 0x7d8c8 && !strcmp(path, base)) {
            r[0] = (uint32_t)mkdirat(rt->bundle_fd, "../Documents", r[1] & 0777u);
#if GUEST_HAS_VFS_MESH
        } else if (site == 0x7d710 && !strncmp(path, base, strlen(base)) &&
                   !strcmp(path + strlen(base), "saves")) {
            int documents = openat(rt->bundle_fd, "../Documents", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            int result = documents < 0 ? -1 : mkdirat(documents, "saves", r[1] & 0777u);
            int error = result < 0 ? errno : 0;
            if (documents >= 0) close(documents);
            __android_log_print(ANDROID_LOG_INFO, TAG, "PFile original mkdir Documents/saves result=%d errno=%d",
                                result, error);
            r[0] = (uint32_t)result;
#endif
        } else return false;
    } else if (pc == GUEST_VFS_WRITE) {
        if (((r[14] & ~1u) - 4u) != 0x7d818) return false;
        r[0] = write_settings_original(rt, r[0], r[1], r[2]);
#endif
#if GUEST_HAS_VFS_TITLE
    } else if (pc == GUEST_TITLE_DIVDI3) {
        const int64_t first = (int64_t)(int32_t)r[1] * INT64_C(4294967296) + r[0];
        const int64_t second = (int64_t)(int32_t)r[3] * INT64_C(4294967296) + r[2];
        if (!second || (first == INT64_MIN && second == -1)) return false;
        const uint64_t result = (uint64_t)(first / second);
        r[0] = (uint32_t)result;
        r[1] = (uint32_t)(result >> 32);
#endif
#if GUEST_HAS_VFS_EFFECTS
    } else if (pc == GUEST_VFS_MULDI3) {
        // The static call graph checks the import. The ARM32 multiply ABI is independent of its caller.
        const uint64_t first = (uint64_t)r[1] << 32 | r[0];
        const uint64_t second = (uint64_t)r[3] << 32 | r[2];
        const uint64_t result = first * second;
        r[0] = (uint32_t)result;
        r[1] = (uint32_t)(result >> 32);
#endif
#if GUEST_HAS_VFS_PNG_DECODE
    } else if (pc == GUEST_VFS_SMOD) {
        if (!r[1]) return false;
        r[0] = (uint32_t)((int64_t)(int32_t)r[0] % (int32_t)r[1]);
#endif
#if GUEST_HAS_VFS_TEXTURE
    } else if (pc == GUEST_VFS_CLOSE) {
        const uint32_t fd = r[0];
#if GUEST_HAS_VFS_PREFERENCES
        if (rt->settings_write_fd >= 0 && fd == (uint32_t)rt->settings_write_fd) {
            r[0] = (uint32_t)close_settings_write(rt, true);
            enter(&rt->guest, r[14]);
            return true;
        }
#endif
        if (!vfs_open_name(rt, fd)) return false;
        if (fd == (uint32_t)rt->archive_fd) rt->archive_fd = -1;
        else rt->loose_font_fd = -1;
        r[0] = (uint32_t)close((int)fd);
#endif
#if GUEST_HAS_VFS_MEMBERS
    } else if (pc == GUEST_VFS_LSEEK) {
        // Darwin ARM32 passes the low/high halves of off_t in r1/r2 and whence in r3.
        int64_t offset = (int64_t)(int32_t)r[2] * INT64_C(4294967296) + r[1];
        const char *name = vfs_open_name(rt, r[0]);
#if GUEST_HAS_RECORD_PERSISTENCE
        if (!name && rt->settings_write_fd >= 0 && r[0] == (uint32_t)rt->settings_write_fd && has_record_write(rt))
            name = rt->record_file;
#endif
        int64_t position = name && r[3] <= SEEK_END ? lseek64((int)r[0], offset, (int)r[3]) : -1;
#ifdef IFUSE_HD_EXPERIMENT
        if (r[0] == (uint32_t)rt->archive_fd && position >= 0) {
            rt->hd_last_vfs_seek = position;
#ifdef IFUSE_HD_MODERN
            /* The authorized VFS's level members. A level seek precedes its texture uploads;
             * any other known level clears the Egypt 1-specific selection. */
            switch (position) {
                case 2780378:
                    if (!rt->hd_menu_track && rt->graphics.probe.updates)
                        hd_model_capture_next_epoch(&rt->graphics);
                    rt->hd_menu_track = true;
                    rt->hd_egypt1_track = rt->hd_adven1_track = false;
                    rt->hd_scene_vfs_offset = (uint32_t)position;
                    break;
                case 3781803: rt->hd_egypt1_track = true; rt->hd_adven1_track = rt->hd_menu_track = false;
                    rt->hd_scene_vfs_offset = (uint32_t)position; break;
                case 284680: rt->hd_adven1_track = true; rt->hd_egypt1_track = rt->hd_menu_track = false;
                    rt->hd_scene_vfs_offset = (uint32_t)position; break;
                case 3696152: case 3874980: case 4021681:
                case 2897304: case 2941444: case 3105601:
                case 376645: case 503563:
                case 1280924: case 1407793: case 1501489:
                    rt->hd_egypt1_track = rt->hd_adven1_track = rt->hd_menu_track = false;
                    rt->hd_scene_vfs_offset = position == 3696152 ? 0 : (uint32_t)position;
                    break;
            }
#endif
        }
#endif
        if (position >= 0)
            __android_log_print(ANDROID_LOG_INFO, TAG, "PFile original seek %s offset=%lld result=%lld",
                                name, (long long)offset, (long long)position);
        r[0] = (uint32_t)position;
        r[1] = (uint32_t)((uint64_t)position >> 32);
#endif
#if GUEST_HAS_VFS_DECODE
    } else if (pc == GUEST_VFS_UMOD) {
        if (r[1] == 0) return false;
        r[0] %= r[1];
    } else if (pc == GUEST_DISPLAY_MEMCPY) {
        if (!r[2]) {
            enter(&rt->guest, r[14]);
            return true;
        }
        void *output = guest_memory(rt, r[0], r[2]);
        const void *input = guest_readable_memory(rt, r[1], r[2]);
        if (!output || !input) return false;
        memmove(output, input, r[2]);
#endif
#if GUEST_HAS_VFS_SCENE
    } else if (pc == GUEST_SCENE_MEMSET) {
        void *output = guest_memory(rt, r[0], r[2]);
        if (!output) return false;
        memset(output, (unsigned char)r[1], r[2]);
#endif
    } else {
        return false;
    }
    enter(&rt->guest, r[14]);
    return true;
}
