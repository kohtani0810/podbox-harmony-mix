/* InstantMix v1 reader. See the shared DB contract for the wire layout. */
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include "crc32.h"
#include "core_alloc.h"
#include "database/instantmix_db.h"

enum {
    HEADER_SIZE = 64,
    TRACK_SIZE = 16,
    CRC_OFFSET = 48,
    MAX_DB_SIZE = 64 * 1024 * 1024,
    MAX_TRACKS = 100000,
    MAX_DIRECTORY = 320 * 1024,
    STREAM_BYTES = 16 * 1024,
};

struct track_record {
    uint32_t path_offset, first_candidate;
    unsigned int path_length, candidate_count;
};

static uint32_t read_u16(const unsigned char *p)
{
    return p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t read_u32(const unsigned char *p)
{
    return read_u16(p) | (read_u16(p + 2) << 16);
}

static bool read_at(int fd, uint32_t offset, void *out, size_t length)
{
    if (lseek(fd, offset, SEEK_SET) != (off_t)offset)
        return false;

    unsigned char *next = out;
    while (length > 0)
    {
        ssize_t received = read(fd, next, length);
        if (received <= 0)
            return false;
        next += received;
        length -= received;
    }
    return true;
}

static bool directory_read(const struct instantmix_db *db, uint32_t offset,
                           void *out, size_t length)
{
    if (offset > db->candidates || length > db->candidates - offset)
        return false;
    if (db->directory)
    {
        memcpy(out, db->directory + offset, length);
        return true;
    }
    return read_at(db->fd, offset, out, length);
}

static bool read_track(const struct instantmix_db *db, uint32_t id,
                       struct track_record *track)
{
    unsigned char row[TRACK_SIZE];
    if (id >= db->tracks ||
        !directory_read(db, HEADER_SIZE + id * TRACK_SIZE, row, sizeof(row)))
        return false;

    track->path_offset = read_u32(row);
    track->path_length = read_u16(row + 4);
    track->candidate_count = read_u16(row + 6);
    track->first_candidate = read_u32(row + 8);
    return read_u32(row + 12) == 0 &&
           track->path_length > 1 && track->path_length < MAX_PATH &&
           track->path_offset <= db->path_bytes &&
           track->path_length <= db->path_bytes - track->path_offset &&
           track->candidate_count <= INSTANTMIX_MAX_CANDIDATES &&
           track->first_candidate <= db->candidate_count &&
           track->candidate_count <= db->candidate_count - track->first_candidate;
}

static bool valid_utf8(const unsigned char *s, size_t length)
{
    size_t i = 0;
    while (i < length)
    {
        uint32_t lead = s[i++];
        if (lead <= 0x7f)
            continue;
        if (lead < 0xc2 || lead > 0xf4)
            return false;

        unsigned int tails = lead < 0xe0 ? 1 : (lead < 0xf0 ? 2 : 3);
        unsigned int remaining = tails;
        uint32_t code = lead & (0x7f >> (tails + 1));
        if (length - i < tails)
            return false;
        while (remaining-- > 0)
        {
            uint32_t tail = s[i++];
            if ((tail & 0xc0) != 0x80)
                return false;
            code = (code << 6) | (tail & 0x3f);
        }
        static const uint32_t minimum[] = {0, 0x80, 0x800, 0x10000};
        if (code < minimum[tails] || code > 0x10ffff ||
            (code >= 0xd800 && code <= 0xdfff))
            return false;
    }
    return true;
}

static bool read_path(const struct instantmix_db *db,
                      const struct track_record *track, char path[MAX_PATH])
{
    if (!directory_read(db, db->paths + track->path_offset, path, track->path_length) ||
        memchr(path, 0, track->path_length) != NULL || path[0] != '/' ||
        !valid_utf8((const unsigned char *)path, track->path_length))
        return false;

    path[track->path_length] = 0;
    const char *component = path + 1;
    for (const char *cursor = component; ; cursor++)
    {
        if (*cursor != '/' && *cursor != 0)
            continue;
        size_t length = cursor - component;
        if (length == 0 || (length == 1 && component[0] == '.') ||
            (length == 2 && component[0] == '.' && component[1] == '.'))
            return false;
        if (*cursor == 0)
            return true;
        component = cursor + 1;
    }
}

static bool decode_candidates(const struct instantmix_db *db, uint32_t id,
                              const unsigned char *bytes, unsigned int count,
                              uint32_t ids[INSTANTMIX_MAX_CANDIDATES])
{
    /* Store the index + 1, and compare full IDs even on hash collisions. */
    unsigned char seen[256] = {0};
    for (unsigned int i = 0; i < count; i++)
    {
        uint32_t candidate = read_u32(bytes + i * 4);
        if (candidate >= db->tracks || candidate == id)
            return false;
        unsigned char slot = (candidate * 2654435769u) >> 24;
        while (seen[slot])
        {
            if (ids[seen[slot] - 1] == candidate)
                return false;
            slot++;
        }
        seen[slot] = i + 1;
        ids[i] = candidate;
    }
    return true;
}

static bool read_candidates(const struct instantmix_db *db, uint32_t id,
                            const struct track_record *track,
                            uint32_t ids[INSTANTMIX_MAX_CANDIDATES])
{
    unsigned char bytes[INSTANTMIX_MAX_CANDIDATES * 4];
    return read_at(db->fd, db->candidates + track->first_candidate * 4,
                   bytes, track->candidate_count * 4) &&
           decode_candidates(db, id, bytes, track->candidate_count, ids);
}

/* Read the index and paths in order. For large directories or low memory,
 * checksum the whole file here and use the bounded seek-based validator. */
static bool checksum_prefix(const struct instantmix_db *db, uint32_t *crc,
                            instantmix_progress_cb progress)
{
    unsigned char fallback[1024];
    uint32_t end = db->directory ? db->candidates : db->size;
    uint32_t block = db->directory ? STREAM_BYTES : sizeof(fallback);
    for (uint32_t pos = 0; pos < end; )
    {
        uint32_t len = end - pos < block ? end - pos : block;
        unsigned char *buf = db->directory ? db->directory + pos : fallback;
        if (!read_at(db->fd, pos, buf, len))
            return false;
        if (!pos)
            memset(buf + CRC_OFFSET, 0, 4);
        *crc = crc_32r(buf, len, *crc);
        pos += len;
        if (progress)
            progress(2 + (db->directory ? 58 : 20) * pos / db->size);
    }
    return true;
}

static bool valid_records(struct instantmix_db *db, instantmix_progress_cb progress)
{
    char paths[2][MAX_PATH];
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES];
    uint32_t next_path = 0, next_candidate = 0;
    uint32_t crc = UINT32_MAX;
    if (db->candidates <= MAX_DIRECTORY)
    {
        db->directory_handle = core_alloc_ex(db->candidates + STREAM_BYTES,
                                             &buflib_ops_locked);
        if (db->directory_handle > 0)
            db->directory = core_get_data(db->directory_handle);
    }
    if (!checksum_prefix(db, &crc, progress))
        return false;

    /* Candidate IDs start immediately after the directory. A list can
     * straddle two slabs. Keep its unconsumed tail for the next refill. */
    unsigned char *buf = db->directory ? db->directory + db->candidates : NULL;
    uint32_t pos = db->candidates, used = 0, filled = 0;

    for (uint32_t id = 0; id < db->tracks; id++)
    {
        struct track_record track;
        char *path = paths[id % 2];
        if (!read_track(db, id, &track) || track.path_offset != next_path ||
            track.first_candidate != next_candidate || !read_path(db, &track, path) ||
            (id > 0 && strcmp(paths[(id - 1) % 2], path) >= 0))
            return false;
        if (buf)
        {
            uint32_t bytes = track.candidate_count * 4;
            if (filled - used < bytes)
            {
                uint32_t left = filled - used;
                memmove(buf, buf + used, left);
                uint32_t len = db->size - pos;
                if (len > STREAM_BYTES - left)
                    len = STREAM_BYTES - left;
                if (left + len < bytes || !read_at(db->fd, pos, buf + left, len))
                    return false;
                crc = crc_32r(buf + left, len, crc);
                pos += len;
                used = 0;
                filled = left + len;
                if (progress)
                    progress(2 + 58 * pos / db->size);
            }
            if (!decode_candidates(db, id, buf + used, track.candidate_count, ids))
                return false;
            used += bytes;
        }
        else
        {
            if (!read_candidates(db, id, &track, ids))
                return false;
            if (progress && !(id % 16))
                progress(22 + 38 * id / db->tracks);
        }
        next_path += track.path_length;
        next_candidate += track.candidate_count;
    }
    return next_path == db->path_bytes && next_candidate == db->candidate_count &&
           (!buf || (pos == db->size && used == filled)) &&
           (crc ^ UINT32_MAX) == db->crc;
}

static enum instantmix_db_result open_slot(struct instantmix_db *db, const char *path,
                                           instantmix_progress_cb progress)
{
    unsigned char header[HEADER_SIZE];
    db->directory_handle = 0;
    db->directory = NULL;
    db->fd = open(path, O_RDONLY);
    if (db->fd < 0)
        return errno == ENOENT ? INSTANTMIX_DB_MISSING : INSTANTMIX_DB_INVALID;
    if (!read_at(db->fd, 0, header, sizeof(header)) ||
        memcmp(header, "IMIXDB01", 8) != 0 ||
        read_u16(header + 8) != 1 || read_u16(header + 10) != HEADER_SIZE ||
        read_u32(header + 28) != HEADER_SIZE || read_u32(header + 52) != 0 ||
        read_u32(header + 56) != 0 || read_u32(header + 60) != 0)
        goto invalid;

    db->size = read_u32(header + 12);
    db->generation = read_u32(header + 16) | ((uint64_t)read_u32(header + 20) << 32);
    db->tracks = read_u32(header + 24);
    db->paths = read_u32(header + 32);
    db->path_bytes = read_u32(header + 36);
    db->candidates = read_u32(header + 40);
    db->candidate_count = read_u32(header + 44);
    db->crc = read_u32(header + CRC_OFFSET);

    if (db->size < HEADER_SIZE || db->size > MAX_DB_SIZE ||
        lseek(db->fd, 0, SEEK_END) != (off_t)db->size || db->generation == 0 ||
        db->tracks > MAX_TRACKS || db->paths != HEADER_SIZE + db->tracks * TRACK_SIZE ||
        (uint64_t)db->paths + db->path_bytes != db->candidates ||
        (uint64_t)db->candidates + (uint64_t)db->candidate_count * 4 != db->size ||
        !valid_records(db, progress))
        goto invalid;
    return INSTANTMIX_DB_OK;

invalid:
    instantmix_db_close(db);
    return INSTANTMIX_DB_INVALID;
}

static bool same_contents(const struct instantmix_db *a, const struct instantmix_db *b)
{
    unsigned char left[512], right[512];
    if (a->size != b->size || a->crc != b->crc)
        return false;
    for (uint32_t offset = 0; offset < a->size; )
    {
        uint32_t length = a->size - offset;
        if (length > sizeof(left))
            length = sizeof(left);
        if (!read_at(a->fd, offset, left, length) ||
            !read_at(b->fd, offset, right, length) ||
            memcmp(left, right, length) != 0)
            return false;
        offset += length;
    }
    return true;
}

static enum instantmix_db_result open_slots(struct instantmix_db *db,
    const char *a, const char *b, instantmix_progress_cb progress)
{
    struct instantmix_db second;
    enum instantmix_db_result first_status = open_slot(db, a, progress);
    enum instantmix_db_result second_status = open_slot(&second, b,
        first_status == INSTANTMIX_DB_MISSING ? progress : NULL);

    if (first_status == INSTANTMIX_DB_OK && second_status == INSTANTMIX_DB_OK &&
        db->generation == second.generation && !same_contents(db, &second))
    {
        instantmix_db_close(db);
        instantmix_db_close(&second);
        return INSTANTMIX_DB_INVALID;
    }
    if (second_status == INSTANTMIX_DB_OK &&
        (first_status != INSTANTMIX_DB_OK || second.generation > db->generation))
    {
        instantmix_db_close(db);
        *db = second;
        return INSTANTMIX_DB_OK;
    }
    instantmix_db_close(&second);
    if (first_status == INSTANTMIX_DB_MISSING && second_status == INSTANTMIX_DB_INVALID)
        return INSTANTMIX_DB_INVALID;
    return first_status;
}

enum instantmix_db_result instantmix_db_open_slots(struct instantmix_db *db,
                                                   const char *a, const char *b)
{
    return open_slots(db, a, b, NULL);
}

enum instantmix_db_result instantmix_db_open_progress(struct instantmix_db *db,
                                                     instantmix_progress_cb progress)
{
    return open_slots(db, "/.rockbox/instantmix-a.db",
                      "/.rockbox/instantmix-b.db", progress);
}

enum instantmix_db_result instantmix_db_open(struct instantmix_db *db)
{
    return instantmix_db_open_progress(db, NULL);
}

void instantmix_db_release_directory(struct instantmix_db *db)
{
    if (db->directory_handle > 0)
        core_free(db->directory_handle);
    db->directory_handle = 0;
    db->directory = NULL;
}

void instantmix_db_close(struct instantmix_db *db)
{
    instantmix_db_release_directory(db);
    if (db->fd >= 0)
        close(db->fd);
    db->fd = -1;
}

enum instantmix_db_result instantmix_db_find(
    const struct instantmix_db *db, const char *seed_path, uint32_t *found)
{
    uint32_t low = 0, high = db->tracks;
    while (low < high)
    {
        struct track_record track;
        char path[MAX_PATH];
        uint32_t id = low + (high - low) / 2;
        if (!read_track(db, id, &track) || !read_path(db, &track, path))
            return INSTANTMIX_DB_INVALID;
        int comparison = strcmp(seed_path, path);
        if (comparison < 0)
            high = id;
        else if (comparison > 0)
            low = id + 1;
        else
        {
            *found = id;
            return INSTANTMIX_DB_OK;
        }
    }
    return INSTANTMIX_DB_NO_TRACK;
}

bool instantmix_db_neighbors(const struct instantmix_db *db, uint32_t id,
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES], unsigned int *count)
{
    struct track_record track;
    *count = 0;
    if (!read_track(db, id, &track) || !read_candidates(db, id, &track, ids))
        return false;
    *count = track.candidate_count;
    return true;
}

enum instantmix_db_result instantmix_db_candidates(
    const struct instantmix_db *db, const char *seed_path,
    uint32_t ids[INSTANTMIX_MAX_CANDIDATES], unsigned int *count)
{
    uint32_t id;
    *count = 0;
    enum instantmix_db_result status = instantmix_db_find(db, seed_path, &id);
    if (status != INSTANTMIX_DB_OK)
        return status;
    return instantmix_db_neighbors(db, id, ids, count) ?
        INSTANTMIX_DB_OK : INSTANTMIX_DB_INVALID;
}

bool instantmix_db_path(const struct instantmix_db *db, uint32_t id,
                        char path[MAX_PATH])
{
    struct track_record track;
    return read_track(db, id, &track) && read_path(db, &track, path);
}
