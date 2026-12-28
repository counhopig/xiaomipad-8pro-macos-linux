/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Byte ranges refer to normalized UTF-8, never UTF-16 NSString offsets. */
#ifndef CHANGELOG_PARSER_H
#define CHANGELOG_PARSER_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "PianoVersion.h"

enum { ChangelogByteLimit = 1024 * 1024, ChangelogSectionLimit = 512 };

typedef enum {
    NewerAvailable, UpToDate, InstalledAhead, MissingCurrent, InvalidLocalVersion, NoEligibleReleases
} ChangelogComparison;

typedef enum {
    ChangelogOK, ChangelogInvalid, ChangelogTooLarge, ChangelogDuplicate, ChangelogIncomplete
} ChangelogResult;

typedef struct {
    size_t start, end; /* half-open, in the normalized document */
} TextSpan;

typedef struct {
    TextSpan heading, title, body;
    bool eligible;
    uint32_t version[3];
} ChangelogSection;

typedef struct {
    char *text;
    size_t length, preamble, count, eligibleCount;
    size_t latest, current;
    ChangelogComparison comparison;
    ChangelogSection sections[ChangelogSectionLimit];
} ChangelogDocument;

static inline bool changelog_fits(size_t used, size_t chunk) {
    return used <= ChangelogByteLimit && chunk <= ChangelogByteLimit - used;
}

static inline bool changelog_due(double last, double now) {
    /* One attempt per day. Do not let a future timestamp suppress checks. */
    return !(last > 0 && last <= now && now - last < 86400.0);
}

static inline bool changelog_utf8(const unsigned char *s, size_t length) {
    for (size_t i = 0; i < length;) {
        unsigned c = s[i++];
        if (c == 0) return false;
        if (c < 0x80) continue;
        if (c < 0xc2 || c > 0xf4) return false;
        unsigned more = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (more > length - i) return false;
        if ((c == 0xe0 && s[i] < 0xa0) || (c == 0xed && s[i] >= 0xa0) ||
            (c == 0xf0 && s[i] < 0x90) || (c == 0xf4 && s[i] >= 0x90)) return false;
        while (more--) if ((s[i++] & 0xc0) != 0x80) return false;
    }
    return true;
}

static inline bool changelog_space(char c) {
    return c == ' ' || c == '\t';
}

static inline bool changelog_prefix(const char *s, size_t n, const char *word) {
    while (*word) {
        if (!n--) return false;
        char c = *s++;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != *word++) return false;
    }
    return true;
}

static inline bool changelog_digit(char c) {
    return c >= '0' && c <= '9';
}

static inline bool changelog_date(const char *s, size_t n) {
    if (n != 10 || s[4] != '-' || s[7] != '-') return false;
    for (size_t i = 0; i < n; ++i)
        if (i != 4 && i != 7 && !changelog_digit(s[i])) return false;
    unsigned year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    unsigned month = (s[5] - '0') * 10 + (s[6] - '0');
    unsigned day = (s[8] - '0') * 10 + (s[9] - '0');
    static const unsigned days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = !(year % 4) && (year % 100 || !(year % 400));
    return year && month && month <= 12 && day && day <= days[month] + (month == 2 && leap);
}

/* The current project starts at 1.0.0. Keep all other headings in history.
 * A version is a complete token, not a prefix of an arbitrary tag. */
static inline bool changelog_release(const char *s, size_t n, uint32_t v[3]) {
    size_t i = 0;
    char token[40]; /* v + three uint32_t components, dots and terminator */
    if (i < n && (s[i] == 'v' || s[i] == 'V')) ++i;
    while (i < n && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) ++i;
    if (!i || i >= sizeof(token)) return false;
    memcpy(token, s, i);
    token[i] = 0;
    if (!piano_version_parse(token, v) || !v[0]) return false;
    if (i == n) return true;
    bool separated = changelog_space(s[i]);
    while (i < n && changelog_space(s[i])) ++i;
    if (i == n) return true;
    if (s[i] == '(' || changelog_prefix(s + i, n - i, "（")) {
        return (n - i == sizeof("(stable)") - 1 && changelog_prefix(s + i, n - i, "(stable)")) ||
               (n - i == sizeof("（正式版）") - 1 && changelog_prefix(s + i, n - i, "（正式版）"));
    }
    /* Unknown annotations, including prereleases in either language, stay
     * available in history. Only an ISO calendar date is also a release. */
    return separated && changelog_date(s + i, n - i);
}

/* Return the end of the last visible token. Backtick runs can span soft
 * line breaks in one paragraph. Only matching lengths close a code span. */
static inline size_t changelog_visible_end(const char *s, size_t i, size_t end,
                                            bool *comment, size_t *ticks) {
    size_t visible = i;
    while (i < end) {
        if (*comment) {
            if (end - i >= 3 && !memcmp(s + i, "-->", 3)) {
                *comment = false;
                i += 3;
            } else ++i;
        } else if (s[i] == '`') {
            size_t start = i++;
            while (i < end && s[i] == '`') ++i;
            if (!*ticks) *ticks = i - start;
            else if (i - start == *ticks) *ticks = 0;
            visible = i;
        } else if (!*ticks && end - i >= 4 && !memcmp(s + i, "<!--", 4)) {
            *comment = true;
            i += 4;
        } else {
            char c = s[i++];
            if (!*ticks && c == '\\' && i < end) ++i;
            if (!changelog_space(c)) visible = i;
        }
    }
    return visible;
}

/* A thematic break takes precedence over a list marker. A setext
 * underline also ends a paragraph without starting a list. */
static inline bool changelog_rule(const char *s, size_t i, size_t end, bool paragraph) {
    char marker = s[i];
    if (marker != '-' && marker != '*' && marker != '_' && marker != '=') return false;
    size_t start = i, count = 0;
    while (end > i && changelog_space(s[end - 1])) --end;
    for (; i < end; ++i) {
        if (s[i] == marker) ++count;
        else if (!changelog_space(s[i])) return false;
    }
    return (marker != '=' && count >= 3) ||
           (paragraph && (marker == '-' || marker == '=') && count == end - start);
}

/* Keep source byte offsets separate from indentation. A tab can straddle
 * a container boundary, leaving columns of padding for its child block. */
typedef struct {
    size_t byte, column, base;
} ChangelogLine;

static inline void changelog_indent(ChangelogLine *p, const char *s, size_t end) {
    while (p->byte < end && changelog_space(s[p->byte])) {
        p->column += s[p->byte] == '\t' ? 4 - p->column % 4 : 1;
        ++p->byte;
    }
}

static inline bool changelog_quote(ChangelogLine *p, const char *s, size_t end) {
    if (p->byte == end || p->column - p->base > 3 || s[p->byte] != '>') return false;
    ++p->byte;
    p->base = ++p->column;
    if (p->byte < end && changelog_space(s[p->byte])) ++p->base;
    changelog_indent(p, s, end);
    return true;
}

/* Consume one item marker. Its parent-relative content column includes
 * up to four columns of padding. Further indentation belongs to the body. */
static inline bool changelog_item(ChangelogLine *p, const char *s, size_t end, bool interrupt) {
    size_t i = p->byte;
    if (s[i] == '-' || s[i] == '*' || s[i] == '+') {
        ++i;
    } else {
        unsigned number = 0;
        while (i < end && changelog_digit(s[i])) {
            if (i - p->byte == 9) return false;
            number = number * 10 + (unsigned)(s[i++] - '0');
        }
        if (i == p->byte || i == end || (s[i] != '.' && s[i] != ')')) return false;
        if (interrupt && number != 1) return false;
        ++i;
    }
    if (i < end && !changelog_space(s[i])) return false;
    ChangelogLine item = {i, p->column + i - p->byte, 0};
    size_t markerEnd = item.column;
    changelog_indent(&item, s, end);
    if (interrupt && item.byte == end) return false;
    item.base = item.byte == end || item.column - markerEnd > 4 ? markerEnd + 1 : item.column;
    *p = item;
    return true;
}

enum { ChangelogContainerLimit = 16 };
typedef struct {
    /* Zero denotes a quote prefix. Each positive entry is the number of
     * columns consumed by one list item relative to its parent. */
    size_t indent[ChangelogContainerLimit], depth;
    enum {
        ChangelogBlockStart, ChangelogBlockEmptyItem, ChangelogBlockParagraph,
        ChangelogBlockFence, ChangelogBlockComment
    } leaf;
    size_t fenceLength, ticks;
    char fenceMarker;
} ChangelogBlocks;

/* Fail closed on damaged or decorated version tokens such as ##v2.0.0,
 * ## [2.0.0] or a truncated triple. Ordinary prose remains history. */
static inline bool changelog_version_start(const char *s, size_t n) {
    if (n && (*s == 'v' || *s == 'V')) { ++s; --n; }
    return n && changelog_digit(*s);
}

static inline bool changelog_ambiguous(const char *s, size_t n) {
    size_t i = 0;
    /* Only skip known decoration. UTF-8 prose can precede a count or date. */
    while (i < n) {
        if (changelog_space(s[i]) || s[i] == '[' || s[i] == '*' || s[i] == '_' || s[i] == '`') ++i;
        else if (changelog_prefix(s + i, n - i, "\u00a0")) i += 2;
        else if (changelog_prefix(s + i, n - i, "\u3000") || changelog_prefix(s + i, n - i, "【") ||
                 changelog_prefix(s + i, n - i, "［") || changelog_prefix(s + i, n - i, "（")) i += 3;
        else break;
    }
    if (!changelog_version_start(s + i, n - i)) return false;
    bool decorated = i != 0, prefixed = s[i] == 'v' || s[i] == 'V';
    if (prefixed) ++i;
    unsigned dots = 0;
    bool digit = false;
    while (i < n && (changelog_digit(s[i]) || s[i] == '.')) {
        if (s[i] == '.') {
            if (!digit) return true;
            ++dots;
        }
        digit = changelog_digit(s[i++]);
    }
    return !digit || dots == 1 || (decorated && (dots || prefixed)) || (!dots && prefixed && i == n);
}

static inline size_t changelog_atx_end(const char *s, size_t i, size_t end) {
    while (end > i && changelog_space(s[end - 1])) --end;
    size_t hashes = end;
    while (hashes > i && s[hashes - 1] == '#') --hashes;
    if (hashes < end && (hashes == i || changelog_space(s[hashes - 1]))) {
        end = hashes;
        while (end > i && changelog_space(s[end - 1])) --end;
    }
    return end;
}

/* Match established containers before opening new ones. A missing prefix
 * is allowed only for a lazy continuation of paragraph text. Leaves such
 * as fences and block comments belong to their exact container path. */
static inline ChangelogResult changelog_block(ChangelogBlocks *blocks, const char *s,
                                              size_t line, size_t end, size_t *heading, bool *visible) {
    ChangelogLine p = {line, 0, 0};
    changelog_indent(&p, s, end);
    size_t depth = 0;
    while (depth < blocks->depth) {
        size_t width = blocks->indent[depth];
        if (width) {
            if (p.byte != end && p.column - p.base < width) break;
            p.base += width;
        } else if (!changelog_quote(&p, s, end)) break;
        ++depth;
    }
    bool matched = depth == blocks->depth;
    if (matched && blocks->leaf == ChangelogBlockFence) {
        size_t j = p.byte;
        while (j < end && s[j] == blocks->fenceMarker) ++j;
        if (p.byte < end && p.column - p.base < 4 && j - p.byte >= blocks->fenceLength) {
            while (j < end && changelog_space(s[j])) ++j;
            if (j == end) {
                blocks->leaf = ChangelogBlockStart;
                return ChangelogOK;
            }
        }
        *visible |= p.byte < end;
        return ChangelogOK;
    }
    bool comment = matched && blocks->leaf == ChangelogBlockComment;
    bool paragraph = blocks->leaf == ChangelogBlockParagraph;
    size_t previous = blocks->depth;
    blocks->depth = depth;
    /* An initially empty list item cannot continue across a blank. */
    if (matched && blocks->leaf == ChangelogBlockEmptyItem && p.byte == end) --blocks->depth;
    blocks->leaf = ChangelogBlockStart;

    /* Reclassify the remainder after every marker, including markers that
     * introduce another container, a heading, or an indented code block. */
    while (!comment && p.byte < end && p.column - p.base < 4) {
        bool interrupt = paragraph && matched;
        if (changelog_rule(s, p.byte, end, interrupt)) {
            *visible = true;
            return ChangelogOK;
        }
        size_t parent = p.base;
        bool quote = changelog_quote(&p, s, end);
        if (!quote && !changelog_item(&p, s, end, interrupt)) break;
        if (blocks->depth == ChangelogContainerLimit) return ChangelogTooLarge;
        blocks->indent[blocks->depth++] = quote ? 0 : p.base - parent;
        paragraph = false;
        if (!quote && p.byte == end) blocks->leaf = ChangelogBlockEmptyItem;
    }
    size_t i = p.byte;
    if (i == end) {
        if (comment) blocks->leaf = ChangelogBlockComment;
        return ChangelogOK;
    }
    bool indented = p.column - p.base >= 4;
    if (comment || (!indented && changelog_prefix(s + i, end - i, "<!--"))) {
        /* The first terminator ends the block at the end of this line.
         * Further inline comments can only affect this line's visibility. */
        if (!comment) i += 4;
        while (end - i >= 3 && memcmp(s + i, "-->", 3)) ++i;
        if (end - i < 3) {
            blocks->leaf = ChangelogBlockComment;
        } else {
            size_t ticks = 0;
            comment = false;
            i += 3;
            *visible |= changelog_visible_end(s, i, end, &comment, &ticks) > i;
        }
        return ChangelogOK;
    }
    if (indented && !paragraph) {
        *visible = true;
        return ChangelogOK;
    }
    if (!indented && (s[i] == '`' || s[i] == '~')) {
        size_t j = i;
        while (j < end && s[j] == s[i]) ++j;
        if (j - i >= 3 && (s[i] == '~' || !memchr(s + j, '`', end - j))) {
            blocks->leaf = ChangelogBlockFence;
            blocks->fenceMarker = s[i];
            blocks->fenceLength = j - i;
            return ChangelogOK;
        }
    }
    if (!indented && !blocks->depth &&
        (changelog_prefix(s + i, end - i, "<!doctype") || changelog_prefix(s + i, end - i, "<html") ||
         changelog_prefix(s + i, end - i, "<body") || changelog_prefix(s + i, end - i, "<head>")))
        return ChangelogInvalid;
    if (!indented && s[i] == '#') {
        size_t level = 1;
        while (i + level < end && s[i + level] == '#') ++level;
        if (level <= 6 && (i + level == end || changelog_space(s[i + level]))) {
            if (!blocks->depth && level == 2) *heading = i;
            else *visible = true;
            return ChangelogOK;
        }
        if (!blocks->depth && level == 2 &&
            (changelog_version_start(s + i + 2, end - i - 2) ||
             changelog_ambiguous(s + i + 2, end - i - 2))) return ChangelogIncomplete;
    }
    /* No block interrupted the paragraph. Restore any omitted prefixes.
     * Inline HTML and code spans cannot swallow a subsequent block. */
    if (paragraph) blocks->depth = previous;
    else blocks->ticks = 0;
    blocks->leaf = ChangelogBlockParagraph;
    *visible |= changelog_visible_end(s, i, end, &comment, &blocks->ticks) > i;
    return ChangelogOK;
}

static inline ChangelogResult changelog_index(ChangelogDocument *doc, const char *local) {
    const char *s = doc->text;
    ChangelogBlocks blocks = {0};
    bool bodyVisible = false;
    doc->preamble = doc->length;
    doc->latest = doc->current = SIZE_MAX;
    for (size_t start = 0; start < doc->length;) {
        size_t line = start, end = start;
        while (end < doc->length && s[end] != '\n') ++end;
        size_t next = end + (end < doc->length);
        start = next;
        size_t heading = SIZE_MAX;
        ChangelogResult result = changelog_block(&blocks, s, line, end, &heading, &bodyVisible);
        if (result != ChangelogOK) return result;
        if (heading == SIZE_MAX) continue;
        size_t i = heading + 2;
        if (doc->count && doc->sections[doc->count - 1].eligible && !bodyVisible) return ChangelogIncomplete;
        bodyVisible = false;
        if (doc->count == ChangelogSectionLimit) return ChangelogTooLarge;
        if (doc->count) doc->sections[doc->count - 1].body.end = line;
        else doc->preamble = line;
        ChangelogSection *part = &doc->sections[doc->count++];
        part->heading = (TextSpan){line, end};
        part->body = (TextSpan){next, doc->length};
        while (i < end && changelog_space(s[i])) ++i;
        /* Keep the raw heading for rendering. Metadata may appear on
         * either side of closing hashes. Visible suffixes still count. */
        bool comment = false;
        size_t ticks = 0;
        size_t titleEnd = changelog_atx_end(s, i, end);
        end = changelog_visible_end(s, i, titleEnd, &comment, &ticks);
        if (comment) return ChangelogIncomplete;
        if (end < titleEnd) end = changelog_atx_end(s, i, end);
        part->title = (TextSpan){i, end};
        part->eligible = changelog_release(s + i, end - i, part->version);
        if (!part->eligible && changelog_ambiguous(s + i, end - i)) return ChangelogIncomplete;
    }
    if (!blocks.depth && (blocks.leaf == ChangelogBlockFence || blocks.leaf == ChangelogBlockComment))
        return ChangelogIncomplete;
    if (doc->count && doc->sections[doc->count - 1].eligible && !bodyVisible) return ChangelogIncomplete;
    if (!doc->count) return ChangelogInvalid;
    uint32_t installed[3];
    bool candidate;
    bool parsed = piano_installed_version(local, installed, &candidate);
    for (size_t i = 0; i < doc->count; ++i) {
        ChangelogSection *part = &doc->sections[i];
        if (!part->eligible) continue;
        for (size_t j = 0; j < i; ++j)
            if (doc->sections[j].eligible && !version_compare(part->version, doc->sections[j].version))
                return ChangelogDuplicate;
        ++doc->eligibleCount;
        if (doc->latest == SIZE_MAX || version_compare(part->version, doc->sections[doc->latest].version) > 0)
            doc->latest = i;
        if (parsed && !candidate && !version_compare(part->version, installed)) doc->current = i;
    }
    if (!parsed) doc->comparison = InvalidLocalVersion;
    else if (!doc->eligibleCount) doc->comparison = NoEligibleReleases;
    else {
        int cmp = version_compare(installed, doc->sections[doc->latest].version);
        /* A candidate is earlier than the matching final, and has no eligible current section. */
        doc->comparison = cmp > 0 ? InstalledAhead : candidate ? NewerAvailable :
                          doc->current == SIZE_MAX ? MissingCurrent :
                          cmp < 0 ? NewerAvailable : UpToDate;
    }
    return ChangelogOK;
}

/* On success the caller owns doc->text. Failures leave no partial document. */
static inline ChangelogResult changelog_parse(const void *bytes, size_t n, const char *local,
                                               ChangelogDocument *doc) {
    if (!doc) return ChangelogInvalid;
    *doc = (ChangelogDocument){0};
    const unsigned char *s = bytes;
    if (!changelog_fits(0, n)) return ChangelogTooLarge;
    if (!s || !n || !changelog_utf8(s, n)) return ChangelogInvalid;
    size_t i = n >= 3 && !memcmp(s, "\xef\xbb\xbf", 3) ? 3 : 0;
    doc->text = malloc(n + 1);
    if (!doc->text) return ChangelogInvalid;
    while (i < n) {
        char c = (char)s[i++];
        if (c == '\r') {
            c = '\n';
            if (i < n && s[i] == '\n') ++i;
        }
        doc->text[doc->length++] = c;
    }
    doc->text[doc->length] = 0;
    ChangelogResult result = changelog_index(doc, local);
    if (result != ChangelogOK) {
        free(doc->text);
        *doc = (ChangelogDocument){0};
    }
    return result;
}

/* Prefer the newest maximum, then installed coverage, then completeness. Language
 * preference is only a tie-breaker, never an input to either network request. */
static inline const ChangelogDocument *changelog_select(const ChangelogDocument *preferred,
                                                        const ChangelogDocument *other, bool *partial) {
    *partial = !preferred || !other;
    if (!preferred || !other) return preferred ? preferred : other;
    int cmp = !preferred->eligibleCount || !other->eligibleCount ?
        (int)preferred->eligibleCount - (int)other->eligibleCount :
        version_compare(preferred->sections[preferred->latest].version, other->sections[other->latest].version);
    *partial = preferred->eligibleCount != other->eligibleCount || cmp;
    if (!*partial) {
        for (size_t i = 0; i < preferred->count; ++i) {
            if (!preferred->sections[i].eligible) continue;
            bool found = false;
            for (size_t j = 0; j < other->count && !found; ++j)
                found = other->sections[j].eligible &&
                    !version_compare(preferred->sections[i].version, other->sections[j].version);
            if (!found) { *partial = true; break; }
        }
    }
    if (cmp) return cmp > 0 ? preferred : other;
    if ((preferred->current == SIZE_MAX) != (other->current == SIZE_MAX))
        return preferred->current != SIZE_MAX ? preferred : other;
    return preferred->eligibleCount >= other->eligibleCount ? preferred : other;
}

#endif
