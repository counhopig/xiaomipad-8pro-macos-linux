// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reuse the EFI fixtures and B1 durable selector with the loader's own retry loop.
#define main identity_suite
#include "identity.c"
#undef main
#define main trial_suite
#include "../../../firmware/boot-manager/tests/test_boot_trial.c"
#undef main

#define STATIC static
#define PIANO_SDAM_STAGE_OFFSET 0x4b
#define checkpoint(box, message) ((void)0)

typedef struct {
    EFI_HANDLE Volume;
    const CHAR16 *KernelPath, *BootArgs;
    void *DeviceTree, *Ramdisk;
} RequestInfo;

static struct mailbox *box;
static struct { const struct boot_bundle *bundle; } handoff, *mHandoff = &handoff;
static struct disk media;
static struct boot_trial_io io;
static RequestInfo request;
static UINT8 registers[256];
static int missing, failedRead, compatible, reject, readError;
static unsigned attempts, opens, frees, trialReads;
static char trace[5];

struct image {
    struct boot_bundle header;
    UINT8 payload[32];
};
static struct image candidate, primary, previous;
static const struct image original = { .header = {.kernel_bytes = 20, .tree_bytes = 1}, .payload = {1} };
static const struct image recovery = { .header = {.kernel_bytes = 12, .tree_bytes = 1}, .payload = {2} };

static int read8(void *ctx, stage0_u8 reg, stage0_u8 *out)
{
    (void)ctx;
    if (reg == 0x45 || reg == 0x46) ++trialReads;
    if (reg == failedRead) {
        failedRead = -1; // A transient error must veto even if the next read succeeds.
        return -1;
    }
    *out = registers[reg];
    return 0;
}

static int write8(void *ctx, stage0_u8 reg, stage0_u8 value)
{
    (void)ctx;
    registers[reg] = value;
    return 0;
}

static const struct stage0_sdam_io sdamIO = {read8, write8, NULL, 0x50};

static EFI_STATUS PianoSdamInit(struct stage0_sdam_io *out, UINT16 *apid)
{
    (void)apid;
    *out = sdamIO;
    return missing ? EFI_NOT_FOUND : EFI_SUCCESS;
}

static BOOLEAN DarwinPrevBundleCompatible(struct mailbox *b, EFI_HANDLE volume)
{
    assert(b == box && volume == request.Volume);
    return compatible;
}

static void DarwinReadIdentity(struct mailbox *b, EFI_HANDLE volume, DEVICE_IDENTITY *identity)
{
    assert(b == box && volume == request.Volume && !identity->Present);
}

static EFI_STATUS DarwinReadBundle(struct mailbox *b, EFI_HANDLE volume, const CHAR16 *path,
                                   const struct boot_bundle **out, UINTN *pages, UINTN *bytes,
                                   DEVICE_IDENTITY *identity)
{
    DarwinReadIdentity(b, volume, identity);
    assert(!*bytes && !*out && ++opens <= 2);
    BOOLEAN prev = path != request.KernelPath;
    if (prev) assert(path && !wcscmp(path, DARWIN_PREV_BUNDLE_PATH));
    if (!prev && readError) return EFI_NOT_FOUND;
    *out = prev ? &previous.header : &primary.header;
    *bytes = sizeof(**out) + (prev ? 13 : 21);
    *pages = 1;
    return EFI_SUCCESS;
}

static void FreePages(void *p, UINTN pages)
{
    assert((p == &previous || p == &primary) && pages == 1);
    ++frees;
}

static const void *snapshot(void *ctx, stage0_u64 *length)
{
    struct disk *d = ctx;
    *length = d->length;
    return fault(d, 'L') || !DarwinBundleHeaderValid(&candidate.header, *length) ? NULL : &candidate;
}

static int digest(void *ctx, const void *data, stage0_u64 n, stage0_u8 *out)
{
    assert(data == &candidate && n <= sizeof(candidate));
    return fault(ctx, 'H') || !SHA256(data, n, out);
}

static EFI_STATUS attempt(const struct boot_bundle *input, const DARWIN_OTA *ota, const DARWIN_OTA_PREV *prev)
{
    assert(attempts < 3);
    trace[attempts++] = '0' + ota->source;
    if (ota->source == 3) {
        assert(input == handoff.bundle && !ota->mask[0]);
    } else {
        BOOLEAN next = ota->source == 5, fallback = ota->source == 2;
        assert(input == (next ? &candidate.header : fallback ? &previous.header : &primary.header));
        UINT64 n = sizeof(*input) + (next ? 31 : fallback ? 13 : 21);
        UINT8 sha[32];
        assert((ota->mask[0] & 2) && !memcmp(ota->bytes, &n, 8));
        assert(SHA256((const UINT8 *)input, n, sha) && !memcmp(ota->loaded, sha, 32));
        if (next) {
            assert(!opens && !prev->flags && !media.published.generation);
            assert(!strcmp(media.trace, "TabLHAFBFab"));
            for (unsigned i = 0; i < 2; ++i) {
                assert(media.blocks[i].state == BOOT_TRIAL_CONSUMED);
                assert(!memcmp(media.blocks[i].manifest.sha256, sha, 32));
            }
        }
        if (fallback) assert(prev->flags == 3 && !memcmp(prev->sha256, sha, 32));
    }
    return reject & (1 << ota->source) ? EFI_NOT_FOUND : EFI_SUCCESS;
}

#include "DarwinAttempts.inc"

static void arm(void)
{
    media = (struct disk){.primary = "primary", .prev = "previous", .id = "root",
                          .root = "installed", .length = sizeof(candidate.header) + 31};
    primary = original;
    previous = recovery;
    candidate = (struct image){.header = {.kernel_bytes = 30, .tree_bytes = 1}, .payload = {5, [30] = 99}};
    io = provider(&media);
    io.load = snapshot;
    io.sha256 = digest;
    manifest m = {.generation = 42, .bytes = media.length};
    memcpy(m.root_code_sha256, media.root, 32);
    assert(SHA256((const UINT8 *)&candidate, m.bytes, m.sha256));
    assert(boot_trial_arm(&io, &m));
    reboot(&media);
    request = (RequestInfo){.Volume = &partition, .KernelPath = L"/EFI/DARWIN/BOOT.BIN"};
    handoff.bundle = NULL;
    memset(registers, 0, sizeof(registers));
    compatible = 1;
    missing = reject = readError = 0;
    failedRead = -1;
}

static void run(const struct boot_trial_io *providerIO, const char *expected, int success,
                unsigned bin, unsigned mac)
{
    attempts = opens = frees = trialReads = 0;
    memset(trace, 0, sizeof(trace));
    assert((boot(&request, providerIO) == EFI_SUCCESS) == success);
    assert(!strcmp(trace, expected));
    assert(opens == frees + readError);
    assert(!memcmp(&primary, &original, sizeof(primary)));
    assert(!memcmp(&previous, &recovery, sizeof(previous)));
    struct stage0_guard g;
    assert(stage0_sdam_guard_read(&sdamIO, &g) >= 0);
    assert(g.boot_bin == bin && g.macos == mac && !g.launcher);
}

static void skipped(const char *expected, unsigned bin, unsigned mac)
{
    run(&io, expected, 1, bin, mac);
    assert(!media.step && media.published.generation == 42);
}

static void exclusions(void)
{
    arm();
    run(NULL, "1", 1, 1, 1);
    assert(media.published.generation == 42 && !media.step && !trialReads);
    arm();
    missing = 1;
    skipped("1", 0, 0);
    arm();
    request.Volume = &gMockEsp;
    skipped("1", 1, 1);
    arm();
    request.KernelPath = L"/custom";
    skipped("4", 1, 1);
    arm();
    request.KernelPath = L"/EFI/DARWIN/BOOT.PREV.BIN";
    skipped("4", 1, 1);
    arm();
    request.BootArgs = L"-v";
    skipped("1", 1, 1);
    arm();
    request.DeviceTree = &candidate;
    skipped("1", 1, 1);
    arm();
    request.Ramdisk = &candidate;
    skipped("1", 1, 1);
    arm();
    handoff.bundle = &candidate.header;
    skipped("3", 0, 0);
    for (unsigned i = 0; i < 10; ++i) {
        unsigned reg = i < 8 ? 0x50 + i : 0x45 + i - 8;
        arm();
        registers[reg] = 7;
        skipped("1", 1, 1);
        arm();
        failedRead = reg;
        skipped("1", 1, 1);
    }
    arm();
    assert(!stage0_sdam_trial_write_pending(&sdamIO, 0x45, 42));
    skipped("1", 1, 1);
    arm();
    stage0_pair_encode(1, registers + 0x50);
    skipped("1", 1, 1);
    for (unsigned i = 0; i < 4; ++i) {
        arm();
        struct stage0_guard g = {i == 0 ? 2 : 0, i == 1, i == 2, i == 3};
        assert(!stage0_sdam_guard_write(&sdamIO, &g));
        skipped("1", 1 + g.boot_bin, 1 + g.macos);
    }
}

int main(void)
{
    test_measure(); // Initializes the mock GPT partition.
    mock_esp_reset(FALSE, NULL, NULL);
    exclusions();
    arm();
    request.KernelPath = L"\\EFI\\DARWIN\\BOOT.BIN";
    run(&io, "5", 1, 0, 0);
    arm();
    request.KernelPath = NULL;
    run(&io, "5", 1, 0, 0);
    arm();
    request.BootArgs = L"";
    assert(stage0_sdam_guard_note_launcher(&sdamIO) == 1);
    run(&io, "5", 1, 0, 0);
    // Watchdog resets without a health acknowledgement or a new publication.
    reboot(&media);
    run(&io, "1", 1, 1, 1);
    assert(!strcmp(media.trace, "T"));
    reboot(&media);
    run(&io, "1", 1, 2, 2);
    reboot(&media);
    run(&io, "2", 1, 2, 3);
    assert(!media.step);

    arm();
    reject = 1 << 5;
    run(&io, "51", 1, 1, 1);
    arm();
    reject = (1 << 5) | (1 << 1);
    run(&io, "512", 1, 2, 1);
    arm();
    reject = 1 << 5;
    readError = 1;
    run(&io, "52", 1, 2, 1);
    arm();
    compatible = 0;
    reject = (1 << 5) | (1 << 1);
    run(&io, "51", 0, 0, 0);
    arm();
    reject = (1 << 5) | (1 << 1) | (1 << 2);
    run(&io, "512", 0, 0, 0);

    for (unsigned i = 1; i <= 16; ++i) {
        arm();
        if (i <= 11) media.fail = i; // T, ab, LH, AFBF, ab
        if (i == 12) candidate.payload[30] ^= 1;
        if (i == 13) --media.length;
        if (i == 14) candidate.header.tree_bytes = 0;
        if (i == 15) { // Shorter but internally consistent. The pinned length must still win.
            --media.length;
            --candidate.header.kernel_bytes;
        }
        if (i == 16) { // Longer valid framing must also stop before hashing.
            ++media.length;
            ++candidate.header.kernel_bytes;
        }
        run(&io, "1", 1, 1, 1);
        assert(!media.published.generation);
        if (i == 15 || i == 16) assert(!strcmp(media.trace, "TabL"));
        if (i <= 11) assert(media.step == i);
        reboot(&media);
        assert(!stage0_sdam_guard_clear(&sdamIO));
        run(&io, "1", 1, 1, 1);
        assert(!strcmp(media.trace, "T"));
    }
    puts("Darwin loader selection, evidence, fallback and reset passed");
    return 0;
}
