#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "playlist/playlist.h"
#include "settings/settings.h"
#include "ata_idle_notify.h"
#include "audio.h"

static const char stage[] = PLAYLIST_CONTROL_FILE ".imnew";
static const char *const tracks[] = {"/Music/日本語.wav", "/Music/Second.wav"};
static bool fault_write, fault_rename;
static int fault_close_fd = -1;
static unsigned busy_check;

ssize_t __real_sim_write(int fd, const void *buf, size_t size);
int __real_sim_rename(const char *old, const char *next);
int __real_sim_close(int fd);
int __real_audio_status(void);

ssize_t __wrap_sim_write(int fd, const void *buf, size_t size)
{
    if (fault_write) {
        fault_write = false;
        return __real_sim_write(fd, buf, size - 1);
    }
    return __real_sim_write(fd, buf, size);
}

int __wrap_sim_rename(const char *old, const char *next)
{
    if (fault_rename && !strcmp(old, stage) && !strcmp(next, PLAYLIST_CONTROL_FILE)) {
        fault_rename = false;
        return -1;
    }
    return __real_sim_rename(old, next);
}

int __wrap_sim_close(int fd)
{
    int rc = __real_sim_close(fd);
    if (fd == fault_close_fd) {
        fault_close_fd = -1;
        return -1;
    }
    return rc;
}

int __wrap_audio_status(void)
{
    if (busy_check && --busy_check == 0)
        return AUDIO_STATUS_PLAY;
    return __real_audio_status();
}

static ssize_t read_log(char *buf, size_t capacity)
{
    int fd = open(PLAYLIST_CONTROL_FILE, O_RDONLY);
    assert(fd >= 0);
    ssize_t length = read(fd, buf, capacity);
    assert(length > 0 && close(fd) == 0);
    return length;
}

static void verify_order(void)
{
    struct playlist_track_info info;
    assert(playlist_amount() == 2);
    for (int i = 0; i < 2; i++) {
        assert(playlist_get_track_info(NULL, i, &info) == 0);
        assert(strcmp(info.filename, tracks[i]) == 0);
    }
}

static void wait_for_track(const char *path)
{
    for (int i = 0; i < 100; i++) {
        struct mp3entry *id3 = audio_current_track();
        if ((audio_status() & AUDIO_STATUS_PLAY) && id3 && !strcmp(id3->path, path)
            && id3->elapsed > 50)
            return;
        sleep(HZ / 10);
    }
    fprintf(stderr, "Playback did not advance for %s\n", path);
    exit(1);
}

void __wrap_root_menu(void)
{
    if (file_exists("/im309-restart")) {
        assert(playlist_resume() == 0);
        verify_order();
        assert(global_status.resume_index == 1);
        assert(global_status.resume_crc32 == playlist_get_filename_crc32(NULL, 1));
        assert(global_status.resume_elapsed > 0);
        playlist_resume_track(global_status.resume_index, global_status.resume_crc32,
                              global_status.resume_elapsed, global_status.resume_offset);
        wait_for_track(tracks[1]);
        puts("IM-309 PASS: new process loaded existing resume format and played saved track");
        exit(0);
    }

    assert(playlist_create(NULL, NULL) == 0);
    assert(playlist_insert_track(NULL, "/Music/Old.wav", PLAYLIST_INSERT_LAST, false, true) >= 0);
    struct playlist_info *current = playlist_get_current();
    unsigned long old_index = current->indices[0];
    int old_fd = current->control_fd;
    char old_log[1024], readback[1024];
    ssize_t old_length = read_log(old_log, sizeof(old_log));
    struct playlist_candidate *candidate = NULL;

    fault_write = true;
    assert(playlist_candidate_prepare(tracks, 2, &candidate) == PLAYLIST_CANDIDATE_IO_ERROR);
    assert(!fault_write && !candidate && !file_exists(stage));
    assert(read_log(readback, sizeof(readback)) == old_length);
    assert(memcmp(old_log, readback, old_length) == 0);

    assert(playlist_candidate_prepare(tracks, 2, &candidate) == PLAYLIST_CANDIDATE_OK);
    struct playlist_candidate *retained = candidate;
    current->changes++;
    assert(playlist_candidate_commit(&candidate) == PLAYLIST_CANDIDATE_STALE);
    assert(candidate == retained);
    assert(playlist_candidate_discard(candidate) == PLAYLIST_CANDIDATE_OK);

    assert(playlist_candidate_prepare(tracks, 2, &candidate) == PLAYLIST_CANDIDATE_OK);
    retained = candidate;
    int capacity = current->max_playlist_size;
    current->max_playlist_size = 1;
    assert(playlist_candidate_commit(&candidate) == PLAYLIST_CANDIDATE_INVALID);
    current->max_playlist_size = capacity;
    assert(candidate == retained);

    busy_check = 2;
    assert(playlist_candidate_commit(&candidate) == PLAYLIST_CANDIDATE_BUSY);
    assert(candidate == retained);

    fault_rename = true;
    assert(playlist_candidate_commit(&candidate) == PLAYLIST_CANDIDATE_IO_ERROR);
    assert(!fault_rename && candidate == retained && file_exists(stage));
    assert(read_log(readback, sizeof(readback)) == old_length);
    assert(memcmp(old_log, readback, old_length) == 0);
    assert(playlist_amount() == 1 && current->indices[0] == old_index && current->control_fd == old_fd);

    fault_close_fd = old_fd;
    assert(playlist_candidate_commit(&candidate) == PLAYLIST_CANDIDATE_OK);
    assert(fault_close_fd == -1 && candidate == NULL && !file_exists(stage));
    assert(audio_status() == 0);
    verify_order();
    assert(global_status.resume_index == 0);
    assert(global_status.resume_crc32 == playlist_get_filename_crc32(NULL, 0));
    assert(global_status.resume_elapsed == 0 && global_status.resume_offset == 0);

    playlist_start(0, 0, 0);
    wait_for_track(tracks[0]);
    playlist_start(1, 0, 0);
    wait_for_track(tracks[1]);
    audio_stop();
    status_save(true);
    call_storage_idle_notifys(true);
    assert(global_status.resume_index == 1);
    int marker = open("/im309-restart", O_CREAT | O_WRONLY | O_EXCL, 0666);
    assert(marker >= 0 && close(marker) == 0);
    puts("IM-309 PASS: faults retained old log, commit moved FD, both new tracks played and resume saved");
    exit(0);
}
