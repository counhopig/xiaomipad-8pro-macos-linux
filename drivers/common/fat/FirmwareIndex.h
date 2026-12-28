// SPDX-License-Identifier: BSD-2-Clause-Patent
// Parse the bounded schema-1 COMPLETE document written by stock_schema.inventory.
// No recursion, escapes, caller-selected paths, or allocations proportional to JSON nesting.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace espfw {

class FirmwareIndex {
    struct Name {
        const uint8_t *data;
        size_t length;
        bool equals(const char *s) const { return length == strlen(s) && !memcmp(data, s, length); }
        bool equals(Name s) const { return length == s.length && !memcmp(data, s.data, length); }
    };

    // One board generation has seventeen files. Paths point into the read-only buffer.
    struct Names {
        Name keys[17];
        unsigned count = 0;
        bool has(Name key) const {
            for (unsigned i = 0; i < count; ++i)
                if (keys[i].equals(key)) return true;
            return false;
        }
    };

    const uint8_t *p, *end;
    void whitespace() {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')) ++p;
    }

    bool take(char c) {
        whitespace();
        if (p == end || *p != c) return false;
        ++p;
        return true;
    }

    bool string(Name &value) {
        if (!take('"')) return false;
        const auto *start = p;
        while (p < end && *p != '"') {
            const auto c = *p++;
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_') continue;
            if ((c != '.' && c != '/') || p == start + 1 || p[-2] == '/' || p[-2] == '.') return false;
        }
        if (p == end || p == start || p - start >= 255 || p[-1] == '/') return false;
        value = {start, size_t(p - start)};
        ++p;
        return true;
    }

    bool number(uint32_t &n) {
        whitespace();
        n = 0;
        if (p == end || *p < '1' || *p > '9') return false;
        while (p < end && *p >= '0' && *p <= '9') {
            n = n * 10 + (*p++ - '0');
            if (n > (16u << 20)) return false;
        }
        return true;
    }

    static int hex(uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool entries(Names &names, const char *path, uint32_t size, const uint8_t *digest) {
        if (!take('{')) return false;
        bool found = false;
        do {
            Name key;
            if (names.count == 17 || !string(key) || names.has(key) || !take(':')) return false;
            names.keys[names.count++] = key;
            bool wanted = key.equals(path);
            if (digest) {
                Name value;
                if (!string(value) || value.length != 64) return false;
                for (unsigned i = 0; i < 32; ++i) {
                    int hi = hex(value.data[2 * i]), lo = hex(value.data[2 * i + 1]);
                    if (hi < 0 || lo < 0 || (wanted && (hi * 16 + lo) != digest[i])) return false;
                }
            } else {
                uint32_t length;
                if (!number(length) || (wanted && length != size)) return false;
            }
            found |= wanted;
        } while (take(','));
        return found && take('}');
    }

public:
    FirmwareIndex(const uint8_t *data, size_t size) : p(data), end(data + size) {}

    bool matches(const char *path, uint32_t size, const uint8_t digest[32]) {
        if (!size || !digest || !path || end - p > 65536 || !take('{')) return false;
        Names files, sizes;
        unsigned fields = 0;
        do {
            Name key;
            if (!string(key) || !take(':')) return false;
            unsigned field;
            if (key.equals("schema")) {
                uint32_t schema;
                if (!number(schema) || schema != 1) return false;
                field = 1;
            } else if (key.equals("board")) {
                Name board;
                if (!string(board) || !board.equals("piano")) return false;
                field = 2;
            } else if (key.equals("files")) {
                if (!entries(files, path, size, digest)) return false;
                field = 4;
            } else if (key.equals("sizes")) {
                if (!entries(sizes, path, size, nullptr)) return false;
                field = 8;
            } else return false;
            if (fields & field) return false;
            fields |= field;
        } while (take(','));
        if (!take('}') || (fields & 7) != 7) return false;
        whitespace();
        if (p != end) return false;
        if (fields & 8) {
            if (files.count != sizes.count) return false;
            for (unsigned i = 0; i < sizes.count; ++i)
                if (!files.has(sizes.keys[i])) return false;
        }
        return true;
    }
};

} // namespace espfw
