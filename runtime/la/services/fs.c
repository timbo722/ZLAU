/*
 * fs.c - "fsp-srv", the filesystem service.
 *
 *   IStorage     a block of bytes: the game's RomFS (romfs.c builds it from the dump folder)
 *   IFileSystem  files and folders: save data, kept in a folder on the phone (or PC)
 *   IFile, IDirectory
 *
 * Save data goes to $LAA_SAVE_DIR, or ~/.local/share/ZLAU/save, then
 * <program id>/<user id>/. Paths from the game are absolute inside the mounted filesystem
 * ("/save.bin"); ".." is refused so the game can't reach outside its folder.
 *
 * Save data is kept as on the Switch, where changes count only once the game says that it is done (it "commits" them). How: (ZLAU) see saves.c. The way before that is still here, for
 * ZLAU_SAVE_BEHIND=0 (the game waits while the whole save is copied) and for games that make folders in their saves:
 * the first change after a commit leaves a mark (<folder>.dirty), and a commit copies the folder to
 * <folder>.committed and removes the mark. Mounted with the mark still there (the app died between
 * a change and its commit), the folder is put back as last committed; what was there is kept in
 * <folder>.uncommitted-<time>. So a crash while saving never leaves a half-written save.
 * switchbrew.org/wiki/Filesystem_services
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: posix.h, os.h, saves.h, smaller buffers (the Wii U's thread stacks are small).
 */
#define _DEFAULT_SOURCE
#include "services.h"
#include <time.h>
#include "kernel.h"
#include "romfs.h"
#include "posix.h"
#include "saves.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FS_RESULT(desc) MAKE_RESULT(2, desc)
#define RESULT_PATH_NOT_FOUND      FS_RESULT(1)
#define RESULT_PATH_ALREADY_EXISTS FS_RESULT(2)
#define RESULT_TARGET_NOT_FOUND    FS_RESULT(1002)
#define RESULT_OUT_OF_RANGE        FS_RESULT(3005)
#define RESULT_INVALID_PATH        FS_RESULT(6001)

#define FS_PATH_MAX 0x301

static uint32_t errno_result(void) {
    return errno == ENOENT || errno == ENOTDIR ? RESULT_PATH_NOT_FOUND
         : errno == EEXIST || errno == ENOTEMPTY ? RESULT_PATH_ALREADY_EXISTS : FS_RESULT(4000);
}

/* mkdir -p */
static int make_dirs(const char *path) {
    char tmp[640];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    }
    return mkdir(tmp, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

/* ================================================================ RomFS as IStorage */
static void romfs_storage_dispatch(ServiceObject *self, IpcCall *call) {
    switch (call->cmd) {
    case 0: {                               /* Read(offset, size) -> B buffer */
        uint64_t off = ipc_in64(call, 0), size = ipc_in64(call, 8);
        IpcBuffer b = ipc_out_buffer(call, 0);
        if (size > b.size) size = b.size;
        void *dst = ipc_guest_ptr(b.addr, size);
        bool gone = ipc_let_go();
        if (!dst || romfs_read(off, dst, size) != 0) call->result = RESULT_OUT_OF_RANGE;
        ipc_take_back(gone);
        static uint64_t reads, bytes;
        reads++;
        bytes += size;
        if (ipc_trace && (reads % 200 == 0 || size >= (1u << 20)))
            fprintf(stderr, "fs: romfs read #%" PRIu64 " 0x%" PRIx64 " +0x%" PRIx64 " (total %.1f MB)\n", reads, off,
                    size, (double)bytes / 1e6);
        break;
    }
    case 4:                                 /* GetSize -> u64 */
        ipc_out64(call, romfs_size());
        break;
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType romfs_storage_type = { "fs:IStorage(RomFS)", romfs_storage_dispatch, NULL };

/* ================================================================ a real folder as IFileSystem */
/* A folder where changes count only after a commit (save data): it and its files share this; never freed (a few per run) */
typedef struct { char root[512]; int dirty; uint64_t since; Saves *saves; bool whole; } Journal;      /* (ZLAU) whole: the way before saves.c */

typedef struct { char root[512]; Journal *journal; } HostFs;

/* (ZLAU) Work on the saves, one at a time, while the other requests go on. The lock of the requests is never waited for with this one held. */
static uint64_t asked, waited;                      /* how long the game had to wait for all that since the last commit */
static bool saves_begin(void) {
    bool gone = ipc_let_go();
    uint64_t now = os_now_ns();
    os_lock(&saves_lock);
    asked = now;
    return gone;
}
static void saves_end(bool gone) {
    waited += os_now_ns() - asked;
    os_unlock(&saves_lock);
    ipc_take_back(gone);
}

static void sync_dir(const char *dir) {
#ifdef O_DIRECTORY
    int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd >= 0) { fsync(fd); close(fd); }
#else
    (void)dir;
#endif
}

/* rm -rf */
static void remove_tree(const char *path) {
    DIR *d = opendir(path);
    if (!d) { saves_step("delete a file"); unlink(path); return; }
    struct dirent *e;
    char sub[640];
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
        remove_tree(sub);
    }
    closedir(d);
    saves_step("delete a folder");
    rmdir(path);
}

/* copy a folder with all in it, and wait until each file is really on the card; 0 or -1 */
static int copy_tree(const char *from, const char *to) {
    struct stat st;
    if (stat(from, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) {
        saves_step("make a file");
        int in = open(from, O_RDONLY), out = open(to, O_CREAT | O_TRUNC | O_WRONLY, 0644), r = in >= 0 && out >= 0 ? 0 : -1;
        static char buf[65536] __attribute__((aligned(64)));      /* (one service call at a time) */
        ssize_t n;
        while (r == 0 && (n = read(in, buf, sizeof buf)) > 0) if (!saves_put(out, buf, (size_t)n)) r = -1;
        saves_step("flush");
        if (out >= 0 && fsync(out) != 0) r = -1;
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        return r;
    }
    saves_step("make a folder");
    if (mkdir(to, 0755) != 0 && errno != EEXIST) return -1;
    DIR *d = opendir(from);
    if (!d) return -1;
    struct dirent *e;
    int r = 0;
    char a[640], b[640];
    while (r == 0 && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        snprintf(a, sizeof a, "%s/%s", from, e->d_name);
        snprintf(b, sizeof b, "%s/%s", to, e->d_name);
        r = copy_tree(a, b);
    }
    closedir(d);
    sync_dir(to);
    return r;
}

/* When the game opens its save: put it back as last committed if a change never got its commit */
static Journal *journal_open(const char *root) {
    static Journal journals[16];
    static int n;
    for (int i = 0; i < n; i++) if (strcmp(journals[i].root, root) == 0) return &journals[i];
    if (n == 16) return NULL;
    Journal *j = &journals[n++];
    snprintf(j->root, sizeof j->root, "%s", root);
    char mark[560], committed[560], kept[600];
    snprintf(mark, sizeof mark, "%s.dirty", root);
    snprintf(committed, sizeof committed, "%s.committed", root);
    struct stat st;
    if (stat(mark, &st) == 0 && stat(committed, &st) == 0) {
        long when = (long)time(NULL);
        do snprintf(kept, sizeof kept, "%s.uncommitted-%ld", root, when++); while (stat(kept, &st) == 0);     /* (ZLAU: twice in a second) */
        if (rename(root, kept) == 0 && copy_tree(committed, root) == 0) {
            fprintf(stderr, "fs: %s had changes the game never committed (the app closed while saving): "
                    "put back as last committed; the changes are kept in %s\n", root, kept);
            unlink(mark);
            sync_dir(root);
        } else {
            fprintf(stderr, "fs: couldn't put %s back as last committed\n", root);
            j->whole = true;
            return j;                               /* (ZLAU: the mark stays) */
        }
    } else {
        unlink(mark);                               /* (no copy: what is there counts as committed) */
    }
    j->saves = saves_open(root);
    const char *behind = getenv("ZLAU_SAVE_BEHIND");
    if (behind && !atoi(behind)) j->whole = j->saves && saves_settle(j->saves);
    return j;
}

/* Before a change: the mark, once per commit */
static void journal_change(Journal *j) {
    if (!j || j->dirty) return;
    char mark[560];
    snprintf(mark, sizeof mark, "%s.dirty", j->root);
    saves_step("mark");
    int fd = open(mark, O_CREAT | O_WRONLY, 0644);
    if (fd >= 0) { fsync(fd); close(fd); }
    char *slash = strrchr(mark, '/');
    if (slash) { *slash = 0; sync_dir(mark); }
    j->dirty = 1;
    j->since = os_now_ns();
}

/* Commit: the folder as it is now becomes the committed copy, then the mark goes */
static void journal_commit(Journal *j) {
    if (!j || !j->dirty) return;
    char committed[560], tmp[560], old[560], mark[560];
    snprintf(committed, sizeof committed, "%s.committed", j->root);
    snprintf(tmp, sizeof tmp, "%s.committing", j->root);
    snprintf(old, sizeof old, "%s.committed-old", j->root);
    snprintf(mark, sizeof mark, "%s.dirty", j->root);
    uint64_t start = os_now_ns();
    sync_dir(j->root);
    remove_tree(tmp);
    if (copy_tree(j->root, tmp) != 0) { fprintf(stderr, "fs: commit of %s: couldn't copy it\n", j->root); return; }
    remove_tree(old);
    saves_step("rename the old copy");
    rename(committed, old);
    saves_step("rename the new copy");
    if (rename(tmp, committed) != 0) { rename(old, committed); return; }
    remove_tree(old);
    const char *slow = getenv("ZLAU_TEST_SAVE");                /* (ZLAU) a safe copy that takes this many ms, as on the console */
    if (slow) os_sleep_until(start + (uint64_t)atoi(slow) * 1000000);
    uint64_t copied = os_now_ns();
    saves_step("delete the mark");
    unlink(mark);
    j->dirty = 0;
    printf("fs: saved: the game wrote for %u ms, making the safe copy took %u ms\n", (unsigned)((start - j->since) / 1000000), (unsigned)((copied - start) / 1000000));
}

/* (ZLAU) Before a change to this file, and the commit. 0: it can't be done safely */
static int change(Journal *j, const char *path) {
    if (j && j->whole) journal_change(j);
    else if (j && j->saves) return saves_change(j->saves, path);
    return 1;
}
static int change_folders(Journal *j) {             /* the new way knows only files: from here on the whole save is copied */
    if (j && !j->whole && j->saves && !(j->whole = saves_settle(j->saves))) return 0;
    if (j && j->whole) journal_change(j);
    return 1;
}
static int renamed(Journal *j) { return !j || j->whole || !j->saves || saves_renamed(j->saves); }
static void spoiled(Journal *j, const char *path, bool yes) { if (j && !j->whole && j->saves) saves_spoiled(j->saves, path, yes); }
static int commit(Journal *j) {
    if (j && j->whole) { journal_commit(j); return !j->dirty; }
    return !j || !j->saves || saves_commit(j->saves);
}
#define RESULT_NOT_SAFE FS_RESULT(4000)

/* Is there a ".." in the path? */
static int has_dotdot(const char *path) {
    for (const char *p = path; *p;) {
        const char *end = strchr(p, '/');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n == 2 && p[0] == '.' && p[1] == '.') return 1;
        p += n + (end != NULL);
    }
    return 0;
}

/* Host path for a game path in the X buffer `index`. Returns 0, or a result code. */
static uint32_t host_path(const HostFs *fs, const IpcCall *call, int index, char *out, size_t out_size) {
    IpcBuffer b = ipc_in_buffer(call, index);
    char path[FS_PATH_MAX + 1] = { 0 };
    const char *p = ipc_guest_ptr(b.addr, b.size);
    if (!p) return RESULT_INVALID_PATH;
    memcpy(path, p, b.size < FS_PATH_MAX ? b.size : FS_PATH_MAX);
    if (path[0] != '/' || has_dotdot(path)) return RESULT_INVALID_PATH;
    snprintf(out, out_size, "%s%s", fs->root, path);
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = 0;   /* "dir/" -> "dir" */
    return 0;
}

/* ---- IFile ---- */
typedef struct { int fd; Journal *journal; char path[640]; } HostFile;

static void file_destroy(ServiceObject *self) {
    HostFile *f = self->state;
    close(f->fd);
    free(f);
}

static void file_command(ServiceObject *self, IpcCall *call) {
    HostFile *f = self->state;
    switch (call->cmd) {
    case 0: {                               /* Read(option, offset, size) -> bytes read, B buffer */
        uint64_t off = ipc_in64(call, 8), size = ipc_in64(call, 16);
        IpcBuffer b = ipc_out_buffer(call, 0);
        if (size > b.size) size = b.size;
        uint8_t *dst = ipc_guest_ptr(b.addr, size);
        if (!dst) { call->result = RESULT_OUT_OF_RANGE; break; }
        long r = file_read_at(f->fd, dst, (size_t)size, off);
        if (r < 0) { call->result = errno_result(); break; }
        ipc_out64(call, (uint64_t)r);
        break;
    }
    case 1: {                               /* Write(option, offset, size, A buffer) */
        uint64_t off = ipc_in64(call, 8), size = ipc_in64(call, 16);
        IpcBuffer b = ipc_in_buffer(call, 0);
        if (size > b.size) size = b.size;
        const uint8_t *src = ipc_guest_ptr(b.addr, size);
        if (!change(f->journal, f->path)) { call->result = RESULT_NOT_SAFE; break; }
        if (off == 0) spoiled(f->journal, f->path, false);
        if (saves_halves() && src && size > 1) {        /* (tests: a cut in the middle of it) */
            saves_step("the game writes, first half");
            file_write_at(f->fd, src, (size_t)size / 2, off);
        }
        saves_step("the game writes, all of it");
        if (!src || file_write_at(f->fd, src, (size_t)size, off) != (long)size) { call->result = errno_result(); spoiled(f->journal, f->path, true); break; }
        saves_step("flush what the game wrote");
        if (f->journal && fsync(f->fd) != 0) { call->result = errno_result(); spoiled(f->journal, f->path, true); }     /* (ZLAU: on the card before its commit) */
        break;
    }
    case 2:                                 /* Flush */
        break;
    case 3:                                 /* SetSize(size) */
        if (!change(f->journal, f->path)) { call->result = RESULT_NOT_SAFE; break; }
        if (file_set_size(f->fd, ipc_in64(call, 0)) != 0 || (f->journal && fsync(f->fd) != 0)) { call->result = errno_result(); spoiled(f->journal, f->path, true); }
        break;
    case 4: {                               /* GetSize -> u64 */
        struct stat st;
        if (fstat(f->fd, &st) != 0) { call->result = errno_result(); break; }
        ipc_out64(call, (uint64_t)st.st_size);
        break;
    }
    default:
        ipc_unknown_command(self, call);
    }
}
static void file_dispatch(ServiceObject *self, IpcCall *call) {
    bool gone = saves_begin();
    file_command(self, call);
    saves_end(gone);
}
static const ServiceType file_type = { "fs:IFile", file_dispatch, file_destroy };

/* ---- IDirectory ---- */
typedef struct { char path[640]; int mode; long pos; } HostDir;   /* mode: 1 = dirs, 2 = files */

/* The next entry the directory should report, starting at d->pos. 0 when there are no more. */
static int next_entry(HostDir *d, char *name, int *is_file, uint64_t *size) {
    DIR *h = opendir(d->path);
    if (!h) return 0;
    long idx = 0;
    struct dirent *e;
    int found = 0;
    while ((e = readdir(h)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char full[1024];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", d->path, e->d_name);
        if (stat(full, &st) != 0) continue;
        int file = !S_ISDIR(st.st_mode);
        if (!(d->mode & (file ? 2 : 1))) continue;
        if (idx++ < d->pos) continue;
        snprintf(name, FS_PATH_MAX, "%s", e->d_name);
        *is_file = file;
        *size = file ? (uint64_t)st.st_size : 0;
        d->pos++;
        found = 1;
        break;
    }
    closedir(h);
    return found;
}

static void directory_dispatch(ServiceObject *self, IpcCall *call) {
    HostDir *d = self->state;
    switch (call->cmd) {
    case 0: {                               /* Read -> count; entries (0x310 bytes each) in B buffer */
        IpcBuffer b = ipc_out_buffer(call, 0);
        uint8_t *out = ipc_guest_ptr(b.addr, b.size);
        uint64_t n = 0;
        char name[FS_PATH_MAX];
        int is_file;
        uint64_t size;
        while (out && (n + 1) * 0x310 <= b.size && next_entry(d, name, &is_file, &size)) {
            uint8_t *e = out + n * 0x310;   /* name[0x301], pad, u8 type @0x304, u64 size @0x308 */
            memset(e, 0, 0x310);
            memcpy(e, name, strlen(name));
            e[0x304] = (uint8_t)is_file;
            le_st64(e + 0x308, size);
            n++;
        }
        ipc_out64(call, n);
        break;
    }
    case 1: {                               /* GetEntryCount -> u64 */
        HostDir tmp = *d;
        tmp.pos = 0;
        char name[FS_PATH_MAX];
        int is_file;
        uint64_t size, n = 0;
        while (next_entry(&tmp, name, &is_file, &size)) n++;
        ipc_out64(call, n);
        break;
    }
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType directory_type = { "fs:IDirectory", directory_dispatch, NULL };

static void hostfs_destroy(ServiceObject *self) { free(self->state); }

static void hostfs_dispatch(ServiceObject *self, IpcCall *call) {
    HostFs *fs = self->state;
    char path[640], path2[640];
    uint32_t r = 0;
    ServiceObject *made = NULL;
    bool gone = saves_begin();
    switch (call->cmd) {
    case 0: {                               /* CreateFile(mode, size, path) */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        if (!change(fs->journal, path)) { r = RESULT_NOT_SAFE; break; }
        int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
        if (fd < 0) { r = errno_result(); break; }
        if (file_set_size(fd, ipc_in64(call, 8)) != 0 || (fs->journal && fsync(fd) != 0)) { r = errno_result(); spoiled(fs->journal, path, true); }
        close(fd);
        break;
    }
    case 1:                                 /* DeleteFile(path) */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        if (!change(fs->journal, path)) { r = RESULT_NOT_SAFE; break; }
        if (unlink(path) != 0) r = errno_result();
        else if (spoiled(fs->journal, path, false), !renamed(fs->journal)) r = RESULT_NOT_SAFE;
        break;
    case 2:                                 /* CreateDirectory(path) */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        if (!change_folders(fs->journal)) { r = RESULT_NOT_SAFE; break; }
        if (mkdir(path, 0755) != 0) r = errno_result();
        break;
    case 3:                                 /* DeleteDirectory(path) */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        if (!change_folders(fs->journal)) { r = RESULT_NOT_SAFE; break; }
        if (rmdir(path) != 0) r = errno_result();
        break;
    case 5: case 6:                         /* RenameFile, RenameDirectory(old path, new path) */
        if ((r = host_path(fs, call, 0, path, sizeof path)) || (r = host_path(fs, call, 1, path2, sizeof path2))) break;
        if (!(call->cmd == 6 ? change_folders(fs->journal) : change(fs->journal, path) && change(fs->journal, path2))) { r = RESULT_NOT_SAFE; break; }
        if (rename(path, path2) != 0) r = errno_result();
        else if (!renamed(fs->journal)) r = RESULT_NOT_SAFE;
        break;
    case 7: {                               /* GetEntryType(path) -> 0 directory, 1 file */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        struct stat st;
        if (stat(path, &st) != 0) { r = RESULT_PATH_NOT_FOUND; break; }
        ipc_out32(call, S_ISDIR(st.st_mode) ? 0 : 1);
        break;
    }
    case 8: {                               /* OpenFile(mode, path) -> IFile. mode: 1 read, 2 write, 4 append */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        uint32_t mode = ipc_in32(call, 0);
        if ((mode & 6) && fs->journal && fs->journal->saves && !saves_ready(fs->journal->saves, path)) { r = RESULT_NOT_SAFE; break; }
        int fd = open(path, (mode & 6) ? O_RDWR : O_RDONLY);
        if (fd < 0) { r = errno_result(); break; }
        HostFile *f = malloc(sizeof *f);
        if (!f) exit(1);
        f->fd = fd;
        f->journal = fs->journal;
        snprintf(f->path, sizeof f->path, "%s", path);
        made = ipc_new_object(&file_type, f);
        break;
    }
    case 9: {                               /* OpenDirectory(mode, path) -> IDirectory */
        if ((r = host_path(fs, call, 0, path, sizeof path))) break;
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) { r = RESULT_PATH_NOT_FOUND; break; }
        HostDir *d = calloc(1, sizeof *d);
        if (!d) exit(1);
        snprintf(d->path, sizeof d->path, "%s", path);
        d->mode = (int)(ipc_in32(call, 0) & 3);
        made = ipc_new_object(&directory_type, d);
        break;
    }
    case 10:                                /* Commit */
        {
            Journal *j = fs->journal;
            bool something = j && (j->whole ? j->dirty : j->saves && saves_changed(j->saves));
            if (!commit(j)) r = RESULT_NOT_SAFE;
            if (something) printf("fs: the game waited %u ms in all for this save%s\n", (unsigned)((waited + os_now_ns() - asked) / 1000000), r ? ", which FAILED" : "");
            waited = 0; asked = os_now_ns();
        }
        break;
    case 11: case 12: {                     /* GetFreeSpaceSize, GetTotalSpaceSize -> u64 */
        ipc_out64(call, call->cmd == 11 ? 1ull << 30 : 4ull << 30);   /* (enough; not looked up) */
        break;
    }
    default:
        ipc_unknown_command(self, call);
    }
    saves_end(gone);
    if (made) ipc_out_object(call, made);
    call->result = r;
}
static const ServiceType hostfs_type = { "fs:IFileSystem", hostfs_dispatch, hostfs_destroy };

static ServiceObject *open_host_fs(const char *dir, int journaled) {
    HostFs *fs = calloc(1, sizeof *fs);
    if (!fs || make_dirs(dir) != 0) { perror(dir); exit(1); }
    snprintf(fs->root, sizeof fs->root, "%s", dir);
    if (journaled) fs->journal = journal_open(dir);
    return ipc_new_object(&hostfs_type, fs);
}

static void save_root(char *out, size_t n) {
    const char *env = getenv("LAA_SAVE_DIR"), *home = getenv("HOME");
    if (env) snprintf(out, n, "%s", env);
    else snprintf(out, n, "%s/.local/share/ZLAU/save", home ? home : ".");
}

/* ---- ISaveDataInfoReader: lists save data; we report none ---- */
static void save_info_reader_dispatch(ServiceObject *self, IpcCall *call) {
    if (call->cmd == 0) { ipc_out64(call, 0); return; }   /* Read -> count */
    ipc_unknown_command(self, call);
}
static const ServiceType save_info_reader_type = { "fs:ISaveDataInfoReader", save_info_reader_dispatch, NULL };

/* ================================================================ fsp-srv */
static void fsp_dispatch(ServiceObject *self, IpcCall *call) {
    switch (call->cmd) {
    case 1:                                 /* SetCurrentProcess(pid) */
    case 1003:                              /* DisableAutoSaveDataCreation */
    case 1004:                              /* SetGlobalAccessLogMode */
    case 1006:                              /* OutputAccessLogToSdCard */
        break;
    case 1005:                              /* GetGlobalAccessLogMode -> u32 */
        ipc_out32(call, 0);
        break;
    case 22:                                /* CreateSaveDataFileSystem: made when opened */
        break;
    case 51: {                              /* OpenSaveDataFileSystem(space, SaveDataAttribute) */
        /* attribute (at +8): program id, user id (16 bytes), system save id, type... */
        uint64_t program = ipc_in64(call, 8), user_lo = ipc_in64(call, 16), user_hi = ipc_in64(call, 24);
        uint8_t type = (uint8_t)ipc_in32(call, 0x28);
        if (program == 0) program = kproc.program_id;   /* 0 = "this program" */
        char dir[512], root[256];
        save_root(root, sizeof root);
        snprintf(dir, sizeof dir, "%s/%016" PRIx64 "/%016" PRIx64 "%016" PRIx64 "_type%u", root, program,
                 user_hi, user_lo, type);
        if (ipc_trace) fprintf(stderr, "fs: save data -> %s\n", dir);
        bool gone = saves_begin();
        ServiceObject *made = open_host_fs(dir, 1);
        saves_end(gone);
        ipc_out_object(call, made);
        break;
    }
    case 61:                                /* OpenSaveDataInfoReaderBySaveDataSpaceId */
        ipc_out_object(call, ipc_new_object(&save_info_reader_type, NULL));
        break;
    case 200:                               /* OpenDataStorageByCurrentProcess -> the RomFS */
        ipc_out_object(call, ipc_new_object(&romfs_storage_type, NULL));
        break;
    case 203:                               /* OpenPatchDataStorageByCurrentProcess: no update */
        call->result = RESULT_TARGET_NOT_FOUND;
        break;
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType fsp_type = { "fsp-srv", fsp_dispatch, NULL };

ServiceObject *service_fsp_create(void) { return ipc_new_object(&fsp_type, NULL); }
