#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "playlist/playlist.h"
#include "playlist/instantmix_recovery.h"
#include "settings/settings.h"

#define MARKER PLAYLIST_CONTROL_FILE ".imtxn"
#define TEMP_MARKER PLAYLIST_CONTROL_FILE ".imtxn.part"
#define UNDO PLAYLIST_CONTROL_FILE ".imundo"
#define CANDIDATE PLAYLIST_CONTROL_FILE ".imnew"
#define RESTORE PLAYLIST_CONTROL_FILE ".imrestore"

static bool armed;
static bool failed;
static bool usb_after_publish;
static unsigned resume_writes;
static const char *fd_tag[128];

static bool fault(const char *phase)
{
    const char *name = getenv("IM317_PHASE");
    return armed && name && !strcmp(name, phase);
}

static bool crashes(void)
{
    return getenv("IM317_CRASH") != NULL;
}

static void crash(void)
{
    _exit(86);
}

static bool fail(const char *phase)
{
    if (!failed && fault(phase) && !crashes())
    {
        failed = true;
        errno = EIO;
        return true;
    }
    return false;
}

static const char *classify(const char *path, int flags)
{
    if (!strcmp(path, CANDIDATE))
        return "candidate";
    if (!strcmp(path, TEMP_MARKER))
        return "marker";
    if (!strcmp(path, UNDO))
        return "undo";
    if (!strcmp(path, RESTORE))
        return "restore";
    if (!strcmp(path, PLAYLIST_CONTROL_FILE))
        return "live";
    if (!strcmp(path, RESUMEFILE ".new.part") || !strcmp(path, RESUMEFILE ".part"))
    {
        if (armed && (flags & O_WRONLY))
            resume_writes++;
        return resume_writes == 1 ? "resume1" : "resume2";
    }
    return "other";
}

int __real_sim_open(const char *, int, ...);
int __real_sim_close(int);
ssize_t __real_sim_write(int, const void *, size_t);
int __real_sim_fsync(int);
int __real_sim_rename(const char *, const char *);
int __real_sim_remove(const char *);
bool __real_usb_host_wants_storage(void);

bool __wrap_usb_host_wants_storage(void)
{
    return usb_after_publish || __real_usb_host_wants_storage();
}

int __wrap_sim_open(const char *path, int flags, ...)
{
    int fd;
    if (flags & O_CREAT)
    {
        va_list args;
        va_start(args, flags);
        int perm = va_arg(args, int);
        va_end(args);
        fd = __real_sim_open(path, flags, perm);
    }
    else
        fd = __real_sim_open(path, flags);
    if (fd >= 0)
    {
        assert((unsigned)fd < sizeof(fd_tag) / sizeof(fd_tag[0]));
        fd_tag[fd] = classify(path, flags);
    }
    return fd;
}

int __wrap_sim_close(int fd)
{
    const char *tag = fd_tag[fd];
    fd_tag[fd] = NULL;
    int rc = __real_sim_close(fd);
    char phase[40];
    snprintf(phase, sizeof(phase), "close-%s", tag ? tag : "untracked");
    return fail(phase) ? -1 : rc;
}

ssize_t __wrap_sim_write(int fd, const void *bytes, size_t size)
{
    char phase[40];
    snprintf(phase, sizeof(phase), "write-%s", fd_tag[fd] ? fd_tag[fd] : "untracked");
    if (fail(phase))
        return __real_sim_write(fd, bytes, size / 2);
    if (fault(phase) && crashes())
    {
        __real_sim_write(fd, bytes, size / 2);
        crash();
    }
    return __real_sim_write(fd, bytes, size);
}

int __wrap_sim_fsync(int fd)
{
    char phase[40];
    snprintf(phase, sizeof(phase), "sync-%s", fd_tag[fd] ? fd_tag[fd] : "untracked");
    if (fail(phase))
        return -1;
    int rc = __real_sim_fsync(fd);
    if (rc == 0 && fault(phase) && crashes())
        crash();
    return rc;
}

int __wrap_sim_rename(const char *from, const char *to)
{
    const char *phase = "rename-other";
    if (!strcmp(from, TEMP_MARKER))
        phase = "rename-marker";
    else if (!strcmp(from, CANDIDATE))
        phase = "rename-live";
    else if (!strcmp(from, RESTORE))
        phase = "rename-restore";
    else if (!strcmp(from, RESUMEFILE ".new.part") || !strcmp(from, RESUMEFILE ".part"))
        phase = resume_writes == 1 ? "rename-resume1" : "rename-resume2";
    if (fault("rollback-fails") &&
        (!strcmp(phase, "rename-resume2") || !strcmp(phase, "rename-restore")))
    {
        failed = true;
        return -1;
    }
    if (fail(phase))
        return -1;
    int rc = __real_sim_rename(from, to);
    /* Native FAT can report an error after a directory entry moved. */
    if (rc == 0 && ((!strcmp(phase, "rename-live") && fail("late-live")) ||
                    (!strcmp(phase, "rename-resume2") && fail("late-resume")) ||
                    (!strcmp(phase, "rename-marker") && fail("late-marker"))))
        return -1;
    if (rc == 0 && fault("usb-after-live") && !strcmp(phase, "rename-live"))
    {
        failed = true;
        usb_after_publish = true;
    }
    if (rc == 0 && fault(phase) && crashes())
        crash();
    return rc;
}

int __wrap_sim_remove(const char *path)
{
    if (!strcmp(path, MARKER))
    {
        if (fault("before-retire") && crashes())
            crash();
        if (fail("retire"))
            return -1;
        int rc = __real_sim_remove(path);
        if (rc == 0 && fault("retire") && crashes())
            crash();
        return rc;
    }
    return __real_sim_remove(path);
}

static void check_queue(const char *first)
{
    struct playlist_track_info track;
    assert(playlist_get_track_info(NULL, 0, &track) == 0);
    assert(!strcmp(track.filename, first));
    assert(global_status.resume_index == 0);
    assert(global_status.resume_crc32 == playlist_get_filename_crc32(NULL, 0));
    bool old = !strcmp(first, "/Music/旧曲.wav");
    assert(global_status.resume_elapsed == (old ? 2468u : 0u));
    assert(global_status.resume_offset == (old ? 9876u : 0u));
    assert(playlist_amount() == (old ? 1 : 2));
}

static void expect_clean(void)
{
    assert(!file_exists(MARKER) && !file_exists(UNDO));
    assert(!file_exists(TEMP_MARKER) && !file_exists(CANDIDATE) && !file_exists(RESTORE));
}

void __wrap_root_menu(void)
{
    const char *expected = getenv("IM317_EXPECT");
    if (expected)
    {
        expect_clean();
        if (!strcmp(expected, "absent"))
        {
            assert(!file_exists(PLAYLIST_CONTROL_FILE) && global_status.resume_index == -1);
            assert(playlist_resume() == -1);
        }
        else
        {
            assert(playlist_resume() == 0);
            check_queue(!strcmp(expected, "old") ? "/Music/旧曲.wav" : "/Music/新曲.wav");
        }
        puts("IM-317 restart coherent");
        exit(0);
    }

    const bool old_present = !getenv("IM317_NO_OLD");
    if (old_present)
    {
        assert(playlist_create(NULL, NULL) == 0);
        assert(playlist_insert_track(NULL, "/Music/旧曲.wav", PLAYLIST_INSERT_LAST, false, true) >= 0);
        const struct instantmix_recovery_resume old = {
            .path_crc = playlist_get_filename_crc32(NULL, 0),
            .elapsed = 2468,
            .offset = 9876,
        };
        assert(settings_write_resume_sync(&old));
    }
    static const char *const ordered[] = {"/Music/新曲.wav", "/Music/Second.wav"};
    struct playlist_candidate *candidate = NULL;
    armed = true;
    enum playlist_candidate_result result = playlist_candidate_prepare(ordered, 2, &candidate);
    if (result == PLAYLIST_CANDIDATE_OK)
        result = playlist_candidate_commit(&candidate);
    armed = false;

    assert(!crashes());
    const char *phase = getenv("IM317_PHASE");
    if (phase && !strcmp(phase, "late-marker"))
    {
        assert(failed && result == PLAYLIST_CANDIDATE_IO_ERROR && candidate);
        assert(playlist_candidate_discard(candidate) == PLAYLIST_CANDIDATE_OK);
        assert(file_exists(MARKER) && file_exists(UNDO));
        assert(playlist_amount() == 0 && playlist_resume() == -1);
        exit(0);
    }
    if (phase && (!strcmp(phase, "rollback-fails") || !strcmp(phase, "usb-after-live")))
    {
        assert(failed && result == PLAYLIST_CANDIDATE_IO_ERROR && !candidate);
        assert(file_exists(MARKER) && file_exists(UNDO));
        assert(playlist_amount() == 0 && playlist_resume() == -1);
        assert(playlist_create(NULL, NULL) == -1);
        puts("IM-317 unresolved rollback preserves recovery artifacts");
        exit(0);
    }
    if (phase)
    {
        assert(failed && result != PLAYLIST_CANDIDATE_OK);
        if (candidate)
            assert(playlist_candidate_discard(candidate) == PLAYLIST_CANDIDATE_OK);
        check_queue("/Music/旧曲.wav");
        expect_clean();
        /* A failure which can be rolled back must not poison another mix. */
        assert(playlist_candidate_prepare(ordered, 2, &candidate) == PLAYLIST_CANDIDATE_OK);
        assert(playlist_candidate_discard(candidate) == PLAYLIST_CANDIDATE_OK);
    }
    else
    {
        assert(result == PLAYLIST_CANDIDATE_OK && !candidate);
        expect_clean();
        check_queue("/Music/新曲.wav");
    }
    puts("IM-317 commit result coherent");
    exit(0);
}

__attribute__((constructor)) static void arm_recovery_at_boot(void)
{
    armed = getenv("IM317_RECOVERY_FAULT") != NULL;
}
