// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_fp_db.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <unistd.h>

enum { DB_VERSION = 2, DB_FLAGS = FP_SUDO_ENABLED | FP_LOCK_REQUESTED };
_Static_assert(sizeof(FpRecord) == 76 && offsetof(FpDb, generation) == 776 && sizeof(FpDb) == 784, "DB layout");

static bool same_finger(GfFinger a, GfFinger b) {
    return a.gid == b.gid && a.fid == b.fid;
}
bool fp_db_valid(const FpDb *db, uid_t owner) {
    if (owner < 500 || owner == (uid_t)-1 || db->owner != owner ||
        db->version != DB_VERSION || db->count > GF_MAX_FINGERS || (db->flags & ~DB_FLAGS))
        return false;
    for (size_t i = 0; i < db->count; ++i) {
        const FpRecord *r = &db->records[i];
        if (r->uid != owner || r->id.gid != GF_GROUP || !r->id.fid ||
            !r->name[0] || !fp_name_valid(r->name)) return false;
        for (size_t j = 0; j < i; ++j) if (same_finger(db->records[j].id, r->id)) return false;
    }
    const FpRecord empty = {0};
    for (size_t i = db->count; i < GF_MAX_FINGERS; ++i)
        if (memcmp(&db->records[i], &empty, sizeof(empty))) return false;
    return true;
}
// Legacy files end before generation. Distinguish absence (0) from v1 (1)
// so a stale writer cannot recreate a disappeared database.
enum { LEGACY_SIZE = offsetof(FpDb, generation) };
typedef struct {
    FpDb db;
    uint64_t checksum;
} DiskDb;

// Detect accidental corruption, including otherwise valid changes to IDs.
static uint64_t checksum(const FpDb *db) {
    const unsigned char *bytes = (const unsigned char *)db;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < sizeof(*db); ++i)
        hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    return hash;
}

// A missing anchor is valid only before the first v2 publication.
typedef struct { uint64_t generation, checksum; } Anchor;
static bool anchor_path(const char *path, char out[1024]) {
    int n = snprintf(out, 1024, "%s.generation", path);
    return n > 0 && n < 1024;
}
static bool read_file(const char *path, void *data, size_t full, size_t *size) {
    *size = 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid &&
              st.st_nlink == 1 && (st.st_mode & 0777) == 0600 &&
              (st.st_size == (off_t)full || (full == sizeof(DiskDb) && st.st_size == LEGACY_SIZE));
    *size = ok ? (size_t)st.st_size : 0;
    size_t offset = 0;
    while (offset < *size) {
        ssize_t n = read(fd, (uint8_t *)data + offset, *size - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += (size_t)n;
    }
    close(fd);
    return ok && offset == *size;
}

bool fp_db_read(const char *path, uid_t owner, FpDb *db) {
    char name[1024];
    Anchor anchor = {0};
    DiskDb disk = {0};
    size_t size, anchored;
    if (!anchor_path(path, name) || !read_file(name, &anchor, sizeof(anchor), &anchored) ||
        !read_file(path, &disk, sizeof(disk), &size)) return false;
    if (size != sizeof(disk) && anchored) return false;
    if (!size) {
        *db = (FpDb){.version = DB_VERSION, .owner = owner};
        return fp_db_valid(db, owner);
    }
    if (size == LEGACY_SIZE) {
        if (disk.db.version != 1) return false;
        disk.db.version = DB_VERSION;
        disk.db.generation = 1;
    } else if (!anchored || disk.db.generation < 2 || disk.db.generation != anchor.generation ||
               disk.checksum != anchor.checksum || disk.checksum != checksum(&disk.db)) return false;
    if (!fp_db_valid(&disk.db, owner)) return false;
    *db = disk.db;
    return true;
}

static bool stage(const char *path, const void *data, size_t size, char temporary[1024]) {
    int len = snprintf(temporary, 1024, "%s.XXXXXX", path);
    if (len < 0 || (size_t)len >= 1024) return false;
    int fd = mkstemp(temporary);
    if (fd < 0) return false;
    size_t offset = 0;
    while (offset < size) {
        ssize_t n = write(fd, (const uint8_t *)data + offset, size - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += (size_t)n;
    }
    bool ok = offset == size && !fchmod(fd, 0600) && !fsync(fd);
    if (close(fd)) ok = false;
    if (!ok) unlink(temporary);
    return ok;
}

static bool publish(const char *path, FpDb *db, int dir) {
    FpDb current;
    if (!fp_db_read(path, db->owner, &current) || current.generation != db->generation)
        return false;
    DiskDb disk = {.db = *db};
    disk.db.generation = db->generation ? db->generation + 1 : 2;
    disk.checksum = checksum(&disk.db);
    Anchor anchor = {disk.db.generation, disk.checksum};
    char name[1024], temporary[1024], staged[1024];
    if (!anchor_path(path, name) || !stage(path, &disk, sizeof(disk), temporary)) return false;
    if (!stage(name, &anchor, sizeof(anchor), staged)) {
        unlink(temporary);
        return false;
    }
    if (rename(temporary, path)) {
        unlink(temporary);
        unlink(staged);
        return false;
    }
    // Publication is irreversible even if directory durability is uncertain.
    db->generation = disk.db.generation;
    // A crash between renames leaves a mismatch. Readers fail closed.
    if (rename(staged, name)) {
        unlink(staged);
        return false;
    }
    return !fsync(dir);
}

bool fp_db_write(const char *path, FpDb *db) {
    if (geteuid() || !fp_db_valid(db, db->owner) || db->generation == UINT64_MAX) return false;
    char parent[1024];
    if (strlen(path) >= sizeof(parent)) return false;
    strcpy(parent, path);
    char *slash = strrchr(parent, '/');
    if (slash) slash[slash == parent ? 1 : 0] = 0;
    int dir = open(slash ? parent : ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return false;
    bool ok = !flock(dir, LOCK_EX | LOCK_NB) && publish(path, db, dir);
    close(dir);
    return ok;
}
FpRecord *fp_db_find(FpDb *db, GfFinger id) {
    for (size_t i = 0; i < db->count; ++i)
        if (same_finger(db->records[i].id, id)) return &db->records[i];
    return NULL;
}
void fp_db_remove(FpDb *db, size_t index) {
    if (index >= db->count) return;
    --db->count;
    memmove(&db->records[index], &db->records[index + 1],
            (db->count - index) * sizeof(db->records[0]));
    db->records[db->count] = (FpRecord){0};
    if (!db->count) db->flags = 0;
}
bool fp_db_matches(const FpDb *db, const GfFinger *actual, size_t count) {
    if (!fp_db_valid(db, db->owner) || count != db->count) return false;
    for (size_t i = 0; i < count; ++i) {
        size_t n = 0;
        while (n < count && !same_finger(db->records[i].id, actual[n])) ++n;
        if (n == count) return false;
    }
    return true;
}
bool fp_db_owned_id(const FpDb *db, uid_t owner, size_t index, GfFinger *id) {
    if (!fp_db_valid(db, owner) || index >= db->count) return false;
    *id = db->records[index].id;
    return true;
}
