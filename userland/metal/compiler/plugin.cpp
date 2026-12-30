// SPDX-License-Identifier: BSD-2-Clause-Patent
// The four functions Metal's compiler service calls. They run in its sandbox, one compiler per connection, on several threads.
#include "compiler.h"

#include <algorithm>
#include <cstring>
#include <syslog.h>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

struct Plugin {
    std::unique_ptr<compiler::Compiler> compiler;
    std::vector<uint8_t> reply;
    std::string error;
};

}  // namespace

// The target data is the chip number. What keeps the compiler from starting is reported by every compilation.
EXPORT void *MTLCompilerCreate(const void *targetData, size_t size) {
    auto *plugin = new Plugin;
    uint32_t chip = 0;
    if (size == sizeof chip) memcpy(&chip, targetData, size);
    if (chip == shader::chipID) plugin->compiler = compiler::Compiler::create(plugin->error);
    else plugin->error = "The GPU " + std::to_string(chip) + " is not supported";
    return plugin;
}

EXPORT void MTLCompilerDelete(void *plugin) { delete static_cast<Plugin *>(plugin); }

EXPORT int MTLCompilerBuildRequestWithSerializedBitcode(void *opaque, const void *keyBytes, size_t keySize, uint32_t, const void *bitcode, size_t bitcodeSize, const void **binary,
                                                        size_t *binarySize, const void **statistics, size_t *statisticsSize, const void **compileTime, size_t *compileTimeSize, const char **error) {
    auto &plugin = *static_cast<Plugin *>(opaque);
    *binary = *statistics = *compileTime = nullptr;
    *binarySize = *statisticsSize = *compileTimeSize = 0;
    shader::CompileKey key{};
    if (keySize) memcpy(&key, keyBytes, std::min(keySize, sizeof key));
    std::string name;
    // Also into the system's log, as many applications keep the error to themselves.
    auto refuse = [&](std::string why) {
        static constexpr const char *stages[] = {"vertex", "fragment", "kernel", "object", "mesh"};
        const auto stage = size_t(key.stage);
        syslog(LOG_ERR, "Adreno Metal: refused: %s function %s: %s", stage < std::size(stages) ? stages[stage] : "unknown", name.empty() ? "without a name" : name.c_str(), why.c_str());
        plugin.error = std::move(why);
        return *error = plugin.error.c_str(), 1;
    };
    if (!plugin.compiler) return refuse(plugin.error);
    if (keySize < sizeof key) return refuse("The shader key is of another version of the driver");
    const std::span libraries = std::span(static_cast<const uint8_t *>(keyBytes), keySize).subspan(sizeof key);
    auto result = plugin.compiler->compile({static_cast<const uint8_t *>(bitcode), bitcodeSize}, key, libraries, name);
    if (auto *why = std::get_if<std::string>(&result)) return refuse(std::move(*why));
    plugin.reply = std::move(std::get<std::vector<uint8_t>>(result));
    *binary = plugin.reply.data();
    *binarySize = plugin.reply.size();
    *error = nullptr;
    return 0;
}

// Called once the reply is on its way.
EXPORT void MTLCompilerReleaseReply(void *plugin) { static_cast<Plugin *>(plugin)->reply = {}; }
