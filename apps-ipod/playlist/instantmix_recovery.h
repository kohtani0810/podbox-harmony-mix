#ifndef INSTANTMIX_RECOVERY_H
#define INSTANTMIX_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

enum instantmix_recovery_result {
    INSTANTMIX_RECOVERY_OK,
    INSTANTMIX_RECOVERY_MISSING,
    INSTANTMIX_RECOVERY_INVALID,
    INSTANTMIX_RECOVERY_IO_ERROR,
    INSTANTMIX_RECOVERY_EXISTS,
};

struct instantmix_recovery_resume {
    uint32_t index; /* UINT32_MAX is the existing "no resume" sentinel. */
    uint32_t path_crc;
    uint64_t elapsed;
    uint64_t offset;
    bool modified;
};

struct instantmix_recovery_log {
    uint32_t length;
    uint32_t crc; /* CRC-32/ISO-HDLC over the entire control log. */
};

struct instantmix_recovery_record {
    bool old_log_present;
    struct instantmix_recovery_log old_log;
    struct instantmix_recovery_log new_log;
    struct instantmix_recovery_resume old_resume;
    struct instantmix_recovery_resume new_resume;
};

struct instantmix_recovery_files {
    const char *record;
    const char *undo;
};

/* The caller serializes access, reserves distinct scratch paths and keeps
 * source files stable. Pass NULL for old_control only after confirming that
 * the old control log is absent. Output files are created exclusively, and
 * partial outputs are retained. Neither source is modified. If preparation
 * returns an error, the caller must leave the live log in place even if a
 * complete recovery record is readable.
 *
 * OK means file sync, close and readback succeeded at the API boundary.
 * Directory and physical media durability, including native FAT flush and
 * power-loss ordering, are outside this contract. */
enum instantmix_recovery_result instantmix_recovery_prepare(
    const struct instantmix_recovery_files *files,
    const char *old_control, const char *new_control,
    const struct instantmix_recovery_resume *old_resume,
    const struct instantmix_recovery_resume *new_resume);

/* Decode a v1 record. MISSING means the record path was absent. Output is
 * written only on success. */
enum instantmix_recovery_result instantmix_recovery_load(
    const char *path, struct instantmix_recovery_record *out);

enum instantmix_recovery_result instantmix_recovery_verify_log(
    const char *path, const struct instantmix_recovery_log *expected);

/* Load the record and stage a verified copy of the undo at a fresh scratch
 * path. An explicit no-old-log record produces no file and returns the old
 * resume tuple. No live names, record or undo are changed. After interruption,
 * retry with a fresh destination and the same record/undo. Output is written
 * only on success. MISSING means the record was absent; a missing required
 * undo is INVALID. */
enum instantmix_recovery_result instantmix_recovery_stage_restore(
    const struct instantmix_recovery_files *files, const char *destination,
    struct instantmix_recovery_record *out);

#endif
