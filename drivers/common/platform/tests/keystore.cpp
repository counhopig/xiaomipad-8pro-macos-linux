// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <climits>
#include <future>
#include <initializer_list>
#include <map>
#include <thread>
#include <vector>
#include "../KeyStoreStandIn.cpp"
#include "ShadowHashSamples.h"

namespace {
constexpr const char *kExpectedBlob =
    "deae15d1873f2b1701e41805bedb2770e9dabc838fde699ff49c8b5f74731fc54a32da1825f165deb081fc2b4ecaf1a0";
constexpr const char *kExpectedUuid = "1ed1f7c957a7fdc4b189dcc76e3b706f";

std::string hex(const uint8_t *p, size_t n)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        out += kDigits[p[i] >> 4];
        out += kDigits[p[i] & 15];
    }
    return out;
}

bool decodeDerDict(const uint8_t *p, size_t n, std::map<std::string, int64_t> &ints,
                   std::map<std::string, std::vector<uint8_t>> *octs = nullptr)
{
    size_t at = 0, total = 0;
    uint8_t tag = 0;
    if (!derHeader(p, n, at, tag, total) || tag != 0x31 || at + total != n)
        return false;
    while (at < n) {
        size_t sl = 0, kl = 0, vl = 0;
        uint8_t vtag = 0;
        if (!derHeader(p, n, at, tag, sl) || tag != 0x30)
            return false;
        const size_t end = at + sl;
        if (!derHeader(p, end, at, tag, kl) || tag != 0x0c)
            return false;
        std::string key(reinterpret_cast<const char *>(p + at), kl);
        at += kl;
        if (!derHeader(p, end, at, vtag, vl) || at + vl != end)
            return false;
        if (vtag == 0x02) {
            if (!vl || vl > 8)
                return false;
            uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(p[at])));
            for (size_t k = 1; k < vl; ++k)
                v = (v << 8) | p[at + k];
            ints[key] = static_cast<int64_t>(v);
        } else if (vtag == 0x04 && octs) {
            (*octs)[key].assign(p + at, p + at + vl);
        } else {
            return false;
        }
        at = end;
    }
    return true;
}

bool decodeDerState(const uint8_t *p, size_t n, std::map<std::string, int64_t> &out)
{
    return decodeDerDict(p, n, out);
}

IOUserClient *openAs(AppleKeyStore *service, MockTask &task, uid_t uid)
{
    gCurrentUid = uid;
    IOUserClient *client = nullptr;
    IOReturn rc = service->newUserClient(&task, &task, 0, nullptr, &client);
    assert(rc == kIOReturnSuccess && client);
    return client;
}

void destroyService(AppleKeyStore *service)
{
    service->stop(nullptr);
    service->free();
    service->release();
}

// The DER aks_set_configuration sends: SET { SEQUENCE { UTF8String key, value } ... }.
struct ConfigItem {
    std::string key;
    uint8_t tag;
    std::vector<uint8_t> value;
};

void derTlv(std::vector<uint8_t> &out, uint8_t tag, const std::vector<uint8_t> &content)
{
    out.push_back(tag);
    if (content.size() >= 0x100) {
        out.push_back(0x82);
        out.push_back(static_cast<uint8_t>(content.size() >> 8));
    } else if (content.size() >= 0x80) {
        out.push_back(0x81);
    }
    out.push_back(static_cast<uint8_t>(content.size()));
    out.insert(out.end(), content.begin(), content.end());
}

std::vector<uint8_t> configDer(const std::vector<ConfigItem> &items)
{
    std::vector<uint8_t> body;
    for (const ConfigItem &item : items) {
        std::vector<uint8_t> seq;
        derTlv(seq, 0x0c, std::vector<uint8_t>(item.key.begin(), item.key.end()));
        derTlv(seq, item.tag, item.value);
        derTlv(body, 0x30, seq);
    }
    std::vector<uint8_t> der;
    derTlv(der, 0x31, body);
    return der;
}

const ConfigItem kGpOff{"gp", 0x02, {0x7f, 0xff, 0xff, 0xff}};
const ConfigItem kPasscode{"p", 0x04, {'s', 'e', 'c', 'r', 'e', 't'}};

IOReturn setConfig(IOUserClient *client, int64_t bag, const std::vector<uint8_t> &der)
{
    uint64_t in[3] = {static_cast<uint64_t>(bag), reinterpret_cast<uintptr_t>(der.data()), der.size()};
    IOExternalMethodArguments args{in, 3};
    return client->externalMethod(30, &args);
}

// Returns the grace period and the configuration flags, or -1 for one the dictionary lacks.
IOReturn getGracePeriod(IOUserClient *client, int64_t bag, int64_t &gp, int64_t *flags = nullptr)
{
    uint64_t in = static_cast<uint64_t>(bag);
    uint8_t buf[64]{};
    IOExternalMethodArguments args{&in, 1, nullptr, 0, buf, sizeof(buf)};
    IOReturn rc = client->externalMethod(31, &args);
    std::map<std::string, int64_t> decoded;
    gp = -1;
    if (flags)
        *flags = -1;
    if (rc == kIOReturnSuccess && decodeDerState(buf, args.structureOutputSize, decoded)) {
        if (decoded.count("gp"))
            gp = decoded["gp"];
        if (flags && decoded.count("cf"))
            *flags = decoded["cf"];
    }
    return rc;
}

std::string nvramGracePeriod()
{
    const std::vector<uint8_t> &v = gNvram["sm8750-keystore-grace-period"];
    return std::string(v.begin(), v.end());
}

// MKBLockDevice (8) and MKBLockDeviceNow (32): scalar bag.
IOReturn lockDevice(IOUserClient *client, int64_t bag, bool now)
{
    uint64_t in = static_cast<uint64_t>(bag);
    IOExternalMethodArguments args{&in, 1};
    return client->externalMethod(now ? 32 : 8, &args);
}

// MKBUnlockDevice (9): scalars bag, password address and length, and whether the secret is an ACM context.
IOReturn unlockDevice(IOUserClient *client, int64_t bag, const char *password, uint64_t acm = 0)
{
    uint64_t in[4] = {static_cast<uint64_t>(bag), reinterpret_cast<uintptr_t>(password),
                      password ? std::strlen(password) : 0, acm};
    IOExternalMethodArguments args{in, 4};
    return client->externalMethod(9, &args);
}

// aks_change_secret (15): bag, generation, flags byte, old and new password, KEK, further secret, option flags.
IOReturn changeSecret(IOUserClient *client, int64_t bag, const char *oldPassword, const char *newPassword,
                      uint32_t count = 12)
{
    uint64_t in[12] = {static_cast<uint64_t>(bag), 0, 0xff, reinterpret_cast<uintptr_t>(oldPassword),
                       std::strlen(oldPassword), reinterpret_cast<uintptr_t>(newPassword), std::strlen(newPassword),
                       0, 0, 0, 0, 0};
    uint64_t out = 7;
    IOExternalMethodArguments args{in, count, &out, 1};
    const IOReturn rc = client->externalMethod(15, &args);
    assert(rc != kIOReturnSuccess || out == 0);
    return rc;
}

using Messages = std::vector<std::pair<UInt32, int32_t>>;
const std::pair<UInt32, int32_t> kChanged{kLockStateChangedMessage, -3}, kFirstUnlock{kFirstUnlockMessage, -3};

Messages takeMessages(IOService *service)
{
    Messages taken;
    taken.swap(service->messages);
    return taken;
}

// make-shadowhash-samples.py's output.
const std::map<std::string, std::string> kSamplePins = {
    {"Seed", "1e40d4dc8ec1dccff55db20c1158f56aa3603d01b49d3af6374cdc5e353bb629"},
    {"User", "59931368d328c75327d2582f32031c3a1e9cfa8f6b77785cf2e45049c29cbb9a"},
    {"Empty", "fd37b4cb9e4f12ea9f692f7a9df6fd80a4de780e9c77cd092605b5c5bfc76cb5"},
    {"EmptyReset", "6cee81463c25ab1cd5bc4a58de0ad10edf9e9c9204d447b4f7d1e7b94072b03f"},
    {"Twin", "7c4bb3e37ac4aee6759a96260e9e0bc57a964868b5d0b5bf412688c91b4ed998"},
    {"EmptyOther", "c3a07f866b3ed90343bdf449f4529f399e8e5556b353e6b9933f8116a4ae6402"},
    {"Reset", "32b69441dd33e3a774453a0bdf7404d4198597906ef983c31d472b1dcea1374c"},
    {"Other", "7d0258007b1de22e1792e209c5c293c3ebda5693078a9b2322228ddd2b0fdd75"},
    {"Root", "8c425043cc4200a60cc525c5d2908a699a9cd312600f1e1c4c5ed938527233fc"},
    {"NoShadow", "7643f5b3011540f001ed1fe5f7ba6df9c93a617f00ae8a62bf92c06ae0f0ea90"},
    {"Truncated", "07ab05d1d70134843fa628b7dc66e5817bd635eb6593bb2607d2a66c93dd01d9"},
    {"Magic", "52bb8bdaf0f2d33af1a3c7af854ec83f68bba5f78fffd4efec57e77146e02efd"},
    {"OffsetWidth", "56c6cedc59ae8bd76689902354fe1cc3a98f0bd0b65b672e2990bd20ed5ed155"},
    {"RefWidth", "d4d670696a7f0837a44b76c9ac6ad4310a87ebba16e29edb277631705b31cba0"},
    {"Top", "3471bd003b166ddfffc0d1b3322e622ccc8aa0c26fa16245cba250ed02647306"},
    {"Count", "86e8fb241e2fc8041baa0e7295a4b28c2186527b8510a6a67f10b1be3d13edf2"},
    {"Table", "84068d879ee53a37257aff1f62cdded13acceab05302e19cc064ec17c1658b4f"},
    {"ObjectPastTable", "b7467f6f57c6f3328c81480a9569d699adc1187d9380725f4936f1ffaf887147"},
    {"DataLength", "21f48dc0c9101b6478f662ca9a9d98ea7de2d315d4c0cea844fd329d1d5cd3a6"},
    {"ShadowNotArray", "14bdaba9ca642f1e947985390b707150cb1a72fd0a6ede97043afae81879d3f1"},
    {"ShadowTwo", "0f55b94e0207232b92cd80bd715df29971355927919c1c043b2a8c4dbcfcd2de"},
    {"ShadowString", "581c8436a237db9818c06ab427f7333dd5844277ecb25f4e367350e5acbeae51"},
    {"InnerTruncated", "6286fd0a628863a4c66a6dfd3fd1fcf56255e661d2bbd931bd0b0b9c09589467"},
    {"InnerTooLarge", "b4ae9628d2c4df89757979ff6fb698b8076941d674b008ba97a5160b157e17c7"},
    {"EntryArray", "838d2cabcd0eab4e25ed2d29c653d4a1aef01a07472f884cd135facbe2951444"},
    {"NoEntry", "73094899087f221076dc79ef04ba79b0a55ca04803a871405c934ad3bf5daaf7"},
    {"Entropy127", "f65fd16b1880d172d0a7f3560dfeb412734dbd9f0d232be9bc2dff4889900f8d"},
    {"Entropy129", "7caf7a21d882565ae49a5ad08b7227b9565eaaa5a114cb841e864b841824bcfb"},
    {"Salt31", "24e75784aa99c5922f1771dbe7a93639a6938b149be275ddcd7b386a6c22f5e2"},
    {"Iterations0", "034001dcc03075b1cd733347ebe2f5f46b1964e651197fa66958287ff1c81201"},
    {"IterationsHigh", "ebf71301a6a9ed17cd9e1c4c88ac13cbbbea3f155460347187b871da9dac52b5"},
    {"IterationsWide", "17ceec233c511e1af3ec6a55468fd2c7f79549d66fb2da433ff89ba33b57afc3"},
    {"IterationsString", "ea269a819107e924c76586cca1e25a9f696c83f9b47cf3018e987571f3979ed4"},
    {"UidArray", "e4c49021be83a2ed7e3c34b5d655391415a2662a4999866165bfe58d011d31e2"},
};

std::vector<uint8_t> sample(const std::string &name)
{
    for (const shadowhash_samples::Sample &s : shadowhash_samples::kSamples) {
        if (name != s.name)
            continue;
        std::vector<uint8_t> bytes;
        for (const char *h = s.hex; h[0] && h[1]; h += 2)
            bytes.push_back(static_cast<uint8_t>(std::stoi(std::string(h, 2), nullptr, 16)));
        uint8_t digest[32];
        unsigned int len = 0;
        EVP_Digest(bytes.data(), bytes.size(), digest, &len, EVP_sha256(), nullptr);
        assert(hex(digest, sizeof(digest)) == kSamplePins.at(name));
        return bytes;
    }
    assert(false);
    return {};
}

const std::string kUsers = "/private/var/db/dslocal/nodes/Default/users";

// The service account also carries uid 501: underscore names are not user records.
void installUsers(const std::vector<uint8_t> &record)
{
    gFiles.clear();
    gFiles[kUsers] = MockFile{{}, 0, 0755, true};
    gFiles[kUsers + "/root.plist"] = MockFile{sample("Root")};
    gFiles[kUsers + "/_www.plist"] = MockFile{sample("User")};
    gFiles[kUsers + "/other.plist"] = MockFile{sample("Other")};
    gFiles[kUsers + "/admin.plist"] = MockFile{record};
}

// Lock state from selector 7 and from the DER of 17 and 35, which must agree.
struct LockState {
    uint64_t bits;
    int64_t ss, sls;
    bool operator==(const LockState &o) const { return bits == o.bits && ss == o.ss && sls == o.sls; }
};
constexpr LockState kUnlocked{4, 4, 0}, kNeverUnlocked{1, 0, 1}, kLocked{5, 4, 1}, kLocking{4, 4, 2};

LockState lockState(IOUserClient *client, int64_t bag)
{
    uint64_t raw = static_cast<uint64_t>(bag), bits = 0;
    IOExternalMethodArguments ls{&raw, 1, &bits, 1};
    assert(client->externalMethod(7, &ls) == kIOReturnSuccess);
    LockState state{bits, -1, -1};
    for (uint32_t sel : {17u, 35u}) {
        uint8_t buf[256]{};
        IOExternalMethodArguments ds{&raw, 1, nullptr, 0, buf, sizeof(buf)};
        assert(client->externalMethod(sel, &ds) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(buf, ds.structureOutputSize, decoded) && decoded["bh"] == 0);
        assert(state.ss == -1 || (state.ss == decoded["ss"] && state.sls == decoded["sls"]));
        state.ss = decoded["ss"];
        state.sls = decoded["sls"];
    }
    return state;
}
}  // namespace

int main()
{
    auto *service = new AppleKeyStore;
    assert(service->init());

    // Real macOS 27.3 caller profiles (verified from 26C62 OS volume).
    MockTask loginwindow{true, {"com.apple.keystore.config.set", "com.apple.keystore.console",
                                "com.apple.keystore.device", "com.apple.keystore.device.smart-card",
                                "com.apple.keystore.domain.console", "com.apple.keystore.stash.access"}};
    MockTask keybagd{true, {"com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.config.set.user_uuid",
                            "com.apple.keystore.device", "com.apple.keystore.device.verify",
                            "com.apple.keystore.escrow.create", "com.apple.keystore.filevault",
                            "com.apple.keystore.stash.access"}};
    MockTask userauthd{false, {"com.apple.keystore.device", "com.apple.keystore.device.verify"}};
    MockTask opendirectoryd{true, {"com.apple.keystore.domain.select", "com.apple.keystore.filevault"}};
    MockTask apfs{true, {"com.apple.keystore.filevault"}};
    MockTask laRemote{false, {"com.apple.keystore.console", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask authd{true, {"com.apple.keystore.console", "com.apple.keystore.filevault"}};
    MockTask securityAgent{false, {"com.apple.keystore.console"}};
    MockTask plainNonRoot{false, {}};
    MockTask userBt{false, {"com.apple.BluetoothServices"}};
    MockTask nonRootAksd{false, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid"}};

    MockTask bluetoothd{true, {"com.apple.BluetoothServices"}};
    MockTask systemSecd{true, {"com.apple.keystore.access-keychain-keys", "com.apple.keystore.info"}};
    MockTask coreauthd{true, {"com.apple.keystore.access-keychain-keys", "com.apple.keystore.device",
                              "com.apple.keystore.device.verify", "com.apple.keystore.filevault"}};
    MockTask userSecd{false, {"com.apple.keystore.access-keychain-keys"}};
    MockTask applekeystored{true, {"com.apple.keystore.domain.select", "com.apple.keystore.config.set.user_uuid",
                                   "com.apple.keystore.config.bind_kek_to_kb", "com.apple.keystore.device",
                                   "com.apple.keystore.filevault", "com.apple.keystore.stash.access"}};
    MockTask chronod{false, {"com.apple.chrono.event-service-publisher", "com.apple.private.chrono-extension-host"}};
    MockTask notificationCenter{false, {"com.apple.chrono.event-service-publisher",
                                        "com.apple.private.chrono-extension-host", "com.apple.chrono.widgetRenderer"}};
    MockTask sysadminctl{false, {"com.apple.private.admin.writeconfig"}};
    MockTask lockScreen{false, {"com.apple.private.admin.writeconfig", "com.apple.private.CoreAuthentication.SPI"}};
    MockTask syspolicyd{true, {"com.apple.keystore.filevault", "com.apple.private.CoreAuthentication.SPI"}};

    for (MockTask *caller : {&loginwindow, &keybagd, &opendirectoryd, &laRemote, &authd, &securityAgent,
                             &userauthd, &nonRootAksd}) {
        IOUserClient *viaDict = nullptr, *viaType = nullptr;
        gCurrentUid = caller->admin ? 0 : 501;
        assert(service->newUserClient(caller, caller, 0, nullptr, &viaDict) == kIOReturnSuccess && viaDict);
        assert(service->newUserClient(caller, caller, 0, &viaType) == kIOReturnSuccess && viaType);
        viaDict->release();
        viaType->release();
    }

    gChosenChipId.data = {1, 2, 3, 4, 5, 6, 7, 8};
    gSessionUid = 501;
    {
        auto *store = new AppleKeyStore;
        assert(store->init());
        IOUserClient *login = openAs(store, loginwindow, 501);
        IOUserClient *reader = openAs(store, chronod, 501);
        IOUserClient *bags = openAs(store, applekeystored, 0);
        IOUserClient *secd = openAs(store, userSecd, 501);
        uint64_t handle = static_cast<uint64_t>(-501);
        IOExternalMethodArguments lock{&handle, 1};
        auto sessionState = [&] {
            uint64_t bits = 0;
            IOExternalMethodArguments args{&handle, 1, &bits, 1};
            assert(secd->externalMethod(7, &args) == kIOReturnSuccess);
            return bits;
        };

        // A zero salt is valid even on first unlock. Start with an explicitly locked session bag.
        installUsers(sample("Empty"));
        assert(bags->externalMethod(13, &lock) == kIOReturnSuccess && sessionState() == kLockedState);
        assert(unlockDevice(login, -3, nullptr) == kIOReturnSuccess);
        assert(lockState(reader, -3) == kUnlocked && sessionState() == kUnlockedSinceBoot);
        assert((takeMessages(store) == Messages{kChanged, kFirstUnlock}));

        installUsers(sample("User"));
        assert(lockDevice(login, -3, true) == kIOReturnSuccess);
        assert(bags->externalMethod(13, &lock) == kIOReturnSuccess);
        gLog.clear();
        gSha512Finals = 0;
        assert(unlockDevice(login, -3, "") == kIOReturnNotPermitted);
        assert(gSha512Finals > 0 && gLog.empty() && sessionState() == kLockedState);
        assert(lockState(reader, -3) == kLocked);
        assert(unlockDevice(login, -501, "secret") == kIOReturnSuccess);
        assert(sessionState() == kUnlockedSinceBoot);

        // A wake probe can cancel a pending lock but cannot reopen the session or a locked device.
        assert(bags->externalMethod(13, &lock) == kIOReturnSuccess);
        gSha512Finals = 0;
        assert(unlockDevice(login, -3, nullptr) == kIOReturnSuccess && sessionState() == kLockedState);
        assert(lockDevice(login, -3, true) == kIOReturnSuccess);
        assert(unlockDevice(login, -3, "") == kIOReturnNotPermitted);
        assert(gSha512Finals == 0 && gLog.empty() && lockState(reader, -3) == kLocked);

        // A different UID with the identical verifier must still run PBKDF2.
        gFiles[kUsers + "/other.plist"] = MockFile{sample("Twin")};
        assert(unlockDevice(login, -502, "") == kIOReturnNotPermitted && gSha512Finals > 0);

        // Same UID, salt and iteration count as User. Only the derived bytes changed.
        installUsers(sample("EmptyReset"));
        gSha512Finals = 0;
        assert(unlockDevice(login, -3, "") == kIOReturnSuccess && gSha512Finals > 0);
        assert(lockState(reader, -3) == kUnlocked && sessionState() == kUnlockedSinceBoot);

        installUsers(sample("User"));
        assert(unlockDevice(login, -3, "secret") == kIOReturnSuccess);
        assert(lockDevice(login, -3, true) == kIOReturnSuccess);
        assert(bags->externalMethod(13, &lock) == kIOReturnSuccess);
        gFiles[kUsers + "/other.plist"] = MockFile{sample("EmptyOther")};
        assert(unlockDevice(login, -502, "") == kIOReturnSuccess && sessionState() == kLockedState);
        assert(unlockDevice(login, -3, "secret") == kIOReturnSuccess);
        assert(lockDevice(login, -3, true) == kIOReturnSuccess);
        installUsers(sample("Empty"));
        assert(unlockDevice(login, -3, "") == kIOReturnSuccess && lockState(reader, -3) == kUnlocked);
        installUsers(sample("User"));
        gSha512Finals = 0;
        assert(unlockDevice(login, -3, "") == kIOReturnSuccess && gSha512Finals > 0);

        secd->release();
        bags->release();
        reader->release();
        login->release();
        destroyService(store);
    }
    installUsers(sample("User"));
    {
        using namespace sm8750bio;
        Event e{};
        auto bio = [&](AppleKeyStore *s, Action action) {
            e.action = action;
            return s->callPlatformFunction("pianoAksBioUnlocked", true, &e, nullptr, nullptr, nullptr) == kIOReturnSuccess;
        };
        assert(!bio(service, Action::Begin) && !bio(service, Action::QueryState));
        gBootArgs = "piano-fp=1 piano-fp-native=1";
        auto *store = new AppleKeyStore;
        assert(store->init());
        // Use the same verified test password at both sides of the UID boundary.
        ShadowHash hash{};
        assert(readShadowHash(501, hash));
        InstallationSecret installation;
        assert(installation.init());
        for (uint32_t uid : {499u, 500u}) {
            DeviceLock device;
            UserBagStore users;
            int32_t handle = 0;
            assert(device.init(store, installation) && users.init());
            assert(users.createBag(handle) == kIOReturnSuccess);
            assert((users.setSystem(handle, uid, 0) == kIOReturnSuccess) == (uid == 500));
            assert(device.opens(uid, reinterpret_cast<const uint8_t *>("secret"), 6, hash));
            assert(device.unlock(true, uid, device.session()) == kIOReturnSuccess);
            Event attempt{};
            // Hold the kernel callback until a different thread has taken
            // the device lock. A lock inversion must fail, not hang the suite.
            unsigned callbacks = 0;
            gNvramHook = [&] {
                assert(gInKernelTask);
                auto query = std::async(std::launch::async, [&] {
                    assert(!device.state().locked);
                    assert(device.session());
                    if (callbacks == 1) device.lock(true, 0);
                });
                assert(query.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
                query.get();
                ++callbacks;
            };
            assert((device.armBioUnlock(attempt, users) == kIOReturnSuccess) == (uid == 500));
            assert(callbacks == 1); // lazy read
            if (uid == 500) {
                // Read-only QueryState tracks unlock, enroll window, lock, and grace-period expiry
                // without loading or mutating NVRAM bindings.
                Event qs{Action::QueryState, 0, 0, 0, 0};
                assert(device.armBioUnlock(qs, users) == kIOReturnSuccess);
                assert(qs.uid == uid && qs.session == device.session());
                assert(qs.authenticator == (kStateUnlocked | kStateEnrollActive));
                assert(callbacks == 1); // unchanged: QueryState did not trigger NVRAM access
                attempt.action = Action::Bind;
                attempt.fid = 7;
                assert(device.armBioUnlock(attempt, users) == kIOReturnSuccess);
                assert(callbacks == 2); // bind write
                assert(device.state().locked); // write completion preserved the concurrent lock
                qs = {Action::QueryState, 0, 0, 0, 0};
                assert(device.armBioUnlock(qs, users) == kIOReturnSuccess);
                assert(qs.uid == uid && qs.authenticator == 0); // locked
                gNvramHook = {};
                assert(device.session());
                device.destroy();
                assert(device.init(store, installation) && !device.session());
                qs = {Action::QueryState, 0, 0, 0, 0};
                assert(device.armBioUnlock(qs, users) == kIOReturnNotPermitted && !qs.uid && !qs.authenticator);
                assert(device.opens(uid, reinterpret_cast<const uint8_t *>("secret"), 6, hash));
                assert(device.unlock(true, uid, device.session()) == kIOReturnSuccess);
                qs = {Action::QueryState, 0, 0, 0, 0};
                assert(device.armBioUnlock(qs, users) == kIOReturnSuccess);
                assert(qs.authenticator == (kStateUnlocked | kStateEnrollActive));
                device.lock(false, 10); // grace period pending: neither unlocked nor enroll-active
                qs = {Action::QueryState, 0, 0, 0, 0};
                assert(device.armBioUnlock(qs, users) == kIOReturnSuccess && qs.authenticator == 0);
                const auto before = device.session();
                gContinuousTime += 11 * NSEC_PER_SEC;
                for (unsigned i = 0; i < 2; ++i) {
                    assert(device.armBioUnlock(qs, users) == kIOReturnSuccess && !qs.authenticator);
                    assert(qs.session == before && device.session() == before && qs.uid == uid);
                }
                assert(device.state().locked && device.session() == before + 1);
                attempt.action = Action::Begin;
                assert(device.armBioUnlock(attempt, users) == kIOReturnSuccess);
                attempt.action = Action::Bind;
                assert(device.armBioUnlock(attempt, users) == kIOReturnNotPermitted);
            }
            gNvramHook = {};
            device.destroy();
            users.destroy();
        }
        installation.destroy();
        gNvram.erase(kBindingVariable);
        gBootArgs = "";
        IOUserClient *login = openAs(store, loginwindow, 501);
        IOUserClient *bags = openAs(store, applekeystored, 0);
        IOUserClient *reader = openAs(store, userSecd, 501);
        uint64_t staged = 0, params[] = {1, 501}, handle = static_cast<uint64_t>(-501);
        IOExternalMethodArguments create{nullptr, 0, &staged, 1}, reg{params, 2}, bag{&handle, 1};
        assert(bags->externalMethod(2, &create) == kIOReturnSuccess && staged == 1);
        assert(bags->externalMethod(5, &reg) == kIOReturnSuccess);
        assert(!bio(store, Action::Begin) && !bio(store, Action::Unlock));
        auto password = [&] { assert(unlockDevice(login, -3, "secret") == kIOReturnSuccess); };
        auto identify = [&] {
            assert(lockDevice(login, -3, true) == kIOReturnSuccess);
            assert(bags->externalMethod(13, &bag) == kIOReturnSuccess);
            assert(bio(store, Action::Begin) && e.uid == 501);
            e.fid = 42;
            e.authenticator = 19;
        };
        password();
        identify();
        assert(!bio(store, Action::Unlock) && !bio(store, Action::Bind));
        password();
        assert(bio(store, Action::Begin));
        advanceAwake(30 * NSEC_PER_SEC);
        assert(!bio(store, Action::Bind));
        password();
        assert(bio(store, Action::Begin));
        e.uid = 502;
        assert(!bio(store, Action::Bind));
        e.uid = 501;
        assert(bio(store, Action::Bind) && !bio(store, Action::Bind));
        assert(bio(store, Action::Begin));
        e.fid = 43;
        assert(!bio(store, Action::Bind));
        identify();
        ++e.uid;
        assert(!bio(store, Action::Unlock));
        --e.uid;
        ++e.fid;
        assert(!bio(store, Action::Unlock));
        --e.fid;
        assert(bio(store, Action::Unlock) && !bio(store, Action::Unlock));
        constexpr LockState active{20, 20, 7};
        assert(lockState(reader, -6) == active && lockState(reader, 0) == active);
        uint8_t der[256]{};
        IOExternalMethodArguments status{nullptr, 0, nullptr, 0, der, sizeof(der)};
        std::map<std::string, int64_t> decoded;
        assert(reader->externalMethod(17, &status) == kIOReturnSuccess);
        assert(decodeDerState(der, status.structureOutputSize, decoded) && decoded["ss"] == 20 && decoded["sls"] == 7);
        gProcessName = "other";
        status.structureOutputSize = sizeof(der);
        decoded.clear();
        assert(reader->externalMethod(17, &status) == kIOReturnSuccess);
        assert(decodeDerState(der, status.structureOutputSize, decoded) && decoded["ss"] == 4 && decoded["sls"] == 0);
        gProcessName = "lastatus";
        uint64_t bits = 0;
        IOExternalMethodArguments ls{&handle, 1, &bits, 1};
        assert(reader->externalMethod(7, &ls) == kIOReturnSuccess && bits == kUnlockedSinceBoot);
        gContinuousTime += 30 * NSEC_PER_SEC - 1;
        assert(lockState(reader, -3) == active);
        ++gContinuousTime;
        assert(lockState(reader, -3) == kUnlocked);
        identify();
        ++e.authenticator;
        assert(!bio(store, Action::Unlock));
        --e.authenticator;
        assert(bio(store, Action::Unlock));
        password();
        assert(lockState(reader, -3) == kUnlocked);
        identify();
        assert(bio(store, Action::Unlock));
        identify();
        assert(lockState(reader, -3) == kLocked);
        assert(bio(store, Action::Unlock));
        assert(bags->externalMethod(4, &bag) == kIOReturnSuccess);
        assert(!bio(store, Action::Begin) && lockState(reader, -3) == kUnlocked);
        assert(bags->externalMethod(5, &reg) == kIOReturnSuccess);
        assert(!bio(store, Action::Begin));
        password();
        assert(bio(store, Action::Begin));
        assert(!bio(store, Action::Bind)); // duplicate, even with fresh authorization
        assert(bio(store, Action::Remove));
        assert(!bio(store, Action::Bind)); // pre-save revocation invalidates capture
        identify();
        assert(!bio(store, Action::Unlock));
        password();
        assert(bio(store, Action::Begin) && bio(store, Action::Bind));
        identify();
        assert(bio(store, Action::Unlock));
        for (e.fid = 43; e.fid <= 52; ++e.fid) {
            password();
            assert(bio(store, Action::Begin));
            assert(bio(store, Action::Bind) == (e.fid < 52));
        }
        auto reboot = [&](bool native = true) {
            reader->release();
            bags->release();
            login->release();
            destroyService(store);
            gBootArgs = native ? "piano-fp=1 piano-fp-native=1" : "piano-fp=1";
            store = new AppleKeyStore;
            assert(store->init() && store->start(nullptr));
            gBootArgs = "";
            login = openAs(store, loginwindow, 501);
            bags = openAs(store, applekeystored, 0);
            reader = openAs(store, userSecd, 501);
            assert(bags->externalMethod(2, &create) == kIOReturnSuccess && staged == 1);
            assert(bags->externalMethod(5, &reg) == kIOReturnSuccess);
            e = {Action::Unlock, 501, 42, 0, 19};
            assert(!bio(store, Action::Unlock) && !bio(store, Action::Begin));
            assert(lockState(reader, -3) == kNeverUnlocked);
            password();
        };
        auto match = [&](uint32_t fid, bool expected) {
            identify();
            e.fid = fid;
            assert(reader->externalMethod(7, &ls) == kIOReturnSuccess && bits == kLockedState);
            assert(bio(store, Action::Unlock) == expected);
            assert(reader->externalMethod(7, &ls) == kIOReturnSuccess);
            assert(bits == (expected ? kUnlockedSinceBoot : kLockedState));
        };
        auto &blob = gNvram.at(kBindingVariable);
        const auto full = blob;
        assert(full.size() == sizeof(BindingRecord));
        const auto reads = gNvramReads, writes = gNvramWrites;
        reboot(false);
        assert(!bio(store, Action::Begin) && !bio(store, Action::Remove) && !bio(store, Action::Bind));
        assert(reads == gNvramReads && writes == gNvramWrites);
        reboot();
        match(42, true);
        match(51, true);
        assert(gNvramReads == reads + 1 && gNvramWrites == writes);
        e.fid = 42;
        gFailNvramWrite = true;
        assert(!bio(store, Action::Remove) && blob == full);
        gFailNvramWrite = false;
        assert(bio(store, Action::Remove) && blob != full);
        assert(bio(store, Action::Remove) && gNvramWrites == writes + 1);
        reboot();
        match(42, false);
        match(51, true);
        password();
        assert(bio(store, Action::Begin));
        e.fid = 42;
        gFailNvramWrite = true;
        assert(!bio(store, Action::Bind));
        gFailNvramWrite = false;
        match(42, false);
        reboot();
        match(42, false);

        auto rejected = [&] {
            reboot();
            match(42, false);
            match(51, false);
            blob = full;
        };
        blob = full;
        blob.back() ^= 1;
        rejected();
        blob.pop_back();
        rejected();
        auto &secret = gFiles.at(kInstallationSecretPath).bytes;
        secret[0] ^= 1;
        rejected();
        secret[0] ^= 1;
        // Re-sign malformed records so the format checks run independently of the MAC check.
        auto signedRecord = [&](auto edit) {
            BindingRecord record;
            memcpy(&record, full.data(), sizeof(record));
            edit(record);
            ByteSpan chunks[] = {
                {reinterpret_cast<const uint8_t *>(kBindingVariable), sizeof(kBindingVariable)},
                {reinterpret_cast<const uint8_t *>(&record), sizeof(record) - sizeof(record.mac)}
            };
            hmacSha256(secret.data(), secret.size(), chunks, 2, record.mac);
            memcpy(blob.data(), &record, sizeof(record));
            wipe(&record, sizeof(record));
        };
        signedRecord([](auto &r) { ++r.version; });
        rejected();
        signedRecord([](auto &r) { ++r.count; });
        rejected();
        signedRecord([](auto &r) { r.entries[9].fid = r.entries[0].fid; });
        rejected();
        signedRecord([](auto &r) { r.entries[9].uid = kMinUserUid - 1; });
        rejected();
        signedRecord([](auto &r) { r.entries[9].fid = 0; });
        rejected();
        signedRecord([](auto &r) {
            for (auto &entry : r.entries)
                if (entry.fid == 42) entry.uid = 502;
        });
        reboot();
        match(42, false);
        match(51, true);
        for (e.fid = 42; e.fid < 51; ++e.fid) assert(bio(store, Action::Remove));
        const auto last = blob;
        gFailNvramWrite = true;
        assert(!bio(store, Action::Remove) && gNvram.at(kBindingVariable) == last);
        gFailNvramWrite = false;
        match(51, true);
        assert(bio(store, Action::Remove) && !gNvram.count(kBindingVariable));
        reboot();
        assert(!gNvram.count(kBindingVariable));
        match(42, false);
        match(51, false);
        reader->release();
        bags->release();
        login->release();
        destroyService(store);
    }
    // Opened by path before start().
    IOUserClient *lw = openAs(service, loginwindow, 501);
    IOUserClient *widgets = openAs(service, chronod, 501);
    IOUserClient *btState = openAs(service, bluetoothd, 0);
    assert(lockState(widgets, -3) == kNeverUnlocked && lockState(btState, -6) == kNeverUnlocked);
    assert(lockState(widgets, 0) == kUnlocked && lockState(btState, -3) == kUnlocked);
    assert(takeMessages(service).empty());
    assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
    assert(lockState(widgets, -3) == kUnlocked && lockState(btState, -6) == kUnlocked);
    assert((takeMessages(service) == Messages{kChanged, kFirstUnlock}));
    assert(service->start(nullptr) && service->publications == 1);

    // Every other caller opens, as on macOS. Without a policy row it reads the device keybag's lock state, a
    // -uid state query answers as for bluetoothd, and key wrapping, the keybag lifecycle and the system bag's
    // handle, UUID, generation and cache flow return NotPermitted.
    for (MockTask *caller : {&apfs, &plainNonRoot, &userBt, &chronod, &notificationCenter, &sysadminctl,
                             &lockScreen, &syspolicyd}) {
        IOUserClient *viaDict = nullptr, *viaType = nullptr;
        gCurrentUid = caller->admin ? 0 : 501;
        assert(service->newUserClient(caller, caller, 0, nullptr, &viaDict) == kIOReturnSuccess && viaDict);
        assert(service->newUserClient(caller, caller, 0, &viaType) == kIOReturnSuccess && viaType);
        viaType->release();
        IOUserClient *c = viaDict;
        IOExternalMethodArguments open0{};
        assert(c->externalMethod(0, &open0) == kIOReturnSuccess);
        for (int64_t bag : {int64_t(0), int64_t(-3)}) {
            uint64_t raw = static_cast<uint64_t>(bag), lock = 0;
            IOExternalMethodArguments ls{&raw, 1, &lock, 1};
            assert(c->externalMethod(7, &ls) == kIOReturnSuccess && lock == 4);
            for (uint32_t sel : {17u, 35u}) {
                uint8_t buf[256]{};
                IOExternalMethodArguments ds{&raw, 1, nullptr, 0, buf, sizeof(buf)};
                assert(c->externalMethod(sel, &ds) == kIOReturnSuccess);
                std::map<std::string, int64_t> decoded;
                assert(decodeDerState(buf, ds.structureOutputSize, decoded));
                assert(decoded["sls"] == 0 && decoded["ss"] == 4 && decoded["bh"] == 0);
            }
            // The configuration too.
            int64_t gp = 0;
            int64_t flags = -1;
            assert(getGracePeriod(c, bag, gp, &flags) == kIOReturnSuccess && gp == 0 && flags == 1);
        }
        uint64_t user = static_cast<uint64_t>(static_cast<int64_t>(-501)), lock = 0;
        IOExternalMethodArguments userLock{&user, 1, &lock, 1};
        assert(c->externalMethod(7, &userLock) == kAksError);
        uint8_t buf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments ds{&user, 1, nullptr, 0, buf, sizeof(buf)};
            assert(c->externalMethod(sel, &ds) == kIOReturnNotFound);
        }
        int64_t gp = 0;
        assert(getGracePeriod(c, -501, gp) == kIOReturnNotFound);
        uint64_t in[2] = {0, 7}, out = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{in, 2, &out, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(c->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{in, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(c->externalMethod(11, &u) == kIOReturnNotPermitted);
        for (uint32_t sel : {2u, 3u, 4u, 5u, 6u, 8u, 9u, 12u, 13u, 14u, 32u, 40u, 160u}) {
            IOExternalMethodArguments b{in, 1, &out, 1};
            assert(c->externalMethod(sel, &b) == kIOReturnNotPermitted);
        }
        IOExternalMethodArguments id{in, 1, nullptr, 0, buf, 16};
        assert(c->externalMethod(23, &id) == kIOReturnNotPermitted);
        c->release();
    }
    assert(service->newUserClient(nullptr, &systemSecd, 0, nullptr, nullptr) == kIOReturnNotReady);

    {
        IOUserClient *admin = openAs(service, sysadminctl, 501);
        IOUserClient *pane = openAs(service, lockScreen, 501);
        IOUserClient *reader = openAs(service, chronod, 501);
        int64_t gp = -1;
        assert(setConfig(admin, -3, configDer({kGpOff})) == kIOReturnNotPermitted);
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x3c}}, {"p", 0x04, {}}})) == kIOReturnNotPermitted);
        assert(!gNvram.count("sm8750-keystore-grace-period"));
        int64_t flags = -1;
        assert(setConfig(admin, -3, configDer({kGpOff, kPasscode})) == kIOReturnSuccess);
        assert(getGracePeriod(reader, -3, gp, &flags) == kIOReturnSuccess && gp == 0x7fffffff && flags == 1);
        assert(getGracePeriod(pane, 0, gp) == kIOReturnSuccess && gp == 0x7fffffff);
        assert(setConfig(pane, 0, configDer({{"acmh", 0x04, {1, 2, 3, 4}}, {"gp", 0x02, {0x01, 0x2c}}})) ==
               kIOReturnSuccess);
        assert(getGracePeriod(reader, 0, gp, &flags) == kIOReturnSuccess && gp == 300 && flags == 1);

        ConfigItem wrong{"p", 0x04, {'w', 'r', 'o', 'n', 'g'}};
        gLog.clear();
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, wrong})) == kIOReturnNotPermitted);
        assert(gLog.size() == 1 && gLog[0].find("wrong") == std::string::npos);
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, wrong, {"acmh", 0x04, {1}}})) ==
               kIOReturnNotPermitted);
        gSessionUid = 0xffffffff;
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, kPasscode})) == kIOReturnNotPermitted);
        gSessionUid = 501;
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, kPasscode, kPasscode})) == kIOReturnBadArgument);
        assert(getGracePeriod(reader, 0, gp) == kIOReturnSuccess && gp == 300);

        gPlatformBinary = false;
        assert(setConfig(pane, 0, configDer({{"acmh", 0x04, {1, 2, 3, 4}}, {"gp", 0x02, {0x05}}})) ==
               kIOReturnNotPermitted);
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, kPasscode})) == kIOReturnSuccess);
        assert(setConfig(lw, -3, configDer({{"gp", 0x02, {0x06}}})) == kIOReturnSuccess);
        gPlatformBinary = true;
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x01, 0x2c}}, kPasscode})) == kIOReturnSuccess);

        // ACM handles of 200 and 300 bytes take the one- and two-byte DER length forms.
        for (size_t n : {size_t(200), size_t(300)}) {
            ConfigItem longHandle{"acmh", 0x04, std::vector<uint8_t>(n, 'x')};
            assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x05}}, longHandle})) == kIOReturnSuccess);
        }

        // Other configuration keys need the Secure Enclave; out-of-range periods and bad DER are refused.
        assert(setConfig(admin, -3, configDer({kGpOff, kPasscode, {"bd", 0x02, {0x01}}})) == kIOReturnNotPermitted);
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0xff}}, kPasscode})) == kIOReturnBadArgument);
        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x00, 0x80, 0x00, 0x00, 0x00}}, kPasscode})) ==
               kIOReturnBadArgument);
        assert(setConfig(admin, -3, configDer({kPasscode})) == kIOReturnBadArgument);
        std::vector<uint8_t> truncated = configDer({kGpOff, kPasscode});
        truncated.pop_back();
        truncated[1] = static_cast<uint8_t>(truncated.size() - 2);
        assert(setConfig(admin, -3, truncated) == kIOReturnBadArgument);
        assert(setConfig(admin, -3, std::vector<uint8_t>(kMaxConfigBytes + 1, 0x31)) == kIOReturnBadArgument);
        uint64_t nullIn[3] = {static_cast<uint64_t>(-3), 0, 8};
        IOExternalMethodArguments nullArgs{nullIn, 3};
        assert(admin->externalMethod(30, &nullArgs) == kIOReturnBadArgument);
        assert(setConfig(admin, -501, configDer({kGpOff, kPasscode})) == kIOReturnNotFound);
        assert(getGracePeriod(reader, -3, gp) == kIOReturnSuccess && gp == 5);

        assert(setConfig(lw, -3, configDer({kGpOff})) == kIOReturnSuccess);
        assert(getGracePeriod(reader, -3, gp) == kIOReturnSuccess && gp == 0x7fffffff);

        assert(setConfig(admin, -3, configDer({{"gp", 0x02, {0x01, 0x2c}}, kPasscode})) == kIOReturnSuccess);
        assert(nvramGracePeriod() == "300");
        for (const char *bad : {"", "12a", "2147483648", "99999999999"}) {
            gNvram["sm8750-keystore-grace-period"].assign(bad, bad + std::strlen(bad));
            assert(getGracePeriod(reader, -3, gp, &flags) == kIOReturnSuccess && gp == 0 && flags == 1);
        }
        admin->release();
        pane->release();
        reader->release();
    }

    {
        IOUserClient *admin = openAs(service, sysadminctl, 501);
        IOUserClient *agent = openAs(service, securityAgent, 501);
        auto setGp = [&](std::vector<uint8_t> value) {
            assert(setConfig(admin, -3, configDer({{"gp", 0x02, value}, kPasscode})) == kIOReturnSuccess);
        };
        for (IOUserClient *c : {widgets, admin, agent}) {
            assert(lockDevice(c, -3, false) == kIOReturnNotPermitted);
            assert(lockDevice(c, -3, true) == kIOReturnNotPermitted);
            assert(unlockDevice(c, -3, "secret") == kIOReturnNotPermitted);
        }

        setGp({0x00});
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
        assert(lockState(widgets, -3) == kLocked && lockState(btState, -6) == kLocked && lockState(widgets, -6) == kLocked);
        assert(lockState(widgets, 0) == kUnlocked && lockState(btState, -3) == kUnlocked);
        assert(unlockDevice(lw, -3, nullptr) == kIOReturnNotPermitted);
        assert(unlockDevice(lw, -3, "") == kIOReturnNotPermitted);
        assert(unlockDevice(lw, -3, "wrong") == kIOReturnNotPermitted);
        assert(unlockDevice(lw, -3, "secret", 1) == kIOReturnNotPermitted);
        assert(lockState(widgets, -3) == kLocked);
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess && lockState(widgets, -3) == kUnlocked);

        setGp({0x01, 0x2c});
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess && lockState(widgets, -3) == kLocking);
        gContinuousTime += 299 * NSEC_PER_SEC;
        assert(lockState(widgets, -3) == kLocking);
        assert(unlockDevice(lw, -3, nullptr) == kIOReturnSuccess && lockState(widgets, -3) == kUnlocked);
        gContinuousTime += 1000 * NSEC_PER_SEC;
        assert(lockState(widgets, -3) == kUnlocked);

        assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
        gContinuousTime += 200 * NSEC_PER_SEC;
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
        setGp({0x0a});
        gContinuousTime += 99 * NSEC_PER_SEC;
        assert(lockState(widgets, -3) == kLocking);
        gContinuousTime += NSEC_PER_SEC;
        assert(lockState(widgets, -3) == kLocked && unlockDevice(lw, -3, nullptr) == kIOReturnNotPermitted);
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess && lockState(widgets, -3) == kLocked);
        assert(unlockDevice(lw, -501, "secret") == kIOReturnSuccess && lockState(widgets, -3) == kUnlocked);

        assert(lockDevice(lw, -501, true) == kIOReturnSuccess && lockState(widgets, -3) == kLocked);
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);

        setGp({0x7f, 0xff, 0xff, 0xff});
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
        gContinuousTime += 100000 * NSEC_PER_SEC;
        assert(lockState(widgets, -3) == kUnlocked && unlockDevice(lw, -3, nullptr) == kIOReturnSuccess);

        for (int64_t bag : {int64_t(0), int64_t(-2), int64_t(1), int64_t(-499)}) {
            assert(lockDevice(lw, bag, false) == kAksError && unlockDevice(lw, bag, "secret") == kAksError);
        }
        uint64_t shortIn[2] = {static_cast<uint64_t>(-3), 0};
        IOExternalMethodArguments shortArgs{shortIn, 2};
        assert(lw->externalMethod(9, &shortArgs) == kIOReturnBadArgument);
        std::string longPassword(kMaxSecretBytes + 1, 'x');
        assert(unlockDevice(lw, -3, longPassword.c_str()) == kIOReturnBadArgument);
        uint64_t nullIn[3] = {static_cast<uint64_t>(-3), 0, 6};
        IOExternalMethodArguments nullArgs{nullIn, 3};
        assert(lw->externalMethod(9, &nullArgs) == kIOReturnBadArgument);
        assert(lockState(widgets, -3) == kUnlocked);
        setGp({0x01, 0x2c});
        admin->release();
        agent->release();
    }

    {
        takeMessages(service);
        assert(lockDevice(lw, -3, false) == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
        advanceAwake(299 * NSEC_PER_SEC);
        runDueThreadCalls();
        assert(takeMessages(service).empty() && lockState(widgets, -3) == kLocking);
        advanceAwake(NSEC_PER_SEC);
        runDueThreadCalls();
        assert((takeMessages(service) == Messages{kChanged}));
        assert(lockState(widgets, -3) == kLocked && takeMessages(service).empty());
        assert(unlockDevice(lw, -3, nullptr) == kIOReturnNotPermitted && takeMessages(service).empty());
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));

        assert(lockDevice(lw, -3, false) == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
        gContinuousTime += 400 * NSEC_PER_SEC;
        runDueThreadCalls();
        assert(takeMessages(service).empty());
        assert(lockState(widgets, -3) == kLocked && (takeMessages(service) == Messages{kChanged}));
        advanceAwake(300 * NSEC_PER_SEC);
        runDueThreadCalls();
        assert(takeMessages(service).empty());
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));

        assert(lockDevice(lw, -3, false) == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
        assert(unlockDevice(lw, -3, nullptr) == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
        advanceAwake(300 * NSEC_PER_SEC);
        runDueThreadCalls();
        assert(takeMessages(service).empty() && lockState(widgets, -3) == kUnlocked);

        assert(lockDevice(lw, -3, true) == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
        assert(lockDevice(lw, -3, true) == kIOReturnSuccess && takeMessages(service).empty());
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess && (takeMessages(service) == Messages{kChanged}));
    }

    {
        IOUserClient *agent = openAs(service, securityAgent, 501);
        auto relock = [&] { assert(lockDevice(lw, -3, true) == kIOReturnSuccess); };
        // The image's seed account (100000 rounds).
        installUsers(sample("Seed"));
        relock();
        gLog.clear();
        assert(unlockDevice(lw, -3, "wrong") == kIOReturnNotPermitted && lockState(widgets, -3) == kLocked);
        assert(gLog.size() == 1 && gLog[0].find("wrong") == std::string::npos &&
               gLog[0].find("does not match") != std::string::npos);
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess && lockState(widgets, -3) == kUnlocked);

        // An administrator reset rewrites the record.
        installUsers(sample("Reset"));
        relock();
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        assert(unlockDevice(lw, -501, "changed") == kIOReturnSuccess && lockState(widgets, -3) == kUnlocked);

        assert(changeSecret(lw, -3, "secret", "changed") == kIOReturnSuccess);
        installUsers(sample("User"));
        assert(changeSecret(lw, -3, "secret", "changed") == kIOReturnSuccess);
        assert(changeSecret(lw, -3, "wrong", "changed") == kIOReturnNotPermitted);
        assert(changeSecret(agent, -3, "secret", "changed") == kIOReturnNotPermitted);
        assert(changeSecret(lw, 0, "secret", "changed") == kAksError);
        assert(changeSecret(lw, -3, "secret", "") == kIOReturnBadArgument);
        assert(changeSecret(lw, -3, "secret", "changed", 10) == kIOReturnBadArgument);
        assert(changeSecret(lw, -3, "changed", "secret", 11) == kIOReturnSuccess);

        relock();
        assert(unlockDevice(lw, -502, "secret") == kIOReturnNotPermitted);
        assert(unlockDevice(lw, -503, "secret") == kIOReturnNotPermitted);
        gSessionUid = 0xffffffff;
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        gSessionUid = 501;

        for (const char *name : shadowhash_samples::kMalformed) {
            installUsers(sample(name));
            gLog.clear();
            assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
            assert(gLog.size() == 1 && gLog[0].find("no usable password record") != std::string::npos);
        }
        installUsers(sample("NoShadow"));
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        installUsers(sample("User"));
        gFiles[kUsers + "/admin.plist"].uid = 501;
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        installUsers(sample("User"));
        gFiles[kUsers + "/admin.plist"].mode = 0620;
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        installUsers(sample("User"));
        gFiles[kUsers + "/admin.plist"].bytes.resize(kMaxRecordBytes + 1);
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        installUsers(sample("User"));
        gFiles[kUsers + "/twin.plist"] = MockFile{sample("User")};
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        installUsers(sample("User"));
        gFiles.erase(kUsers);
        assert(unlockDevice(lw, -3, "secret") == kIOReturnNotPermitted);
        assert(lockState(widgets, -3) == kLocked);

        // The directory read across several VNOP_READDIR calls.
        installUsers(sample("User"));
        gReaddirMaxEntries = 1;
        assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
        gReaddirMaxEntries = 1000;
        takeMessages(service);
        agent->release();
    }

    // 1. bluetoothd (root + BluetoothServices -> kCapState): system state only; -501 state returns NotFound;
    //    key wrap/unwrap and keybag management return NotPermitted.
    IOUserClient *btClient = openAs(service, bluetoothd, 0);
    for (uint64_t bag : {uint64_t(0), static_cast<uint64_t>(static_cast<uint32_t>(-3)),
                         static_cast<uint64_t>(static_cast<int64_t>(-3))}) {
        uint64_t outScalar = 0;
        IOExternalMethodArguments lockArgs{&bag, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kIOReturnSuccess && outScalar == 4);
    }
    for (int64_t badBag : {int64_t(-2), int64_t(-501), int64_t(1)}) {
        uint64_t raw = static_cast<uint64_t>(badBag), outScalar = 0;
        IOExternalMethodArguments lockArgs{&raw, 1, &outScalar, 1};
        assert(btClient->externalMethod(7, &lockArgs) == kAksError);
    }
    {
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(btClient->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
        uint8_t key[16]{1}, blob[32]{};
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, key, sizeof(key)};
        assert(btClient->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, key, sizeof(key), nullptr, 0, blob, 24};
        assert(btClient->externalMethod(11, &u) == kIOReturnNotPermitted);
        for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
            IOExternalMethodArguments b{wrapIn, 1, &wrapOut, 1};
            assert(btClient->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
        }
    }
    assert(btClient->clientClose() == kIOReturnSuccess && btClient->terminated);
    btClient->release();

    // 2. coreauthd (root UID 0 + access-keychain-keys -> kCapState | kCapKeys):
    //    querying -501 device state returns kIOReturnNotFound (keeping LocalAuthentication on OpenDirectory/acm_fastsim).
    {
        IOUserClient *ca = openAs(service, coreauthd, 0);
        uint64_t uid501Bag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        uint8_t stateBuf[256]{};
        for (uint32_t sel : {17u, 35u}) {
            IOExternalMethodArguments s{&uid501Bag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(ca->externalMethod(sel, &s) == kIOReturnNotFound);
        }
        uint64_t uid501 = 501, sysOut = 0;
        IOExternalMethodArguments gs{&uid501, 1, &sysOut, 1};
        assert(ca->externalMethod(14, &gs) == kIOReturnNotFound);
        ca->release();
    }

    // 3. System secd (root UID 0 + access-keychain-keys): system keybag works and remains bit-for-bit compatible
    //    with upstream 58e5461 / existing Bluetooth link-key blobs.
    IOUserClient *secd = openAs(service, systemSecd, 0);
    assert(secd->externalMethod(7, nullptr) == kAksError);

    for (uint32_t sel : {0u, 26u, 27u, 55u, 101u, 102u, 150u, 160u}) {
        IOExternalMethodArguments h{};
        assert(secd->externalMethod(sel, &h) == kIOReturnSuccess);
    }
    // Selector 150 rejects non-zero scalar or struct inputs.
    {
        uint64_t badIn = 1;
        IOExternalMethodArguments h1{&badIn, 1};
        assert(secd->externalMethod(150, &h1) == kIOReturnBadArgument);
        uint8_t extra[4]{};
        IOExternalMethodArguments h2{nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, extra, sizeof(extra)};
        assert(secd->externalMethod(150, &h2) == kIOReturnBadArgument);
    }
    for (uint32_t bagSel : {2u, 3u, 4u, 5u, 6u, 12u, 13u}) {
        uint64_t hIn[2] = {1, 501}, hOut = 0;
        IOExternalMethodArguments b{hIn, 1, &hOut, 1};
        assert(secd->externalMethod(bagSel, &b) == kIOReturnNotPermitted);
    }
    uint64_t sysOut = 99, devBag = static_cast<uint64_t>(static_cast<int64_t>(-3));
    uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-2));
    IOExternalMethodArguments getSys{&devBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &getSys) == kIOReturnSuccess && sysOut == 0);
    IOExternalMethodArguments badSys{&userBag, 1, &sysOut, 1};
    assert(secd->externalMethod(14, &badSys) == kAksError);
    IOExternalMethodArguments badCache{&userBag, 1};
    assert(secd->externalMethod(160, &badCache) == kAksError);

    uint8_t stateBuf[256]{};
    for (uint32_t sel : {17u, 35u}) {
        uint64_t bag0 = 0;
        IOExternalMethodArguments s{&bag0, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &s) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, s.structureOutputSize, decoded));
        assert(decoded.size() == 10 && decoded["sls"] == 0 && decoded["ss"] == 4 && decoded["bh"] == 0);

        IOMemoryDescriptor desc;
        IOExternalMethodArguments d{&bag0, 1, nullptr, 0, nullptr, 0, &desc, 0};
        assert(secd->externalMethod(sel, &d) == kIOReturnSuccess && d.structureOutputDescriptorSize == s.structureOutputSize);
        assert(desc.prepared == 1 && desc.completed == 1);

        IOExternalMethodArguments uState{&userBag, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &uState) == kAksError);
    }
    // Selector 142 (internal-state query): requires com.apple.keystore.info, exact 1 scalar input,
    // and honors readsDeviceLock() on -3/-6 as well as system bag 0 and user bag -uid.
    {
        uint64_t bag0 = 0;
        IOExternalMethodArguments internal{&bag0, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(142, &internal) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, internal.structureOutputSize, decoded));
        assert(decoded.size() == 10 && decoded["sls"] == 0 && decoded["ss"] == 4 && decoded["bh"] == 0);

        // Missing scalar input or extra scalar output is rejected.
        IOExternalMethodArguments bad0{nullptr, 0, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(142, &bad0) == kIOReturnBadArgument);
        uint64_t sOut = 0;
        IOExternalMethodArguments badOut{&bag0, 1, &sOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(142, &badOut) == kIOReturnBadArgument);

        // access-keychain-keys without com.apple.keystore.info is denied selector 142.
        IOUserClient *noInfo = openAs(service, userSecd, 501);
        IOExternalMethodArguments denied142{&bag0, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(noInfo->externalMethod(142, &denied142) == kIOReturnNotPermitted);
        noInfo->release();

        // UID 501 caller with com.apple.keystore.info sees device lock state on -3 and -6.
        MockTask infoTask{false, {"com.apple.keystore.info"}};
        IOUserClient *info501 = openAs(service, infoTask, 501);
        IOUserClient *lw142 = openAs(service, loginwindow, 501);
        assert(lockDevice(lw142, -3, true) == kIOReturnSuccess);
        for (int64_t h : {int64_t(-3), int64_t(-6)}) {
            uint64_t raw = static_cast<uint64_t>(h);
            IOExternalMethodArguments q{&raw, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(info501->externalMethod(142, &q) == kIOReturnSuccess);
            decoded.clear();
            assert(decodeDerState(stateBuf, q.structureOutputSize, decoded));
            assert(decoded["sls"] == 1);
        }
        assert(unlockDevice(lw142, -3, "secret") == kIOReturnSuccess);
        {
            uint64_t raw = static_cast<uint64_t>(static_cast<int64_t>(-3));
            IOExternalMethodArguments q{&raw, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
            assert(info501->externalMethod(142, &q) == kIOReturnSuccess);
            decoded.clear();
            assert(decodeDerState(stateBuf, q.structureOutputSize, decoded));
            assert(decoded["sls"] == 0);
        }
        lw142->release();
        info501->release();
    }

    // Missing or all-zero unique-chip-id refuses key derivation with kAksError.
    gChosenChipId.data.assign(8, 0);
    uint64_t wrapIn[2] = {0, 7}, wrapOut = 0;
    uint8_t plain40[40], blob[64]{}, back[64]{};
    for (size_t i = 0; i < sizeof(plain40); ++i)
        plain40[i] = static_cast<uint8_t>(i);
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
    }

    // Upstream 58e5461 system-bag compatibility + identity binding + tamper rejection.
    gChosenChipId.data = {1, 2, 3, 4, 5, 6, 7, 8};
    {
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, blob, sizeof(blob), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == 48 && wrapOut == 7);
        assert(hex(blob, 48) == kExpectedBlob);
        // securityd_system names the same bag -6.
        uint64_t anyIn[2] = {static_cast<uint64_t>(int64_t(-6)), wrapIn[1]};
        uint8_t blobAny[48]{};
        IOExternalMethodArguments wa{anyIn, 2, &wrapOut, 1, blobAny, sizeof(blobAny), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &wa) == kIOReturnSuccess && std::memcmp(blobAny, blob, 48) == 0);

        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        for (size_t pos : {size_t(0), size_t(7), size_t(8), size_t(47)}) {
            blob[pos] ^= 1;
            IOExternalMethodArguments bad{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
            assert(secd->externalMethod(11, &bad) == kAksError);
            blob[pos] ^= 1;
        }

        // Changing /chosen/unique-chip-id invalidates previously wrapped blobs.
        gChosenChipId.data[0] = 9;
        IOExternalMethodArguments wrongId{wrapIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &wrongId) == kAksError);
        gChosenChipId.data[0] = 1;

        uint8_t uuid[16]{};
        uint64_t bag0 = 0;
        IOExternalMethodArguments idArgs{&bag0, 1, nullptr, 0, uuid, sizeof(uuid)};
        assert(secd->externalMethod(23, &idArgs) == kIOReturnSuccess && hex(uuid, 16) == kExpectedUuid);

        uint64_t genOut = 9;
        IOExternalMethodArguments genArgs{wrapIn, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kIOReturnSuccess && genOut == 0);
    }

    // Round-trip boundary lengths (1, 33, 256) and reject user bags & unsupported selectors for root secd.
    uint8_t large[257]{}, wrapped[300]{}, recovered[300]{};
    for (size_t n : {size_t(1), size_t(33), size_t(256)}) {
        for (size_t i = 0; i < n; ++i)
            large[i] = static_cast<uint8_t>(i * 5 + 1);
        IOExternalMethodArguments w{wrapIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, large, static_cast<uint32_t>(n)};
        assert(secd->externalMethod(10, &w) == kIOReturnSuccess && w.structureOutputSize == n + 8);
        IOExternalMethodArguments u{wrapIn, 2, nullptr, 0, recovered, sizeof(recovered), nullptr, 0, wrapped, w.structureOutputSize};
        assert(secd->externalMethod(11, &u) == kIOReturnSuccess && u.structureOutputSize == n);
        assert(std::memcmp(recovered, large, n) == 0);
    }
    for (int64_t badBag : {int64_t(-2), int64_t(-501), int64_t(1)}) {
        uint64_t userWrap[2] = {static_cast<uint64_t>(badBag), 7}, genOut = 0;
        IOExternalMethodArguments w{userWrap, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, sizeof(plain40)};
        assert(secd->externalMethod(10, &w) == kAksError);
        IOExternalMethodArguments u{userWrap, 2, nullptr, 0, back, sizeof(back), nullptr, 0, blob, 48};
        assert(secd->externalMethod(11, &u) == kAksError);
        IOExternalMethodArguments idArgs{&userWrap[0], 1, nullptr, 0, back, 16};
        assert(secd->externalMethod(23, &idArgs) == kAksError);
        IOExternalMethodArguments genArgs{userWrap, 2, &genOut, 1};
        assert(secd->externalMethod(40, &genArgs) == kAksError);
    }
    for (uint32_t sel : {1u, 16u, 18u, 36u, 73u, 79u, 83u, 86u, 1000u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(sel, &x) == kAksError);
    }
    for (uint32_t fvSel : {74u, 75u, 76u, 77u, 78u, 84u, 85u}) {
        IOExternalMethodArguments x{wrapIn, 2, &wrapOut, 1, stateBuf, sizeof(stateBuf)};
        assert(secd->externalMethod(fvSel, &x) == kIOReturnNotPermitted);
    }

    // 4. Per-user session secd (UID 501 & UID 502): deterministic single bag per UID, class & UID isolation.
    IOUserClient *secd501 = openAs(service, userSecd, 501);
    IOUserClient *secd502 = openAs(service, userSecd, 502);
    const uint64_t hSession = static_cast<uint64_t>(static_cast<int64_t>(-2));
    const uint64_t h501 = static_cast<uint64_t>(static_cast<int64_t>(-501));
    const uint64_t h502 = static_cast<uint64_t>(static_cast<int64_t>(-502));
    uint8_t uuid501a[16]{}, uuid501b[16]{}, uuid502[16]{}, wrapped501[64]{}, wrapped501c6[64]{};
    {
        IOExternalMethodArguments a{&hSession, 1, nullptr, 0, uuid501a, sizeof(uuid501a)};
        IOExternalMethodArguments b{&h501, 1, nullptr, 0, uuid501b, sizeof(uuid501b)};
        IOExternalMethodArguments c{&h502, 1, nullptr, 0, uuid502, sizeof(uuid502)};
        assert(secd501->externalMethod(23, &a) == kIOReturnSuccess);
        assert(secd501->externalMethod(23, &b) == kIOReturnSuccess);
        assert(secd502->externalMethod(23, &c) == kIOReturnSuccess);
        assert(std::memcmp(uuid501a, uuid501b, 16) == 0);
        assert(std::memcmp(uuid501a, uuid502, 16) != 0);
        assert(hex(uuid501a, 16) != kExpectedUuid);

        // Wrap via -2 (class 7 and class 6), unwrap via -501; reject cross-class and cross-UID unwrap.
        uint64_t wIn7[2] = {hSession, 7}, wIn6[2] = {hSession, 6}, uIn501[2] = {h501, 7}, uIn502[2] = {h502, 7};
        IOExternalMethodArguments w7{wIn7, 2, &wrapOut, 1, wrapped501, sizeof(wrapped501), nullptr, 0, plain40, 40};
        IOExternalMethodArguments w6{wIn6, 2, &wrapOut, 1, wrapped501c6, sizeof(wrapped501c6), nullptr, 0, plain40, 40};
        assert(secd501->externalMethod(10, &w7) == kIOReturnSuccess && w7.structureOutputSize == 48 && wrapOut == 7);
        assert(secd501->externalMethod(10, &w6) == kIOReturnSuccess && w6.structureOutputSize == 48 && wrapOut == 6);
        assert(std::memcmp(wrapped501, wrapped501c6, 48) != 0);
        assert(std::memcmp(wrapped501, blob, 48) != 0);

        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        IOExternalMethodArguments wrongClass{wIn6, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &wrongClass) == kAksError);
        IOExternalMethodArguments crossUid{uIn502, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd502->externalMethod(11, &crossUid) == kAksError);
        // UID 501 cannot access UID 502's handle; device state returns kIOReturnNotFound.
        IOExternalMethodArguments badOther{&h502, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(17, &badOther) == kIOReturnNotFound);
        assert(secd501->externalMethod(35, &badOther) == kIOReturnNotFound);

        // UID 501 device state reports signed negative bh = -501 and sls = 0.
        IOExternalMethodArguments ownState{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(secd501->externalMethod(35, &ownState) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, ownState.structureOutputSize, decoded));
        assert(decoded["sls"] == 0 && decoded["bh"] == -501);

        // aks_get_system(-3) and aks_get_system(501) return sign-extended -501 for UID 501 secd.
        uint64_t outH = 0, reqSelf = 501, reqOther = 502;
        IOExternalMethodArguments gs1{&devBag, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs1) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs2{&reqSelf, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs2) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);
        IOExternalMethodArguments gs3{&reqOther, 1, &outH, 1};
        assert(secd501->externalMethod(14, &gs3) == kIOReturnNotFound);
    }

    // 5. applekeystored (root UID 0 + domain.select + config.set.user_uuid -> kCapState | kCapBags):
    //    first-boot create/save/set_system/unload lifecycle, lock/unlock gating, and no wrap/unwrap privilege.
    IOUserClient *aksd = openAs(service, applekeystored, 0);
    uint8_t userKbBlob[32]{};
    size_t userKbLen = 0;
    {
        // applekeystored cannot wrap or unwrap keys.
        uint64_t wIn[2] = {h501, 7};
        IOExternalMethodArguments w{wIn, 2, &wrapOut, 1, wrapped, sizeof(wrapped), nullptr, 0, plain40, 40};
        assert(aksd->externalMethod(10, &w) == kIOReturnNotPermitted);
        IOExternalMethodArguments u{wIn, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(aksd->externalMethod(11, &u) == kIOReturnNotPermitted);

        // Before registration, aks_get_system(501) and device_state(-501) return NotFound.
        uint64_t req501 = 501, outH = 0;
        IOExternalMethodArguments gs{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gs) == kIOReturnNotFound);
        IOExternalMethodArguments ds0{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd->externalMethod(35, &ds0) == kIOReturnNotFound);

        // Create -> save (before set_system, unbound) -> set_system(1, 501) -> unload(1).
        uint64_t createIn[6] = {1, 0, 0, 0, 0, 0}, stagedH = 0;
        IOExternalMethodArguments cr{createIn, 6, &stagedH, 1};
        assert(aksd->externalMethod(2, &cr) == kIOReturnSuccess && stagedH == 1);

        IOExternalMethodArguments sv{&stagedH, 1, nullptr, 0, userKbBlob, sizeof(userKbBlob)};
        assert(aksd->externalMethod(3, &sv) == kIOReturnSuccess && sv.structureOutputSize == kUserBlobBytes);
        userKbLen = sv.structureOutputSize;

        uint64_t setIn[4] = {stagedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd->externalMethod(5, &ss) == kIOReturnSuccess);

        IOExternalMethodArguments gsAfter{&req501, 1, &outH, 1};
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // Unloading staging handle 1 clears staging without unregistering -501.
        IOExternalMethodArguments unl{&stagedH, 1};
        assert(aksd->externalMethod(4, &unl) == kIOReturnSuccess);
        assert(aksd->externalMethod(4, &unl) == kAksError);
        assert(aksd->externalMethod(14, &gsAfter) == kIOReturnSuccess && static_cast<int64_t>(outH) == -501);

        // Locking -501 gates secd501 wrap/unwrap; unlocking restores it.
        IOExternalMethodArguments lk{&h501, 1};
        assert(aksd->externalMethod(13, &lk) == kIOReturnSuccess);
        uint64_t lockSt = 0;
        IOExternalMethodArguments ls{&h501, 1, &lockSt, 1};
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kLockedState);
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments blocked{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501->externalMethod(11, &blocked) == kAksError);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd->externalMethod(12, &ulk) == kIOReturnSuccess);
        assert(aksd->externalMethod(7, &ls) == kIOReturnSuccess && lockSt == kUnlockedSinceBoot);
        assert(secd501->externalMethod(11, &blocked) == kIOReturnSuccess && std::memcmp(back, plain40, 40) == 0);

        // No kMaxUserBags=16 cap: register 25 distinct UIDs (501..525) cleanly.
        for (uint32_t uid = 502; uid <= 525; ++uid) {
            uint64_t h = 0;
            IOExternalMethodArguments c{createIn, 6, &h, 1};
            assert(aksd->externalMethod(2, &c) == kIOReturnSuccess && h == 1);
            uint64_t si[4] = {h, uid, 0, 0};
            IOExternalMethodArguments s{si, 4};
            assert(aksd->externalMethod(5, &s) == kIOReturnSuccess);
            IOExternalMethodArguments u1{&h, 1};
            assert(aksd->externalMethod(4, &u1) == kIOReturnSuccess);
            uint64_t req = uid, got = 0;
            IOExternalMethodArguments g{&req, 1, &got, 1};
            assert(aksd->externalMethod(14, &g) == kIOReturnSuccess && static_cast<int64_t>(got) == -static_cast<int64_t>(uid));
        }

        // Concurrent queries across threads under IOLock (verified by ASan/UBSan).
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&]() {
                for (int iter = 0; iter < 50; ++iter) {
                    uint64_t uIn[2] = {h501, 7};
                    uint8_t outBuf[64]{};
                    IOExternalMethodArguments uReq{uIn, 2, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0, wrapped501, 48};
                    assert(secd501->externalMethod(11, &uReq) == kIOReturnSuccess);
                    assert(std::memcmp(outBuf, plain40, 40) == 0);
                }
            });
        }
        for (auto &th : workers)
            th.join();
    }

    secd->release();
    secd501->release();
    secd502->release();
    aksd->release();
    lw->release();
    widgets->release();
    btState->release();
    destroyService(service);

    // 6. Simulated reboot: fresh AppleKeyStore instance; applekeystored loads saved user.kb blob (via descriptor),
    //    calls set_system + unlock, and secd501 unwraps the pre-reboot blob bit-for-bit.
    auto *rebooted = new AppleKeyStore;
    assert(rebooted->init() && rebooted->start(nullptr));
    IOUserClient *aksd2 = openAs(rebooted, applekeystored, 0);
    IOUserClient *secd501r = openAs(rebooted, userSecd, 501);
    {
        // At boot the image restores the variable after the service starts; until then nothing writes it.
        IOUserClient *reader = openAs(rebooted, chronod, 501);
        IOUserClient *lw2 = openAs(rebooted, loginwindow, 501);
        const std::vector<uint8_t> saved = gNvram["sm8750-keystore-grace-period"];
        gNvram.erase("sm8750-keystore-grace-period");
        int64_t gp = -1, flags = -1;
        assert(getGracePeriod(reader, -3, gp, &flags) == kIOReturnSuccess && gp == 0 && flags == 1);
        assert(lockDevice(lw2, -3, false) == kIOReturnSuccess && !gNvram.count("sm8750-keystore-grace-period"));
        gNvram["sm8750-keystore-grace-period"] = saved;
        assert(getGracePeriod(reader, -3, gp) == kIOReturnSuccess && gp == 300);
        assert(lockState(reader, -3) == kNeverUnlocked && unlockDevice(lw2, -3, nullptr) == kIOReturnNotPermitted);
        assert(unlockDevice(lw2, -3, "renewed") == kIOReturnNotPermitted && lockState(reader, -3) == kNeverUnlocked);
        assert(unlockDevice(lw2, -3, "secret") == kIOReturnSuccess && lockState(reader, -3) == kUnlocked);
        reader->release();
        lw2->release();
    }
    {
        // Reject tampered user.kb blob and wrong-device user.kb blob.
        userKbBlob[userKbLen - 1] ^= 1;
        uint64_t badH = 0;
        IOExternalMethodArguments badLoad{nullptr, 0, &badH, 1, nullptr, 0, nullptr, 0, userKbBlob, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        userKbBlob[userKbLen - 1] ^= 1;

        gChosenChipId.data[0] ^= 1;
        assert(aksd2->externalMethod(6, &badLoad) == kAksError);
        gChosenChipId.data[0] ^= 1;

        // Load valid user.kb via structureInputDescriptor -> set_system(1, 501) -> starts locked -> unlock(-501).
        IOMemoryDescriptor inDesc;
        std::memcpy(inDesc.bytes, userKbBlob, userKbLen);
        inDesc.length = userKbLen;
        uint64_t loadedH = 0;
        IOExternalMethodArguments loadArgs{nullptr, 0, &loadedH, 1, nullptr, 0, nullptr, 0, nullptr, 0, &inDesc, static_cast<uint32_t>(userKbLen)};
        assert(aksd2->externalMethod(6, &loadArgs) == kIOReturnSuccess && loadedH == 1);
        assert(inDesc.prepared == 1 && inDesc.completed == 1);

        uint64_t setIn[4] = {loadedH, 501, 0, 0};
        IOExternalMethodArguments ss{setIn, 4};
        assert(aksd2->externalMethod(5, &ss) == kIOReturnSuccess);

        // Save bound blob for 501 and verify it cannot be bound to 502.
        uint8_t boundBlob[32]{};
        IOExternalMethodArguments sv501{&h501, 1, nullptr, 0, boundBlob, sizeof(boundBlob)};
        assert(aksd2->externalMethod(3, &sv501) == kIOReturnSuccess && sv501.structureOutputSize == kUserBlobBytes);

        // After load + set_system, bag starts locked until unlock_bag is called.
        IOExternalMethodArguments dsLocked{&h501, 1, nullptr, 0, stateBuf, sizeof(stateBuf)};
        assert(aksd2->externalMethod(35, &dsLocked) == kIOReturnSuccess);
        std::map<std::string, int64_t> decoded;
        assert(decodeDerState(stateBuf, dsLocked.structureOutputSize, decoded));
        assert(decoded["sls"] == 1 && decoded["bh"] == -501);

        uint64_t unlkIn[3] = {h501, 0, 0};
        IOExternalMethodArguments ulk{unlkIn, 3};
        assert(aksd2->externalMethod(12, &ulk) == kIOReturnSuccess);
        IOExternalMethodArguments unl{&loadedH, 1};
        assert(aksd2->externalMethod(4, &unl) == kIOReturnSuccess);

        // Pre-reboot secd501 blob unwraps cleanly after reboot!
        uint64_t uIn501[2] = {h501, 7};
        IOExternalMethodArguments u501{uIn501, 2, nullptr, 0, back, sizeof(back), nullptr, 0, wrapped501, 48};
        assert(secd501r->externalMethod(11, &u501) == kIOReturnSuccess && u501.structureOutputSize == 40);
        assert(std::memcmp(back, plain40, 40) == 0);

        // A UID-501-bound blob cannot be bound to UID 502 via set_system.
        uint64_t h2 = 0;
        IOExternalMethodArguments l2{nullptr, 0, &h2, 1, nullptr, 0, nullptr, 0, boundBlob, kUserBlobBytes};
        assert(aksd2->externalMethod(6, &l2) == kIOReturnSuccess && h2 == 1);
        uint64_t crossSet[4] = {h2, 502, 0, 0};
        IOExternalMethodArguments cs{crossSet, 4};
        assert(aksd2->externalMethod(5, &cs) == kAksError);
    }

    // 7. FileVault / SecureToken (selectors 74..78, 84, 85): gated on com.apple.keystore.filevault
    //    (plus com.apple.keystore.domain.select for selector 75 console-domain verification opts & 2).
    {
        auto fvSeq = [](std::initializer_list<std::vector<uint8_t>> items) {
            std::vector<uint8_t> body;
            for (const auto &it : items)
                derTlv(body, 0x04, it);
            std::vector<uint8_t> seq;
            derTlv(seq, 0x30, body);
            return seq;
        };
        auto decodeOneOctet = [](const uint8_t *p, size_t n, std::vector<uint8_t> &out) {
            DerSlice s[1];
            if (!parseDerOctetSeq(p, n, s, 1))
                return false;
            out.assign(s[0].data, s[0].data + s[0].len);
            return true;
        };
        auto bytesOf = [](const char *s) {
            return std::vector<uint8_t>(reinterpret_cast<const uint8_t *>(s),
                                        reinterpret_cast<const uint8_t *>(s) + std::strlen(s));
        };

        const std::vector<uint8_t> noParams;
        const std::vector<uint8_t> shortParams(16, 0);
        const std::vector<uint8_t> zeroParams(24, 0);
        const std::vector<uint8_t> overParams(25, 0);
        const std::vector<uint8_t> uuidA{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const std::vector<uint8_t> uuidB{16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
        const std::vector<uint8_t> uuidTok{0xaa, 0xbb, 0xcc, 0xdd, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 1, 2};
        const std::vector<uint8_t> pwA = bytesOf("user-alpha-pass");
        const std::vector<uint8_t> pwA2 = bytesOf("user-alpha-rotated");
        const std::vector<uint8_t> pwB = bytesOf("user-beta-pass");
        const std::vector<uint8_t> pwWrong = bytesOf("wrong-password");

        // Root without com.apple.keystore.filevault is refused on all 7 selectors.
        IOUserClient *noEntFv = openAs(rebooted, loginwindow, 0);
        for (IOUserClient *denied : {noEntFv}) {
            uint64_t sIn[4]{}, sOut = 0;
            uint8_t oBuf[256]{};
            for (uint32_t sel : {74u, 75u, 76u, 77u, 78u, 84u, 85u}) {
                IOExternalMethodArguments a{sIn, 4, &sOut, 1, oBuf, sizeof(oBuf)};
                assert(denied->externalMethod(sel, &a) == kIOReturnNotPermitted);
            }
        }
        noEntFv->release();

        IOUserClient *od = openAs(rebooted, opendirectoryd, 0);
        IOUserClient *apfsClient = openAs(rebooted, apfs, 0);
        IOUserClient *authdClient = openAs(rebooted, authd, 0);

        // opendirectoryd (domain.select + filevault, no config.set.user_uuid) must stay denied on bag/key/state selectors.
        {
            uint64_t sIn[2] = {0, 7}, sOut = 0;
            uint8_t oBuf[64]{};
            for (uint32_t deniedSel : {2u, 10u, 14u}) {
                IOExternalMethodArguments da{sIn, 2, &sOut, 1, oBuf, sizeof(oBuf)};
                assert(od->externalMethod(deniedSel, &da) == kIOReturnNotPermitted);
            }
        }

        // aks_fv_get_size (78): verifier (2) and access token (1) return kFvBlobBytes via inline or descriptor input;
        // accepts params <= 24B, rejects > 24B, type 0/3, or high-32-bit garbage.
        {
            for (const auto &prm : {noParams, shortParams, zeroParams}) {
                const std::vector<uint8_t> inDer = fvSeq({prm});
                for (uint64_t type : {uint64_t(1), uint64_t(2)}) {
                    uint64_t sz = 0;
                    IOExternalMethodArguments a{&type, 1, &sz, 1, nullptr, 0, nullptr, 0,
                                                inDer.data(), static_cast<uint32_t>(inDer.size())};
                    assert(od->externalMethod(78, &a) == kIOReturnSuccess && sz == kFvBlobBytes);
                }
            }
            const std::vector<uint8_t> inDer = fvSeq({zeroParams});
            IOMemoryDescriptor inDesc;
            std::memcpy(inDesc.bytes, inDer.data(), inDer.size());
            inDesc.length = inDer.size();
            uint64_t t2 = 2, sz = 0;
            IOExternalMethodArguments da{&t2, 1, &sz, 1, nullptr, 0, nullptr, 0, nullptr, 0, &inDesc};
            assert(od->externalMethod(78, &da) == kIOReturnSuccess && sz == kFvBlobBytes &&
                   inDesc.prepared == 1 && inDesc.completed == 1);
            for (uint64_t badType : {uint64_t(0), uint64_t(3), (uint64_t(1) << 32) | 1}) {
                IOExternalMethodArguments bad{&badType, 1, &sz, 1, nullptr, 0, nullptr, 0,
                                              inDer.data(), static_cast<uint32_t>(inDer.size())};
                assert(od->externalMethod(78, &bad) == kIOReturnBadArgument);
            }
            const std::vector<uint8_t> badPrmDer = fvSeq({overParams});
            IOExternalMethodArguments bp{&t2, 1, &sz, 1, nullptr, 0, nullptr, 0,
                                         badPrmDer.data(), static_cast<uint32_t>(badPrmDer.size())};
            assert(od->externalMethod(78, &bp) == kIOReturnBadArgument);
        }

        // aks_fv_set_protection (84): ownership ops (16, 17) return kIOReturnUnsupportedMode (0xe00002e6);
        // unknown/non-ownership ops return kAksError; high-32-bit scalar garbage or op=3 non-zero flags -> BadArgument.
        {
            const std::vector<uint8_t> inDer = fvSeq({zeroParams, {}, {}, {}});
            for (uint64_t op : {uint64_t(16), uint64_t(17)}) {
                uint64_t sIn[4] = {op, 0, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
                IOExternalMethodArguments a{sIn, 4};
                assert(od->externalMethod(84, &a) == kIOReturnUnsupportedMode);
            }
            for (uint64_t op : {uint64_t(0), uint64_t(11), uint64_t(18), uint64_t(25), uint64_t(0xffffffffu)}) {
                uint64_t sIn[4] = {op, 0, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
                IOExternalMethodArguments a{sIn, 4};
                assert(od->externalMethod(84, &a) == kAksError);
            }
            uint64_t hiOp[4] = {(uint64_t(1) << 32) | 3, 0, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
            IOExternalMethodArguments aHiOp{hiOp, 4};
            assert(od->externalMethod(84, &aHiOp) == kIOReturnBadArgument);
            uint64_t hiFlags[4] = {17, uint64_t(1) << 32, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
            IOExternalMethodArguments aHiFlags{hiFlags, 4};
            assert(od->externalMethod(84, &aHiFlags) == kIOReturnBadArgument);
            uint64_t badFlags[4] = {3, 1, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
            IOExternalMethodArguments aBadFlags{badFlags, 4};
            assert(od->externalMethod(84, &aBadFlags) == kIOReturnBadArgument);
        }

        // aks_fv_new_verifier (76) -> verifierA for uuidA / pwA, empty-password verifier, and >128B / 1024B passwords.
        std::vector<uint8_t> verifierA, verifierEmpty;
        {
            const std::vector<uint8_t> inDer = fvSeq({noParams, pwA, uuidA});
            uint64_t sIn[3] = {0, reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
            uint8_t outBuf[256]{};
            IOExternalMethodArguments a{sIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &a) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, a.structureOutputSize, verifierA) && verifierA.size() == kFvBlobBytes);

            const std::vector<uint8_t> emptyDer = fvSeq({noParams, {}, uuidA});
            uint64_t eIn[3] = {0, reinterpret_cast<uintptr_t>(emptyDer.data()), emptyDer.size()};
            IOExternalMethodArguments ea{eIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &ea) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, ea.structureOutputSize, verifierEmpty) && verifierEmpty.size() == kFvBlobBytes);

            // Password > SHA512_BLOCK_LENGTH (128) and at kMaxSecretBytes (1024) succeed; 1025 fails.
            const std::vector<uint8_t> pw1024(kMaxSecretBytes, 'Z');
            const std::vector<uint8_t> maxDer = fvSeq({shortParams, pw1024, uuidA});
            uint64_t mIn[3] = {0, reinterpret_cast<uintptr_t>(maxDer.data()), maxDer.size()};
            IOExternalMethodArguments ma{mIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &ma) == kIOReturnSuccess);
            const std::vector<uint8_t> pw1025(kMaxSecretBytes + 1, 'Z');
            const std::vector<uint8_t> overDer = fvSeq({noParams, pw1025, uuidA});
            uint64_t oIn[3] = {0, reinterpret_cast<uintptr_t>(overDer.data()), overDer.size()};
            IOExternalMethodArguments oa{oIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &oa) == kIOReturnBadArgument);
        }

        // aks_fv_new_access_token (74): bound token with verifierA+pwA, wrong password -> 0xe00002ce,
        // non-empty passcode with empty verifier rejected (no silent unbound downgrade), and unbound token.
        std::vector<uint8_t> boundToken, unboundToken, emptyBoundToken;
        {
            const std::vector<uint8_t> badDer = fvSeq({zeroParams, pwWrong, verifierA, uuidTok});
            uint64_t bIn[2] = {reinterpret_cast<uintptr_t>(badDer.data()), badDer.size()};
            uint8_t outBuf[256]{};
            IOExternalMethodArguments ba{bIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &ba) == kIOReturnNotReadable);

            const std::vector<uint8_t> downgradeDer = fvSeq({zeroParams, pwA, {}, uuidTok});
            uint64_t dIn[2] = {reinterpret_cast<uintptr_t>(downgradeDer.data()), downgradeDer.size()};
            IOExternalMethodArguments da{dIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &da) == kIOReturnBadArgument);

            const std::vector<uint8_t> inDer = fvSeq({zeroParams, pwA, verifierA, uuidTok});
            uint64_t sIn[2] = {reinterpret_cast<uintptr_t>(inDer.data()), inDer.size()};
            IOExternalMethodArguments a{sIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &a) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, a.structureOutputSize, boundToken) && boundToken.size() == kFvBlobBytes);

            const std::vector<uint8_t> eTokDer = fvSeq({zeroParams, {}, verifierEmpty, uuidTok});
            uint64_t eIn[2] = {reinterpret_cast<uintptr_t>(eTokDer.data()), eTokDer.size()};
            IOExternalMethodArguments ea{eIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &ea) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, ea.structureOutputSize, emptyBoundToken) &&
                   emptyBoundToken.size() == kFvBlobBytes);

            const std::vector<uint8_t> uDer = fvSeq({zeroParams, {}, {}, uuidTok});
            uint64_t uIn[2] = {reinterpret_cast<uintptr_t>(uDer.data()), uDer.size()};
            IOExternalMethodArguments ua{uIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &ua) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, ua.structureOutputSize, unboundToken) && unboundToken.size() == kFvBlobBytes);

            // Cross-type swap: passing an access token as verifier must fail with kAksError.
            const std::vector<uint8_t> swapDer = fvSeq({zeroParams, pwA, boundToken, uuidTok});
            uint64_t swIn[2] = {reinterpret_cast<uintptr_t>(swapDer.data()), swapDer.size()};
            IOExternalMethodArguments swa{swIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(74, &swa) == kAksError);
        }

        // aks_fv_get_blob_state (85): verify kt, id, kid(16), sr(8), flags (unbound bit 27), lockout=0,
        // descriptor I/O, and foreign >256B SEP blob rejection with kAksError (not BadArgument).
        auto checkBlobState = [&](IOUserClient *c, const std::vector<uint8_t> &b, int64_t wantKt, int64_t wantFlags,
                                  const std::vector<uint8_t> &wantId) {
            const std::vector<uint8_t> inDer = fvSeq({zeroParams, b});
            uint8_t outBuf[256]{};
            IOExternalMethodArguments a{nullptr, 0, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0,
                                        inDer.data(), static_cast<uint32_t>(inDer.size())};
            assert(c->externalMethod(85, &a) == kIOReturnSuccess);
            std::map<std::string, int64_t> ints;
            std::map<std::string, std::vector<uint8_t>> octs;
            assert(decodeDerDict(outBuf, a.structureOutputSize, ints, &octs));
            assert(ints["kt"] == wantKt && ints["f"] == wantFlags && ints["kv"] == 1);
            assert(ints["sfa"] == 0 && ints["sfao"] == 0 && ints["mua"] == 0 && ints["sb"] == 0 &&
                   ints["sbo"] == 0 && ints["vgsg"] == 0);
            assert(octs["id"] == wantId && octs["kid"].size() == 16 && octs["sr"].size() == 8);
            assert(std::memcmp(octs["sr"].data(), b.data() + kFvSaltOff, kFvSrBytes) == 0);
        };
        static_assert(kFvStateOwner == (1u << 12), "kFvStateOwner must match LACADMUser.isDeviceOwner");
        checkBlobState(od, verifierA, 2, kFvStateOwner, uuidA);
        checkBlobState(od, boundToken, 1, 0, uuidTok);
        checkBlobState(od, unboundToken, 1, static_cast<int64_t>(kFvFlagUnbound), uuidTok);
        // coreautha asks as the user before it takes a password; refused, it falls back to PAM and no policy is satisfied.
        IOUserClient *dialog = openAs(rebooted, laRemote, 501);
        checkBlobState(dialog, boundToken, 1, 0, uuidTok);
        dialog->release();
        {
            const std::vector<uint8_t> inDer = fvSeq({zeroParams, verifierA});
            IOMemoryDescriptor inDesc, outDesc;
            std::memcpy(inDesc.bytes, inDer.data(), inDer.size());
            inDesc.length = inDer.size();
            IOExternalMethodArguments da{nullptr, 0, nullptr, 0, nullptr, 0, &outDesc, 0, nullptr, 0, &inDesc};
            assert(od->externalMethod(85, &da) == kIOReturnSuccess && inDesc.prepared == 1 &&
                   inDesc.completed == 1 && outDesc.prepared == 1 && outDesc.completed == 1);
            std::map<std::string, int64_t> ints;
            std::map<std::string, std::vector<uint8_t>> octs;
            assert(decodeDerDict(outDesc.bytes, da.structureOutputDescriptorSize, ints, &octs) &&
                   ints["kt"] == 2);

            // Real Apple Silicon SEP blobs (~400B) exceed 256B and must fail with kAksError, not BadArgument.
            const std::vector<uint8_t> foreignSep(400, 0x5a);
            const std::vector<uint8_t> foreignDer = fvSeq({zeroParams, foreignSep});
            uint8_t outBuf[256]{};
            IOExternalMethodArguments fa{nullptr, 0, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0,
                                         foreignDer.data(), static_cast<uint32_t>(foreignDer.size())};
            assert(od->externalMethod(85, &fa) == kAksError);
        }

        // aks_fv_bind_access_token (84, op 3): bind unboundToken to verifierA's KEK; re-binding and swaps fail.
        std::vector<uint8_t> newlyBoundToken;
        {
            const std::vector<uint8_t> badPwDer = fvSeq({noParams, pwWrong, verifierA, unboundToken});
            uint64_t badIn[4] = {3, 0, reinterpret_cast<uintptr_t>(badPwDer.data()), badPwDer.size()};
            uint8_t outBuf[256]{};
            IOExternalMethodArguments ba{badIn, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(84, &ba) == kIOReturnNotReadable);

            const std::vector<uint8_t> bindDer = fvSeq({noParams, pwA, verifierA, unboundToken});
            uint64_t bIn[4] = {3, 0, reinterpret_cast<uintptr_t>(bindDer.data()), bindDer.size()};
            IOExternalMethodArguments a{bIn, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(84, &a) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, a.structureOutputSize, newlyBoundToken) && newlyBoundToken.size() == kFvBlobBytes);
            checkBlobState(od, newlyBoundToken, 1, 0, uuidTok);

            const std::vector<uint8_t> rebindDer = fvSeq({noParams, pwA, verifierA, newlyBoundToken});
            uint64_t rbIn[4] = {3, 0, reinterpret_cast<uintptr_t>(rebindDer.data()), rebindDer.size()};
            IOExternalMethodArguments rba{rbIn, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(84, &rba) == kAksError);

            const std::vector<uint8_t> swapTokDer = fvSeq({noParams, pwA, verifierA, verifierA});
            uint64_t stIn[4] = {3, 0, reinterpret_cast<uintptr_t>(swapTokDer.data()), swapTokDer.size()};
            IOExternalMethodArguments sta{stIn, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(84, &sta) == kAksError);

            const std::vector<uint8_t> swapVerDer = fvSeq({noParams, pwA, boundToken, unboundToken});
            uint64_t svIn[4] = {3, 0, reinterpret_cast<uintptr_t>(swapVerDer.data()), swapVerDer.size()};
            IOExternalMethodArguments sva{svIn, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(84, &sva) == kAksError);
        }

        // aks_fv_verify_user_opts (75): right password, blank password, domain.select gating on opts & 2,
        // ACM rejection, wrong password, unbound token, cross-type swaps, and unrelated KEK verifier.
        auto verifyUser = [&](IOUserClient *c, const std::vector<uint8_t> &pw, const std::vector<uint8_t> &ver,
                              const std::vector<uint8_t> &tok, uint64_t opts = 2,
                              const std::vector<uint8_t> &acm = {}) {
            const std::vector<uint8_t> inDer = fvSeq({noParams, pw, ver, tok, acm});
            uint64_t sIn[3] = {reinterpret_cast<uintptr_t>(inDer.data()), inDer.size(), opts};
            uint8_t outBuf[64]{};
            IOExternalMethodArguments a{sIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            const IOReturn rc = c->externalMethod(75, &a);
            if (rc == kIOReturnSuccess)
                assert(a.structureOutputSize == 2 && outBuf[0] == 0x30 && outBuf[1] == 0x00);
            return rc;
        };
        assert(verifyUser(od, pwA, verifierA, boundToken, 2) == kIOReturnSuccess);
        assert(verifyUser(od, pwA, verifierA, newlyBoundToken, 0) == kIOReturnSuccess);
        assert(verifyUser(od, {}, verifierEmpty, emptyBoundToken, 2) == kIOReturnSuccess);
        assert(verifyUser(od, pwWrong, verifierEmpty, emptyBoundToken, 2) == kIOReturnNotReadable);
        // Root + filevault without domain.select (apfs, authd): opts=0 allowed, console-domain opts=2 refused.
        assert(verifyUser(apfsClient, pwA, verifierA, boundToken, 0) == kIOReturnSuccess);
        assert(verifyUser(apfsClient, pwA, verifierA, boundToken, 2) == kIOReturnNotPermitted);
        assert(verifyUser(authdClient, pwA, verifierA, boundToken, 2) == kIOReturnNotPermitted);
        // Non-empty ACM handle: reject invalid lengths, never call ACM on wrong password, inject verified
        // passphrase (type 1, 88 B) and FileVault/SecureToken (type 10, 112 B) credentials into
        // AppleCredentialManager on success, and propagate ACM errors cleanly.
        {
            const std::vector<uint8_t> acmHandle{0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
                                                 0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f};
            const std::vector<uint8_t> zeroUuid(16, 0);
            gAcmCalls.clear();
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, {1, 2, 3, 4}) == kIOReturnBadArgument);
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, std::vector<uint8_t>(17, 0xaa)) == kIOReturnBadArgument);
            assert(verifyUser(od, pwWrong, verifierA, boundToken, 2, acmHandle) == kIOReturnNotReadable);
            assert(verifyUser(od, pwA, verifierA, unboundToken, 2, acmHandle) == kIOReturnNotReadable);
            assert(gAcmCalls.empty());

            // Undersized output buffer must fail before calling ACM (no credential side effect).
            {
                const std::vector<uint8_t> inDer = fvSeq({noParams, pwA, verifierA, boundToken, acmHandle});
                uint64_t sIn[3] = {reinterpret_cast<uintptr_t>(inDer.data()), inDer.size(), 2};
                uint8_t tiny[1]{};
                IOExternalMethodArguments a{sIn, 3, nullptr, 0, tiny, sizeof(tiny)};
                assert(od->externalMethod(75, &a) == kIOReturnNoSpace);
                assert(gAcmCalls.empty());
            }

            gAcmReturn = kIOReturnSuccess;
            gAcmFailOnCall = 0;
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, acmHandle) == kIOReturnSuccess);
            assert(gAcmCalls.size() == 2 && gMockAcmService.refs == 1);
            const MockAcmCall &c = gAcmCalls[0];
            assert(c.functionName == "performCommandV3" && c.wait && c.outDescNull && c.outLen == 0);
            assert(c.inDirection == kIODirectionOut && c.inBytes.size() == 88);
            assert(getLe32(c.inBytes.data()) == 0x53435244u);  // "DRCS"
            assert(c.inBytes[4] == 5 && c.inBytes[5] == 0 && c.inBytes[6] == 0 && c.inBytes[7] == 2);
            assert(std::memcmp(c.inBytes.data() + 8, acmHandle.data(), 16) == 0);
            assert(getLe32(c.inBytes.data() + 24) == 1 && getLe32(c.inBytes.data() + 28) == 1);
            assert(getLe32(c.inBytes.data() + 32) == 0 && getLe32(c.inBytes.data() + 36) == 0xffffffffu);
            assert(getLe32(c.inBytes.data() + 52) == 28);
            assert(getLe32(c.inBytes.data() + 56) == 2);
            assert(getLe32(c.inBytes.data() + 60) == 0 && getLe32(c.inBytes.data() + 64) == 0);
            assert(std::memcmp(c.inBytes.data() + 68, uuidA.data(), 16) == 0);
            assert(getLe32(c.inBytes.data() + 84) == 1);
            int32_t pid = 0;
            uint64_t taskPtr = 1;
            std::memcpy(&pid, c.ctxBytes.data(), 4);
            std::memcpy(&taskPtr, c.ctxBytes.data() + 4, 8);
            assert(pid == -2 && taskPtr == 0 && c.ctxBytes[12] == 5);

            // Second call: credType 10 (FileVault/SecureToken, 112 B) for BootPolicy (policy 1014).
            const MockAcmCall &c10 = gAcmCalls[1];
            assert(c10.functionName == "performCommandV3" && c10.wait && c10.outDescNull && c10.outLen == 0);
            assert(c10.inDirection == kIODirectionOut && c10.inBytes.size() == 112);
            assert(getLe32(c10.inBytes.data()) == 0x53435244u);
            assert(c10.inBytes[4] == 5 && c10.inBytes[7] == 2);
            assert(std::memcmp(c10.inBytes.data() + 8, acmHandle.data(), 16) == 0);
            assert(getLe32(c10.inBytes.data() + 24) == 10 && getLe32(c10.inBytes.data() + 28) == 1);
            assert(getLe32(c10.inBytes.data() + 32) == 0 && getLe32(c10.inBytes.data() + 36) == 0xffffffffu);
            assert(getLe32(c10.inBytes.data() + 52) == 52);
            assert(getLe32(c10.inBytes.data() + 56) == 0x18u);
            assert(std::memcmp(c10.inBytes.data() + 60, uuidA.data(), 16) == 0);
            assert(std::memcmp(c10.inBytes.data() + 76, boundToken.data() + 16, 16) == 0);
            assert(std::memcmp(c10.inBytes.data() + 92, zeroUuid.data(), 16) == 0);
            assert(getLe32(c10.inBytes.data() + 108) == 1);

            // Non-empty 24-byte aks_fv_param_s volume UUID is serialized into credType 10 bytes [92..107].
            {
                gAcmCalls.clear();
                std::vector<uint8_t> fvParams(24, 0);
                for (size_t i = 0; i < 16; ++i)
                    fvParams[i] = static_cast<uint8_t>(0xc0 + i);
                const std::vector<uint8_t> inDer = fvSeq({fvParams, pwA, verifierA, boundToken, acmHandle});
                uint64_t sIn[3] = {reinterpret_cast<uintptr_t>(inDer.data()), inDer.size(), 2};
                uint8_t outSeq[16]{};
                IOExternalMethodArguments a{sIn, 3, nullptr, 0, outSeq, sizeof(outSeq)};
                assert(od->externalMethod(75, &a) == kIOReturnSuccess && a.structureOutputSize == 2);
                assert(gAcmCalls.size() == 2 && gAcmCalls[1].inBytes.size() == 112);
                assert(std::memcmp(gAcmCalls[1].inBytes.data() + 92, fvParams.data(), 16) == 0);
            }

            // Root daemon caller (opendirectoryd) has AU_DEFAUDITID (0xffffffff); ACM injection must succeed
            // while wrong passwords still fail without touching ACM.
            {
                gAcmCalls.clear();
                const uint32_t savedAuid = gSessionUid;
                gSessionUid = 0xffffffffu;
                assert(verifyUser(od, pwWrong, verifierA, boundToken, 2, acmHandle) == kIOReturnNotReadable);
                assert(gAcmCalls.empty());
                assert(verifyUser(od, pwA, verifierA, boundToken, 2, acmHandle) == kIOReturnSuccess);
                assert(gAcmCalls.size() == 2 && gAcmCalls[0].inBytes.size() == 88 && gAcmCalls[1].inBytes.size() == 112);
                assert(std::memcmp(gAcmCalls[0].inBytes.data() + 68, uuidA.data(), 16) == 0);
                assert(std::memcmp(gAcmCalls[1].inBytes.data() + 60, uuidA.data(), 16) == 0);
                gSessionUid = savedAuid;
            }

            // ACM error on call 1, call 2, or missing AppleCredentialManager fails closed without leaking refs.
            gAcmCalls.clear();
            gAcmReturn = -6;
            gAcmFailOnCall = 0;
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, acmHandle) == kAksError);
            assert(gAcmCalls.size() == 1 && gMockAcmService.refs == 1);
            gAcmCalls.clear();
            gAcmFailOnCall = 2;
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, acmHandle) == kAksError);
            assert(gAcmCalls.size() == 2 && gMockAcmService.refs == 1);
            gAcmFailOnCall = 0;
            gAcmReturn = kIOReturnSuccess;
            gAcmPresent = false;
            assert(verifyUser(od, pwA, verifierA, boundToken, 2, acmHandle) == kAksError);
            assert(gMockAcmService.refs == 1);
            gAcmPresent = true;
            gAcmCalls.clear();
        }
        assert(verifyUser(od, pwWrong, verifierA, boundToken) == kIOReturnNotReadable);
        assert(verifyUser(od, pwA, verifierA, unboundToken) == kIOReturnNotReadable);
        assert(verifyUser(od, {}, verifierEmpty, boundToken) == kIOReturnNotReadable);  // unrelated KEK
        assert(verifyUser(od, pwA, boundToken, verifierA) == kAksError);  // cross-type swap
        assert(verifyUser(od, pwA, verifierA, verifierA) == kAksError);   // verifier in token slot
        assert(verifyUser(od, pwA, verifierA, boundToken, (uint64_t(1) << 32) | 2) == kIOReturnBadArgument);
        apfsClient->release();
        authdClient->release();

        // aks_fv_rewrap_verifier (77): rotate user A password AND mint user B verifier sharing the same KEK.
        std::vector<uint8_t> verifierA2, verifierB;
        {
            const std::vector<uint8_t> badDer = fvSeq({noParams, pwWrong, verifierA, uuidA, pwA2});
            uint64_t bIn[2] = {reinterpret_cast<uintptr_t>(badDer.data()), badDer.size()};
            uint8_t outBuf[256]{};
            IOExternalMethodArguments ba{bIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(77, &ba) == kIOReturnNotReadable);

            const std::vector<uint8_t> swapDer = fvSeq({noParams, pwA, boundToken, uuidA, pwA2});
            uint64_t swIn[2] = {reinterpret_cast<uintptr_t>(swapDer.data()), swapDer.size()};
            IOExternalMethodArguments swa{swIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(77, &swa) == kAksError);

            const std::vector<uint8_t> rotDer = fvSeq({noParams, pwA, verifierA, uuidA, pwA2});
            uint64_t rIn[2] = {reinterpret_cast<uintptr_t>(rotDer.data()), rotDer.size()};
            IOExternalMethodArguments ra{rIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(77, &ra) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, ra.structureOutputSize, verifierA2) && verifierA2.size() == kFvBlobBytes);

            const std::vector<uint8_t> bUserDer = fvSeq({noParams, pwA2, verifierA2, uuidB, pwB});
            uint64_t uIn[2] = {reinterpret_cast<uintptr_t>(bUserDer.data()), bUserDer.size()};
            IOExternalMethodArguments ua{uIn, 2, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(77, &ua) == kIOReturnSuccess);
            assert(decodeOneOctet(outBuf, ua.structureOutputSize, verifierB) && verifierB.size() == kFvBlobBytes);
        }
        assert(verifyUser(od, pwA, verifierA2, boundToken) == kIOReturnNotReadable);
        assert(verifyUser(od, pwA2, verifierA2, boundToken) == kIOReturnSuccess);
        assert(verifyUser(od, pwB, verifierB, boundToken) == kIOReturnSuccess);
        assert(verifyUser(od, pwWrong, verifierB, boundToken) == kIOReturnNotReadable);
        checkBlobState(od, verifierB, 2, kFvStateOwner, uuidB);

        // Tampering any byte of verifier or access token is rejected; even if an attacker recomputes the outer
        // device MAC using public unique-chip-id, the Encrypt-then-MAC inner tag still rejects tampered ciphertext.
        for (size_t pos : {size_t(0), size_t(4), size_t(8), size_t(16), size_t(48), size_t(64), size_t(96), size_t(127)}) {
            verifierB[pos] ^= 1;
            const std::vector<uint8_t> stDer = fvSeq({zeroParams, verifierB});
            uint8_t outBuf[256]{};
            IOExternalMethodArguments st{nullptr, 0, nullptr, 0, outBuf, sizeof(outBuf), nullptr, 0,
                                         stDer.data(), static_cast<uint32_t>(stDer.size())};
            assert(od->externalMethod(85, &st) == kAksError);
            assert(verifyUser(od, pwB, verifierB, boundToken) == kAksError);
            verifierB[pos] ^= 1;

            boundToken[pos] ^= 1;
            assert(verifyUser(od, pwB, verifierB, boundToken) == kAksError);
            boundToken[pos] ^= 1;
        }
        {
            std::vector<uint8_t> forged = verifierB;
            forged[kFvWrappedOff] ^= 1;
            uint8_t dev[SHA256_DIGEST_LENGTH];
            assert(deviceKey(dev));
            fvDeviceMac(dev, forged.data(), forged.data() + kFvDevTagOff);
            assert(verifyUser(od, pwB, forged, boundToken) == kIOReturnNotReadable);
        }

        // Malformed / non-canonical / trailing / oversized DER, copyin fault, small outBuf, and missing chip-id.
        {
            const std::vector<uint8_t> truncDer{0x30, 0x05, 0x04, 0x01, 0xaa};
            uint64_t tIn[3] = {0, reinterpret_cast<uintptr_t>(truncDer.data()), truncDer.size()};
            uint8_t outBuf[256]{};
            IOExternalMethodArguments ta{tIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &ta) == kIOReturnBadArgument);

            // Non-canonical DER lengths (0x81 0x06 and 0x82 0x00 0x80) rejected by derHeader.
            const std::vector<uint8_t> nonCanon{0x30, 0x81, 0x06, 0x04, 0x00, 0x04, 0x00, 0x04, 0x00};
            uint64_t ncIn[3] = {0, reinterpret_cast<uintptr_t>(nonCanon.data()), nonCanon.size()};
            IOExternalMethodArguments nca{ncIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &nca) == kIOReturnBadArgument);
            std::vector<uint8_t> nonCanon82{0x30, 0x82, 0x00, 0x80};
            nonCanon82.resize(4 + 0x80, 0);
            uint64_t nc82In[3] = {0, reinterpret_cast<uintptr_t>(nonCanon82.data()), nonCanon82.size()};
            IOExternalMethodArguments nca82{nc82In, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &nca82) == kIOReturnBadArgument);

            // Trailing byte after valid DER sequence rejected.
            std::vector<uint8_t> trailing = fvSeq({noParams, pwA, uuidA});
            trailing.push_back(0x00);
            uint64_t trIn[3] = {0, reinterpret_cast<uintptr_t>(trailing.data()), trailing.size()};
            IOExternalMethodArguments tra{trIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &tra) == kIOReturnBadArgument);

            uint64_t overIn[3] = {0, reinterpret_cast<uintptr_t>(truncDer.data()), kMaxFvDerBytes + 1};
            IOExternalMethodArguments oa{overIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &oa) == kIOReturnBadArgument);

            uint64_t faultIn[3] = {0, 0, 16};
            IOExternalMethodArguments fa{faultIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &fa) == kIOReturnBadArgument);

            const std::vector<uint8_t> badUuid = fvSeq({noParams, pwA, {1, 2, 3}});
            uint64_t buIn[3] = {0, reinterpret_cast<uintptr_t>(badUuid.data()), badUuid.size()};
            IOExternalMethodArguments bua{buIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &bua) == kIOReturnBadArgument);

            const std::vector<uint8_t> badParams = fvSeq({overParams, pwA, uuidA});
            uint64_t bpIn[3] = {0, reinterpret_cast<uintptr_t>(badParams.data()), badParams.size()};
            IOExternalMethodArguments bpa{bpIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &bpa) == kIOReturnBadArgument);

            // Output buffer too small -> kIOReturnNoSpace; missing /chosen/unique-chip-id -> kAksError.
            const std::vector<uint8_t> validDer = fvSeq({noParams, pwA, uuidA});
            uint64_t vIn[3] = {0, reinterpret_cast<uintptr_t>(validDer.data()), validDer.size()};
            uint8_t tinyOut[8]{};
            IOExternalMethodArguments smallA{vIn, 3, nullptr, 0, tinyOut, sizeof(tinyOut)};
            assert(od->externalMethod(76, &smallA) == kIOReturnNoSpace);

            gHasChosen = false;
            IOExternalMethodArguments noChipA{vIn, 3, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(od->externalMethod(76, &noChipA) == kAksError);
            gHasChosen = true;
        }

        // Persistence across service restart (same unique-chip-id succeeds; changed chip-id fails).
        od->release();
        auto *afterBoot = new AppleKeyStore;
        assert(afterBoot->init() && afterBoot->start(nullptr));
        IOUserClient *od2 = openAs(afterBoot, opendirectoryd, 0);
        assert(verifyUser(od2, pwA2, verifierA2, boundToken) == kIOReturnSuccess);
        assert(verifyUser(od2, pwB, verifierB, boundToken) == kIOReturnSuccess);
        checkBlobState(od2, boundToken, 1, 0, uuidTok);
        gChosenChipId.data[0] ^= 1;
        assert(verifyUser(od2, pwB, verifierB, boundToken) == kAksError);
        gChosenChipId.data[0] ^= 1;
        od2->release();
        destroyService(afterBoot);
    }

    // 8. Software EC & KEM reference keys (selector 43): gated on access-keychain-keys or sik.access;
    //    supports P-256 / P-384 and Kyber / ML-KEM oc/osgn/ock/okd/oke/odel/ovk/oskc; strictly rejects attestation ops.
    {
        auto refDict = [](const std::vector<std::pair<std::string, std::vector<uint8_t>>> &rawEntries) {
            std::vector<std::vector<uint8_t>> seqs;
            for (const auto &[k, valTlv] : rawEntries) {
                std::vector<uint8_t> body;
                derTlv(body, 0x0c, std::vector<uint8_t>(k.begin(), k.end()));
                body.insert(body.end(), valTlv.begin(), valTlv.end());
                std::vector<uint8_t> seq;
                derTlv(seq, 0x30, body);
                seqs.push_back(std::move(seq));
            }
            std::sort(seqs.begin(), seqs.end());
            std::vector<uint8_t> all;
            for (const auto &s : seqs)
                all.insert(all.end(), s.begin(), s.end());
            std::vector<uint8_t> out;
            derTlv(out, 0x31, all);
            return out;
        };
        auto derUtf8 = [](const std::string &s) {
            std::vector<uint8_t> out;
            derTlv(out, 0x0c, std::vector<uint8_t>(s.begin(), s.end()));
            return out;
        };
        auto derOct = [](const std::vector<uint8_t> &v) {
            std::vector<uint8_t> out;
            derTlv(out, 0x04, v);
            return out;
        };
        auto derInt = [](int64_t v) {
            uint8_t c[9];
            size_t n = derIntegerContent(v, c);
            std::vector<uint8_t> out;
            derTlv(out, 0x02, std::vector<uint8_t>(c, c + n));
            return out;
        };
        auto callSel43 = [](IOUserClient *c, int64_t bag, const std::vector<uint8_t> &inDer,
                            std::vector<uint8_t> &outDer, bool viaDesc = false) {
            uint64_t h = static_cast<uint64_t>(bag);
            outDer.clear();
            if (viaDesc) {
                IOMemoryDescriptor inD, outD;
                assert(inDer.size() <= sizeof(inD.bytes));
                std::memcpy(inD.bytes, inDer.data(), inDer.size());
                inD.length = inDer.size();
                IOExternalMethodArguments a{&h, 1, nullptr, 0, nullptr, 0, &outD, 0, nullptr, 0, &inD,
                                            static_cast<uint32_t>(inDer.size())};
                IOReturn rc = c->externalMethod(43, &a);
                if (rc == kIOReturnSuccess)
                    outDer.assign(outD.bytes, outD.bytes + a.structureOutputDescriptorSize);
                return rc;
            }
            std::vector<uint8_t> buf(8192, 0);
            IOExternalMethodArguments a{&h, 1, nullptr, 0, buf.data(), static_cast<uint32_t>(buf.size()), nullptr, 0,
                                        inDer.data(), static_cast<uint32_t>(inDer.size())};
            IOReturn rc = c->externalMethod(43, &a);
            if (rc == kIOReturnSuccess)
                outDer.assign(buf.data(), buf.data() + a.structureOutputSize);
            return rc;
        };
        auto unwrapOctet = [](const std::vector<uint8_t> &der, std::vector<uint8_t> &raw) {
            size_t at = 0, len = 0;
            uint8_t tag = 0;
            if (!derHeader(der.data(), der.size(), at, tag, len) || tag != 0x04 || at + len != der.size())
                return false;
            raw.assign(der.data() + at, der.data() + at + len);
            return true;
        };

        MockTask ctkdTask{false, {"com.apple.keystore.access-keychain-keys", "com.apple.keystore.sik.access"}};
        MockTask idsTask{false, {"com.apple.keystore.sik.access"}};
        IOUserClient *ctkd501 = openAs(rebooted, ctkdTask, 501);
        IOUserClient *ctkdSys = openAs(rebooted, ctkdTask, 259);  // _ctkd daemon (UID < 500)
        IOUserClient *ctkd502 = openAs(rebooted, ctkdTask, 502);
        IOUserClient *ids501 = openAs(rebooted, idsTask, 501);
        IOUserClient *deniedClient = openAs(rebooted, plainNonRoot, 501);

        // The ACL of a key that asks for nothing but private key use, as SecAccessControlCreateWithFlags() makes it.
        const std::vector<uint8_t> yes = {0x01, 0x01, 0x01};
        auto withAcl = [&](const std::vector<std::pair<std::string, std::vector<uint8_t>>> &acl) {
            return derOct(refDict({{"acl", refDict(acl)}}));
        };
        const std::vector<uint8_t> edAcl =
            withAcl({{"osgn", yes}, {"ock", yes}, {"okd", yes}, {"oa", yes}, {"odel", yes}});
        const std::vector<uint8_t> create256 = refDict({
            {"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(0x40000007LL)}, {"rko", derInt(0x10)},
            {"ed", edAcl},
        });
        std::vector<uint8_t> blob256, out;
        // Unauthorized caller refused; bad scalar counts refused; bad/cross-UID handles refused.
        assert(callSel43(deniedClient, -6, create256, out) == kIOReturnNotPermitted);
        {
            uint64_t two[2] = {0, 0}, sOut = 0;
            IOExternalMethodArguments badArgs{two, 2, &sOut, 1, nullptr, 0, nullptr, 0,
                                              create256.data(), static_cast<uint32_t>(create256.size())};
            assert(ctkd501->externalMethod(43, &badArgs) == kIOReturnBadArgument);
        }
        assert(callSel43(ctkd501, -502, create256, out) == kAksError);
        assert(callSel43(ctkdSys, -2, create256, out) == kAksError);
        // sik.access-only client (ids501) must NOT widen any other selector (including 142) and must be denied handle -6.
        assert(callSel43(ids501, -6, create256, out) == kIOReturnNotPermitted);
        for (uint32_t deniedSel : {2u, 3u, 4u, 5u, 6u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 23u, 32u, 40u,
                                   74u, 75u, 76u, 77u, 78u, 84u, 85u, 142u, 160u}) {
            uint64_t dummyIn[12]{}, dummyOut[2]{};
            uint8_t dummyBuf[64]{};
            IOExternalMethodArguments da{dummyIn, 1, dummyOut, 1, dummyBuf, sizeof(dummyBuf), nullptr, 0, dummyBuf, 16};
            assert(ids501->externalMethod(deniedSel, &da) == kIOReturnNotPermitted);
        }
        {
            const std::vector<uint8_t> gpDer = refDict({{"gp", derInt(60)}});
            uint64_t cfgIn[3] = {0, reinterpret_cast<uintptr_t>(gpDer.data()), gpDer.size()};
            IOExternalMethodArguments cfgA{cfgIn, 3};
            assert(ids501->externalMethod(30, &cfgA) == kIOReturnNotPermitted);
        }

        // Create P-256 ref-key via descriptor I/O on user bag (-3 -> UID 501), verify structure + echoed ed/rko.
        assert(callSel43(ctkd501, -3, create256, blob256, true) == kIOReturnSuccess);
        bool found = false;
        uint8_t tag = 0;
        DerSlice rkBody{}, rkTlv{}, edBody{}, edTlv{}, pubBody{}, pubTlv{};
        assert(derDictLookup(blob256.data(), blob256.size(), "rk", found, tag, rkBody, rkTlv) && found && tag == 0x31);
        assert(derDictLookup(blob256.data(), blob256.size(), "ed", found, tag, edBody, edTlv) && found);
        assert(edTlv.len == edAcl.size() && std::memcmp(edTlv.data, edAcl.data(), edAcl.size()) == 0);
        assert(derDictLookup(rkTlv.data, rkTlv.len, "pub", found, tag, pubBody, pubTlv) && found && tag == 0x04 &&
               pubBody.len == 65 && pubBody.data[0] == 0x04);
        std::vector<uint8_t> pub256(pubBody.data, pubBody.data + pubBody.len);

        // Sign digest ("osgn") via -501 and -2 (same UID 501 scope) and cross-verify with independent OpenSSL verify.
        uint8_t digest[32]{};
        for (size_t i = 0; i < sizeof(digest); ++i)
            digest[i] = static_cast<uint8_t>(0xa5 ^ i);
        const std::vector<uint8_t> signReq = refDict({
            {"o", derUtf8("osgn")}, {"rk", blob256}, {"d", derOct(std::vector<uint8_t>(digest, digest + 32))},
        });
        std::vector<uint8_t> sigDer, sigRaw;
        assert(callSel43(ctkd501, -501, signReq, sigDer, true) == kIOReturnSuccess);
        assert(unwrapOctet(sigDer, sigRaw) && sigRaw.size() >= 64 && sigRaw[0] == 0x30);
        {
            EVP_PKEY *pubKey = host_ccec::makeKey(&host_ccec::kCp256, pub256.data(), pub256.size(), nullptr, 0);
            assert(pubKey);
            EVP_PKEY_CTX *vctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pubKey, nullptr);
            assert(vctx && EVP_PKEY_verify_init(vctx) > 0);
            assert(EVP_PKEY_verify(vctx, sigRaw.data(), sigRaw.size(), digest, sizeof(digest)) == 1);
            sigRaw[sigRaw.size() - 1] ^= 1;
            assert(EVP_PKEY_verify(vctx, sigRaw.data(), sigRaw.size(), digest, sizeof(digest)) != 1);
            EVP_PKEY_CTX_free(vctx);
            EVP_PKEY_free(pubKey);
        }
        // sik.access caller (identityservicesd, UID 501) can also sign via -2; UID 502 & system bag (-6) fail.
        assert(callSel43(ids501, -2, signReq, sigDer) == kIOReturnSuccess);
        assert(callSel43(ctkd502, -502, signReq, out) == kAksError);
        assert(callSel43(ctkd501, -6, signReq, out) == kAksError);

        // ECDH ("ock") against an independent OpenSSL P-256 peer: uncompressed (65B), compressed (33B), compact (32B).
        {
            host_ccec::Ctx peer{};
            assert(ccec_compact_generate_key(ccec_cp_256(), ccrng(nullptr), &peer) == 0);
            uint8_t peerFull[97]{};
            ccec_x963_export(1, peerFull, &peer);
            assert(peerFull[0] == 0x04);
            std::vector<uint8_t> peerUncomp(peerFull, peerFull + 65);
            std::vector<uint8_t> peerComp(33);
            peerComp[0] = (peerFull[64] & 1) ? 0x03 : 0x02;
            std::memcpy(peerComp.data() + 1, peerFull + 1, 32);
            std::vector<uint8_t> peerCompact(peerFull + 1, peerFull + 33);

            // Compute expected shared secret from peer's side using ref-key's public key.
            host_ccec::Ctx refPubCtx{};
            assert(ccec_x963_import_pub(ccec_cp_256(), pub256.size(), pub256.data(), &refPubCtx) == 0);
            uint8_t expectedSec[32]{};
            size_t expLen = sizeof(expectedSec);
            assert(ccecdh_compute_shared_secret(&peer, &refPubCtx, &expLen, expectedSec, ccrng(nullptr)) == 0 &&
                   expLen == 32);

            for (const auto &peerBytes : {peerUncomp, peerComp, peerCompact}) {
                const std::vector<uint8_t> ecdhReq = refDict({
                    {"o", derUtf8("ock")}, {"rk", blob256}, {"pub", derOct(peerBytes)},
                });
                std::vector<uint8_t> secDer, secRaw;
                assert(callSel43(ctkd501, -501, ecdhReq, secDer) == kIOReturnSuccess);
                assert(unwrapOctet(secDer, secRaw) && secRaw.size() == 32);
                assert(std::memcmp(secRaw.data(), expectedSec, 32) == 0);
            }
            const std::vector<uint8_t> badPeerReq = refDict({
                {"o", derUtf8("ock")}, {"rk", blob256}, {"pub", derOct({1, 2, 3})},
            });
            assert(callSel43(ctkd501, -501, badPeerReq, out) == kIOReturnBadArgument);
        }

        // Validate ("ovk"), delete ("odel"), and rewrap class ("oskc") over descriptor I/O too.
        assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", blob256}}), out, true) ==
                   kIOReturnSuccess &&
               out.empty());
        assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("odel")}, {"rk", blob256}}), out, true) ==
                   kIOReturnSuccess &&
               out.empty());
        std::vector<uint8_t> blobReclassed;
        assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oskc")}, {"rk", blob256}, {"bc", derInt(8)}}),
                         blobReclassed, true) == kIOReturnSuccess);
        // Verify oskc preserves "ed" and updates "bc" to 8, and rejects missing/invalid/WKU classes.
        {
            DerSlice rRkB{}, rRkT{}, rEdB{}, rEdT{}, rBcB{}, rBcT{};
            int64_t newBcVal = 0;
            assert(derDictLookup(blobReclassed.data(), blobReclassed.size(), "rk", found, tag, rRkB, rRkT) && found);
            assert(derDictLookup(blobReclassed.data(), blobReclassed.size(), "ed", found, tag, rEdB, rEdT) && found &&
                   rEdT.len == edAcl.size() && std::memcmp(rEdT.data, edAcl.data(), edAcl.size()) == 0);
            assert(derDictLookup(rRkT.data, rRkT.len, "bc", found, tag, rBcB, rBcT) && found && tag == 0x02 &&
                   decodeDerInt64(rBcB.data, rBcB.len, newBcVal) && newBcVal == 8);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oskc")}, {"rk", blob256}}), out) ==
                   kIOReturnBadArgument);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oskc")}, {"rk", blob256}, {"bc", derInt(0)}}),
                             out) == kIOReturnBadArgument);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oskc")}, {"rk", blob256}, {"bc", derInt(20)}}),
                             out) == kIOReturnNotPermitted);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(0)}}),
                             out) == kIOReturnBadArgument);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(20)}}),
                             out) == kIOReturnNotPermitted);
        }
        assert(callSel43(ctkd501, -501,
                         refDict({{"o", derUtf8("osgn")}, {"rk", blobReclassed},
                                  {"d", derOct(std::vector<uint8_t>(digest, digest + 32))}}),
                         sigDer) == kIOReturnSuccess);

        // Adversarial DER structure checks: bare inner dict, "ad" ACL smuggling, unknown keys, duplicate keys,
        // and tampering of every inner field (bc, kt, rko, kid, pub, pd, ed).
        {
            // Bare inner "rk" dict (without outer { "rk": ... } wrapper) must be rejected.
            std::vector<uint8_t> bareInner(rkTlv.data, rkTlv.data + rkTlv.len);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", bareInner}}), out) ==
                   kIOReturnBadArgument);

            // Key created without "ed": smuggling top-level "ad" (auth_data ACL fallback) or extra outer key fails.
            std::vector<uint8_t> blobNoEd;
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(7)}}),
                             blobNoEd) == kIOReturnSuccess);
            DerSlice noEdRkB{}, noEdRkT{};
            assert(derDictLookup(blobNoEd.data(), blobNoEd.size(), "rk", found, tag, noEdRkB, noEdRkT) && found);
            std::vector<uint8_t> innerNoEd(noEdRkT.data, noEdRkT.data + noEdRkT.len);
            std::vector<uint8_t> smuggledAd = refDict({{"rk", innerNoEd}, {"ad", edAcl}});
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", smuggledAd}}), out) ==
                   kIOReturnBadArgument);
            std::vector<uint8_t> extraOuter = refDict({{"rk", innerNoEd}, {"xx", derInt(1)}});
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", extraOuter}}), out) ==
                   kIOReturnBadArgument);
            std::vector<uint8_t> dupOuter = refDict({{"rk", innerNoEd}, {"rk", innerNoEd}});
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", dupOuter}}), out) ==
                   kIOReturnBadArgument);

            // Helper to parse inner rk dict into editable key->TLV map for field-level tamper & extra/dup key tests.
            auto extractInner = [&](const std::vector<uint8_t> &outerBlob) {
                std::vector<std::pair<std::string, std::vector<uint8_t>>> fields;
                DerSlice iB{}, iT{};
                assert(derDictLookup(outerBlob.data(), outerBlob.size(), "rk", found, tag, iB, iT) && found);
                size_t at = 0, sLen = 0;
                uint8_t t = 0;
                assert(derHeader(iT.data, iT.len, at, t, sLen) && t == 0x31);
                while (at < iT.len) {
                    size_t qLen = 0, kLen = 0, vLen = 0;
                    uint8_t vt = 0;
                    assert(derHeader(iT.data, iT.len, at, t, qLen) && t == 0x30);
                    const size_t qEnd = at + qLen;
                    assert(derHeader(iT.data, qEnd, at, t, kLen) && t == 0x0c);
                    std::string k(reinterpret_cast<const char *>(iT.data + at), kLen);
                    at += kLen;
                    const size_t vStart = at;
                    assert(derHeader(iT.data, qEnd, at, vt, vLen) && at + vLen == qEnd);
                    fields.emplace_back(std::move(k), std::vector<uint8_t>(iT.data + vStart, iT.data + qEnd));
                    at = qEnd;
                }
                return fields;
            };
            const auto baseFields = extractInner(blob256);
            // Unknown inner key and duplicate inner key rejected.
            {
                auto withExtra = baseFields;
                withExtra.emplace_back("zz", derInt(1));
                std::vector<uint8_t> badBlob = refDict({{"rk", refDict(withExtra)}, {"ed", edAcl}});
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", badBlob}}), out) == kAksError);

                auto withDup = baseFields;
                withDup.emplace_back("kv", derInt(1));
                std::vector<uint8_t> dupBlob = refDict({{"rk", refDict(withDup)}, {"ed", edAcl}});
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", dupBlob}}), out) == kAksError);
            }
            // Tampering each inner field (bc, kt, rko, kid, pub, pd) individually fails MAC verification.
            for (const char *fieldName : {"bc", "kt", "rko", "kid", "pub", "pd"}) {
                auto mod = baseFields;
                bool touched = false;
                for (auto &[k, v] : mod) {
                    if (k == fieldName) {
                        if (k == "bc")
                            v = derInt(8);
                        else if (k == "kt")
                            v = derInt(5);
                        else if (k == "rko")
                            v = derInt(0x11);
                        else
                            v.back() ^= 1;
                        touched = true;
                    }
                }
                assert(touched);
                std::vector<uint8_t> badBlob = refDict({{"rk", refDict(mod)}, {"ed", edAcl}});
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", badBlob}}), out) == kAksError);
            }
            // Forged blobs carrying kt=6 or rko & 0x40 must return kAksUnsupported on all ref-key ops.
            for (const char *kind : {"kt6", "rko40"}) {
                auto mod = baseFields;
                for (auto &[k, v] : mod) {
                    if (std::strcmp(kind, "kt6") == 0 && k == "kt")
                        v = derInt(6);
                    if (std::strcmp(kind, "rko40") == 0 && k == "rko")
                        v = derInt(0x40);
                }
                std::vector<uint8_t> forged = refDict({{"rk", refDict(mod)}, {"ed", edAcl}});
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", forged}}), out) ==
                       kAksUnsupported);
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("odel")}, {"rk", forged}}), out) ==
                       kAksUnsupported);
                assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oskc")}, {"rk", forged}, {"bc", derInt(8)}}),
                                 out) == kAksUnsupported);
                assert(callSel43(ctkd501, -501,
                                 refDict({{"o", derUtf8("osgn")}, {"rk", forged},
                                          {"d", derOct(std::vector<uint8_t>(digest, digest + 32))}}),
                                 out) == kAksUnsupported);
                assert(callSel43(ctkd501, -501,
                                 refDict({{"o", derUtf8("ock")}, {"rk", forged}, {"pub", derOct(pub256)}}), out) ==
                       kAksUnsupported);
                assert(callSel43(ctkd501, -501,
                                 refDict({{"o", derUtf8("okd")}, {"rk", forged}, {"d", derOct(std::vector<uint8_t>(32, 1))}}),
                                 out) == kAksUnsupported);
                assert(callSel43(ctkd501, -501,
                                 refDict({{"o", derUtf8("oke")}, {"rk", forged}, {"pub", derOct(pub256)}}), out) ==
                       kAksUnsupported);
            }
        }

        // Tampering external data "ed" ACL fails MAC verification; stripping "ed" also fails MAC verification.
        {
            std::vector<uint8_t> tampered = blob256;
            const size_t aclPos = static_cast<size_t>(
                std::search(tampered.begin(), tampered.end(), edAcl.begin(), edAcl.end()) - tampered.begin());
            assert(aclPos < tampered.size());
            tampered[aclPos + edAcl.size() - 1] ^= 1;
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", tampered}}), out) == kAksError);
            std::vector<uint8_t> stripped = refDict({{"rk", std::vector<uint8_t>(rkTlv.data, rkTlv.data + rkTlv.len)}});
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", stripped}}), out) == kAksError);
        }

        // Handle 0 isolates UID >= 500 to caller's unlocked user bag (matches -3 / -uid) and blocks cross-UID & locked.
        {
            std::vector<uint8_t> blobH0;
            assert(callSel43(ctkd501, 0, create256, blobH0) == kIOReturnSuccess);
            const std::vector<uint8_t> signH0 = refDict({
                {"o", derUtf8("osgn")}, {"rk", blobH0}, {"d", derOct(std::vector<uint8_t>(digest, digest + 32))},
            });
            assert(callSel43(ctkd501, -501, signH0, sigDer) == kIOReturnSuccess);
            assert(callSel43(ctkd502, 0, signH0, out) == kAksError);
            assert(callSel43(ctkdSys, 0, signH0, out) == kAksError);
        }

        // Locked user bag blocks user ref-key operations on both -501 and 0 until unlocked.
        {
            IOExternalMethodArguments lk{&h501, 1};
            assert(aksd2->externalMethod(13, &lk) == kIOReturnSuccess);
            assert(callSel43(ctkd501, -501, signReq, out) == kAksError);
            assert(callSel43(ctkd501, 0, signReq, out) == kAksError);
            uint64_t unlkIn[3] = {h501, 0, 0};
            IOExternalMethodArguments ulk{unlkIn, 3};
            assert(aksd2->externalMethod(12, &ulk) == kIOReturnSuccess);
            assert(callSel43(ctkd501, -501, signReq, out) == kIOReturnSuccess);
            assert(callSel43(ctkd501, 0, signReq, out) == kIOReturnSuccess);
        }

        // An ACL that asks for more than use is refused, for every kind of key.
        for (int64_t kt : {4, 7, 10, 14}) {
            auto create = [&](const std::vector<uint8_t> &ed) {
                return callSel43(ctkd501, -501,
                                 refDict({{"o", derUtf8("oc")}, {"kt", derInt(kt)}, {"bc", derInt(7)}, {"ed", ed}}), out);
            };
            assert(create(withAcl({{"dacl", yes}})) == kIOReturnSuccess);
            assert(create(derOct({})) == kIOReturnSuccess);
            // .userPresence, .biometryAny, .applicationPassword, an operation switched off, a malformed ACL.
            const std::vector<uint8_t> presence = refDict({{"cpo", derUtf8("DeviceOwnerAuthentication")}});
            assert(create(withAcl({{"osgn", presence}, {"ock", presence}, {"odel", yes}})) == kIOReturnUnsupportedMode);
            assert(create(withAcl({{"osgn", refDict({{"cbio", refDict({})}})}})) == kIOReturnUnsupportedMode);
            assert(create(withAcl({{"osgn", yes}, {"prp", yes}})) == kIOReturnUnsupportedMode);
            assert(create(withAcl({{"osgn", {0x01, 0x01, 0x00}}})) == kIOReturnUnsupportedMode);
            assert(create(derOct(refDict({{"acl", yes}}))) == kIOReturnUnsupportedMode);
            assert(create(derOct(refDict({{"acl", refDict({})}, {"acl", refDict({{"prp", yes}})}}))) == kIOReturnUnsupportedMode);
            assert(create(refDict({{"acl", refDict({{"osgn", yes}})}})) == kIOReturnBadArgument);
        }

        // Boundary inputs: ed at 4096 B (accepted) vs 4097 B (rejected), digest len 0 / 129, off-curve / wrong-curve peer.
        {
            // 0x04 0x82 0x0f 0xfc + 4092 bytes = exact 4096-byte TLV; + 4093 bytes = 4097-byte TLV.
            std::vector<uint8_t> ed4096 = derOct(std::vector<uint8_t>(4092, 0x42));
            std::vector<uint8_t> ed4097 = derOct(std::vector<uint8_t>(4093, 0x42));
            assert(ed4096.size() == 4096 && ed4097.size() == 4097);
            std::vector<uint8_t> bigBlob;
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(7)}, {"ed", ed4096}}),
                             bigBlob, true) == kIOReturnSuccess);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("ovk")}, {"rk", bigBlob}}), out, true) ==
                   kIOReturnSuccess);
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(7)}, {"ed", ed4097}}),
                             out, true) == kIOReturnBadArgument);

            // Empty and oversized (> 128 B) digests rejected.
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("osgn")}, {"rk", blob256}, {"d", derOct({})}}),
                             out) == kIOReturnBadArgument);
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("osgn")}, {"rk", blob256}, {"d", derOct(std::vector<uint8_t>(129, 1))}}),
                             out) == kIOReturnBadArgument);

            // Off-curve P-256 point (0x04 || zeros) and wrong-curve P-384 pubkey rejected by ock.
            std::vector<uint8_t> offCurve(65, 0);
            offCurve[0] = 0x04;
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("ock")}, {"rk", blob256}, {"pub", derOct(offCurve)}}),
                             out) == kAksError);
            std::vector<uint8_t> wrongCurveLen(97, 0);
            wrongCurveLen[0] = 0x04;
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("ock")}, {"rk", blob256}, {"pub", derOct(wrongCurveLen)}}),
                             out) == kIOReturnBadArgument);
        }

        // Compact EC key types kt=5 (P-256) and kt=8 (P-384) create + sign + verify.
        for (int64_t kt : {int64_t(5), int64_t(8)}) {
            const bool is384 = (kt == 8);
            const size_t primeBytes = is384 ? 48u : 32u;
            const size_t pubBytes = 1 + 2 * primeBytes;
            const ccec_cp *cp = is384 ? &host_ccec::kCp384 : &host_ccec::kCp256;
            std::vector<uint8_t> cBlob;
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(kt)}, {"bc", derInt(7)}}),
                             cBlob) == kIOReturnSuccess);
            DerSlice cRkB{}, cRkT{}, cPubB{}, cPubT{};
            assert(derDictLookup(cBlob.data(), cBlob.size(), "rk", found, tag, cRkB, cRkT) && found);
            assert(derDictLookup(cRkT.data, cRkT.len, "pub", found, tag, cPubB, cPubT) && found &&
                   cPubB.len == pubBytes);
            std::vector<uint8_t> d(primeBytes, 0x5c);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("osgn")}, {"rk", cBlob}, {"d", derOct(d)}}),
                             sigDer) == kIOReturnSuccess);
            assert(unwrapOctet(sigDer, sigRaw));
            EVP_PKEY *pk = host_ccec::makeKey(cp, cPubB.data, cPubB.len, nullptr, 0);
            EVP_PKEY_CTX *vc = EVP_PKEY_CTX_new_from_pkey(nullptr, pk, nullptr);
            assert(pk && vc && EVP_PKEY_verify_init(vc) > 0 &&
                   EVP_PKEY_verify(vc, sigRaw.data(), sigRaw.size(), d.data(), d.size()) == 1);
            EVP_PKEY_CTX_free(vc);
            EVP_PKEY_free(pk);
        }

        // Software KEM reference keys: kt=9/10 (Kyber-768/1024) and kt=13/14 (ML-KEM-768/1024).
        // Verify oc -> oke (DER dict {d, ock}) -> okd (raw 32-byte secret) -> ovk / oskc / odel,
        // cross-UID rejection, invalid kt=11/12 rejection, and EC/KEM op mismatch rejection.
        {
            struct KemSpec {
                int64_t kt;
                size_t pubLen;
                size_t encLen;
            };
            const KemSpec specs[] = {
                {9, 1184, 1088},
                {10, 1568, 1568},
                {13, 1184, 1088},
                {14, 1568, 1568},
            };
            for (const KemSpec &s : specs) {
                std::vector<uint8_t> kBlob;
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("oc")}, {"kt", derInt(s.kt)}, {"bc", derInt(8)}}),
                                 kBlob, true) == kIOReturnSuccess);
                DerSlice kRkB{}, kRkT{}, kPubB{}, kPubT{};
                assert(derDictLookup(kBlob.data(), kBlob.size(), "rk", found, tag, kRkB, kRkT) && found);
                assert(derDictLookup(kRkT.data, kRkT.len, "pub", found, tag, kPubB, kPubT) && found &&
                       kPubB.len == s.pubLen);
                std::vector<uint8_t> kPub(kPubB.data, kPubB.data + kPubB.len);

                // Encapsulate ("oke") -> DER dict { "d": ct, "ock": secret }.
                std::vector<uint8_t> encDer;
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("oke")}, {"rk", kBlob}, {"pub", derOct(kPub)}}),
                                 encDer, true) == kIOReturnSuccess);
                DerSlice ctB{}, ctT{}, ssB{}, ssT{};
                assert(derDictLookup(encDer.data(), encDer.size(), "d", found, tag, ctB, ctT) && found &&
                       tag == 0x04 && ctB.len == s.encLen);
                assert(derDictLookup(encDer.data(), encDer.size(), "ock", found, tag, ssB, ssT) && found &&
                       tag == 0x04 && ssB.len == 32);
                std::vector<uint8_t> ct(ctB.data, ctB.data + ctB.len);
                std::vector<uint8_t> expectedSs(ssB.data, ssB.data + ssB.len);

                // Decapsulate ("okd") -> raw 32-byte shared secret (matching aks_ref_key_decapsulate ABI).
                std::vector<uint8_t> decSs;
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("okd")}, {"rk", kBlob}, {"d", derOct(ct)}}),
                                 decSs, true) == kIOReturnSuccess);
                assert(decSs == expectedSs);

                // Reclass ("oskc"), validate ("ovk"), decapsulate again, and delete ("odel").
                std::vector<uint8_t> kReclassed;
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("oskc")}, {"rk", kBlob}, {"bc", derInt(10)}}),
                                 kReclassed, true) == kIOReturnSuccess);
                assert(callSel43(ids501, -3, refDict({{"o", derUtf8("ovk")}, {"rk", kReclassed}}), out, true) ==
                       kIOReturnSuccess);
                decSs.clear();
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("okd")}, {"rk", kReclassed}, {"d", derOct(ct)}}),
                                 decSs, true) == kIOReturnSuccess);
                assert(decSs == expectedSs);
                assert(callSel43(ids501, -3, refDict({{"o", derUtf8("odel")}, {"rk", kReclassed}}), out, true) ==
                       kIOReturnSuccess);

                // Negative checks: wrong ciphertext length, wrong UID, EC ops on KEM key.
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("okd")}, {"rk", kBlob}, {"d", derOct({1, 2, 3})}}),
                                 out, true) == kIOReturnBadArgument);
                assert(callSel43(ctkd502, -502,
                                 refDict({{"o", derUtf8("okd")}, {"rk", kBlob}, {"d", derOct(ct)}}),
                                 out, true) == kAksError);
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("osgn")}, {"rk", kBlob},
                                          {"d", derOct(std::vector<uint8_t>(digest, digest + 32))}}),
                                 out, true) == kAksError);
                assert(callSel43(ids501, -3,
                                 refDict({{"o", derUtf8("ock")}, {"rk", kBlob}, {"pub", derOct(pub256)}}),
                                 out, true) == kAksError);
            }
            // Invalid 26C62 aks_key_type slots 11 and 12 stay rejected; KEM ops on EC key rejected.
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(11)}, {"bc", derInt(7)}}),
                             out) == kAksUnsupported);
            assert(callSel43(ctkd501, -501, refDict({{"o", derUtf8("oc")}, {"kt", derInt(12)}, {"bc", derInt(7)}}),
                             out) == kAksUnsupported);
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("okd")}, {"rk", blob256}, {"d", derOct(std::vector<uint8_t>(32, 1))}}),
                             out) == kAksError);
            assert(callSel43(ctkd501, -501,
                             refDict({{"o", derUtf8("oke")}, {"rk", blob256}, {"pub", derOct(pub256)}}),
                             out) == kAksError);
        }

        // P-384 on system bag (-6 and _ctkd -3 -> scopeUid 0): create + sign + OpenSSL verify.
        {
            const std::vector<uint8_t> create384 = refDict({
                {"o", derUtf8("oc")}, {"kt", derInt(7)}, {"bc", derInt(4)},
            });
            std::vector<uint8_t> blob384;
            assert(callSel43(ctkdSys, -6, create384, blob384) == kIOReturnSuccess);
            assert(derDictLookup(blob384.data(), blob384.size(), "rk", found, tag, rkBody, rkTlv) && found);
            assert(derDictLookup(rkTlv.data, rkTlv.len, "pub", found, tag, pubBody, pubTlv) && found &&
                   pubBody.len == 97 && pubBody.data[0] == 0x04);
            uint8_t d48[48]{};
            for (size_t i = 0; i < sizeof(d48); ++i)
                d48[i] = static_cast<uint8_t>(i + 1);
            const std::vector<uint8_t> sign384 = refDict({
                {"o", derUtf8("osgn")}, {"rk", blob384}, {"d", derOct(std::vector<uint8_t>(d48, d48 + 48))},
            });
            assert(callSel43(ctkdSys, -3, sign384, sigDer) == kIOReturnSuccess);
            assert(unwrapOctet(sigDer, sigRaw));
            EVP_PKEY *pubKey = host_ccec::makeKey(&host_ccec::kCp384, pubBody.data, pubBody.len, nullptr, 0);
            EVP_PKEY_CTX *vctx = EVP_PKEY_CTX_new_from_pkey(nullptr, pubKey, nullptr);
            assert(pubKey && vctx && EVP_PKEY_verify_init(vctx) > 0);
            assert(EVP_PKEY_verify(vctx, sigRaw.data(), sigRaw.size(), d48, sizeof(d48)) == 1);
            EVP_PKEY_CTX_free(vctx);
            EVP_PKEY_free(pubKey);
        }

        // Hardware attestation ops and attestation key types / options stay strictly rejected (kAksUnsupported).
        for (const char *attestOp : {"oa", "osa", "osc", "oga", "oska", "oskc2", "oskgp", "osko", "osks"}) {
            const std::vector<uint8_t> req = refDict({{"o", derUtf8(attestOp)}, {"rk", blob256}});
            assert(callSel43(ctkd501, -6, req, out) == kAksUnsupported);
        }
        assert(callSel43(ctkd501, -6, refDict({{"o", derUtf8("oc")}, {"kt", derInt(6)}, {"bc", derInt(4)}}), out) ==
               kAksUnsupported);
        assert(callSel43(ctkd501, -6,
                         refDict({{"o", derUtf8("oc")}, {"kt", derInt(4)}, {"bc", derInt(4)}, {"rko", derInt(0x40)}}),
                         out) == kAksUnsupported);

        // Extra negative tests: oke with wrong-length pub, forged kt=6/rko&0x40 on okd/oke, undersized output.
        {
            std::vector<uint8_t> kBlobNeg;
            assert(callSel43(ids501, -3, refDict({{"o", derUtf8("oc")}, {"kt", derInt(10)}, {"bc", derInt(8)}}),
                             kBlobNeg, true) == kIOReturnSuccess);
            assert(callSel43(ids501, -3,
                             refDict({{"o", derUtf8("oke")}, {"rk", kBlobNeg}, {"pub", derOct({1, 2, 3})}}), out,
                             true) == kIOReturnBadArgument);

            // Undersized output buffer returns kIOReturnNoSpace on oc and osgn.
            uint64_t h501u = static_cast<uint64_t>(static_cast<int64_t>(-501));
            uint8_t tiny[4]{};
            IOExternalMethodArguments smallOc{&h501u, 1, nullptr, 0, tiny, sizeof(tiny), nullptr, 0,
                                              create256.data(), static_cast<uint32_t>(create256.size())};
            assert(ctkd501->externalMethod(43, &smallOc) == kIOReturnNoSpace);
            IOExternalMethodArguments smallSign{&h501u, 1, nullptr, 0, tiny, sizeof(tiny), nullptr, 0,
                                                signReq.data(), static_cast<uint32_t>(signReq.size())};
            assert(ctkd501->externalMethod(43, &smallSign) == kIOReturnNoSpace);
        }

        // A stored key needs the value this installation keeps for root alone: the chip ID and the UID, which anyone can
        // read, do not open it elsewhere.
        {
            const std::string secret = "/private/var/db/piano-keystore-secret";
            const MockFile kept = gFiles.at(secret);
            assert(kept.bytes.size() == 32 && kept.uid == 0 && kept.mode == 0600);
            // SIGNS with blob256, and MAKES another key, after a start of a service that finds FILE there.
            auto afterStart = [&](const MockFile *file, bool signs, bool makes) {
                if (file)
                    gFiles[secret] = *file;
                else
                    gFiles.erase(secret);
                auto *started = new AppleKeyStore;
                assert(started->init());
                IOUserClient *client = openAs(started, ctkdTask, 501);
                assert((callSel43(client, -501, signReq, out) == kIOReturnSuccess) == signs);
                assert((callSel43(client, -501, create256, out) == kIOReturnSuccess) == makes);
                client->release();
                destroyService(started);
            };
            afterStart(&kept, true, true);
            afterStart(nullptr, false, true);
            assert(gFiles.at(secret).bytes.size() == 32 && gFiles.at(secret).bytes != kept.bytes);
            const MockFile empty{{}, 0, 0600}, cut{{1, 2, 3}, 0, 0600}, readable{kept.bytes, 0, 0644}, users{kept.bytes, 501, 0600};
            afterStart(&empty, false, true);
            for (const MockFile *unusable : {&cut, &readable, &users}) {
                afterStart(unusable, false, false);
                assert(gFiles.at(secret).bytes == unusable->bytes);
            }
            gDataMounted = false;
            afterStart(nullptr, false, false);
            gDataMounted = true;
        }

        ctkd501->release();
        ctkdSys->release();
        ctkd502->release();
        ids501->release();
        deniedClient->release();
    }

    // com.apple.keystore.device.uuid (sharingd): allows reading the device keybag UUID (selector 23, bag 0)
    // while keeping user bags, get_system (selector 14), and key wrapping closed; selector 142 reads user bag -501.
    {
        MockTask sharingTask{false, {"com.apple.keystore.device.uuid"}};
        IOUserClient *sharingd = openAs(rebooted, sharingTask, 501);
        assert(sharingd);
        uint64_t bag0 = 0;
        uint8_t uuidOut[16]{};
        IOExternalMethodArguments u0{&bag0, 1, nullptr, 0, uuidOut, sizeof(uuidOut)};
        assert(sharingd->externalMethod(23, &u0) == kIOReturnSuccess && u0.structureOutputSize == 16);
        uint8_t expectedUuid[16]{};
        IOExternalMethodArguments uRef{&bag0, 1, nullptr, 0, expectedUuid, sizeof(expectedUuid)};
        assert(secd501r->externalMethod(23, &uRef) == kIOReturnSuccess && uRef.structureOutputSize == 16);
        assert(std::memcmp(uuidOut, expectedUuid, 16) == 0);

        uint64_t userBag = static_cast<uint64_t>(static_cast<int64_t>(-501));
        IOExternalMethodArguments uUser{&userBag, 1, nullptr, 0, uuidOut, sizeof(uuidOut)};
        assert(sharingd->externalMethod(23, &uUser) == kAksError);

        uint64_t sOut = 0;
        IOExternalMethodArguments gs{nullptr, 0, &sOut, 1, nullptr, 0};
        assert(sharingd->externalMethod(14, &gs) == kIOReturnNotPermitted);
        sharingd->release();

        MockTask infoOnly{false, {"com.apple.keystore.info"}};
        IOUserClient *info501 = openAs(rebooted, infoOnly, 501);
        uint8_t stBuf[160]{};
        IOExternalMethodArguments q501{&userBag, 1, nullptr, 0, stBuf, sizeof(stBuf)};
        assert(info501->externalMethod(142, &q501) == kAksNotFound);
        info501->release();

        MockTask infoKeys{false, {"com.apple.keystore.info", "com.apple.keystore.access-keychain-keys"}};
        IOUserClient *infoKeys501 = openAs(rebooted, infoKeys, 501);
        assert(infoKeys501->externalMethod(142, &q501) == kIOReturnSuccess);
        std::map<std::string, int64_t> dec;
        assert(decodeDerState(stBuf, q501.structureOutputSize, dec) && dec["bh"] == -501 && dec["sls"] == 0);
        uint64_t otherBag = static_cast<uint64_t>(static_cast<int64_t>(-502));
        IOExternalMethodArguments q502{&otherBag, 1, nullptr, 0, stBuf, sizeof(stBuf)};
        assert(infoKeys501->externalMethod(142, &q502) == kAksNotFound);
        infoKeys501->release();
    }

    // Selector 42 (_aks_verify_password): counts {1,4,5}, entitlement gate on bag 0 or <= -10,
    // staging/small handle safety, 2-item LE 4-byte-aligned packed array edge cases, buffer wiping,
    // verified 0xe00002ce vs 0xe00002d8 error mapping, and rate limiting.
    {
        auto appendLe32 = [](std::vector<uint8_t> &out, uint32_t v) {
            out.push_back(static_cast<uint8_t>(v));
            out.push_back(static_cast<uint8_t>(v >> 8));
            out.push_back(static_cast<uint8_t>(v >> 16));
            out.push_back(static_cast<uint8_t>(v >> 24));
        };
        auto packVerify = [&](const std::vector<uint8_t> &pw, const std::vector<uint8_t> &aux, uint8_t padByte = 0) {
            std::vector<uint8_t> buf;
            appendLe32(buf, 2u);
            for (const std::vector<uint8_t> *item : {&pw, &aux}) {
                appendLe32(buf, static_cast<uint32_t>(item->size()));
                buf.insert(buf.end(), item->begin(), item->end());
                const size_t pad = (size_t(0) - item->size()) & size_t(3);
                buf.insert(buf.end(), pad, padByte);
            }
            return buf;
        };
        auto bytesOf = [](const char *s) {
            return std::vector<uint8_t>(reinterpret_cast<const uint8_t *>(s),
                                        reinterpret_cast<const uint8_t *>(s) + std::strlen(s));
        };
        auto callVerify4 = [](IOUserClient *c, uint64_t handle, uint64_t flag1, const void *ptr, uint64_t len) {
            uint64_t in[4] = {handle, flag1, reinterpret_cast<uintptr_t>(ptr), len};
            IOExternalMethodArguments args{in, 4};
            return c->externalMethod(42, &args);
        };
        auto callVerify5 = [](IOUserClient *c, uint64_t handle, uint64_t flag1, const void *ptr, uint64_t len,
                              uint64_t flag2) {
            uint64_t in[5] = {handle, flag1, reinterpret_cast<uintptr_t>(ptr), len, flag2};
            IOExternalMethodArguments args{in, 5};
            return c->externalMethod(42, &args);
        };
        auto u64h = [](int32_t h) { return static_cast<uint64_t>(static_cast<int64_t>(h)); };

        // Pure helper contracts.
        assert(verifyPasswordOptions(0, 0) == 0x200u);
        assert(verifyPasswordOptions(1, 0) == 0x280u);
        assert(verifyPasswordOptions(0, 1) == 0x300u);
        assert(verifyPasswordOptions(7, 9) == 0x380u);
        assert(mapVerifyPasswordError(kAksSepUnavailableError) == kIOReturnNotReady);
        assert(mapVerifyPasswordError(kAksAuthError) == static_cast<IOReturn>(0xe00002ce));
        assert(mapVerifyPasswordError(kIOReturnSuccess) == kIOReturnSuccess);
        assert(mapVerifyPasswordError(kIOReturnBadArgument) == kIOReturnBadArgument);

        // Fresh service instance keeps throttle state isolated from earlier tests.
        auto *verifySvc = new AppleKeyStore;
        assert(verifySvc->init());
        installUsers(sample("User"));
        gSessionUid = 501;

        MockTask verifyOnlyTask{false, {"com.apple.keystore.device.verify"}};
        IOUserClient *verifyOnly = openAs(verifySvc, verifyOnlyTask, 501);
        IOUserClient *verifyAsUser = openAs(verifySvc, userauthd, 501);
        IOUserClient *noVerifyLw = openAs(verifySvc, loginwindow, 501);
        IOUserClient *noVerifySecd = openAs(verifySvc, userSecd, 501);
        IOUserClient *noVerifyAksd = openAs(verifySvc, applekeystored, 0);
        IOUserClient *noVerifyPlain = openAs(verifySvc, plainNonRoot, 501);
        IOUserClient *stateReader = openAs(verifySvc, chronod, 501);

        const std::vector<uint8_t> goodPw = bytesOf("secret");
        const std::vector<uint8_t> badPw = bytesOf("wrong-pw");
        const std::vector<uint8_t> auxCanary = bytesOf("aux-canary-bytes!");
        const std::vector<uint8_t> validPacked = packVerify(goodPw, {});
        const std::vector<uint8_t> validWithAux = packVerify(goodPw, auxCanary, 0xa5);
        const std::vector<uint8_t> badPacked = packVerify(badPw, auxCanary, 0x5a);

        // Track every heap buffer freed via IOFreeData and verify secret/packed/record buffers were zero-wiped.
        // Skip zero-check only on readShadowHash's 8192-byte readdir buffer, checking instead that no secret leaked.
        std::vector<size_t> freedSizes;
        bool allFreedZero = true;
        bool readdirClean = true;
        gOnFreeData = [&](const void *p, size_t n) {
            const auto *b = static_cast<const uint8_t *>(p);
            if (n == kDirectoryChunk) {
                std::string raw(reinterpret_cast<const char *>(b), n);
                if (raw.find("secret") != std::string::npos || raw.find("wrong-pw") != std::string::npos ||
                    raw.find("aux-canary-bytes") != std::string::npos)
                    readdirClean = false;
                return;
            }
            freedSizes.push_back(n);
            for (size_t i = 0; i < n; ++i) {
                if (b[i] != 0)
                    allFreedZero = false;
            }
        };
        auto resetWipeWatch = [&] {
            freedSizes.clear();
            allFreedZero = true;
            readdirClean = true;
        };
        auto sawFreedSize = [&](size_t want) {
            return std::find(freedSizes.begin(), freedSizes.end(), want) != freedSizes.end();
        };

        // 1. Bad scalar/output/structure counts rejected cleanly.
        for (uint32_t badCount : {0u, 2u, 3u, 6u, 7u}) {
            uint64_t in[7] = {u64h(-501), 0, reinterpret_cast<uintptr_t>(validPacked.data()), validPacked.size(), 0, 0,
                              0};
            IOExternalMethodArguments args{in, badCount};
            assert(verifyOnly->externalMethod(42, &args) == kIOReturnBadArgument);
            assert(noVerifyPlain->externalMethod(42, &args) == kIOReturnBadArgument);
        }
        {
            IOExternalMethodArguments nullPtr{nullptr, 4};
            assert(verifyOnly->externalMethod(42, &nullPtr) == kIOReturnBadArgument);
            uint64_t in[5] = {u64h(-501), 0, reinterpret_cast<uintptr_t>(validPacked.data()), validPacked.size(), 0};
            uint64_t outScalar = 0;
            IOExternalMethodArguments badScalarOut{in, 4, &outScalar, 1};
            assert(verifyOnly->externalMethod(42, &badScalarOut) == kIOReturnBadArgument);
            uint8_t outBuf[8]{};
            IOExternalMethodArguments badStructOut{in, 4, nullptr, 0, outBuf, sizeof(outBuf)};
            assert(verifyOnly->externalMethod(42, &badStructOut) == kIOReturnBadArgument);
            uint8_t descBacking[8]{};
            IOMemoryDescriptor *outDesc = IOMemoryDescriptor::withAddress(descBacking, sizeof(descBacking), 0);
            assert(outDesc);
            IOExternalMethodArguments badStructOutDesc{in, 4, nullptr, 0, nullptr, 0, outDesc, 0};
            assert(verifyOnly->externalMethod(42, &badStructOutDesc) == kIOReturnBadArgument);
            IOExternalMethodArguments badStructIn{in, 4, nullptr, 0, nullptr, 0, nullptr, 0, descBacking,
                                                  sizeof(descBacking)};
            assert(verifyOnly->externalMethod(42, &badStructIn) == kIOReturnBadArgument);
            IOExternalMethodArguments badStructInDesc{in, 4, nullptr, 0, nullptr, 0, nullptr, 0, nullptr, 0, outDesc,
                                                      0};
            assert(verifyOnly->externalMethod(42, &badStructInDesc) == kIOReturnBadArgument);
            outDesc->release();
            // Reject upper 32 bits set on flag1 or flag2.
            assert(callVerify4(verifyOnly, u64h(-501), 1ULL << 32, validPacked.data(), validPacked.size()) ==
                   kIOReturnBadArgument);
            assert(callVerify5(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size(), 1ULL << 32) ==
                   kIOReturnBadArgument);
        }

        // Exact 1-element array tests count == 1 without reading out of bounds (checked by ASan).
        {
            uint64_t h0[1] = {u64h(0)};
            IOExternalMethodArguments c1Bag0{h0, 1};
            assert(noVerifyPlain->externalMethod(42, &c1Bag0) == kIOReturnNotPermitted);
            uint64_t h501[1] = {u64h(-501)};
            IOExternalMethodArguments c1Bag501{h501, 1};
            assert(verifyOnly->externalMethod(42, &c1Bag501) == kIOReturnBadArgument);
            uint64_t h1[1] = {u64h(1)};
            IOExternalMethodArguments c1Stage{h1, 1};
            assert(noVerifyPlain->externalMethod(42, &c1Stage) == kIOReturnBadArgument);
        }

        // 2. Missing entitlement rejected on 0, -10, -501, INT32_MIN, -3, -2, -6 (sign- and zero-extended).
        for (IOUserClient *unentitled : {noVerifyLw, noVerifySecd, noVerifyAksd, noVerifyPlain}) {
            for (uint64_t h : {u64h(0), u64h(-10), static_cast<uint64_t>(static_cast<uint32_t>(-10)), u64h(-501),
                               u64h(INT32_MIN), static_cast<uint64_t>(static_cast<uint32_t>(INT32_MIN)), u64h(-3),
                               u64h(-2), u64h(-6)}) {
                assert(callVerify4(unentitled, h, 0, validPacked.data(), validPacked.size()) == kIOReturnNotPermitted);
            }
        }
        // Root/no-session -3 and -2 still require device.verify.
        gSessionUid = 0;
        IOUserClient *noVerifyRoot = openAs(verifySvc, applekeystored, 0);
        assert(callVerify4(noVerifyRoot, u64h(-3), 0, validPacked.data(), validPacked.size()) == kIOReturnNotPermitted);
        assert(callVerify4(noVerifyRoot, u64h(-2), 0, validPacked.data(), validPacked.size()) == kIOReturnNotPermitted);
        noVerifyRoot->release();
        gSessionUid = 501;

        // device.verify alone must NOT grant any other privileged selector.
        {
            uint64_t bag0 = 0, out1 = 0;
            uint8_t buf[64]{};
            for (uint32_t sel : {2u, 3u, 4u, 5u, 6u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 23u, 32u, 40u, 43u, 74u,
                                 75u, 76u, 77u, 78u, 84u, 85u, 142u, 160u}) {
                IOExternalMethodArguments a{&bag0, 1, &out1, 1, buf, sizeof(buf)};
                assert(verifyOnly->externalMethod(sel, &a) == kIOReturnNotPermitted);
            }
        }

        // 3. Staging and small handles bypass the entitlement gate without exposing any ShadowHash oracle.
        {
            uint64_t stageHandle = 0;
            IOExternalMethodArguments createArgs{nullptr, 0, &stageHandle, 1};
            assert(noVerifyAksd->externalMethod(2, &createArgs) == kIOReturnSuccess && stageHandle == 1);
            uint64_t setSysIn[2] = {stageHandle, 501};
            IOExternalMethodArguments setSysArgs{setSysIn, 2};
            assert(noVerifyAksd->externalMethod(5, &setSysArgs) == kIOReturnSuccess);
            std::vector<uint8_t> badCount(12, 0);
            for (int32_t h : {1, 2, 9, -1, -4, -5, -7, -8, -9}) {
                resetWipeWatch();
                gSha512Finals = 0;
                const IOReturn rc = callVerify4(noVerifyPlain, u64h(h), 0, validWithAux.data(), validWithAux.size());
                assert(rc == kAksError && rc != kIOReturnNotPermitted && gSha512Finals == 0);
                assert(sawFreedSize(validWithAux.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);
                // Malformed payload on small handle returns kIOReturnBadArgument (not kIOReturnNotPermitted).
                assert(callVerify4(noVerifyPlain, u64h(h), 0, badCount.data(), badCount.size()) ==
                       kIOReturnBadArgument);
            }
            // Malformed 64-bit handles are rejected.
            assert(callVerify4(verifyOnly, 0x0000000100000000ULL, 0, validPacked.data(), validPacked.size()) ==
                   kAksError);
            assert(callVerify4(verifyOnly, 0xffffffff00000001ULL, 0, validPacked.data(), validPacked.size()) ==
                   kAksError);
            IOExternalMethodArguments unloadArgs{&stageHandle, 1};
            assert(noVerifyAksd->externalMethod(4, &unloadArgs) == kIOReturnSuccess);
        }

        // 4. 2-item LE 4-byte-aligned packed input parse edge cases and buffer wiping on malformed inputs.
        {
            assert(callVerify4(verifyOnly, u64h(-501), 0, nullptr, validPacked.size()) == kIOReturnBadArgument);
            for (uint64_t badLen : {0u, 1u, 4u, 8u, 11u})
                assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), badLen) == kIOReturnBadArgument);
            const std::vector<uint8_t> tooLarge(4097, 0);
            assert(callVerify4(verifyOnly, u64h(-501), 0, tooLarge.data(), tooLarge.size()) == kIOReturnBadArgument);

            // Exactly 4096 bytes succeeds (password + padded aux item).
            const std::vector<uint8_t> exactAux(4096 - 4 - 4 - 8 - 4, 0x5a);
            const std::vector<uint8_t> exact4096 = packVerify(goodPw, exactAux, 0xcc);
            assert(exact4096.size() == 4096);
            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-501), 0, exact4096.data(), exact4096.size()) == kIOReturnSuccess);
            assert(sawFreedSize(exact4096.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);

            // Trailing bytes after item 1 (within the 4096-byte cap) are tolerated and wiped.
            std::vector<uint8_t> withTrailing = validWithAux;
            withTrailing.insert(withTrailing.end(), {0xde, 0xad, 0xbe, 0xef, 0x77});
            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-501), 0, withTrailing.data(), withTrailing.size()) ==
                   kIOReturnSuccess);
            assert(sawFreedSize(withTrailing.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);

            // Malformed buffers: bad counts, truncated item headers/bodies/padding, and overflowing item lengths.
            auto makeRaw = [&](uint32_t count, const std::vector<std::pair<uint32_t, std::vector<uint8_t>>> &items) {
                std::vector<uint8_t> b;
                appendLe32(b, count);
                for (const auto &[lenField, payload] : items) {
                    appendLe32(b, lenField);
                    b.insert(b.end(), payload.begin(), payload.end());
                }
                return b;
            };
            const std::vector<std::vector<uint8_t>> malformed = {
                makeRaw(0, {{0, {}}, {0, {}}}),                                 // count 0
                makeRaw(1, {{6, goodPw}, {0, {}}}),                             // count 1
                makeRaw(3, {{6, goodPw}, {0, {}}}),                             // count 3
                makeRaw(UINT32_MAX, {{6, goodPw}, {0, {}}}),                    // count UINT32_MAX
                makeRaw(2, {{6, {'s', 'e', 'c', 'r', 'e', 't'}}}),              // truncated before item 1 header
                makeRaw(2, {{6, {'s', 'e', 'c', 'r', 'e', 't', 0}}}),           // truncated item 0 pad + item 1
                makeRaw(2, {{6, {'s', 'e', 'c', 'r', 'e', 't', 0, 0}}, {1, {'a'}}}),  // missing item 1 pad bytes
                makeRaw(2, {{10, goodPw}, {0, {}}}),                            // item 0 length exceeds buffer
                makeRaw(2, {{6, {'s', 'e', 'c', 'r', 'e', 't', 0, 0}}, {4, {'a', 'b'}}}),  // item 1 exceeds buffer
                makeRaw(2, {{0xffffffffu, goodPw}, {0, {}}}),                   // item 0 overflow wrap
                makeRaw(2, {{0xfffffffdu, goodPw}, {0, {}}}),                   // item 0 pad wrap
                makeRaw(2, {{0x80000000u, goodPw}, {0, {}}}),                   // item 0 high bit
                makeRaw(2, {{0, {}}, {0xffffffffu, {}}}),                       // item 1 overflow wrap
                makeRaw(2, {{0, {}}, {0xfffffffcu, {}}}),                       // item 1 large length
                // ASN.1 DER is NOT accepted by selector 42.
                {0x30, 0x0c, 0x04, 0x06, 's', 'e', 'c', 'r', 'e', 't', 0x04, 0x00},
            };
            for (const auto &bad : malformed) {
                assert(bad.size() >= 12);
                resetWipeWatch();
                assert(callVerify4(verifyOnly, u64h(-501), 0, bad.data(), bad.size()) == kIOReturnBadArgument);
                assert(sawFreedSize(bad.size()) && allFreedZero && readdirClean);
            }
            // Oversized password (> 1024 bytes) rejected and wiped; exact 1024-byte password accepted and wiped.
            const std::vector<uint8_t> pwTooLong = packVerify(std::vector<uint8_t>(1025, 'x'), {});
            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-501), 0, pwTooLong.data(), pwTooLong.size()) == kIOReturnBadArgument);
            assert(sawFreedSize(pwTooLong.size()) && allFreedZero && readdirClean);
            const std::vector<uint8_t> pw1024 = packVerify(std::vector<uint8_t>(1024, 'y'), {});
            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-501), 0, pw1024.data(), pw1024.size()) == kAksAuthError);
            assert(sawFreedSize(pw1024.size()) && sawFreedSize(1024) && allFreedZero && readdirClean);
            // Reset UID 501's single failure from the 1024-byte test before lock-state checks.
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
        }

        // 5. Entitled verification succeeds without changing device/session lock state and wipes buffers.
        {
            uint64_t h501 = u64h(-501);
            IOExternalMethodArguments lock501{&h501, 1};
            assert(noVerifyAksd->externalMethod(13, &lock501) == kIOReturnSuccess);
            assert(lockState(stateReader, -3) == kNeverUnlocked);

            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
            assert(sawFreedSize(validPacked.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);
            resetWipeWatch();
            assert(callVerify5(verifyOnly, u64h(-3), 1, validWithAux.data(), validWithAux.size(), 1) ==
                   kIOReturnSuccess);
            assert(sawFreedSize(validWithAux.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);
            assert(callVerify4(verifyOnly, u64h(-2), 1, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
            // Device and user session bags remain locked (pure verification).
            assert(lockState(stateReader, -3) == kNeverUnlocked);
            uint64_t bagBits = 0;
            IOExternalMethodArguments ls501{&h501, 1, &bagBits, 1};
            assert(noVerifySecd->externalMethod(7, &ls501) == kIOReturnSuccess && bagBits == kLockedState);

            // System bag 0, -10, -499, INT32_MIN, and entitled root no-session -3/-2 return kAksError (no UB).
            for (int32_t h : {0, -10, -499, INT32_MIN})
                assert(callVerify4(verifyOnly, u64h(h), 0, validPacked.data(), validPacked.size()) == kAksError);
            gSessionUid = 0;
            IOUserClient *verifyRoot = openAs(verifySvc, verifyOnlyTask, 0);
            assert(callVerify4(verifyRoot, u64h(-3), 0, validPacked.data(), validPacked.size()) == kAksError);
            assert(callVerify4(verifyRoot, u64h(-2), 0, validPacked.data(), validPacked.size()) == kAksError);
            verifyRoot->release();
            gSessionUid = 501;

            // Empty password is verified against ShadowHash (rejected for User with 0xe00002ce, accepted for Empty).
            const std::vector<uint8_t> emptyPacked = packVerify({}, {});
            assert(emptyPacked.size() == 12);
            assert(callVerify4(verifyOnly, u64h(-501), 0, emptyPacked.data(), emptyPacked.size()) == kAksAuthError);
            installUsers(sample("Empty"));
            assert(callVerify4(verifyOnly, u64h(-501), 0, emptyPacked.data(), emptyPacked.size()) == kIOReturnSuccess);
            installUsers(sample("User"));
        }

        // 6. Wrong-password (0xe00002ce), backoff-locked (0xe00002d8), wiping, notifications, and clock behavior.
        {
            gLog.clear();
            takeMessages(verifySvc);
            for (int attempt = 0; attempt < 5; ++attempt) {
                resetWipeWatch();
                assert(callVerify4(verifyOnly, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                assert(sawFreedSize(badPacked.size()) && sawFreedSize(badPw.size()) && allFreedZero && readdirClean);
            }
            // Entering backoff emits a lock-state-changed notification without unlocking the bag.
            assert((takeMessages(verifySvc) == Messages{kChanged}));
            assert(lockState(stateReader, -3) == kNeverUnlocked);
            for (const std::string &line : gLog) {
                assert(line.find("wrong-pw") == std::string::npos);
                assert(line.find("aux-canary-bytes") == std::string::npos);
                assert(line.find("secret") == std::string::npos);
            }
            // Active 5s lockout rejects even the valid password with 0xe00002d8 without running PBKDF2;
            // temporary copyin/password buffers are still wiped before return.
            resetWipeWatch();
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                   kIOReturnNotReady);
            assert(gSha512Finals == 0 && sawFreedSize(validPacked.size()) && sawFreedSize(goodPw.size()) &&
                   allFreedZero && readdirClean);
            // Continuous clock drives backoff: advancing only absolute time must NOT unlock.
            gAbsoluteTime += 10 * NSEC_PER_SEC;
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                   kIOReturnNotReady);
            assert(gSha512Finals == 0);
            advanceAwake(4 * NSEC_PER_SEC);
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                   kIOReturnNotReady);
            assert(gSha512Finals == 0);
            // At 5s expiry, wrong attempt #6 returns 0xe00002ce and triggers 10s backoff.
            advanceAwake(1 * NSEC_PER_SEC);
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
            assert(gSha512Finals > 0);
            advanceAwake(9 * NSEC_PER_SEC);
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                   kIOReturnNotReady);
            assert(gSha512Finals == 0);
            // At 10s expiry, valid password succeeds, resets the failure counter, and announces backoff clearance.
            advanceAwake(1 * NSEC_PER_SEC);
            takeMessages(verifySvc);
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
            assert((takeMessages(verifySvc) == Messages{kChanged}));

            // Cross-handle sharing: 4 failures on -501 + 1 failure on -3 lock out -2.
            for (int attempt = 0; attempt < 4; ++attempt)
                assert(callVerify4(verifyOnly, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
            assert(callVerify4(verifyOnly, u64h(-3), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
            gSha512Finals = 0;
            assert(callVerify4(verifyOnly, u64h(-2), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
            assert(gSha512Finals == 0);
            gContinuousTime += 5 * NSEC_PER_SEC;
            assert(callVerify4(verifyOnly, u64h(-2), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);

            // Missing user record returns 0xe00002ce and wipes temporary buffers.
            resetWipeWatch();
            assert(callVerify4(verifyOnly, u64h(-999), 0, validWithAux.data(), validWithAux.size()) == kAksAuthError);
            assert(sawFreedSize(validWithAux.size()) && sawFreedSize(goodPw.size()) && allFreedZero && readdirClean);

            // Concurrent calls serialize cleanly without races.
            gOnFreeData = nullptr;
            std::vector<std::future<IOReturn>> futs;
            for (int i = 0; i < 6; ++i) {
                futs.push_back(std::async(std::launch::async, [&] {
                    return callVerify4(verifyAsUser, u64h(-501), 0, badPacked.data(), badPacked.size());
                }));
            }
            int authErrs = 0, blocked = 0;
            for (auto &f : futs) {
                const IOReturn rc = f.get();
                if (rc == kAksAuthError)
                    ++authErrs;
                else if (rc == kIOReturnNotReady)
                    ++blocked;
                else
                    assert(false);
            }
            assert(authErrs == 5 && blocked == 1);
            advanceAwake(6 * NSEC_PER_SEC);
            assert(callVerify4(verifyOnly, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
        }

        // 7. Regression tests for throttle slot isolation and non-eviction.
        {
            // Helper: clone sample("User") with a different 3-digit UID (501..517), preserving bplist00 offsets.
            const std::vector<uint8_t> userBase = sample("User");
            const std::vector<uint8_t> uid501Marker = {0x53, '5', '0', '1'};
            size_t markerPos = std::string::npos;
            for (size_t i = 0; i + uid501Marker.size() <= userBase.size(); ++i) {
                if (std::memcmp(userBase.data() + i, uid501Marker.data(), uid501Marker.size()) == 0) {
                    assert(markerPos == std::string::npos);
                    markerPos = i;
                }
            }
            assert(markerPos != std::string::npos);
            auto recordForUid = [&](uint32_t uid) {
                std::vector<uint8_t> rec = userBase;
                char digits[4];
                std::snprintf(digits, sizeof(digits), "%03u", uid);
                std::memcpy(rec.data() + markerPos + 1, digits, 3);
                return rec;
            };

            // Repro A (pre-lockout eviction): flooding nonexistent UIDs must not evict uid 501 failures 1..4.
            {
                auto *svc = new AppleKeyStore;
                assert(svc->init());
                installUsers(userBase);
                IOUserClient *c = openAs(svc, verifyOnlyTask, 501);
                for (int attempt = 0; attempt < 4; ++attempt)
                    assert(callVerify4(c, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                for (int cycle = 0; cycle < 3; ++cycle) {
                    for (int32_t dummy = 1000; dummy < 1016; ++dummy) {
                        gSha512Finals = 0;
                        const IOReturn rc = callVerify4(c, u64h(-dummy), 0, badPacked.data(), badPacked.size());
                        assert((rc == kAksAuthError || rc == kIOReturnNotReady) && gSha512Finals == 0);
                    }
                }
                assert(callVerify4(c, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                gSha512Finals = 0;
                assert(callVerify4(c, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                assert(gSha512Finals == 0);
                c->release();
                destroyService(svc);
            }

            // Repro B (expired-backoff eviction) + 3600s max backoff clamp.
            {
                auto *svc = new AppleKeyStore;
                assert(svc->init());
                installUsers(userBase);
                IOUserClient *c = openAs(svc, verifyOnlyTask, 501);
                // Failures 1..10: 5..9 incur 5,10,20,40,80s; 10th incurs 160s.
                for (int attempt = 1; attempt <= 10; ++attempt) {
                    assert(callVerify4(c, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                    if (attempt >= 5 && attempt < 10)
                        advanceAwake((5ULL << (attempt - 5)) * NSEC_PER_SEC);
                }
                advanceAwake(161 * NSEC_PER_SEC);  // backoff expired; failures==10 must remain tracked
                for (int32_t dummy = 2000; dummy < 2020; ++dummy) {
                    gSha512Finals = 0;
                    const IOReturn rc = callVerify4(c, u64h(-dummy), 0, badPacked.data(), badPacked.size());
                    assert((rc == kAksAuthError || rc == kIOReturnNotReady) && gSha512Finals == 0);
                }
                // 11th failure must apply 320s backoff (not reset to 5s).
                assert(callVerify4(c, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                advanceAwake(319 * NSEC_PER_SEC);
                gSha512Finals = 0;
                assert(callVerify4(c, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                assert(gSha512Finals == 0);
                advanceAwake(1 * NSEC_PER_SEC);
                // Continue through failure 16 to confirm clamp at 3600s.
                const uint64_t expectedSecs[] = {640, 1280, 2560, 3600, 3600};
                for (uint64_t waitSec : expectedSecs) {
                    assert(callVerify4(c, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                    advanceAwake((waitSec - 1) * NSEC_PER_SEC);
                    gSha512Finals = 0;
                    assert(callVerify4(c, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                           kIOReturnNotReady);
                    assert(gSha512Finals == 0);
                    advanceAwake(1 * NSEC_PER_SEC);
                }
                assert(callVerify4(c, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                c->release();
                destroyService(svc);
            }

            // Repro C (missing-UID DoS): flooding nonexistent UIDs must not lock out legitimate uid 501.
            {
                auto *svc = new AppleKeyStore;
                assert(svc->init());
                installUsers(userBase);
                IOUserClient *c = openAs(svc, verifyOnlyTask, 501);
                int missingAuth = 0, missingBlocked = 0;
                for (int32_t dummy = 3000; dummy < 3016; ++dummy) {
                    for (int attempt = 0; attempt < 5; ++attempt) {
                        gSha512Finals = 0;
                        const IOReturn rc = callVerify4(c, u64h(-dummy), 0, badPacked.data(), badPacked.size());
                        assert(gSha512Finals == 0);
                        if (rc == kAksAuthError)
                            ++missingAuth;
                        else if (rc == kIOReturnNotReady)
                            ++missingBlocked;
                        else
                            assert(false);
                    }
                }
                assert(missingAuth == 5 && missingBlocked == 75);
                assert(callVerify4(c, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                c->release();
                destroyService(svc);
            }

            // 17th real UID when 16 real UIDs hold failures > 0 (pre-lockout and expired backoff) must fail closed
            // without evicting any of the 16 tracked real UIDs.
            {
                auto *svc = new AppleKeyStore;
                assert(svc->init());
                gFiles.clear();
                gFiles[kUsers] = MockFile{{}, 0, 0755, true};
                for (uint32_t uid = 501; uid <= 517; ++uid)
                    gFiles[kUsers + "/user" + std::to_string(uid) + ".plist"] = MockFile{recordForUid(uid)};
                IOUserClient *c = openAs(svc, verifyOnlyTask, 501);
                // 501..508: pre-lockout (failures == 1); 509..516: backoff-locked then expired (failures == 5).
                for (int32_t uid = 501; uid <= 508; ++uid)
                    assert(callVerify4(c, u64h(-uid), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                for (int32_t uid = 509; uid <= 516; ++uid) {
                    for (int attempt = 0; attempt < 5; ++attempt)
                        assert(callVerify4(c, u64h(-uid), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                }
                advanceAwake(6 * NSEC_PER_SEC);
                // 17th real UID (517) fails closed with 0 PBKDF2 for both valid and wrong passwords.
                gSha512Finals = 0;
                assert(callVerify4(c, u64h(-517), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                assert(callVerify4(c, u64h(-517), 0, badPacked.data(), badPacked.size()) == kIOReturnNotReady);
                assert(gSha512Finals == 0);
                // None of 501..508 lost their failure count (4 more failures trigger backoff).
                for (int32_t uid = 501; uid <= 508; ++uid) {
                    for (int attempt = 0; attempt < 4; ++attempt)
                        assert(callVerify4(c, u64h(-uid), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                    gSha512Finals = 0;
                    assert(callVerify4(c, u64h(-uid), 0, validPacked.data(), validPacked.size()) ==
                           kIOReturnNotReady);
                    assert(gSha512Finals == 0);
                }
                // None of 509..516 lost their expired failure count (1 failure triggers 10s backoff).
                for (int32_t uid = 509; uid <= 516; ++uid) {
                    assert(callVerify4(c, u64h(-uid), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                    gSha512Finals = 0;
                    assert(callVerify4(c, u64h(-uid), 0, validPacked.data(), validPacked.size()) ==
                           kIOReturnNotReady);
                    assert(gSha512Finals == 0);
                }
                advanceAwake(9 * NSEC_PER_SEC);
                assert(callVerify4(c, u64h(-509), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                advanceAwake(1 * NSEC_PER_SEC);
                // Once uid 509 succeeds (freeing a slot), real uid 517 can verify and succeed.
                assert(callVerify4(c, u64h(-509), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(callVerify4(c, u64h(-517), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                c->release();
                destroyService(svc);
            }
        }

        gOnFreeData = nullptr;
        verifyOnly->release();
        verifyAsUser->release();
        noVerifyLw->release();
        noVerifySecd->release();
        noVerifyAksd->release();
        noVerifyPlain->release();
        stateReader->release();
        destroyService(verifySvc);

        // 8. Opt-in native selector 42 enrollment-window refresh and revocation invariants.
        {
            using sm8750bio::Action;
            using sm8750bio::Event;
            const std::vector<uint8_t> userBase = sample("User");
            const std::vector<uint8_t> uid501Marker = {0x53, '5', '0', '1'};
            size_t markerPos = std::string::npos;
            for (size_t i = 0; i + uid501Marker.size() <= userBase.size(); ++i) {
                if (std::memcmp(userBase.data() + i, uid501Marker.data(), uid501Marker.size()) == 0) {
                    assert(markerPos == std::string::npos);
                    markerPos = i;
                }
            }
            assert(markerPos != std::string::npos);
            auto recordForUid = [&](uint32_t uid) {
                std::vector<uint8_t> rec = userBase;
                char digits[4];
                std::snprintf(digits, sizeof(digits), "%03u", uid);
                std::memcpy(rec.data() + markerPos + 1, digits, 3);
                return rec;
            };
            auto installTwoUsers = [&] {
                gFiles.clear();
                gFiles[kUsers] = MockFile{{}, 0, 0755, true};
                gFiles[kUsers + "/user501.plist"] = MockFile{recordForUid(501)};
                gFiles[kUsers + "/user502.plist"] = MockFile{recordForUid(502)};
                std::vector<uint8_t> secret(32, 0x2b);
                gFiles[kInstallationSecretPath] = MockFile{secret, 0, 0600};
            };
            auto bioCall = [](AppleKeyStore *s, Event &ev) {
                return s->callPlatformFunction("pianoAksBioUnlocked", true, &ev, nullptr, nullptr, nullptr) ==
                       kIOReturnSuccess;
            };
            auto clearCall = [](AppleKeyStore *s) {
                return s->callPlatformFunction("pianoAksBioClear", true, nullptr, nullptr, nullptr, nullptr);
            };
            auto makeNative = [&](const char *bootArgs, AppleKeyStore *&svc, IOUserClient *&lw, IOUserClient *&aksd,
                                  IOUserClient *&verify, IOUserClient *&plain, IOUserClient *&reader) {
                gNvram.erase(kBindingVariable);
                gBootArgs = bootArgs;
                gSessionUid = 501;
                gPlatformPresent = true;
                sm8750power::gJoinShouldSucceed = true;
                svc = new AppleKeyStore;
                assert(svc->init() && svc->start(nullptr));
                gBootArgs = "";
                lw = openAs(svc, loginwindow, 501);
                aksd = openAs(svc, applekeystored, 0);
                verify = openAs(svc, verifyOnlyTask, 501);
                plain = openAs(svc, plainNonRoot, 501);
                reader = openAs(svc, chronod, 501);
                uint64_t staged = 0, regArgs[] = {1, 501};
                IOExternalMethodArguments create{nullptr, 0, &staged, 1}, reg{regArgs, 2};
                assert(aksd->externalMethod(2, &create) == kIOReturnSuccess && staged == 1);
                assert(aksd->externalMethod(5, &reg) == kIOReturnSuccess);
            };
            auto teardownNative = [&](AppleKeyStore *svc, IOUserClient *lw, IOUserClient *aksd, IOUserClient *verify,
                                      IOUserClient *plain, IOUserClient *reader) {
                reader->release();
                plain->release();
                verify->release();
                aksd->release();
                lw->release();
                destroyService(svc);
                gNvram.erase(kBindingVariable);
                gBootArgs = "";
                gPlatformPresent = true;
                sm8750power::gJoinShouldSucceed = true;
            };

            installTwoUsers();

            // Non-native mode (single flag or no flags): never joins power tree, rejects pianoAksBioClear,
            // and selector 42 never mints an enrollment grant.
            for (const char *flags : {"", "piano-fp=1", "piano-fp-native=1"}) {
                AppleKeyStore *svc = nullptr;
                IOUserClient *lw = nullptr, *aksd = nullptr, *ver = nullptr, *pln = nullptr, *rdr = nullptr;
                const unsigned joinsBefore = sm8750power::gJoinCalls;
                const unsigned stopsBefore = sm8750power::gPmStopCalls;
                makeNative(flags, svc, lw, aksd, ver, pln, rdr);
                assert(sm8750power::gJoinCalls == joinsBefore);
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(clearCall(svc) == kIOReturnNotPermitted);
                Event ev{Action::Begin, 0, 0, 0, 0};
                assert(!bioCall(svc, ev));
                assert(lockState(rdr, -3) == kUnlocked);
                teardownNative(svc, lw, aksd, ver, pln, rdr);
                assert(sm8750power::gPmStopCalls == stopsBefore);
            }

            // Failed power-tree join calls PMstop immediately and does not double-stop on teardown.
            {
                gNvram.erase(kBindingVariable);
                gBootArgs = "piano-fp=1 piano-fp-native=1";
                const unsigned joinsBefore = sm8750power::gJoinCalls;
                const unsigned stopsBefore = sm8750power::gPmStopCalls;
                sm8750power::gJoinShouldSucceed = false;
                auto *svc = new AppleKeyStore;
                assert(svc->init() && svc->start(nullptr));
                assert(sm8750power::gJoinCalls == joinsBefore + 1);
                assert(sm8750power::gPmStopCalls == stopsBefore + 1);
                destroyService(svc);
                assert(sm8750power::gPmStopCalls == stopsBefore + 1);
                sm8750power::gJoinShouldSucceed = true;
                gBootArgs = "";
            }

            // Missing platform/provider in native mode skips power-tree join and PMstop cleanly.
            {
                gNvram.erase(kBindingVariable);
                gBootArgs = "piano-fp=1 piano-fp-native=1";
                gPlatformPresent = false;
                const unsigned joinsBefore = sm8750power::gJoinCalls;
                const unsigned stopsBefore = sm8750power::gPmStopCalls;
                auto *svc = new AppleKeyStore;
                assert(svc->init() && svc->start(nullptr));
                assert(sm8750power::gJoinCalls == joinsBefore);
                destroyService(svc);
                assert(sm8750power::gPmStopCalls == stopsBefore);
                gPlatformPresent = true;
                gBootArgs = "";
            }

            // Native mode: full refresh, negative-control, lock-state preservation, continuous expiry,
            // and immediate revocation matrix.
            {
                AppleKeyStore *svc = nullptr;
                IOUserClient *lw = nullptr, *aksd = nullptr, *ver = nullptr, *pln = nullptr, *rdr = nullptr;
                const unsigned joinsBefore = sm8750power::gJoinCalls;
                const unsigned stopsBefore = sm8750power::gPmStopCalls;
                makeNative("piano-fp=1 piano-fp-native=1", svc, lw, aksd, ver, pln, rdr);
                assert(sm8750power::gJoinCalls == joinsBefore + 1);

                // Validate pianoAksBioClear argument checks.
                uint32_t dummy = 0;
                assert(svc->callPlatformFunction("pianoAksBioClear", false, nullptr, nullptr, nullptr, nullptr) ==
                       kIOReturnBadArgument);
                assert(svc->callPlatformFunction("pianoAksBioClear", true, &dummy, nullptr, nullptr, nullptr) ==
                       kIOReturnBadArgument);
                assert(svc->callPlatformFunction("pianoAksBioClear", true, nullptr, &dummy, nullptr, nullptr) ==
                       kIOReturnBadArgument);
                assert(svc->callPlatformFunction("pianoAksBioClear", true, nullptr, nullptr, &dummy, nullptr) ==
                       kIOReturnBadArgument);
                assert(svc->callPlatformFunction("pianoAksBioClear", true, nullptr, nullptr, nullptr, &dummy) ==
                       kIOReturnBadArgument);

                // BeforeFirstUnlock: selector 42 succeeds without unlocking or granting enrollment.
                assert(lockState(rdr, -3) == kNeverUnlocked);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kNeverUnlocked);
                Event ev{Action::Begin, 0, 0, 0, 0};
                assert(!bioCall(svc, ev));

                // Initial password unlock (selector 9) establishes session 501, then window expires after 35 s.
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked);
                advanceAwake(35 * NSEC_PER_SEC);
                Event stale{Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, stale) && stale.uid == 501);
                stale.action = Action::Bind;
                stale.fid = 60;
                assert(!bioCall(svc, stale));

                // Locked state: selector 42 succeeds without unlocking or granting enrollment.
                assert(lockDevice(lw, -3, true) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocked);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocked);
                Event lockedEv{Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, lockedEv));
                lockedEv.action = Action::Bind;
                lockedEv.fid = 60;
                assert(!bioCall(svc, lockedEv));

                // Unlock back via password, let initial window expire, then test selector 42 refresh on -501, -3, -2
                // and verify stale pre-verify Action::Begin is rejected because fSession was bumped.
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
                advanceAwake(35 * NSEC_PER_SEC);
                Event preVerify{Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, preVerify) && preVerify.uid == 501);
                uint32_t nextFid = 60;
                for (int32_t h : {-501, -3, -2}) {
                    advanceAwake(35 * NSEC_PER_SEC);
                    assert(callVerify4(ver, u64h(h), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                    assert(lockState(rdr, -3) == kUnlocked);
                    if (h == -501) {
                        preVerify.action = Action::Bind;
                        preVerify.fid = nextFid;
                        assert(!bioCall(svc, preVerify));
                    }
                    // Single-use: first Bind succeeds, second Bind fails.
                    ev = {Action::Begin, 0, 0, 0, 0};
                    assert(bioCall(svc, ev) && ev.uid == 501);
                    ev.action = Action::Bind;
                    ev.fid = nextFid;
                    assert(bioCall(svc, ev));
                    assert(!bioCall(svc, ev));
                    ev = {Action::Begin, 0, 0, 0, 0};
                    assert(bioCall(svc, ev) && ev.uid == 501);
                    ev.action = Action::Bind;
                    ev.fid = nextFid + 1;
                    assert(!bioCall(svc, ev));
                    ++nextFid;
                }

                // Post-Touch ID unlock: fBioDeadline is active (no fEnrollDeadline); selector 42 clears bio token,
                // keeps device unlocked, and refreshes fEnrollDeadline for UID 501.
                assert(lockDevice(lw, -3, true) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev) && ev.uid == 501);
                ev.action = Action::Unlock;
                ev.fid = 60;
                ev.authenticator = 0x55;
                assert(bioCall(svc, ev));
                constexpr LockState bioActiveState{20, 20, 7};
                assert(lockState(rdr, -3) == bioActiveState);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                ev.action = Action::Bind;
                ev.fid = 63;
                assert(!bioCall(svc, ev));
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                ev.action = Action::Bind;
                ev.fid = 63;
                assert(bioCall(svc, ev));

                // Cross-UID isolation: entitled valid match for UID 502 while fSessionUid == 501 must NOT refresh
                // fEnrollDeadline or allow binding UID 502 (or UID 501).
                advanceAwake(35 * NSEC_PER_SEC);
                assert(callVerify4(ver, u64h(-502), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev) && ev.uid == 501);
                ev.action = Action::Bind;
                ev.fid = 64;
                assert(!bioCall(svc, ev));
                ev.uid = 502;
                assert(!bioCall(svc, ev));

                // Negative cases MUST NOT refresh or extend an existing fEnrollDeadline or bump fSession:
                // run all negative cases including 5th-failure backoff rejection and check both sides of t0 + 30s.
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                Event grantEv{Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, grantEv) && grantEv.uid == 501);
                advanceAwake(10 * NSEC_PER_SEC);
                // Wrong password (4 failures: stay below backoff threshold first).
                for (int attempt = 0; attempt < 4; ++attempt)
                    assert(callVerify4(ver, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                // Missing UID.
                assert(callVerify4(ver, u64h(-999), 0, validPacked.data(), validPacked.size()) == kAksAuthError);
                // Unentitled caller (both plain and loginwindow without device.verify).
                assert(callVerify4(pln, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                       kIOReturnNotPermitted);
                assert(callVerify4(lw, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                       kIOReturnNotPermitted);
                // Staging and small handles.
                for (int32_t h : {1, 2, -1, -4, -7})
                    assert(callVerify4(ver, u64h(h), 0, validPacked.data(), validPacked.size()) == kAksError);
                // Cross-UID valid password must not extend UID 501's remaining window or bump fSession.
                assert(callVerify4(ver, u64h(-502), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                // 5th wrong password triggers backoff; valid password during backoff is rejected and does not extend.
                assert(callVerify4(ver, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                // Advance to t0 + 30s (absolute clock jumped 60s): none extended the deadline past t0 + 30s.
                gAbsoluteTime += 60 * NSEC_PER_SEC;
                gContinuousTime += 20 * NSEC_PER_SEC;
                Event expiredGrant = grantEv;
                expiredGrant.action = Action::Bind;
                expiredGrant.fid = 64;
                assert(!bioCall(svc, expiredGrant));

                // Positive boundary check at t1 + 30s - 1 (absolute clock frozen) WITH all negative cases including
                // 5th-failure backoff rejection: original grantEv still binds (none bumped fSession).
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev) && ev.uid == 501);
                advanceAwake(10 * NSEC_PER_SEC);
                for (int attempt = 0; attempt < 4; ++attempt)
                    assert(callVerify4(ver, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                assert(callVerify4(ver, u64h(-999), 0, validPacked.data(), validPacked.size()) == kAksAuthError);
                assert(callVerify4(pln, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                       kIOReturnNotPermitted);
                assert(callVerify4(lw, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                       kIOReturnNotPermitted);
                for (int32_t h : {1, 2, -1, -4, -7})
                    assert(callVerify4(ver, u64h(h), 0, validPacked.data(), validPacked.size()) == kAksError);
                assert(callVerify4(ver, u64h(-502), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(callVerify4(ver, u64h(-501), 0, badPacked.data(), badPacked.size()) == kAksAuthError);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnNotReady);
                gContinuousTime += 20 * NSEC_PER_SEC - 1;
                ev.action = Action::Bind;
                ev.fid = 64;
                assert(bioCall(svc, ev));

                // Empty password verification must neither extend/bump an active grant nor mint a new one.
                const std::vector<uint8_t> emptyPacked = packVerify({}, {});
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                grantEv = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, grantEv) && grantEv.uid == 501);
                gFiles[kUsers + "/user501.plist"] = MockFile{sample("Empty")};
                advanceAwake(10 * NSEC_PER_SEC);
                assert(callVerify4(ver, u64h(-501), 0, emptyPacked.data(), emptyPacked.size()) == kIOReturnSuccess);
                gContinuousTime += 20 * NSEC_PER_SEC;
                expiredGrant = grantEv;
                expiredGrant.action = Action::Bind;
                expiredGrant.fid = 65;
                assert(!bioCall(svc, expiredGrant));
                gFiles[kUsers + "/user501.plist"] = MockFile{recordForUid(501)};
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                grantEv = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, grantEv) && grantEv.uid == 501);
                gFiles[kUsers + "/user501.plist"] = MockFile{sample("Empty")};
                advanceAwake(10 * NSEC_PER_SEC);
                assert(callVerify4(ver, u64h(-501), 0, emptyPacked.data(), emptyPacked.size()) == kIOReturnSuccess);
                gContinuousTime += 20 * NSEC_PER_SEC - 1;
                grantEv.action = Action::Bind;
                grantEv.fid = 65;
                assert(bioCall(svc, grantEv));
                // Now with grant consumed, empty password must not mint a fresh grant.
                assert(callVerify4(ver, u64h(-501), 0, emptyPacked.data(), emptyPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev) && ev.uid == 501);
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));
                gFiles[kUsers + "/user501.plist"] = MockFile{recordForUid(501)};

                auto bioTokenFlag = [&] {
                    uint64_t h = u64h(-3), bits = 0;
                    IOExternalMethodArguments ls{&h, 1, &bits, 1};
                    assert(rdr->externalMethod(7, &ls) == kIOReturnSuccess);
                    return (bits & kBioUnlockTokenFlag) != 0;
                };
                auto unlockViaBio = [&] {
                    assert(lockDevice(lw, -3, true) == kIOReturnSuccess);
                    Event ue{Action::Begin, 0, 0, 0, 0};
                    assert(bioCall(svc, ue) && ue.uid == 501);
                    ue.action = Action::Unlock;
                    ue.fid = 60;
                    ue.authenticator = 0x55;
                    assert(bioCall(svc, ue));
                    assert(lockState(rdr, -3) == bioActiveState && bioTokenFlag());
                };

                // Immediate clearing on lock, grace-period lock, sleep (kOff), explicit clear, password change, logout.
                // 1) Immediate lock.
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(lockDevice(lw, -3, true) == kIOReturnSuccess);
                assert(!bioTokenFlag());
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);

                // 2) Grace-period lock (still unlocked visibly, fDeadline != 0): clears bio token and grant, blocks
                // refresh, and settles to locked with no bio token.
                assert(setConfig(lw, -3, configDer({ConfigItem{"gp", 0x02, {60}}})) == kIOReturnSuccess);
                unlockViaBio();
                assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocking && !bioTokenFlag());
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(lockDevice(lw, -3, false) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocking && !bioTokenFlag());
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocking && !bioTokenFlag());
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));
                // Grace-period expiry settles to locked and keeps enrollment revoked.
                gContinuousTime += 60 * NSEC_PER_SEC;
                assert(lockState(rdr, -3) == kLocked && !bioTokenFlag());
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kLocked && !bioTokenFlag());
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);

                // 3) Sleep (setPowerState(kOff)): clears bio token and grant immediately without altering lock state;
                // kOn does not restore them.
                unlockViaBio();
                assert(svc->setPowerState(sm8750power::kOff, nullptr) == sm8750power::kAckNow);
                assert(lockState(rdr, -3) == kUnlocked && !bioTokenFlag());
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(svc->setPowerState(sm8750power::kOff, nullptr) == sm8750power::kAckNow);
                assert(lockState(rdr, -3) == kUnlocked && !bioTokenFlag());
                assert(svc->setPowerState(sm8750power::kOn, nullptr) == sm8750power::kAckNow);
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));

                // 4) Explicit drop/clear (pianoAksBioClear): clears bio token and grant without altering lock state.
                unlockViaBio();
                assert(clearCall(svc) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked && !bioTokenFlag());
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(clearCall(svc) == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked && !bioTokenFlag());
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));

                // 5) Password change (selector 15): failed change preserves grant; successful change clears bio token
                // and grant.
                unlockViaBio();
                assert(changeSecret(lw, -3, "secret", "secret") == kIOReturnSuccess);
                assert(lockState(rdr, -3) == kUnlocked && !bioTokenFlag());
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(changeSecret(lw, -3, "wrong-old", "wrong-new") == kIOReturnNotPermitted);
                assert(changeSecret(lw, -3, "secret", "secret") == kIOReturnSuccess);
                assert(!bioTokenFlag());
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(!bioCall(svc, ev));

                // 6) Failed password change did NOT clear a valid grant (verify Bind still succeeds after failure).
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(bioCall(svc, ev));
                assert(changeSecret(lw, -3, "wrong-old", "wrong-new") == kIOReturnNotPermitted);
                ev.action = Action::Bind;
                ev.fid = 66;
                assert(bioCall(svc, ev));

                // 7) Concurrent revocation interleavings during in-flight selector 42 (after session snapshot and
                // password verification start, before fLock acquisition) must NEVER leak fEnrollDeadline.
                auto checkInterleaved = [&](const char *label, const LockState &wantState, auto revoke) {
                    (void)label;
                    advanceAwake(35 * NSEC_PER_SEC);
                    bool fired = false;
                    gOnSha512Final = [&] {
                        fired = true;
                        revoke();
                    };
                    assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) ==
                           kIOReturnSuccess);
                    assert(fired && !gOnSha512Final);
                    assert(lockState(rdr, -3) == wantState && !bioTokenFlag());
                    Event post{Action::Begin, 0, 0, 0, 0};
                    assert(bioCall(svc, post) && post.uid == 501);
                    post.action = Action::Bind;
                    post.fid = 67;
                    assert(!bioCall(svc, post));
                };
                checkInterleaved("clear", kUnlocked, [&] { assert(clearCall(svc) == kIOReturnSuccess); });
                checkInterleaved("sleep", kUnlocked, [&] {
                    assert(svc->setPowerState(sm8750power::kOff, nullptr) == sm8750power::kAckNow);
                    assert(svc->setPowerState(sm8750power::kOn, nullptr) == sm8750power::kAckNow);
                });
                checkInterleaved("pwchange", kUnlocked, [&] {
                    assert(changeSecret(lw, -3, "secret", "secret") == kIOReturnSuccess);
                });
                checkInterleaved("remove", kUnlocked, [&] {
                    Event rm{Action::Remove, 501, 63, 0, 0};
                    assert(bioCall(svc, rm));
                });
                checkInterleaved("lock", kLocked, [&] { assert(lockDevice(lw, -3, true) == kIOReturnSuccess); });
                assert(unlockDevice(lw, -3, "secret") == kIOReturnSuccess);

                // 8) Logout (unloadBag of -501) and session re-register: clear session and block selector 42 from
                // re-minting a grant until password unlock.
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                uint64_t bag501 = u64h(-501);
                IOExternalMethodArguments unload501{&bag501, 1};
                assert(aksd->externalMethod(4, &unload501) == kIOReturnSuccess);
                ev = {Action::Begin, 0, 0, 0, 0};
                assert(!bioCall(svc, ev));
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(!bioCall(svc, ev));
                uint64_t staged = 0, regArgs[] = {1, 501};
                IOExternalMethodArguments create{nullptr, 0, &staged, 1}, reg{regArgs, 2};
                assert(aksd->externalMethod(2, &create) == kIOReturnSuccess && staged == 1);
                assert(aksd->externalMethod(5, &reg) == kIOReturnSuccess);
                assert(callVerify4(ver, u64h(-501), 0, validPacked.data(), validPacked.size()) == kIOReturnSuccess);
                assert(!bioCall(svc, ev));

                gOnSha512Final = nullptr;
                teardownNative(svc, lw, aksd, ver, pln, rdr);
                assert(sm8750power::gPmStopCalls == stopsBefore + 1);
            }
        }
    }

    secd501r->release();
    aksd2->release();
    destroyService(rebooted);
    return 0;
}
