/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ChangelogParser.h"
#include <assert.h>
#include <stdio.h>

static ChangelogDocument a, b;

static void parse(ChangelogDocument *doc, const char *text, const char *local, ChangelogComparison expected) {
    free(doc->text);
    assert(changelog_parse(text, strlen(text), local, doc) == ChangelogOK);
    assert(doc->comparison == expected);
}

static void rejected(const char *text, size_t length, ChangelogResult expected) {
    ChangelogDocument doc;
    assert(changelog_parse(text, length, "1.0.0", &doc) == expected);
    assert(!doc.text && !doc.count);
}

static void real_file(const char *name, ChangelogDocument *doc) {
    FILE *file = fopen(name, "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    long bytes = ftell(file);
    assert(bytes > 0 && bytes <= ChangelogByteLimit);
    rewind(file);
    char *source = malloc((size_t)bytes + 1);
    assert(source && fread(source, 1, (size_t)bytes, file) == (size_t)bytes);
    source[bytes] = 0;
    fclose(file);
    parse(doc, source, "1.3.2", NewerAvailable);
    assert(doc->preamble > 0 && doc->count >= 35 && doc->eligibleCount >= 8);
    assert(doc->current != SIZE_MAX);
    size_t newer = 0;
    bool release = false, patch = false;
    const char *rc = strstr(doc->text, "\n## 2.0.0-rc1\n");
    bool history = false;
    for (size_t i = 0; i < doc->count; ++i) {
        const ChangelogSection *s = &doc->sections[i];
        assert(s->heading.end + 1 == s->body.start);
        assert(s->body.end == (i + 1 < doc->count ? doc->sections[i + 1].heading.start : doc->length));
        if (rc && doc->text + s->heading.start == rc + 1) {
            assert(!s->eligible && s->body.end > s->body.start);
            history = true;
        }
        if (!s->eligible) continue;
        assert(s->version[0] >= 1);
        if (version_compare(s->version, doc->sections[doc->current].version) <= 0) continue;
        ++newer;
        if (!version_compare(s->version, (uint32_t[]){1,4,0})) release = true;
        if (!version_compare(s->version, (uint32_t[]){1,3,3})) patch = true;
    }
    assert(newer >= 2 && release && patch);
    assert(!rc || history);
    assert(!doc->sections[doc->count - 1].eligible);
    if (doc->eligibleCount == 8) {
        assert(newer == 2 && !version_compare(doc->sections[doc->latest].version, (uint32_t[]){1,4,0}));
        parse(doc, source, "1.4.0", UpToDate);
        assert(doc->latest == doc->current);
        parse(doc, source, "2.0.0-rc1", InstalledAhead);
        parse(doc, source, "2.0.0", InstalledAhead);
    }
    free(source);
}

static void candidates(void) {
    const char *preview = "## 2.0.0-rc1\npreview\n## 1.4.0\nstable\n";
    parse(&a, preview, "1.4.0", UpToDate);
    assert(a.count == 2 && a.eligibleCount == 1 && !a.sections[0].eligible && a.current == 1 && a.latest == 1);
    parse(&a, preview, "2.0.0-rc1", InstalledAhead);
    const char *final = "## 2.0.0\nfinal\n## 2.0.0-rc1\npreview\n## 1.4.0\nstable\n";
    const char *versions[] = {"2.0.0-dev1", "2.0.0-alpha3", "2.0.0-beta10", "2.0.0-rc255"};
    for (size_t i = 0; i < sizeof(versions)/sizeof(*versions); ++i) {
        parse(&a, final, versions[i], NewerAvailable);
        assert(a.current == SIZE_MAX && a.latest == 0 && a.eligibleCount == 2);
    }
    const char *bad[] = {"2.0.0-rc", "2.0.0-rc0", "2.0.0-rc256", "2.0.0-rc1x",
                         "2.0.0-other1", "10000.0.0-dev1", "02.0.0-rc1", "2.0.0-rc01"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) parse(&a, preview, bad[i], InvalidLocalVersion);
}

static void blocks(void) {
    const char *text =
        "\xef\xbb\xbf# changelog\r\n"
        "## v1.0.0 ###   \r\nfirst\r\n"
        "> ## 9.9.9\r\n- ## 9.9.8\r\n  ## 9.9.7\r\n    ## 9.9.6\r\n\t## 9.9.5\r\n"
        "### 9.9.9\r\n1. ## 9.9.9\r\n"
        "~~~sh\r\n## 9.9.9\r\n~~~~\r\n"
        "````plain\r\n```\r\n## 9.9.9\r\n````\r\n"
        "<!--\r\n## 9.9.9\r\n-->\r\n"
        "## 1.10.0\r\nlatest\r\n## 1.2.0\r\nold\r\n"
        "## History\r\n## 0.11.0\r\nupstream\r\n## 0.1.0 (preview)\r\npreview";
    parse(&a, text, "V1.2.0", NewerAvailable);
    assert(a.text[0] == '#' && !strchr(a.text, '\r'));
    assert(a.count == 6 && a.eligibleCount == 3 && a.latest == 1 && a.current == 2);
    assert(a.preamble == strlen("# changelog\n"));
    ChangelogSection s = a.sections[0];
    assert(s.title.end - s.title.start == 6 && !memcmp(a.text + s.title.start, "v1.0.0", 6));
    assert(s.heading.end - s.heading.start == strlen("## v1.0.0 ###   "));
    assert(!memcmp(a.text + s.body.start, "first\n", 6) && s.body.end == a.sections[1].heading.start);
    parse(&a, text, "1.7.0", MissingCurrent);
    parse(&a, text, "not-installed", InvalidLocalVersion);
    parse(&a, text, NULL, InvalidLocalVersion);
    parse(&a, text, "2.0.0", InstalledAhead);
    parse(&a, text, "1.10.0", UpToDate);
    const char *ignored =
        "## 2.0.1-rc1\nrc\n## 2.0.1.2\nextra\n## 4.0.0(unknown)\nx\n"
        "## 2.0.0 （预览版）\npreview\n## 2.0.0 (Preview)\nx\n## 2.0.0 preview\nx\n"
        "## 3.0.1beta\nbeta\n## 4.0.1+build\nx\n## 4294967296.0.0\nx\n"
        "## 0.11.0\nhistory\n## 0.1.0（预览版）\nx";
    parse(&a, ignored, "1.0.0", NoEligibleReleases);
    assert(a.count == 11 && a.latest == SIZE_MAX);
    parse(&a, "## 2.0.0（正式版）\nvalid\n## 1.3.2 2026-12-27\nnote", "1.3.2", NewerAvailable);
    assert(a.eligibleCount == 2);
}

static void atx_and_stability(void) {
    for (int indent = 0; indent <= 3; ++indent) {
        char fixture[180];
        snprintf(fixture, sizeof(fixture), "%*s##\t2.0.0 ###\nnew\n## 1.4.0\ninstalled", indent, "");
        parse(&a, fixture, "1.4.0", NewerAvailable);
        assert(a.count == 2 && a.eligibleCount == 2 && a.latest == 0);
        assert(a.sections[0].heading.start == 0 && a.sections[0].title.start == (size_t)indent + 3);
    }
    parse(&a, "The opener is `<!--`.\n  ## 2.0.0\nThe closer is `-->`.\n## 1.4.0\ninstalled",
          "1.4.0", NewerAvailable);
    assert(a.count == 2 && a.current == 1);
    parse(&a, "```<!--```\n## 2.0.0\n`<!--` literal\n## 1.4.0\nok", "1.4.0", NewerAvailable);
    parse(&a, "## 1.4.0\ninstalled\n- parent\n  ## 9.9.9\n  - child\n   ## 9.9.8\n\n"
              "1. item\n   ## 8.8.8\n> ## 7.7.7\n    ## 6.6.6\n  ~~~sh\n## 5.5.5\n  ~~~",
          "1.4.0", UpToDate);
    assert(a.count == 1);
    parse(&a, "## 2.0.0 RC1\nx\n## 2.0.0 prerelease\ny\n## 2.0.0 候选版\nz\n"
              "## 2.0.0 2026-02-29\nx\n## 2.0.0 nightly\nx\n## 2.0.0 2028-02-29 preview\nx\n"
              "## 2.0.0 (preview)\nx\n## 1.4.0\nstable", "1.4.0", UpToDate);
    assert(a.count == 8 && a.eligibleCount == 1 && a.latest == 7);
    parse(&a, "## 2.0.0 2028-02-29\nnew\n## 1.4.0 (stable)\ninstalled", "1.4.0", NewerAvailable);
    const char *incomplete[] = {
        "## 2.0.0\n<!-- release notes pending -->\n## 1.0.0\nok",
        "## 1.0.0\nok\n## 2.0.0\n \t\n<!-- multi\n## 9.9.9\n-->\n  <!-- note -->  \n",
        "## 1.0.0\nok\n##v2.0.0\nambiguous",
        "## [v2.0.0]\nnew\n## 1.0.0\ninstalled",
        "## 2.0\npartial\n## 1.0.0\ninstalled",
        "## 2.0.\npartial\n## 1.0.0\ninstalled",
        "##\u00a02.0.0\nnew\n## 1.0.0\ninstalled",
    };
    for (size_t i = 0; i < sizeof(incomplete) / sizeof(*incomplete); ++i)
        rejected(incomplete[i], strlen(incomplete[i]), ChangelogIncomplete);
    parse(&a, "## 1.4.0\n<!-- release notes pending --> \ntext <!-- x -->", "1.4.0", UpToDate);
}

static void paragraph_boundaries(void) {
    const char *newer[] = {
        "B <!--\n## 2.0.0\nnew\n-->\n## 1.4.0\ninstalled\n",
        "A `x\ny <!--`\n\n## 2.0.0\nnew\n\nB `x\ny -->`\n\n## 1.4.0\ninstalled\n",
        "A ``x\ny ` <!--``\n## 2.0.0\nnew\n## 1.4.0\ninstalled",
        "Intro\n2. another\n   ## 2.0.0\nnew\n## 1.4.0\ninstalled\n",
        "Intro\n2) another\n   ## 2.0.0\nnew\n## 1.4.0\ninstalled",
        "## 2.0.0 <!-- metadata -->\nnew\n## 1.4.0\ninstalled\n",
        "## 支持 2 款设备\ntext\n## 2.0.0\nnew\n## 1.4.0\ninstalled\n",
    };
    bool partial;
    parse(&b, "## 2.0.0\nnew\n## 1.4.0\ninstalled\n", "1.4.0", NewerAvailable);
    for (size_t i = 0; i < sizeof(newer) / sizeof(*newer); ++i) {
        parse(&a, newer[i], "1.4.0", NewerAvailable);
        assert(a.eligibleCount == 2 && a.current != SIZE_MAX && a.sections[a.latest].version[0] == 2);
        assert(changelog_select(&a, &b, &partial) == &a && !partial);
        assert(changelog_select(&b, &a, &partial) == &b && !partial);
    }

    /* Unclosed backticks cannot cross a blank, heading, rule or code block.
     * A genuine multiline comment after each break still hides its H2. */
    const char *breaks[] = {"\n", "  \t\n", "# heading\n", "### heading\n", "---\n", "~~~\nexample\n~~~\n",
                            "> quote\n", "- item\n"};
    for (size_t i = 0; i < sizeof(breaks) / sizeof(*breaks); ++i) {
        char text[160];
        snprintf(text, sizeof(text), "A `x\n%s<!--\n## 9.9.9\n-->\n## 1.4.0\ninstalled", breaks[i]);
        parse(&a, text, "1.4.0", UpToDate);
        assert(a.count == 1);
    }
    const char *lists[] = {"Intro\n1. item", "Intro\n1) item", "Intro\n\n2. item",
                           "# Heading\n2) item", "Intro\n---\n2. item", "2. item"};
    for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i) {
        char text[160];
        snprintf(text, sizeof(text), "%s\n   ## 9.9.9\nnested\n## 1.4.0\ninstalled", lists[i]);
        parse(&a, text, "1.4.0", UpToDate);
        assert(a.count == 1);
    }
}

static void lazy_list_continuations(void) {
    /* The same marker can start a sibling after a lazy continuation but
     * cannot interrupt ordinary prose. Only top-level H2s are releases. */
    const char *nested[] = {
        "1. first\ncontinued\n2. another",
        "1) first\ncontinued\n2) another",
        "1. first\ncontinued\nstill going\n2. another",
        "1) first\n   indented\ncontinued\n2) another",
        "1. first\ncontinued\n2. another\ncontinued\n3. last",
        "1. first\ncontinued\n> quoted\ncontinued\n2. another",
        "1. first\ncontinued\n",
        "1. first\ncontinued",
    };
    const char *top[] = {
        "Intro\n2. another",
        "Intro\n2) another",
        "1. first\ncontinued\n\nIntro\n2. another",
        "1) first\ncontinued\n### Heading\nIntro\n2) another",
        "1. first\ncontinued\n   ### Child\nIntro\n2. another",
        "1. first\ncontinued\n---\nIntro\n2. another",
        "1. first\ncontinued\n~~~\ncode\n~~~\nIntro\n2. another",
        "1. first\ncontinued\n<!-- break -->\nIntro\n2. another",
        "1. ## Child\nIntro\n2. another",
    };
    char text[200];
    bool partial;
    parse(&b, "## 1.4.0\ninstalled\n", "1.4.0", UpToDate);
    for (size_t i = 0; i < sizeof(nested) / sizeof(*nested); ++i) {
        snprintf(text, sizeof(text), "## 1.4.0\ninstalled\n%s\n   ## 2.0.0\n   example\n", nested[i]);
        parse(&a, text, "1.4.0", UpToDate);
        assert(a.count == 1 && a.eligibleCount == 1 && a.sections[0].body.end == strlen(text));
        assert(changelog_select(&a, &b, &partial) == &a && !partial);
    }
    for (size_t i = 0; i < sizeof(top) / sizeof(*top); ++i) {
        snprintf(text, sizeof(text), "## 1.4.0\ninstalled\n%s\n   ## 2.0.0\n   example\n", top[i]);
        parse(&a, text, "1.4.0", NewerAvailable);
        assert(a.count == 2 && a.eligibleCount == 2 && a.latest == 1);
    }
    parse(&a, "## 1.4.0\ninstalled\n1. first\ncontinued\n2. another\n   ## 2.0.0\n   example\n"
              "## 1.5.0\nreal release", "1.4.0", NewerAvailable);
    assert(a.count == 2 && a.latest == 1 && a.sections[1].version[0] == 1);
}

/* Lazy text after a child paragraph keeps the next sibling in a list.
 * After a non-paragraph block it starts prose, which 2. cannot interrupt. */
static void check_child(const char *parent, const char *child, ChangelogComparison expected) {
    char text[320];
    char delimiter = parent[1] == ')' ? ')' : '.';
    int n = snprintf(text, sizeof(text), "## 1.4.0\ninstalled\n%s first\n%s"
                     "continued\n2%c another\n   ## 2.0.0\n   example\n", parent, child, delimiter);
    assert(n > 0 && n < (int)sizeof(text));
    parse(&a, text, "1.4.0", expected);
    parse(&b, text, "1.4.0", expected);
    bool partial;
    assert(changelog_select(&a, &b, &partial) == &a && !partial);
    assert(a.count == (expected == UpToDate ? 1u : 2u) && a.count == a.eligibleCount);
    assert(a.sections[a.latest].body.end == (size_t)n);
}

static void container_boundaries(void) {
    const char *markers[] = {"1.", "1)", "-", "*"};
    size_t count = sizeof(markers) / sizeof(*markers);
    for (size_t d = 0; d < count; ++d) {
        const char *parent = markers[d];
        for (size_t j = 0; j < count; ++j) {
            char child[120];
            /* Child content starts at column six for ordered items, five
             * for bullets. Four more columns after a blank start code. */
            int column = 3 + (int)strlen(markers[j]) + 1;
            for (int pad = 0; pad <= 4; ++pad) {
                snprintf(child, sizeof(child), "   %s child\n\n%*smore\n", markers[j], column + pad, "");
                check_child(parent, child, pad < 4 ? UpToDate : NewerAvailable);
            }
            snprintf(child, sizeof(child), "   %s ### Child\n", markers[j]);
            check_child(parent, child, NewerAvailable);
            snprintf(child, sizeof(child), "   %s > ### Child\n", markers[j]);
            check_child(parent, child, NewerAvailable);
            snprintf(child, sizeof(child), "   %s > quoted\n", markers[j]);
            check_child(parent, child, UpToDate);
        }
        check_child(parent, "\n\tcode\n", UpToDate);
        check_child(parent, "\n\t\tcode\n", NewerAvailable);
        check_child(parent, "\n  \t  code\n", strlen(parent) == 1 ? NewerAvailable : UpToDate);
        check_child(parent, "\n  \t   code\n", NewerAvailable);
        check_child(parent, "   1. child\n\n\t\tmore\n", UpToDate);
        check_child(parent, "   > - ### Child\n", NewerAvailable);
        check_child(parent, "   > - a ``x\ny ` <!--``\n", UpToDate);
        check_child(parent, "   - ```md\n     ## 9.0.0\n     ```\n", NewerAvailable);
        check_child(parent, "   > ~~~\n   > ## 9.0.0\n   > ~~~\n", NewerAvailable);
        check_child(parent, "   - <!--\n     ## 9.0.0\n     -->\n", NewerAvailable);
        check_child(parent, "   - <!--\n", NewerAvailable);
        check_child(parent, "   - ~~~\n", NewerAvailable);
    }
    parse(&a, "## 1.4.0\ninstalled\n<!-- first --> <!-- second\n## 2.0.0\nnew\n-->",
          "1.4.0", NewerAvailable);
    parse(&a, "## 1.4.0\ninstalled\n\n1.\n\n   ## 2.0.0\nnew", "1.4.0", NewerAvailable);
    parse(&a, "## 1.4.0\ninstalled\n1.\tchild\n   ## 2.0.0\nnew", "1.4.0", NewerAvailable);
    check_child("01.", "continued\n", UpToDate);
    check_child("1.", "   >\t- ### Child\n", NewerAvailable);
    check_child("1.", "   -\titem\n\n\t\t   more\n", UpToDate);
    check_child("1.", "   -\titem\n\n\t\t\tcode\n", NewerAvailable);
    char text[160];
    for (int depth = ChangelogContainerLimit; depth <= ChangelogContainerLimit + 1; ++depth) {
        char quotes[ChangelogContainerLimit + 2];
        memset(quotes, '>', (size_t)depth);
        quotes[depth] = 0;
        snprintf(text, sizeof(text), "## 1.4.0\ninstalled\n%s ## 9.0.0\nexample", quotes);
        if (depth == ChangelogContainerLimit) parse(&a, text, "1.4.0", UpToDate);
        else rejected(text, strlen(text), ChangelogTooLarge);
    }
}

static void heading_annotations(void) {
    const char *heading = "  ## v2.0.0 <!-- first --> <!-- 中文 --> ###";
    char fixture[200];
    snprintf(fixture, sizeof(fixture), "%s\nnew\n## 1.4.0 ## <!-- installed -->\nold", heading);
    parse(&a, fixture, "1.4.0", NewerAvailable);
    ChangelogSection s = a.sections[0];
    assert(a.eligibleCount == 2 && s.heading.end == strlen(heading) && s.body.start == strlen(heading) + 1);
    assert(s.title.end - s.title.start == 6 && !memcmp(a.text + s.title.start, "v2.0.0", 6));
    assert(!memcmp(a.text + s.body.start, "new\n", 4));
    parse(&a, "## 2.0.0 RC1 <!-- meta -->\nx\n## 3.0.0 <!-- meta --> prerelease\nx\n"
              "## 4.0.0 `<!-- example -->`\nx\n## 1.4.0\ninstalled", "1.4.0", UpToDate);
    assert(a.eligibleCount == 1 && a.count == 4);
    parse(&a, "## 支持2款设备\ntext\n## 新增 2.0 功能\ntext\n## 【2 款设备】\ntext\n## 1.4.0\ninstalled",
          "1.4.0", UpToDate);
    assert(a.count == 4 && a.eligibleCount == 1 && a.current == 3);
    const char *decorated = "## 【2.0.0】\nnew\n## 1.4.0\ninstalled";
    rejected(decorated, strlen(decorated), ChangelogIncomplete);
    const char *duplicate = "## 2.0.0 <!-- meta -->\nnew\n## v2.0.0\nagain";
    rejected(duplicate, strlen(duplicate), ChangelogDuplicate);
    const char *empty = "## 2.0.0 <!-- meta -->\n<!-- invisible -->\n## 1.4.0\ninstalled";
    rejected(empty, strlen(empty), ChangelogIncomplete);
    const char *unfinished = "## 2.0.0 <!-- meta\n## 1.4.0\ninstalled";
    rejected(unfinished, strlen(unfinished), ChangelogIncomplete);
}

static void invalid(void) {
    const char *duplicate = "## v01.02.003\na\n## 1.2.3\nb";
    rejected(duplicate, strlen(duplicate), ChangelogDuplicate);
    const char *invalid[] = { "", "  \n", "404: Not Found", "<HTML>\n## 3.0.0\nfake", "<!DOCTYPE html>\n## 1.0.0\nbad",
        "## 1.2.3\n\xc0\xaf", "## 1.2.3\n\xed\xa0\x80", "## 1.2.3\n\xf4\x90\x80\x80", "## 1.2.3\n\xe4\xb8" };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        rejected(invalid[i], strlen(invalid[i]), ChangelogInvalid);
    const char nul[] = "## 1.0.0\nx\0y";
    rejected(nul, sizeof(nul) - 1, ChangelogInvalid);
    const char unfinished[] = "## 1.0.0\n```\n## 9.0.0";
    rejected(unfinished, sizeof(unfinished) - 1, ChangelogIncomplete);
    rejected("## 1.0.0\n", 9, ChangelogIncomplete);
    rejected("x", ChangelogByteLimit + 1, ChangelogTooLarge);
    assert(changelog_fits(ChangelogByteLimit - 5, 5));
    assert(!changelog_fits(ChangelogByteLimit - 5, 6));
    assert(!changelog_fits(SIZE_MAX, 0) && !changelog_fits(1, SIZE_MAX));
    assert(changelog_due(0, 1) && !changelog_due(100, 101) && changelog_due(101, 100));
    assert(changelog_due(100, 86500) && !changelog_due(100, 86499));
}

static void lag(void) {
    bool partial;
    parse(&a, "## 1.4.0\nA\n## 1.3.2\nB", "1.3.2", NewerAvailable);
    parse(&b, "## 1.3.2\nC", "1.3.2", UpToDate);
    assert(changelog_select(&b, &a, &partial) == &a && partial);
    assert(changelog_select(&a, NULL, &partial) == &a && partial);
    assert(changelog_select(NULL, NULL, &partial) == NULL && partial);
    parse(&b, "## 1.4.0\nC\n## 1.3.3\nD", "1.3.2", MissingCurrent);
    assert(changelog_select(&b, &a, &partial) == &a && partial);
    parse(&b, "## 1.3.2\nX\n## 1.4.0\nY", "1.3.2", NewerAvailable);
    assert(changelog_select(&b, &a, &partial) == &b && !partial);
    parse(&a, "## 2.0.0\nnew\n## 1.4.0\ninstalled", "1.4.0", NewerAvailable);
    parse(&b, "## 2.0.0\nnew\n## 1.3.0\nold\n## 1.2.0\nolder", "1.4.0", MissingCurrent);
    assert(changelog_select(&a, &b, &partial) == &a && partial);
    assert(changelog_select(&b, &a, &partial) == &a && partial);
    parse(&a, "## 2.0.0\nnew\n## 1.3.0\nold", "1.4.0", MissingCurrent);
    assert(changelog_select(&a, &b, &partial) == &b && partial);
    assert(changelog_select(&b, &a, &partial) == &b && partial);
}

int main(void) {
    real_file("CHANGELOG.md", &a);
    real_file("CHANGELOG.en.md", &b);
    bool partial;
    assert(changelog_select(&a, &b, &partial) == &a && !partial);
    candidates();
    blocks();
    atx_and_stability();
    paragraph_boundaries();
    lazy_list_continuations();
    container_boundaries();
    heading_annotations();
    invalid();
    lag();
    free(a.text);
    free(b.text);
    puts("changelog_test: passed");
    return 0;
}
