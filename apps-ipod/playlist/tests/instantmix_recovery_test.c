#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "crc32.h"
#include "instantmix_recovery.h"

static const struct instantmix_recovery_files files = {".imtxn", ".imundo"};
static const char old_control[] = ".playlist_control";
static const char new_control[] = ".imnew";
static char old_bytes[4096];
static size_t old_length;
static const char new_bytes[] = "P:6::\nA:0:-1:/Music/新しい曲.alac\n";
static const struct instantmix_recovery_resume old_resume = {
    7, 0xa1b2c3d4, UINT64_C(0x123456789), UINT64_MAX, true
};
static const struct instantmix_recovery_resume new_resume = {
    0, 0x10203040, 0, 0, false
};

enum fault_mode { NO_FAULT, SHORT_WRITE, INTERRUPT_WRITE, FAIL_SYNC };
static enum fault_mode fault;
static unsigned int countdown;

ssize_t __real_write(int fd, const void *data, size_t size);
int __real_fsync(int fd);

ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    if ((fault == SHORT_WRITE || fault == INTERRUPT_WRITE) && --countdown == 0)
    {
        ssize_t written = __real_write(fd, data, size / 2);
        assert(written == (ssize_t)(size / 2));
        if (fault == INTERRUPT_WRITE)
            _exit(77);
        fault = NO_FAULT;
        return written;
    }
    return __real_write(fd, data, size);
}

int __wrap_fsync(int fd)
{
    if (fault == FAIL_SYNC && --countdown == 0)
    {
        fault = NO_FAULT;
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

static void write_file(const char *path, const void *bytes, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert(fd >= 0);
    assert(__real_write(fd, bytes, size) == (ssize_t)size);
    assert(close(fd) == 0);
}

static size_t read_file(const char *path, void *bytes, size_t capacity)
{
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    ssize_t count = read(fd, bytes, capacity);
    assert(count >= 0);
    unsigned char extra;
    assert(read(fd, &extra, 1) == 0);
    assert(close(fd) == 0);
    return count;
}

static void assert_contents(const char *path, const void *bytes, size_t size)
{
    char found[sizeof(old_bytes)];
    assert(size <= sizeof(found));
    assert(read_file(path, found, sizeof(found)) == size);
    assert(memcmp(found, bytes, size) == 0);
}

static void assert_absent(const char *path)
{
    assert(access(path, F_OK) < 0 && errno == ENOENT);
}

static void assert_resume(const struct instantmix_recovery_resume *actual,
                          const struct instantmix_recovery_resume *expected)
{
    assert(actual->index == expected->index && actual->path_crc == expected->path_crc);
    assert(actual->elapsed == expected->elapsed && actual->offset == expected->offset);
    assert(actual->modified == expected->modified);
}

static void start_case(const char *directory, bool have_old)
{
    assert(mkdir(directory, 0700) == 0);
    assert(chdir(directory) == 0);
    if (have_old)
        write_file(old_control, old_bytes, old_length);
    write_file(new_control, new_bytes, sizeof(new_bytes) - 1);
}

static void end_case(void)
{
    assert(fault == NO_FAULT);
    assert_contents(new_control, new_bytes, sizeof(new_bytes) - 1);
    assert(chdir("..") == 0);
}

static enum instantmix_recovery_result prepare(void)
{
    return instantmix_recovery_prepare(&files, old_control, new_control,
                                      &old_resume, &new_resume);
}

static void test_roundtrip(void)
{
    start_case("roundtrip", true);
    struct instantmix_recovery_record record;
    assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_MISSING);
    assert(prepare() == INSTANTMIX_RECOVERY_OK);
    assert(prepare() == INSTANTMIX_RECOVERY_EXISTS);
    assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_OK);
    assert(record.old_log_present && record.old_log.length == old_length);
    assert(record.new_log.length == sizeof(new_bytes) - 1);
    assert_resume(&record.old_resume, &old_resume);
    assert_resume(&record.new_resume, &new_resume);
    assert(instantmix_recovery_verify_log(new_control, &record.new_log) ==
           INSTANTMIX_RECOVERY_OK);
    assert(instantmix_recovery_verify_log(new_control, &record.old_log) ==
           INSTANTMIX_RECOVERY_INVALID);
    assert_contents(files.undo, old_bytes, old_length);
    assert_contents(old_control, old_bytes, old_length);
    end_case();
}

static void test_no_old_log(void)
{
    start_case("no-old-log", false);
    struct instantmix_recovery_record record;
    struct instantmix_recovery_resume unset = {UINT32_MAX, UINT32_MAX,
                                              UINT64_MAX, UINT64_MAX, false};
    assert(prepare() == INSTANTMIX_RECOVERY_MISSING);
    assert_absent(files.undo);
    assert_absent(files.record);
    assert(instantmix_recovery_prepare(&files, NULL, new_control, &unset, &new_resume)
           == INSTANTMIX_RECOVERY_OK);
    assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
           INSTANTMIX_RECOVERY_OK);
    assert(!record.old_log_present);
    assert_resume(&record.old_resume, &unset);
    assert_absent(old_control);
    assert_absent(".restore");
    write_file(files.undo, old_bytes, old_length);
    assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
           INSTANTMIX_RECOVERY_INVALID);
    end_case();
}

static void test_write_failures(unsigned int record_write)
{
    const struct {
        const char *directory;
        enum fault_mode mode;
        unsigned int count;
        enum instantmix_recovery_result record_result;
    } cases[] = {
        {"short-undo", SHORT_WRITE, 2, INSTANTMIX_RECOVERY_MISSING},
        {"short-record", SHORT_WRITE, record_write, INSTANTMIX_RECOVERY_INVALID},
        {"sync-undo", FAIL_SYNC, 1, INSTANTMIX_RECOVERY_MISSING},
        {"sync-record", FAIL_SYNC, 2, INSTANTMIX_RECOVERY_OK},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        start_case(cases[i].directory, true);
        fault = cases[i].mode;
        countdown = cases[i].count;
        assert(prepare() == INSTANTMIX_RECOVERY_IO_ERROR);
        struct instantmix_recovery_record record;
        assert(instantmix_recovery_load(files.record, &record) == cases[i].record_result);
        assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
               cases[i].record_result);
        if (cases[i].record_result == INSTANTMIX_RECOVERY_OK)
            assert_contents(".restore", old_bytes, old_length);
        else
            assert_absent(".restore");
        assert_contents(old_control, old_bytes, old_length);
        assert(prepare() == INSTANTMIX_RECOVERY_EXISTS);
        end_case();
    }
}

static void test_corruption(void)
{
    start_case("corruption", true);
    assert(prepare() == INSTANTMIX_RECOVERY_OK);
    unsigned char bytes[128], changed[128];
    size_t length = read_file(files.record, bytes, sizeof(bytes));
    static const unsigned char header[] = {'I', 'M', 'T', 'X', 1, 0, 0, 0, 92, 0, 0, 0};
    assert(length == 92 && memcmp(bytes, header, sizeof(header)) == 0);
    struct instantmix_recovery_record record;

    memcpy(changed, bytes, length);
    changed[40] ^= 0x08;
    write_file(files.record, changed, length);
    assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_INVALID);

    write_file(files.record, bytes, length - 1);
    assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_INVALID);
    bytes[length] = 0;
    write_file(files.record, bytes, length + 1);
    assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_INVALID);

    /* A valid CRC does not make a foreign version or invalid field acceptable. */
    const unsigned int field_offsets[] = {4, 8, 12, 35, 56, 84};
    for (size_t i = 0; i < sizeof(field_offsets) / sizeof(field_offsets[0]); i++)
    {
        memcpy(changed, bytes, length);
        changed[field_offsets[i]] ^= 0x80;
        uint32_t crc = crc_32r(changed, length - 4, UINT32_MAX) ^ UINT32_MAX;
        for (unsigned int j = 0; j < 4; j++)
            changed[length - 4 + j] = crc >> (j * 8);
        write_file(files.record, changed, length);
        assert(instantmix_recovery_load(files.record, &record) == INSTANTMIX_RECOVERY_INVALID);
    }

    write_file(files.record, bytes, length);
    char bad_log[sizeof(old_bytes)];
    memcpy(bad_log, old_bytes, old_length);
    bad_log[old_length / 2] ^= 1;
    write_file(files.undo, bad_log, old_length);
    assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
           INSTANTMIX_RECOVERY_INVALID);
    assert_absent(".restore");
    assert(unlink(files.undo) == 0);
    assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
           INSTANTMIX_RECOVERY_INVALID);
    assert_absent(".restore");
    assert_contents(old_control, old_bytes, old_length);
    end_case();
}

static void wait_for_interrupt(pid_t child)
{
    int status;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 77);
}

static void test_interrupted_prepare(unsigned int record_write)
{
    for (unsigned int i = 0; i < 2; i++)
    {
        start_case(i == 0 ? "interrupted-undo" : "interrupted-record", true);
        pid_t child = fork();
        assert(child >= 0);
        if (child == 0)
        {
            fault = INTERRUPT_WRITE;
            countdown = i == 0 ? 2 : record_write;
            (void)prepare();
            _exit(78);
        }
        wait_for_interrupt(child);
        struct instantmix_recovery_record record;
        assert(instantmix_recovery_stage_restore(&files, ".restore", &record) ==
               (i == 0 ? INSTANTMIX_RECOVERY_MISSING : INSTANTMIX_RECOVERY_INVALID));
        assert_absent(".restore");
        assert_contents(old_control, old_bytes, old_length);
        end_case();
    }
}

static void test_repeat_restore(void)
{
    start_case("repeat-restore", true);
    assert(prepare() == INSTANTMIX_RECOVERY_OK);
    unsigned char record_bytes[128];
    size_t length = read_file(files.record, record_bytes, sizeof(record_bytes));
    /* Simulate a pending transaction whose caller already published the new log. */
    write_file(old_control, new_bytes, sizeof(new_bytes) - 1);
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        fault = INTERRUPT_WRITE;
        countdown = 2;
        struct instantmix_recovery_record record;
        (void)instantmix_recovery_stage_restore(&files, ".partial", &record);
        _exit(78);
    }
    wait_for_interrupt(child);
    struct instantmix_recovery_record record;
    assert(instantmix_recovery_stage_restore(&files, ".partial", &record) ==
           INSTANTMIX_RECOVERY_EXISTS);
    assert(instantmix_recovery_stage_restore(&files, ".restore1", &record) ==
           INSTANTMIX_RECOVERY_OK);
    assert_contents(".restore1", old_bytes, old_length);
    assert_resume(&record.old_resume, &old_resume);
    /* A second recovery attempt still has the original independent source. */
    assert(instantmix_recovery_stage_restore(&files, ".restore2", &record) ==
           INSTANTMIX_RECOVERY_OK);
    assert_contents(".restore2", old_bytes, old_length);
    assert_contents(files.undo, old_bytes, old_length);
    assert_contents(files.record, record_bytes, length);
    assert_contents(old_control, new_bytes, sizeof(new_bytes) - 1);
    end_case();
}

int main(void)
{
    memcpy(old_bytes, "P:6::\n", 6);
    old_length = 6;
    for (unsigned int i = 0; i < 64; i++)
    {
        int count = snprintf(old_bytes + old_length, sizeof(old_bytes) - old_length,
                             "A:%u:-1:/Music/既存-%u.alac\n", i, i);
        assert(count > 0 && (size_t)count < sizeof(old_bytes) - old_length);
        old_length += count;
    }
    const unsigned int record_write = (old_length + 511) / 512 + 1;
    test_roundtrip();
    test_no_old_log();
    test_write_failures(record_write);
    test_corruption();
    test_interrupted_prepare(record_write);
    test_repeat_restore();
    puts("InstantMix recovery tests passed");
    return 0;
}
