// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef __APPLE__
#define _GNU_SOURCE
#endif
#include "nat.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static int wake[2], status, wait_error;
static pid_t child;

static void notify(int sig)
{
    int saved = errno;
    unsigned char byte = sig;
    (void)write(wake[1], &byte, 1);
    errno = saved;
}

static int reaped(void)
{
    pid_t pid;
    do pid = waitpid(child, &status, WNOHANG); while (pid < 0 && errno == EINTR);
    if (pid < 0) wait_error = errno;
    return pid != 0;
}

static void terminate(void)
{
    // Allow ten 100 ms relay ticks for shutdown, then as long for KILL.
    for (int i = 0; i < 20; i++) {
        if (i == 0 || i == 10) kill(child, i ? SIGKILL : SIGTERM);
        if (reaped()) return;
        // Reuse the 100 ms child check interval from commit 05e06056.
        nanosleep(&(struct timespec){.tv_nsec = 100000000}, NULL);
    }
    if (!reaped()) wait_error = ETIMEDOUT;
}

static int stopped(void)
{
    unsigned char signals[64];
    ssize_t n = read(wake[0], signals, sizeof signals);
    for (ssize_t i = 0; i < n; i++)
        if (signals[i] != SIGCHLD) kill(child, signals[i]);
    return reaped();
}

static int private_fd(int fd)
{
    return fcntl(fd, F_SETFD, FD_CLOEXEC) || fcntl(fd, F_SETFL, O_NONBLOCK);
}

static int spawn(char **args, int fd)
{
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    sigset_t supervised, mask;
    sigemptyset(&supervised);
    sigaddset(&supervised, SIGCHLD);
    sigaddset(&supervised, SIGINT);
    sigaddset(&supervised, SIGTERM);
    if (sigprocmask(SIG_UNBLOCK, &supervised, NULL) ||
        sigprocmask(SIG_SETMASK, NULL, &mask)) return errno;
    int err = posix_spawn_file_actions_init(&files);
    if (err) return err;
    err = posix_spawnattr_init(&attr);
    if (!err) {
        err = posix_spawn_file_actions_adddup2(&files, fd, 3);
#ifdef __APPLE__
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
        for (int i = 0; !err && i < 3; i++)
            if (!(fcntl(i, F_GETFD) & FD_CLOEXEC))
                err = posix_spawn_file_actions_addinherit_np(&files, i);
#else
        if (!err) err = posix_spawn_file_actions_addclosefrom_np(&files, 4);
#endif
        if (!err) err = posix_spawnattr_setflags(&attr, flags);
        if (!err) err = posix_spawnattr_setsigmask(&attr, &mask);
        if (!err) err = posix_spawnattr_setsigdefault(&attr, &supervised);
        if (!err) err = posix_spawn(&child, args[0], &files, &attr, args, environ);
        posix_spawnattr_destroy(&attr);
    }
    posix_spawn_file_actions_destroy(&files);
    return err;
}

static int launch(char **args, struct forward *rules, int count)
{
    // Allow a burst of 64 full Ethernet frames in either direction.
    int pair[2], size = 64 * NAT_MAX;
    struct sigaction action = {.sa_handler = notify, .sa_flags = SA_NOCLDSTOP};
    sigfillset(&action.sa_mask);
    if (pipe(wake) || private_fd(wake[0]) || private_fd(wake[1]) ||
        socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) || private_fd(pair[0]) ||
        sigaction(SIGCHLD, &action, NULL) ||
        sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        signal(SIGPIPE, SIG_IGN) == SIG_ERR) return -1;
    for (int i = 0; i < 2; i++)
        if (setsockopt(pair[i], SOL_SOCKET, SO_SNDBUF, &size, sizeof size) ||
            setsockopt(pair[i], SOL_SOCKET, SO_RCVBUF, &size, sizeof size)) return -1;
    args[2] = "3";
    int error = spawn(args, pair[1]);
    if (error) {
        errno = error;
        perror(args[0]);
        return 127;
    }
    close(pair[1]);
    if (nat_loop(pair[0], stopped, rules, count, wake[0])) {
        terminate();
        fputs("gh-nat: relay failed\n", stderr);
    }
    close(pair[0]);
    if (wait_error) {
        errno = wait_error;
        perror("gh-nat: waitpid");
        return 1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static int port(const char **s)
{
    int n = 0;
    while (**s >= '0' && **s <= '9') {
        n = n * 10 + (**s - '0');
        (*s)++;
        if (n > 65535) return 0;
    }
    return n;
}

static int usage(const char *reason)
{
    fprintf(stderr, "gh-nat: %s\n", reason);
    fputs("Usage: gh-nat [--forward host_port:guest_port]... [--dns ipv4] -- gh-linux [args...]\n", stderr);
    return 2;
}

int main(int argc, char **argv)
{
    struct forward rules[NAT_FORWARDS];
    int hosts[NAT_FORWARDS], count = 0, i = 1;
    while (i < argc && strcmp(argv[i], "--")) {
        if (i + 1 == argc) return usage("expected -- or an option with a value");
        const char *value = argv[i + 1];
        if (!strcmp(argv[i], "--dns")) {
            if (dns_server || inet_pton(AF_INET, value, &dns_server) != 1 || !dns_server)
                return usage("expected one --dns with a nonzero IPv4 address");
        } else if (!strcmp(argv[i], "--forward")) {
            if (count == NAT_FORWARDS) return usage("at most 16 --forward rules");
            int host = port(&value);
            if (*value++ != ':') return usage("--forward requires host:guest");
            int guest = port(&value);
            if (!host || !guest || *value) return usage("--forward requires host:guest ports in 1..65535");
            for (int j = 0; j < count; j++)
                if (hosts[j] == host) return usage("duplicate --forward host port");
            hosts[count] = host;
            rules[count++] = (struct forward){.fd = -1, .port = guest};
        } else return usage("unknown option, expected --forward, --dns or --");
        i += 2;
    }
    if (i + 1 >= argc || !*argv[i + 1]) return usage("expected -- followed by a child executable");
    i++;
    for (int j = i + 1; j < argc; j++)
        if (!strcmp(argv[j], "--net-fd") || !strncmp(argv[j], "--net-fd=", 9))
            return usage("child --net-fd conflicts with gh-nat");
    for (int j = 0; j < count; j++)
        if (nat_listen(&rules[j], hosts[j], rules[j].port)) goto error;
    char **args = calloc(argc - i + 3, sizeof *args);
    if (!args) goto error;
    args[0] = argv[i];
    args[1] = "--net-fd";
    memcpy(args + 3, argv + i + 1, (argc - i - 1) * sizeof *args);
    int rc = launch(args, rules, count);
    free(args);
    if (rc >= 0) return rc;
error:
    perror("gh-nat");
    return 1;
}
