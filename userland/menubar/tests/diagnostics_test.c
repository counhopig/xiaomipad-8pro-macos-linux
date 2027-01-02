// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _DARWIN_C_SOURCE 1 // mkdtemp in <unistd.h> on macOS
#define _POSIX_C_SOURCE 200809L
#include "DiagnosticsSanitizer.h"
#include <assert.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void privacy(void)
{
    const char *cases[] = {
        "serial=0123456", "androidboot.serialno=abc", "\"IOPlatformSerialNumber\" = \"X123\"",
        "BSSID=00:aa:BB:cc:11:22", "ff:00:01:02:03:04", "10.0.0.1", "[fe80::1%en0]",
        "::ffff:192.168.1.3", "2001:db8:1:2:3:4:5:6", "SSID=Home network", "WPA_PSK=secret",
        "passphrase=two words", "credentials: user,password", "my-computer.local",
        "b381840a-d8cb-4854-93b4-81e1d1ed692e", "cpu_percent=1 SSID=x", "battery_mv=1.2.3.4",
        "/mnt/persist", "mipps_keys", "Keychain", "~/Library/ColorSync", "uptime_seconds="
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(*cases); ++i) {
        Diagnostics d = {0};
        diagAppend(&d, cases[i], strlen(cases[i]));
        assert(!strcmp(d.text, "<redacted>\n"));
    }
    Diagnostics d = {0};
    const char blob[] = "cpu_percent=21\npath=/Users/Jane Doe/Documents\nnetwork_errors=0\0secret\n"
                        "\xff\x80\nnetwork_errors=0";
    diagAppend(&d, NULL, 0);
    diagAppend(&d, "", 0);
    assert(!d.used);
    diagAppend(&d, blob, sizeof(blob) - 1);
    assert(!strcmp(d.text, "cpu_percent=21\n<redacted>\n<redacted>\n<redacted>\nnetwork_errors=0\n"));
    assert(!strstr(d.text, "/Users/") && !strstr(d.text, "Jane Doe"));
    assert(d.used == strlen(d.text));
}

static void limits(void)
{
    Diagnostics d = {0};
    char buf[DiagSection + 1];
    memset(buf, 'x', sizeof(buf));
    diagAppend(&d, buf, sizeof(buf));
    assert(!d.used);
    memset(buf, '\n', sizeof(buf));
    diagAppend(&d, buf, sizeof(buf));
    assert(d.used <= DiagSection && d.used + strlen("<redacted>\n") > DiagSection);
    for (int i = 0; i < 10; ++i) diagAppend(&d, buf, sizeof(buf));
    assert(d.used <= DiagTotal && d.used + strlen("<redacted>\n") > DiagTotal);
    assert(d.text[d.used - 1] == '\n' && strlen(d.text) == d.used);
    d = (Diagnostics){0};
    const char line[] = "cpu_percent=100\n";
    for (int i = 0; i < 500; ++i) diagAppend(&d, line, sizeof(line) - 1);
    assert(d.used == DiagTotal && d.text[DiagTotal] == 0);
}

static void publish(void)
{
    char path[] = "/tmp/piano-diag-XXXXXX";
    assert(mkdtemp(path));
    int dir = open(path, O_RDONLY | O_DIRECTORY);
    assert(dir >= 0);
    Diagnostics d = {0};
    assert(!diagPublish(dir, "empty", &d));
    const char sample[] = "battery_percent=55\n";
    diagAdd(&d, "battery_percent", 55);
    assert(!diagPublish(dir, "../escape", &d));
    assert(diagPublish(dir, "result", &d));
    diagAppend(&d, "serial", 6);
    assert(!diagPublish(dir, "result", &d));
    assert(!symlinkat("result", dir, "link"));
    assert(!diagPublish(dir, "link", &d));
    int fd = openat(dir, "result", O_RDONLY);
    struct stat st;
    assert(fd >= 0 && !fstat(fd, &st) && !(st.st_mode & 077));
    char data[64] = {0};
    assert(read(fd, data, sizeof(data)) == (ssize_t)sizeof(sample) - 1);
    assert(!strcmp(data, sample));
    assert(!close(fd));
    assert(!unlinkat(dir, "link", 0) && !unlinkat(dir, "result", 0));
    assert(!close(dir) && !rmdir(path));
}

int main(void)
{
    privacy();
    limits();
    publish();
    puts("PASS: diagnostic privacy, bounded binary input, section and archive limits, atomic publication");
}
