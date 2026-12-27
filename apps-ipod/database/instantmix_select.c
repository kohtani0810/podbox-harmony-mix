#include "database/instantmix_select.h"

static bool already_selected(const struct instantmix_selection *selection, uint32_t id)
{
    for (unsigned int i = 0; i < selection->count; i++)
        if (selection->ids[i] == id)
            return true;
    return false;
}

enum instantmix_select_result instantmix_selection_prepare(
    struct instantmix_selection *selection, const char *seed_path,
    unsigned int limit)
{
    return instantmix_selection_prepare_progress(selection, seed_path, limit, NULL);
}

enum instantmix_select_result instantmix_selection_prepare_progress(
    struct instantmix_selection *selection, const char *seed_path,
    unsigned int limit, instantmix_progress_cb progress)
{
    selection->count = 0;
    enum instantmix_db_result status = instantmix_db_open_progress(&selection->db, progress);
    if (status == INSTANTMIX_DB_MISSING)
        return INSTANTMIX_SELECT_DB_MISSING;
    if (status != INSTANTMIX_DB_OK)
        return INSTANTMIX_SELECT_DB_INVALID;
    if (progress)
        progress(60);

    uint32_t seed;
    status = instantmix_db_find(&selection->db, seed_path, &seed);
    if (status != INSTANTMIX_DB_OK)
    {
        instantmix_selection_close(selection);
        return status == INSTANTMIX_DB_NO_TRACK ? INSTANTMIX_SELECT_SEED_MISSING
                                               : INSTANTMIX_SELECT_DB_INVALID;
    }

    if (limit > INSTANTMIX_MAX_CANDIDATES)
        limit = INSTANTMIX_MAX_CANDIDATES;

    /* The accepted tracks double as a bounded FIFO. Exhaust the seed's
     * ranked list first, then expand each accepted track at most once. */
    uint32_t neighbors[INSTANTMIX_MAX_CANDIDATES];
    uint32_t missing[128] = {0}; /* exact ID + 1, collisions only evict */
    for (unsigned int next = 0; next <= selection->count && selection->count < limit; next++)
    {
        uint32_t parent = next ? selection->ids[next - 1] : seed;
        unsigned int available;
        if (!instantmix_db_neighbors(&selection->db, parent, neighbors, &available))
            goto invalid;
        for (unsigned int i = 0; i < available && selection->count < limit; i++)
        {
            if (progress)
            {
                /* Direct search, followed by finite breadth-first expansion. */
                unsigned int scanned = next * INSTANTMIX_MAX_CANDIDATES + i;
                unsigned int done = next ? 10 + 12 * scanned /
                    (limit * INSTANTMIX_MAX_CANDIDATES) : 10 * i / available;
                unsigned int found = 22 * selection->count / limit;
                progress(60 + (found > done ? found : done));
            }
            uint32_t id = neighbors[i];
            uint32_t *miss = &missing[id % 128];
            if (id == seed || *miss == id + 1 || already_selected(selection, id))
                continue;
            char path[MAX_PATH];
            if (!instantmix_db_path(&selection->db, id, path))
                goto invalid;
            if (file_exists(path))
                selection->ids[selection->count++] = id;
            else
                *miss = id + 1;
        }
    }

    if (selection->count == 0)
    {
        instantmix_selection_close(selection);
        return INSTANTMIX_SELECT_NO_CANDIDATES;
    }

    return INSTANTMIX_SELECT_OK;

invalid:
    instantmix_selection_close(selection);
    return INSTANTMIX_SELECT_DB_INVALID;
}

void instantmix_selection_close(struct instantmix_selection *selection)
{
    instantmix_db_close(&selection->db);
    selection->count = 0;
}
