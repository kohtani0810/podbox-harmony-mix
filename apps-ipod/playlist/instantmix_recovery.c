#include <errno.h>
#include <string.h>
#ifdef ROCKBOX
#include "file.h"
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include "crc32.h"
#include "instantmix_recovery.h"

/* IMTX v1. All integers are little-endian. The last word is the CRC of
 * every preceding byte. The format does not depend on C struct layout. */
enum {
    RECORD_VERSION = 1,
    RECORD_SIZE = 92,
    RECORD_CRC = 88,
    OLD_LOG_PRESENT = 1,
    MAX_LOG_BYTES = 0x10000000, /* playlist control offsets use 28 bits */
    COPY_BUFFER_SIZE = 512,
};

static uint32_t load_u32(const unsigned char *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t load_u64(const unsigned char *p)
{
    return load_u32(p) | ((uint64_t)load_u32(p + 4) << 32);
}

static void store_u32(unsigned char *p, uint32_t value)
{
    for (unsigned int i = 0; i < 4; i++)
        p[i] = value >> (8 * i);
}

static void store_u64(unsigned char *p, uint64_t value)
{
    store_u32(p, value);
    store_u32(p + 4, value >> 32);
}

static void store_resume(unsigned char *p,
                         const struct instantmix_recovery_resume *resume)
{
    store_u32(p, resume->index);
    store_u32(p + 4, resume->path_crc);
    store_u64(p + 8, resume->elapsed);
    store_u64(p + 16, resume->offset);
    store_u32(p + 24, resume->modified);
}

static bool resume_index_valid(uint32_t index)
{
    return index <= INT32_MAX || index == UINT32_MAX;
}

static bool load_resume(const unsigned char *p,
                        struct instantmix_recovery_resume *resume)
{
    uint32_t index = load_u32(p);
    uint32_t modified = load_u32(p + 24);
    if (!resume_index_valid(index) || modified > 1)
        return false;

    *resume = (struct instantmix_recovery_resume){
        index, load_u32(p + 4), load_u64(p + 8), load_u64(p + 16), modified
    };
    return true;
}

static void encode_record(unsigned char *bytes,
                          const struct instantmix_recovery_record *record)
{
    memcpy(bytes, "IMTX", 4);
    store_u32(bytes + 4, RECORD_VERSION);
    store_u32(bytes + 8, RECORD_SIZE);
    store_u32(bytes + 12, record->old_log_present ? OLD_LOG_PRESENT : 0);
    store_u32(bytes + 16, record->old_log.length);
    store_u32(bytes + 20, record->old_log.crc);
    store_u32(bytes + 24, record->new_log.length);
    store_u32(bytes + 28, record->new_log.crc);
    store_resume(bytes + 32, &record->old_resume);
    store_resume(bytes + 60, &record->new_resume);
    store_u32(bytes + RECORD_CRC,
              crc_32r(bytes, RECORD_CRC, UINT32_MAX) ^ UINT32_MAX);
}

static bool decode_record(const unsigned char *bytes,
                          struct instantmix_recovery_record *out)
{
    uint32_t flags = load_u32(bytes + 12);
    if (memcmp(bytes, "IMTX", 4) != 0 || load_u32(bytes + 4) != RECORD_VERSION ||
        load_u32(bytes + 8) != RECORD_SIZE || flags > OLD_LOG_PRESENT ||
        load_u32(bytes + RECORD_CRC) !=
            (crc_32r(bytes, RECORD_CRC, UINT32_MAX) ^ UINT32_MAX))
        return false;

    struct instantmix_recovery_record record = {
        .old_log_present = flags == OLD_LOG_PRESENT,
        .old_log = {load_u32(bytes + 16), load_u32(bytes + 20)},
        .new_log = {load_u32(bytes + 24), load_u32(bytes + 28)},
    };
    if (record.new_log.length == 0 || record.new_log.length > MAX_LOG_BYTES ||
        (record.old_log_present && (record.old_log.length == 0 ||
                                   record.old_log.length > MAX_LOG_BYTES)) ||
        (!record.old_log_present && (record.old_log.length || record.old_log.crc)) ||
        !load_resume(bytes + 32, &record.old_resume) ||
        !load_resume(bytes + 60, &record.new_resume))
        return false;

    *out = record;
    return true;
}

static enum instantmix_recovery_result finish_input(
    int fd, enum instantmix_recovery_result result)
{
    return close(fd) == 0 ? result : INSTANTMIX_RECOVERY_IO_ERROR;
}

static enum instantmix_recovery_result finish_output(
    int fd, enum instantmix_recovery_result result)
{
    if (result == INSTANTMIX_RECOVERY_OK && fsync(fd) != 0)
        result = INSTANTMIX_RECOVERY_IO_ERROR;
    return finish_input(fd, result);
}

static enum instantmix_recovery_result read_record(const char *path,
                                                   unsigned char *bytes)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return errno == ENOENT ? INSTANTMIX_RECOVERY_MISSING
                               : INSTANTMIX_RECOVERY_IO_ERROR;

    size_t size = 0;
    /* Include one extra byte to reject trailing data. */
    while (size < RECORD_SIZE + 1)
    {
        ssize_t count = read(fd, bytes + size, RECORD_SIZE + 1 - size);
        if (count < 0)
            return finish_input(fd, INSTANTMIX_RECOVERY_IO_ERROR);
        if (count == 0)
            break;
        size += count;
    }
    return finish_input(fd, size == RECORD_SIZE ? INSTANTMIX_RECOVERY_OK
                                                : INSTANTMIX_RECOVERY_INVALID);
}

enum instantmix_recovery_result instantmix_recovery_load(
    const char *path, struct instantmix_recovery_record *out)
{
    if (!path || !out)
        return INSTANTMIX_RECOVERY_INVALID;

    unsigned char bytes[RECORD_SIZE + 1];
    enum instantmix_recovery_result result = read_record(path, bytes);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;
    return decode_record(bytes, out) ? INSTANTMIX_RECOVERY_OK
                                     : INSTANTMIX_RECOVERY_INVALID;
}

static enum instantmix_recovery_result scan_log(
    int source, int destination, struct instantmix_recovery_log *log)
{
    unsigned char buffer[COPY_BUFFER_SIZE];
    uint32_t crc = UINT32_MAX;
    uint32_t length = 0;
    ssize_t count;

    while ((count = read(source, buffer, sizeof(buffer))) > 0)
    {
        if ((uint32_t)count > MAX_LOG_BYTES - length)
            return INSTANTMIX_RECOVERY_INVALID;
        if (destination >= 0 && write(destination, buffer, count) != count)
            return INSTANTMIX_RECOVERY_IO_ERROR;
        crc = crc_32r(buffer, count, crc);
        length += count;
    }
    if (count < 0)
        return INSTANTMIX_RECOVERY_IO_ERROR;
    if (length == 0)
        return INSTANTMIX_RECOVERY_INVALID;
    *log = (struct instantmix_recovery_log){length, crc ^ UINT32_MAX};
    return INSTANTMIX_RECOVERY_OK;
}

static enum instantmix_recovery_result inspect_log(
    const char *path, struct instantmix_recovery_log *log)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return errno == ENOENT ? INSTANTMIX_RECOVERY_MISSING
                               : INSTANTMIX_RECOVERY_IO_ERROR;
    return finish_input(fd, scan_log(fd, -1, log));
}

enum instantmix_recovery_result instantmix_recovery_verify_log(
    const char *path, const struct instantmix_recovery_log *expected)
{
    if (!path || !expected || expected->length == 0 ||
        expected->length > MAX_LOG_BYTES)
        return INSTANTMIX_RECOVERY_INVALID;

    struct instantmix_recovery_log actual;
    enum instantmix_recovery_result result = inspect_log(path, &actual);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;
    return actual.length == expected->length && actual.crc == expected->crc
           ? INSTANTMIX_RECOVERY_OK : INSTANTMIX_RECOVERY_INVALID;
}

/* A closed output that disappeared before readback is an I/O failure. */
static enum instantmix_recovery_result copy_log(
    const char *source, const char *destination, struct instantmix_recovery_log *log)
{
    int fd = open(source, O_RDONLY);
    if (fd < 0)
        return errno == ENOENT ? INSTANTMIX_RECOVERY_MISSING
                               : INSTANTMIX_RECOVERY_IO_ERROR;

    int copy = open(destination, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (copy < 0)
    {
        enum instantmix_recovery_result result =
            errno == EEXIST ? INSTANTMIX_RECOVERY_EXISTS : INSTANTMIX_RECOVERY_IO_ERROR;
        return finish_input(fd, result);
    }

    enum instantmix_recovery_result result = scan_log(fd, copy, log);
    result = finish_input(fd, result);
    result = finish_output(copy, result);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;

    result = instantmix_recovery_verify_log(destination, log);
    return result == INSTANTMIX_RECOVERY_MISSING ? INSTANTMIX_RECOVERY_IO_ERROR : result;
}

static enum instantmix_recovery_result require_absent(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd >= 0)
        return finish_input(fd, INSTANTMIX_RECOVERY_EXISTS);
    return errno == ENOENT ? INSTANTMIX_RECOVERY_OK : INSTANTMIX_RECOVERY_IO_ERROR;
}

static enum instantmix_recovery_result write_record(
    const char *path, const struct instantmix_recovery_record *record)
{
    unsigned char bytes[RECORD_SIZE];
    encode_record(bytes, record);

    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0)
        return errno == EEXIST ? INSTANTMIX_RECOVERY_EXISTS
                               : INSTANTMIX_RECOVERY_IO_ERROR;

    enum instantmix_recovery_result result = finish_output(fd,
        write(fd, bytes, sizeof(bytes)) == sizeof(bytes)
        ? INSTANTMIX_RECOVERY_OK : INSTANTMIX_RECOVERY_IO_ERROR);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;

    unsigned char actual[RECORD_SIZE + 1];
    result = read_record(path, actual);
    if (result == INSTANTMIX_RECOVERY_MISSING)
        return INSTANTMIX_RECOVERY_IO_ERROR;
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;
    return memcmp(actual, bytes, sizeof(bytes)) == 0
           ? INSTANTMIX_RECOVERY_OK : INSTANTMIX_RECOVERY_INVALID;
}

enum instantmix_recovery_result instantmix_recovery_prepare(
    const struct instantmix_recovery_files *files,
    const char *old_control, const char *new_control,
    const struct instantmix_recovery_resume *old_resume,
    const struct instantmix_recovery_resume *new_resume)
{
    if (!files || !files->record || !files->undo || !new_control ||
        !old_resume || !new_resume || !resume_index_valid(old_resume->index) ||
        !resume_index_valid(new_resume->index))
        return INSTANTMIX_RECOVERY_INVALID;

    enum instantmix_recovery_result result = require_absent(files->record);
    if (result == INSTANTMIX_RECOVERY_OK)
        result = require_absent(files->undo);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;

    struct instantmix_recovery_record record = {
        .old_log_present = old_control != NULL,
        .old_resume = *old_resume,
        .new_resume = *new_resume,
    };
    result = inspect_log(new_control, &record.new_log);
    if (result == INSTANTMIX_RECOVERY_OK && old_control)
        result = copy_log(old_control, files->undo, &record.old_log);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;

    return write_record(files->record, &record);
}

enum instantmix_recovery_result instantmix_recovery_stage_restore(
    const struct instantmix_recovery_files *files, const char *destination,
    struct instantmix_recovery_record *out)
{
    if (!files || !files->record || !files->undo || !destination || !out)
        return INSTANTMIX_RECOVERY_INVALID;

    struct instantmix_recovery_record record;
    enum instantmix_recovery_result result = instantmix_recovery_load(files->record, &record);
    if (result != INSTANTMIX_RECOVERY_OK)
        return result;

    if (record.old_log_present)
    {
        result = instantmix_recovery_verify_log(files->undo, &record.old_log);
        if (result == INSTANTMIX_RECOVERY_OK)
        {
            struct instantmix_recovery_log copied;
            result = copy_log(files->undo, destination, &copied);
            if (result == INSTANTMIX_RECOVERY_OK &&
                (copied.length != record.old_log.length || copied.crc != record.old_log.crc))
                return INSTANTMIX_RECOVERY_INVALID;
        }
        if (result == INSTANTMIX_RECOVERY_MISSING)
            return INSTANTMIX_RECOVERY_INVALID;
    }
    else
    {
        result = require_absent(files->undo);
        if (result == INSTANTMIX_RECOVERY_EXISTS)
            return INSTANTMIX_RECOVERY_INVALID;
    }

    if (result == INSTANTMIX_RECOVERY_OK)
        *out = record;
    return result;
}
