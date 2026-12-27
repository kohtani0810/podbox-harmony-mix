#ifndef INSTANTMIX_DB_H
#define INSTANTMIX_DB_H

#include <stdbool.h>
#include <stdint.h>
#include "file.h"

#define INSTANTMIX_MAX_CANDIDATES 100
typedef void (*instantmix_progress_cb)(unsigned int percent);

struct instantmix_db {
    int fd;
    uint64_t generation;
    uint32_t size, crc, tracks, paths, path_bytes, candidates, candidate_count;
    /* Pinned for this open only. Never reuse across a USB remount. */
    int directory_handle;
    unsigned char *directory;
};

enum instantmix_db_result {
    INSTANTMIX_DB_OK,
    INSTANTMIX_DB_MISSING,
    INSTANTMIX_DB_INVALID,
    INSTANTMIX_DB_NO_TRACK,
};

enum instantmix_db_result instantmix_db_open(struct instantmix_db *db);
enum instantmix_db_result instantmix_db_open_progress(struct instantmix_db *db,
                                                     instantmix_progress_cb progress);
void instantmix_db_release_directory(struct instantmix_db *db);
enum instantmix_db_result instantmix_db_open_slots(struct instantmix_db *db,
                                                   const char *a, const char *b);
void instantmix_db_close(struct instantmix_db *db);
enum instantmix_db_result instantmix_db_find(
    const struct instantmix_db *db, const char *path, uint32_t *id);
bool instantmix_db_neighbors(const struct instantmix_db *db, uint32_t id,
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES], unsigned int *count);
enum instantmix_db_result instantmix_db_candidates(
    const struct instantmix_db *db, const char *seed_path,
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES], unsigned int *count);
bool instantmix_db_path(const struct instantmix_db *db, uint32_t id,
                        char path[MAX_PATH]);

#endif
