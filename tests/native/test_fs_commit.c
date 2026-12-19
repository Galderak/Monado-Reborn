// T037: atomic save writes and commits (runtime/services/fs.c).
// fs.c is included so its static write / journal helpers are driven directly; pwrite is mocked to return short writes,
// ENOSPC and EINTR. The runtime symbols referenced by the service handlers are stubbed below so the test links on its own.
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#define fs_getpid _getpid
static ssize_t real_pwrite(int fd, const void *buf, size_t n, off_t off) {
    __int64 old = _lseeki64(fd, (__int64)off, SEEK_SET);
    if (old < 0) return -1;
    int written = _write(fd, buf, (unsigned)n);
    int error = errno;
    _lseeki64(fd, old, SEEK_SET);
    errno = error;
    return written;
}
ssize_t pread(int fd, void *buf, size_t n, off_t off) {
    __int64 old = _lseeki64(fd, (__int64)off, SEEK_SET);
    if (old < 0) return -1;
    int got = _read(fd, buf, (unsigned)n);
    int error = errno;
    _lseeki64(fd, old, SEEK_SET);
    errno = error;
    return got;
}
#else
#define fs_getpid getpid
static ssize_t real_pwrite(int fd, const void *buf, size_t n, off_t off) {
    return pwrite(fd, buf, n, off);
}
#endif

static int mock_write_mode;
enum { MOCK_NORMAL, MOCK_SHORT, MOCK_ZERO, MOCK_FAIL, MOCK_PARTIAL, MOCK_EINTR };
static int mock_eintr_once;
ssize_t mock_pwrite(int fd, const void *buf, size_t n, off_t off) {
    switch (mock_write_mode) {
    case MOCK_SHORT: if (n > 3) n = 3; break;
    case MOCK_ZERO: return 0;
    case MOCK_PARTIAL:
        mock_write_mode = MOCK_FAIL;
        return real_pwrite(fd, buf, 2, off);
    case MOCK_FAIL: errno = ENOSPC; return -1;
    case MOCK_EINTR:
        if (!mock_eintr_once) { mock_eintr_once = 1; errno = EINTR; return -1; }
        break;
    default: break;
    }
    return real_pwrite(fd, buf, n, off);
}
#include "../../runtime/host/utf8_path.h"
static int rename_failures, rename_calls, rename_error;
static bool block_delete_restore;
static int mock_rename(const char *from, const char *to) {
    if (block_delete_restore && (strstr(from, ".journal.tmp/0") ||
                                 (!strstr(from, ".journal") && strstr(to, ".journal.tmp") && !strstr(to, ".journal.tmp/")))) {
        errno = EACCES;
        return -1;
    }
    if (++rename_calls <= rename_failures) { errno = rename_error; return -1; }
    return xcde_utf8_rename(from, to);
}
static int busy_open_once;
static int mock_open(const char *path, int flags, int mode) {
    if (busy_open_once) { busy_open_once = 0; errno = EBUSY; return -1; }
    return xcde_utf8_open(path, flags, mode);
}
#include "../../runtime/platform.h"
static int fail_flush, fail_directory_sync;
static int mock_fsync(int fd) {
    if (fail_flush) { fail_flush = 0; errno = ENOSPC; return -1; }
#ifndef _WIN32
    struct stat sb;
    if (fail_directory_sync && !fstat(fd, &sb) && S_ISDIR(sb.st_mode)) {
        fail_directory_sync = 0;
        errno = ENOSPC;
        return -1;
    }
#endif
    return fsync(fd);
}
#define fsync mock_fsync
#define xcde_utf8_open mock_open
#define xcde_utf8_rename mock_rename
#define pwrite mock_pwrite
#include "../../runtime/services/fs.c"
#undef fsync
#undef pwrite
#undef xcde_utf8_rename
#undef xcde_utf8_open

static char io_log[4096];
void rt_logf(const char *fmt, ...) {
    if (!strstr(fmt, "errno=")) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(io_log, sizeof io_log, fmt, args);
    va_end(args);
}
void diag_unimplemented(const char *kind, const char *fmt, ...) { (void)kind; (void)fmt; }
void plat_will_write(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

static int qs_flush_fail, qs_clear_calls, qs_stage_calls, qs_prepare_track;
int quickstep_save_prepare(const char *root, const char *path, const void *payload, int64_t offset, int64_t bytes,
                           QuickstepSaveWrite *plan) {
    (void)root; (void)path; (void)payload; (void)offset; (void)bytes;
    memset(plan, 0, sizeof *plan);
    if (qs_prepare_track) plan->tracked = true;
    return 0;
}
int quickstep_save_stage(const char *root, const QuickstepSaveWrite *plan) {
    (void)root; (void)plan; qs_stage_calls++; return 0;
}
int quickstep_save_flush(const char *root) {
    (void)root;
    if (qs_flush_fail) { errno = ENOSPC; return -1; }
    return 0;
}
void quickstep_save_clear_pending(const char *root) { (void)root; qs_clear_calls++; }
void quickstep_save_observe(const char *root, const char *path, const void *payload, int64_t offset, int64_t bytes) {
    (void)root; (void)path; (void)payload; (void)offset; (void)bytes;
}
int quickstep_save_changed(const char *root, const char *path, const char *destination) {
    (void)root; (void)path; (void)destination; return 0;
}
void save_editor_file_read(const char *path, uint64_t addr, int64_t off, int64_t size) {
    (void)path; (void)addr; (void)off; (void)size;
}
void flags_ext_save_read(const char *path, uint64_t addr, int64_t off, int64_t size) {
    (void)path; (void)addr; (void)off; (void)size;
}
void flags_ext_save_written(const char *path, uint64_t addr, int64_t off, int64_t size) {
    (void)path; (void)addr; (void)off; (void)size;
}
void xcde_overflow_stash_save_write(const char *root, const char *path, const void *payload, int64_t off, int64_t size) {
    (void)root; (void)path; (void)payload; (void)off; (void)size;
}
void xcde_overflow_stash_save_changed(const char *root, const char *path, const char *dest) {
    (void)root; (void)path; (void)dest;
}

// The Windows linker keeps the service-section handlers even with --gc-sections; these make the whole fs.c unit link
// without pulling in the rest of the runtime (the test never calls the service registration paths).
const char *g_romfs_dir = "targets/romfs";
bool gf_is_package(void) { return false; }
bool rando_romfs_override(const char *path, char *out, size_t cap) { (void)path; (void)out; (void)cap; return false; }
const char *rando_seed_dir(void) { return NULL; }
bool rvfs_init(const char *dir, char *why, size_t why_size) { (void)dir; (void)why; (void)why_size; return false; }
uint64_t rvfs_size(void) { return 0; }
int64_t rvfs_read(uint8_t *dst, uint64_t size, uint64_t off) { (void)dst; (void)size; (void)off; return 0; }
const char *rvfs_file_at(uint64_t off) { (void)off; return NULL; }
void romfs_file_read_hook(const char *path) { (void)path; }
Service *service_new(const char *name, ServiceHandler h, void *state) {
    static Service svc;
    svc = (Service){.name = name, .handler = h, .state = state};
    return &svc;
}
void ipc_return_object(IpcResp *resp, Service *s) { resp->objects[resp->nobjects++] = s; }
void rt_fatal_trace(void) { abort(); }

static int fails;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static char base[1024], root[1100], journal[1200];

static void path_join(char *out, size_t cap, const char *a, const char *b) {
    snprintf(out, cap, "%s/%s", a, b);
}
static int write_text(const char *path, const char *text) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text), at = 0;
    while (at < n) {
        ssize_t w = write(fd, text + at, n - at);
        if (w <= 0) { close(fd); return -1; }
        at += (size_t)w;
    }
    return close(fd);
}
static int read_text(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    if (n < 0) return -1;
    out[n] = 0;
    return 0;
}
static bool exists(const char *path) { struct stat sb; return !stat(path, &sb); }

static void reset_tree(void) {
    snprintf(base, sizeof base, "build/test-fs-commit-%ld", (long)fs_getpid());
    snprintf(root, sizeof root, "%s/save_0", base);
    snprintf(journal, sizeof journal, "%s.journal", root);
    rm_rf(base, false);
    xcde_utf8_mkdir("build");
    xcde_utf8_mkdir(base);
    xcde_utf8_mkdir(root);
}

static void test_pwrite_all(void) {
    char p[1200], got[64] = {0};
    path_join(p, sizeof p, root, "short.bin");
    int fd = open(p, O_CREAT | O_TRUNC | O_RDWR, 0644);
    CHECK(fd >= 0);
    const char payload[] = "abcdefghij";
    mock_write_mode = MOCK_SHORT;
    CHECK(pwrite_all(fd, payload, sizeof payload - 1, 0) == 0);
    mock_write_mode = MOCK_NORMAL;
    CHECK(lseek(fd, 0, SEEK_SET) == 0);
    CHECK(read(fd, got, sizeof got - 1) == (ssize_t)(sizeof payload - 1));
    CHECK(!strcmp(got, payload));
    close(fd);

    fd = open(p, O_CREAT | O_TRUNC | O_RDWR, 0644);
    CHECK(fd >= 0);
    mock_write_mode = MOCK_ZERO;
    CHECK(pwrite_all(fd, payload, sizeof payload - 1, 0) == -1);
    CHECK(errno == EIO);
    mock_write_mode = MOCK_FAIL;
    CHECK(pwrite_all(fd, payload, sizeof payload - 1, 0) == -1);
    CHECK(errno == ENOSPC);
    mock_write_mode = MOCK_EINTR;
    mock_eintr_once = 0;
    CHECK(pwrite_all(fd, payload, sizeof payload - 1, 0) == 0);
    mock_write_mode = MOCK_NORMAL;
    close(fd);
}

static void test_file_write(void) {
    char p[1200], got[8] = {0};
    path_join(p, sizeof p, root, "plain.bin");
    int fd = open(p, O_CREAT | O_TRUNC | O_RDWR, 0644);
    CHECK(fd >= 0);
    HostFile f = {0};
    f.fd = fd;
    strlcpy(f.path, p, sizeof f.path);
    strlcpy(f.root, root, sizeof f.root);
    f.journal = -1;
    Service svc = {.name = "IFile", .state = &f};
    char payload[] = "xyz";
    uint8_t data[32] = {0};
    IpcReq req = {.cmd = 1, .data = data};
    IpcResp resp = {0};
    req.a[0] = (IpcBuf){(uint64_t)(uintptr_t)payload, sizeof payload - 1};
    req.na = 1;

    // Offset / size are validated for every file, not only save mounts.
    *(int64_t *)(data + 8) = -1;
    *(int64_t *)(data + 16) = 1;
    file(&svc, &req, &resp);
    CHECK(resp.result != 0);

    memset(&resp, 0, sizeof resp);
    *(int64_t *)(data + 8) = 0;
    *(int64_t *)(data + 16) = -1;
    file(&svc, &req, &resp);
    CHECK(resp.result != 0);

    memset(&resp, 0, sizeof resp);
    *(int64_t *)(data + 8) = 0;
    *(int64_t *)(data + 16) = (int64_t)sizeof payload;  // one past the IPC buffer
    file(&svc, &req, &resp);
    CHECK(resp.result != 0);

    memset(&resp, 0, sizeof resp);
    *(int64_t *)(data + 8) = INT64_MAX;
    *(int64_t *)(data + 16) = 1;  // offset + size would wrap
    file(&svc, &req, &resp);
    CHECK(resp.result != 0);

    lseek(fd, 0, SEEK_SET);
    CHECK(read(fd, got, sizeof got) == 0);

    memset(&resp, 0, sizeof resp);
    *(int64_t *)(data + 8) = 1;
    *(int64_t *)(data + 16) = 2;
    mock_write_mode = MOCK_FAIL;
    file(&svc, &req, &resp);
    mock_write_mode = MOCK_NORMAL;
    CHECK(resp.result != 0);

    memset(&resp, 0, sizeof resp);
    *(int64_t *)(data + 8) = 1;
    *(int64_t *)(data + 16) = 2;
    mock_write_mode = MOCK_SHORT;
    file(&svc, &req, &resp);
    mock_write_mode = MOCK_NORMAL;
    CHECK(resp.result == 0);
    lseek(fd, 0, SEEK_SET);
    CHECK(read(fd, got, sizeof got) == 3);
    CHECK(got[0] == 0 && got[1] == 'x' && got[2] == 'y');

    memset(&resp, 0, sizeof resp);
    req.cmd = 2;
    file(&svc, &req, &resp);
    CHECK(resp.result == 0);       // a real fsync succeeds
    f.fd = -1;
    memset(&resp, 0, sizeof resp);
    file(&svc, &req, &resp);
    CHECK(resp.result != 0);       // ... and a failed one is reported
    f.fd = fd;
    close(fd);
}

static int prompts, retry_count;
bool ui_retry_save(const char *path, int error) {
    CHECK(strstr(path, "slot.sav") || !strcmp(path, root));
    CHECK(error == ENOSPC || error == EACCES || error == EBUSY);
    int rc = pthread_mutex_trylock(&g_journal_lock);
    CHECK(rc == 0);
    if (!rc) pthread_mutex_unlock(&g_journal_lock);
    if (++prompts > retry_count) return false;
    mock_write_mode = MOCK_NORMAL;
    qs_flush_fail = 0;
    return true;
}

static void test_save_prompt(void) {
    reset_tree();
    char path[1200], got[16];
    path_join(path, sizeof path, root, "slot.sav");
    CHECK(!write_text(path, "original"));
    HostFs fs = {.save = true, .journal = 0};
    strlcpy(fs.root, root, sizeof fs.root);
    strlcpy(g_journals[0].root, root, sizeof g_journals[0].root);
    Service svc = {.state = &fs};
    uint32_t mode = 2;
    IpcReq req = {.cmd = 8, .data = (const uint8_t *)&mode, .nx = 1};
    req.x[0].addr = (uintptr_t)"slot.sav";
    IpcResp resp = {0};

#ifdef _WIN32
    // An actual sharing violation must survive CRT conversion to EACCES.
    HANDLE locked = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(locked != INVALID_HANDLE_VALUE);
    filesystem(&svc, &req, &resp);
    CHECK(prompts == 1 && resp.result == FS_TARGET_LOCKED && !resp.nobjects);
    CHECK(strstr(io_log, path) && strstr(io_log, "win32=32 "));
    CloseHandle(locked);
    prompts = 0;
    resp = (IpcResp){0};

    // The conflict may be in another slot copied into the same snapshot.
    char other[1200];
    path_join(other, sizeof other, root, "other.sav");
    CHECK(!write_text(other, "another slot"));
    locked = CreateFileA(other, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(locked != INVALID_HANDLE_VALUE);
    filesystem(&svc, &req, &resp);
    CHECK(prompts == 1 && resp.result == FS_TARGET_LOCKED && !resp.nobjects);
    CHECK(strstr(io_log, other) && strstr(io_log, "win32=32 "));
    CHECK(!exists(journal) && !g_journals[0].dirty);
    CloseHandle(locked);
    prompts = 0;
    resp = (IpcResp){0};
#endif
    // A missing save slot must still reach the game's normal creation path.
    req.x[0].addr = (uintptr_t)"missing.sav";
    filesystem(&svc, &req, &resp);
    CHECK(!prompts && resp.result == FS_PATH_NOT_FOUND && !exists(journal));
    req.x[0].addr = (uintptr_t)"slot.sav";
    resp = (IpcResp){0};

    // Cancel a failed snapshot before the SDK gets a writable file.
    rename_calls = 0;
    rename_failures = 1;
    rename_error = ENOSPC;
    filesystem(&svc, &req, &resp);
    CHECK(prompts == 1 && resp.result == FS_TARGET_LOCKED && !resp.nobjects);
    CHECK(!exists(journal) && !g_journals[0].dirty);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "original"));

    // Retry a failed open and a failed snapshot in the same request.
    busy_open_once = 1;
    prompts = rename_calls = 0;
    retry_count = 2;
    resp = (IpcResp){0};
    filesystem(&svc, &req, &resp);
    CHECK(prompts == 2 && !resp.result && resp.nobjects == 1);
    CHECK(exists(journal) && g_journals[0].dirty);
    if (resp.nobjects) {
        Service *opened = resp.objects[0];
        opened->on_close(opened);
        free(opened->state);
    }
    CHECK(!journal_commit(0));
    journal_finish_cleanup(&g_journals[0]);
    rename_failures = retry_count = prompts = 0;
}

static void test_late_save_failure(void) {
    reset_tree();
    char path[1200], thumb[1200], got[32];
    path_join(path, sizeof path, root, "slot.sav");
    path_join(thumb, sizeof thumb, root, "slot.tmb");
    CHECK(!write_text(path, "original"));
    CHECK(!write_text(thumb, "old"));
    HostFs fs = {.save = true, .journal = 0};
    strlcpy(fs.root, root, sizeof fs.root);
    SaveJournal *sj = &g_journals[0];
    strlcpy(sj->root, root, sizeof sj->root);
    Service mount = {.state = &fs};
    IpcReq commit = {.cmd = 10};
    IpcResp resp = {0};
    int64_t data[] = {0, 1, 5};
    IpcReq write_req = {.cmd = 1, .data = (const uint8_t *)data, .na = 1};
    write_req.a[0] = (IpcBuf){(uintptr_t)"ABCDE", 5};
    HostFile f = {.save = true, .journal = 0, .generation = sj->generation};
    strlcpy(f.root, root, sizeof f.root);
    strlcpy(f.path, path, sizeof f.path);
    Service slot = {.state = &f};
    f.fd = open(path, O_RDWR);
    CHECK(f.fd >= 0);
    qs_prepare_track = 1;
    qs_stage_calls = qs_clear_calls = prompts = 0;

    // The second write fails after a two-byte prefix reached disk. Retry
    // must use the original offset and stage metadata exactly once.
    mock_write_mode = MOCK_PARTIAL;
    retry_count = 1;
    file(&slot, &write_req, &resp);
    CHECK(!resp.result && prompts == 1 && qs_stage_calls == 1);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "oABCDEal"));
    CHECK(!write_text(thumb, "new"));
    retry_count = prompts = 0;
    write_req.a[0].addr = (uintptr_t)"12345";
    mock_write_mode = MOCK_PARTIAL;
    file(&slot, &write_req, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && prompts == 1 && f.fd == -1);
    CHECK(!sj->dirty && !exists(journal) && qs_clear_calls == 1);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "original"));
    CHECK(!read_text(thumb, got, sizeof got) && !strcmp(got, "old"));
    resp = (IpcResp){0};
    filesystem(&mount, &commit, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && prompts == 1);
    mock_write_mode = MOCK_NORMAL;
    qs_prepare_track = 0;

    // The next transaction works, including Retry at commit time.
    f.generation = sj->generation;
    f.fd = open(path, O_RDWR);
    resp = (IpcResp){0};
    file(&slot, &write_req, &resp);
    CHECK(!resp.result);
    file_close(&slot);
    prompts = 0;
    qs_flush_fail = retry_count = 1;
    filesystem(&mount, &commit, &resp);
    CHECK(!resp.result && prompts == 1 && !sj->dirty);
    journal_finish_cleanup(sj);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "o12345al"));

    // Cancel after a successful write but a failed explicit flush.
    f.generation = sj->generation;
    f.fd = open(path, O_RDWR);
    write_req.a[0].addr = (uintptr_t)"ABCDE";
    file(&slot, &write_req, &resp);
    CHECK(!resp.result);
    prompts = retry_count = 0;
    fail_flush = 1;
    IpcReq flush = {.cmd = 2};
    file(&slot, &flush, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && prompts == 1 && f.fd == -1);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "o12345al"));
#ifndef _WIN32
    // Commit already moved .journal to .dead when the parent sync fails.
    // Cancel must recover from that location, before any async deletion.
    CHECK(!journal_touch(0));
    CHECK(!write_text(path, "unsynced"));
    fail_directory_sync = 1;
    prompts = 0;
    resp = (IpcResp){0};
    filesystem(&mount, &commit, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && prompts == 1 && !sj->retiring);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "o12345al"));
#endif
    resp = (IpcResp){0};
    // If a lock prevents rollback, no subsequent commit may discard the
    // snapshot. Access recovers after the lock clears.
    CHECK(!journal_touch(0));
    CHECK(!write_text(path, "torn"));
    prompts = retry_count = rename_calls = 0;
    rename_failures = 100;
    rename_error = ENOSPC;
    filesystem(&mount, &commit, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && prompts == 1);
    CHECK(sj->restore_pending && exists(journal));
    CHECK(journal_commit(0) == -1 && exists(journal));
    rename_failures = 0;
    resp = (IpcResp){0};
    filesystem(&mount, &commit, &resp);
    CHECK(resp.result == FS_TARGET_LOCKED && !sj->restore_pending && !sj->dirty);
    CHECK(!read_text(path, got, sizeof got) && !strcmp(got, "o12345al"));
    prompts = 0;
}

static void test_journal_commit(void) {
    char file[1200], text[8] = {0};
    reset_tree();
    path_join(file, sizeof file, root, "old.bin");
    CHECK(write_text(file, "old") == 0);

    // The first change snapshots the committed save.
    snprintf(g_journals[0].root, sizeof g_journals[0].root, "%s", root);
    g_journals[0].dirty = false;
    // A persistent lock refuses the save. Other errors fail immediately.
    rename_error = EACCES;
    rename_failures = 100;
    rename_calls = 0;
    CHECK(journal_touch(0) == -1 && errno == EACCES);
    CHECK(rename_calls == 5 && !exists(journal) && !g_journals[0].dirty);
    CHECK(read_text(file, text, sizeof text) == 0 && !strcmp(text, "old"));
    rename_calls = 0;
    rename_error = ENOSPC;
    CHECK(journal_touch(0) == -1 && errno == ENOSPC);
    CHECK(rename_calls == 1 && !exists(journal) && !g_journals[0].dirty);

    // A temporary lock clears without losing the snapshot.
    rename_calls = 0;
    rename_error = EACCES;
    busy_open_once = 1;
    rename_failures = 2;
    CHECK(journal_touch(0) == 0);
    CHECK(!busy_open_once && rename_calls == 3);
    rename_failures = 0;
    CHECK(exists(journal));
    CHECK(g_journals[0].dirty);
    path_join(file, sizeof file, journal, "old.bin");
    CHECK(read_text(file, text, sizeof text) == 0 && !strcmp(text, "old"));

    // A failed flush / fsync keeps the journal and leaves the commit dirty.
    qs_flush_fail = 1;
    qs_clear_calls = 0;
    CHECK(journal_commit(0) == -1);
    CHECK(exists(journal));
    CHECK(g_journals[0].dirty);

    qs_flush_fail = 0;
    CHECK(journal_commit(0) == 0);
    journal_finish_cleanup(&g_journals[0]);
    CHECK(!exists(journal));
    CHECK(!g_journals[0].dirty);
    CHECK(qs_clear_calls == 1);

    // A tree that cannot be flushed (here: it is gone) must not drop the journal either.
    reset_tree();
    path_join(file, sizeof file, root, "old.bin");
    CHECK(write_text(file, "old") == 0);
    snprintf(g_journals[1].root, sizeof g_journals[1].root, "%s", root);
    g_journals[1].dirty = false;
    CHECK(journal_touch(1) == 0);
    CHECK(exists(journal));
    rm_rf(root, false);
    CHECK(journal_commit(1) == -1);
    CHECK(exists(journal));
    CHECK(g_journals[1].dirty);

    // A missing source tree cannot create a journal, so the change is refused before it starts.
    g_journals[1].dirty = false;
    CHECK(journal_touch(1) == -1);
    CHECK(!g_journals[1].dirty);

    // A leftover .journal.dead (crash mid-cleanup) must be deleted at mount without overwriting root.
    reset_tree();
    g_njournals = 0;
    char dead[1200];
    snprintf(dead, sizeof dead, "%s.journal.dead", root);
    path_join(file, sizeof file, root, "live.bin");
    CHECK(write_text(file, "new") == 0);
    CHECK(xcde_utf8_mkdir(dead) == 0);
    path_join(file, sizeof file, dead, "stale.bin");
    CHECK(write_text(file, "old") == 0);
    CHECK(journal_mount(root) == 0);
    CHECK(!exists(dead));
    path_join(file, sizeof file, root, "live.bin");
    CHECK(read_text(file, text, sizeof text) == 0 && !strcmp(text, "new"));
}

static void test_save_write_and_unjournaled_commit(void) {
    char p[1200];
    reset_tree();
    // A failed save write must not stage Quick Step metadata; a succeeding write does.
    path_join(p, sizeof p, root, "save.bin");
    int fd = open(p, O_CREAT | O_TRUNC | O_RDWR, 0644);
    CHECK(fd >= 0);
    HostFile hf = {0};
    hf.fd = fd;
    strlcpy(hf.path, p, sizeof hf.path);
    strlcpy(hf.root, root, sizeof hf.root);
    hf.save = true;
    hf.journal = -1;
    Service fsvc = {.name = "IFile", .state = &hf};
    char buf[] = "abc";
    uint8_t wdata[32] = {0};
    *(int64_t *)(wdata + 8) = 0;
    *(int64_t *)(wdata + 16) = 3;
    IpcReq wreq = {.cmd = 1, .data = wdata};
    wreq.a[0] = (IpcBuf){(uint64_t)(uintptr_t)buf, 3};
    wreq.na = 1;
    IpcResp wresp = {0};
    qs_prepare_track = 1;
    qs_stage_calls = 0;
    mock_write_mode = MOCK_FAIL;
    file(&fsvc, &wreq, &wresp);
    mock_write_mode = MOCK_NORMAL;
    CHECK(wresp.result != 0);
    CHECK(qs_stage_calls == 0);

    memset(&wresp, 0, sizeof wresp);
    file(&fsvc, &wreq, &wresp);
    CHECK(wresp.result == 0);
    CHECK(qs_stage_calls == 1);
    qs_prepare_track = 0;
    close(fd);

    // An unjournaled save mount (e.g. XCDE_SAVE_JOURNAL_OFF) still flushes and clears Quick Step metadata on Commit.
    HostFs hfs = {0};
    strlcpy(hfs.root, root, sizeof hfs.root);
    hfs.save = true;
    hfs.journal = -1;
    Service fssvc = {.name = "IFileSystem", .state = &hfs};
    IpcReq creq = {.cmd = 10};
    IpcResp cresp = {0};
    qs_clear_calls = 0;
    filesystem(&fssvc, &creq, &cresp);
    CHECK(cresp.result == 0);
    CHECK(qs_clear_calls == 1);
}

static void save_header(const char *name, uint64_t stamp) {
    char path[1200];
    path_join(path, sizeof path, root, name);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    uint64_t header[] = {10, stamp};
    CHECK(fwrite(header, sizeof header, 1, f) == 1);
    CHECK(fseek(f, QUICKSTEP_SAVE_BYTES - 1, SEEK_SET) == 0);
    CHECK(fputc(0, f) == 0);
    CHECK(fclose(f) == 0);
}

static void test_autosave_history(void) {
    const char *old = g_save_dir;
    g_save_dir = base;
    save_header("bfsgame00a.sav", 900);
    save_header("bfsgame00.sav", 800);
    save_header("bfsmeria01a.sav", 700);
    AutosaveHistory h = xcde_autosave_history(0, 3);
    CHECK(!h.count && h.next == 1);
    save_header("bfsgame03a.sav", 200);
    save_header("bfsgame01a.sav", 100);
    h = xcde_autosave_history(0, 3);
    CHECK(h.count == 2 && h.ids[0] == 3 && h.ids[1] == 1 && h.next == 2);
    save_header("bfsgame02a.sav", 300);
    h = xcde_autosave_history(0, 3);
    CHECK(h.count == 3 && h.ids[0] == 2 && h.ids[1] == 3 && h.next == 1);
    h = xcde_autosave_history(0, 1);
    CHECK(h.count == 1 && h.ids[0] == 2 && h.next == 2);
    h = xcde_autosave_history(1, 3);
    CHECK(h.count == 1 && h.ids[0] == 1 && h.next == 2);
    for (unsigned id = 4; id <= MONADO_AUTOSAVE_MAX; ++id) {
        char name[32];
        snprintf(name, sizeof name, "bfsgame%02ua.sav", id);
        save_header(name, 100 * id);
    }
    h = xcde_autosave_history(0, 100);
    CHECK(h.count == MONADO_AUTOSAVE_MAX && h.ids[0] == MONADO_AUTOSAVE_MAX && h.next == 1);
    save_header("bfsgame10a.sav", 0);
    h = xcde_autosave_history(0, 10);
    CHECK(h.count == 9 && h.next == 1);
    char path[1200];
    path_join(path, sizeof path, root, "bfsgame01a.sav");
    CHECK(write_text(path, "short") == 0);
    h = xcde_autosave_history(0, 10);
    CHECK(h.count == 8 && h.next == 3);

    // Polling on the game thread must return even with the journal busy.
    uint16_t file = 0;
    pthread_mutex_lock(&g_journal_lock);
    CHECK(!xcde_poll_autosave_target(0, 10, 1, &file));
    CHECK(!xcde_poll_autosave_target(0, 10, 1, &file));
    pthread_mutex_unlock(&g_journal_lock);
    // Change story and load generation while the first result is pending.
    for (int i = 0; i < 2000; ++i) {
        if (xcde_poll_autosave_target(1, 1, 2, &file)) break;
        usleep(1000);
    }
    CHECK(file == 1);
    g_save_dir = old;
}

static void test_manual_delete(void) {
    reset_tree();
    const char *old = g_save_dir;
    g_save_dir = base;
    g_njournals = 0;
    char paths[7][1200], dir[1200], got[32];
    const char *names[] = {"bfsgame00.sav", "bfsgame00.tmb", ".monado-quickstep/bfsgame00.sav",
                           ".monado-stash/bfsgame00.sav.bin", "bfsgame00a.sav", "bfsgame01a.sav", "bfsmeria00.sav"};
    path_join(dir, sizeof dir, root, ".monado-quickstep");
    CHECK(xcde_utf8_mkdir(dir) == 0);
    path_join(dir, sizeof dir, root, ".monado-stash");
    CHECK(xcde_utf8_mkdir(dir) == 0);
    for (int i = 0; i < 7; ++i) {
        path_join(paths[i], sizeof paths[i], root, names[i]);
        CHECK(write_text(paths[i], "original") == 0);
    }
    CHECK(!xcde_delete_manual_save(0, 0)); // no journal
    CHECK(journal_mount(root) == 0);
    CHECK(!xcde_delete_manual_save(2, 0));
    CHECK(!xcde_delete_manual_save(0, 99));
    qs_flush_fail = 1;
    CHECK(!xcde_delete_manual_save(0, 0));
    qs_flush_fail = 0;
    for (int i = 0; i < 7; ++i)
        CHECK(read_text(paths[i], got, sizeof got) == 0 && !strcmp(got, "original"));
    CHECK(journal_commit(0) == 0);
    // Fail both the staged rename and the fallback directory restore.
    qs_flush_fail = block_delete_restore = 1;
    CHECK(!xcde_delete_manual_save(0, 0));
    qs_flush_fail = block_delete_restore = 0;
    CHECK(g_journals[0].restore_pending && exists(journal));
    CHECK(journal_commit(0) && journal_touch(0));
    CHECK(!journal_restore_locked(&g_journals[0]));
    CHECK(journal_commit(0) && errno == ECANCELED);
    for (int i = 0; i < 7; ++i)
        CHECK(read_text(paths[i], got, sizeof got) == 0 && !strcmp(got, "original"));
    CHECK(xcde_delete_manual_save(0, 0));
    for (int i = 0; i < 7; ++i) CHECK(exists(paths[i]) == (i >= 4));
    CHECK(!exists(journal));
    journal_finish_cleanup(&g_journals[0]);
    char dead[1200];
    snprintf(dead, sizeof dead, "%s.journal.dead", root);
    CHECK(!exists(dead));
    g_save_dir = old;
}

int main(void) {
    reset_tree();
    test_pwrite_all();
    test_file_write();
    test_save_prompt();
    test_late_save_failure();
    test_journal_commit();
    test_save_write_and_unjournaled_commit();
    test_autosave_history();
    test_manual_delete();
    rm_rf(base, false);
    printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
