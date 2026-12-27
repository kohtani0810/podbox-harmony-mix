#ifndef INSTANTMIX_SELECT_H
#define INSTANTMIX_SELECT_H

#include <stdint.h>
#include "database/instantmix_db.h"

struct instantmix_selection {
    /* Owns the open descriptor until instantmix_selection_close(). */
    struct instantmix_db db;
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES];
    unsigned int count;
};

enum instantmix_select_result {
    INSTANTMIX_SELECT_OK,
    INSTANTMIX_SELECT_DB_MISSING,
    INSTANTMIX_SELECT_DB_INVALID,
    INSTANTMIX_SELECT_SEED_MISSING,
    INSTANTMIX_SELECT_NO_CANDIDATES,
};

/* Opens/validates the DB and prepares up to limit existing candidates in DB
 * rank order, expanding selected tracks breadth first on shortage. The seed
 * is excluded. A successful selection owns the DB until explicitly closed. */
enum instantmix_select_result instantmix_selection_prepare(
    struct instantmix_selection *selection, const char *seed_path,
    unsigned int limit);

void instantmix_selection_close(struct instantmix_selection *selection);
enum instantmix_select_result instantmix_selection_prepare_progress(
    struct instantmix_selection *selection, const char *seed_path,
    unsigned int limit, instantmix_progress_cb progress);

#endif
