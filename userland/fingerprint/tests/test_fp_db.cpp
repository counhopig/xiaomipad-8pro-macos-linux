// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include <sys/stat.h>
#include "piano_fp_db.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <unistd.h>

static constexpr uid_t owner = 501;
static constexpr uid_t other = 502;
static void metadata() {
    FpDb db{};
    db.version = 2;
    db.owner = owner;
    db.flags = FP_SUDO_ENABLED;
    db.count = 2;
    db.records[0] = FpRecord{owner, {0, 37}, "Index"};
    db.records[1] = FpRecord{owner, {0, 42}, "Thumb"};
    assert(fp_db_valid(&db, owner));
    assert(!fp_db_valid(&db, other));
    assert(!fp_db_find(&db, {0, 109}));
    assert(fp_db_find(&db, {0, 42}) == &db.records[1]);
    FpDb deleting = db;
    GfFinger id{};
    assert(!fp_db_owned_id(&deleting, other, 0, &id));
    deleting.records[0].uid = other;
    assert(!fp_db_owned_id(&deleting, owner, 1, &id));
    deleting = db;
    while (deleting.count) {
        assert(fp_db_owned_id(&deleting, owner, deleting.count - 1, &id));
        assert(id.fid == 37 || id.fid == 42);
        fp_db_remove(&deleting, deleting.count - 1);
    }
    assert(!fp_db_owned_id(&deleting, owner, 0, &id));
    const GfFinger actual[] = {{0, 109}, {0, 42}};
    assert(!fp_db_matches(&db, actual, 2));
    assert(db.count == 2 && db.records[0].id.fid == 37);
    const GfFinger reversed[] = {{0, 42}, {0, 37}};
    assert(fp_db_matches(&db, reversed, 2));
    db.records[1].id.fid = 37;
    assert(!fp_db_valid(&db, owner));
    db.records[1].id.fid = 42;
    fp_db_remove(&db, 0);
    assert(db.flags == FP_SUDO_ENABLED);
    fp_db_remove(&db, 0);
    assert(db.count == 0 && db.flags == 0 && fp_db_valid(&db, owner));
    db.records[1].id.fid = 3;
    assert(!fp_db_valid(&db, owner));
    db = {};
    db.version = 2;
    db.owner = owner;
    db.flags = FP_LOCK_REQUESTED;
    assert(fp_db_valid(&db, owner));
    db.flags = FP_LOCK_READY;
    assert(!fp_db_valid(&db, owner));
}
static void files() {
    char temp[] = "/tmp/piano-fp-test.XXXXXX";
    assert(mkdtemp(temp));
    char path[256], link[256];
    std::snprintf(path, sizeof(path), "%s/db", temp);
    std::snprintf(link, sizeof(link), "%s/link", temp);
    FpDb db{}, copy{};
    assert(fp_db_read(path, owner, &db));
    db.count = 1;
    db.records[0] = FpRecord{owner, {0, 5}, "Index"};
    if (geteuid() == 0) {
        assert(fp_db_write(path, &db));
        struct stat before{}, after{};
        assert(!stat(path, &before) && (before.st_mode & 0777) == 0600);
        assert(fp_db_write(path, &db));
        assert(!stat(path, &after) && before.st_ino != after.st_ino);
        assert(fp_db_read(path, owner, &copy));
        assert(!std::memcmp(&copy, &db, sizeof(db)));
        assert(!fp_db_read(path, other, &copy));
        assert(!truncate(path, 1));
        assert(!fp_db_read(path, owner, &copy));
    } else {
        assert(!fp_db_write(path, &db));
        FILE *file = std::fopen(path, "wb");
        assert(file && std::fwrite(&db, sizeof(db), 1, file) == 1);
        assert(!std::fclose(file) && !chmod(path, 0600));
        assert(!fp_db_read(path, owner, &copy)); // Root ownership is mandatory.
    }
    assert(!symlink(path, link));
    assert(!fp_db_write(link, &db));
    assert(!fp_db_read(link, owner, &copy));
    assert(!unlink(link));
    assert(!unlink(path));
    if (!geteuid()) {
        std::snprintf(path, sizeof(path), "%s/db.generation", temp);
        assert(!unlink(path));
    }
    assert(!rmdir(temp));
}
int main() {
    metadata();
    files();
    std::puts("PASS test_fp_db");
}
