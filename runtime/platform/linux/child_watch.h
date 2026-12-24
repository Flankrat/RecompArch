// SPDX-License-Identifier: GPL-3.0-or-later
// A program the hub started (a game's build, with its compilers) ends when the hub is gone, however
// the hub ended. On Windows the job does that (win32/platform.cpp); here nothing did: after a crash
// of the hub the build went on unseen, and the next start built the same game beside it, in the same
// files. PR_SET_PDEATHSIG is no use: it goes by the thread that started the program, not by the hub.
#pragma once

#include <cerrno>
#include <csignal>
#include <ctime>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

// Called in the forked child, after setsid() and the redirections (only async-signal-safe calls):
// starts the program and stays as its parent, in the same process group, so that stopping the group
// stops both. When starter (the hub's process) is gone the whole group is stopped; when the program
// ends, this process ends with its exit code (128 + the signal's number when a signal ended it).
[[noreturn]] inline void ChildWatch_Run(const char* path, char* const* argv, pid_t starter)
{
    // the hub's files and pipes: a pipe that this process kept open would not close with the hub's end
#ifdef SYS_close_range
    const bool closed = syscall(SYS_close_range, 3u, ~0u, 0u) == 0;
#else
    const bool closed = false;
#endif
    for (int fd = 3; !closed && fd < 4096; fd++) close(fd);
    // (the hub's own handlers are still set up in a forked process)
    for (int s : { SIGTERM, SIGINT, SIGHUP, SIGCHLD }) signal(s, SIG_DFL);
    const pid_t program = fork();
    if (program <= 0)   // (the program itself; also when there is no second process to be had: unwatched, as before)
    {
        execv(path, argv);
        _exit(127);
    }
    for (;;)
    {
        int st = 0;
        const pid_t r = waitpid(program, &st, WNOHANG);
        if (r == program) _exit(WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st));
        if (r < 0 && errno != EINTR) _exit(127);
        if (getppid() != starter)
        {
            kill(0, SIGTERM);   // (the group, this process with it)
            _exit(143);
        }
        const timespec wait{ 0, 100'000'000 };
        nanosleep(&wait, nullptr);
    }
}
