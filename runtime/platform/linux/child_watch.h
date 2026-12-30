// SPDX-License-Identifier: GPL-3.0-or-later
// A program the hub or a game started (a game's build, with its compilers) ends when its starter is
// gone, however that ended. On Windows the job does that (win32/platform.cpp); here nothing did:
// after a crash of the hub the build went on unseen, and the next start built the same game beside
// it, in the same files. PR_SET_PDEATHSIG is no use: it goes by the thread that started the
// program, not by the whole starter.
//
// How: the starter holds one end of a pipe, which nobody ever writes to. A small shell in the
// child's process group reads the other end. The system closes the starter's end when it ends, also
// by a crash or a kill; the shell's read is over then, and it stops the group. It is a program of
// its own and no copy of the starter that waits: such a copy would keep the starter's memory
// shared, so that a game that compiles a piece of code while it plays would have to copy every page
// it writes to meanwhile.
#pragma once

#include <cerrno>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

struct ChildWatch
{
    int starter = -1, shell = -1;   // the pipe's two ends; both close by themselves in every program that is started
};

// Before the fork. Without a pipe (no more files to be had) the child runs unwatched.
// Android ends what an app started with the app: nothing to watch there
inline ChildWatch ChildWatch_Make()
{
#ifdef __ANDROID__
    return {};
#endif
    int fd[2];
#ifdef __APPLE__
    // (no pipe2 there: two steps, so platform.cpp starts one program at a time, s_startingChild)
    if (pipe(fd) != 0) return {};
    for (const int end : fd) fcntl(end, F_SETFD, FD_CLOEXEC);
#else
    if (pipe2(fd, O_CLOEXEC) != 0) return {};
#endif
    // (never 0 to 2, which the child replaces: this program may have been started without them)
    ChildWatch w{ fcntl(fd[1], F_DUPFD_CLOEXEC, 3), fcntl(fd[0], F_DUPFD_CLOEXEC, 3) };
    close(fd[0]);
    close(fd[1]);
    return w;
}

// In the forked child, after setsid() (only async-signal-safe calls): starts the shell in this
// process group. Not as a child of the program to come, which knows nothing of it: of a process in
// between, which ends at once
inline void ChildWatch_StartShell(const ChildWatch& w)
{
    if (w.starter < 0 || w.shell < 0) return;
    const pid_t between = fork();
    if (between == 0)
    {
        if (fork() == 0)
        {
            dup2(w.shell, 0);
            execl("/bin/sh", "sh", "-c", "read -r x; kill -TERM 0", (char*)nullptr);
        }
        _exit(127);
    }
    while (between > 0 && waitpid(between, nullptr, 0) < 0 && errno == EINTR) {}
}

// In the starter, after the fork
inline void ChildWatch_Started(ChildWatch& w)
{
    if (w.shell >= 0) close(w.shell);
    w.shell = -1;
}

// In the starter, once the program has ended (or didn't start): the shell ends too, and with it
// whatever the program left running, as on Windows
inline void ChildWatch_Close(ChildWatch& w)
{
    ChildWatch_Started(w);
    if (w.starter >= 0) close(w.starter);
    w.starter = -1;
}
