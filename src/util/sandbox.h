// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// Capability mode for the one-shot commands: FreeBSD's capsicum(4).
/// A command opens what it needs (its files, the directory it reads,
/// the terminal), limits those descriptors to what it does with them,
/// and enters capability mode before it reads what comes from outside
/// (a ring, the LLM's reply, the daemon's replies). From there on the
/// process reaches nothing by a path, opens no connection and runs no
/// program: a parser that a crafted input took over can do no more than
/// the descriptors allow. On Linux each call does nothing and is 0.

namespace budyk {

/// Whether a build has capability mode at all (FreeBSD).
bool sandbox_supported();

/// Enters capability mode, having first read what libc would otherwise
/// open on first use there (the time zone, the C library's message
/// catalogue for strerror()). 0, or -errno; a FreeBSD kernel built
/// without capability mode (ENOSYS) is 0, as capsicum_helpers(3)'s
/// caph_enter() has it, and so is Linux. `entered`, when given, says
/// whether the process is in capability mode now.
int sandbox_enter(bool* entered = nullptr);

/// Whether the process is in capability mode.
bool sandbox_active();

/// Limits standard input to reading and standard output and error to
/// writing, with of the terminal's ioctls only those that read its mode
/// and size, and with `terminal` (a full-screen program's) those that
/// set its mode and flush or drain it: a parser taken over could
/// otherwise push characters into the terminal's input (TIOCSTI), which
/// the shell would run after the command. A descriptor that is closed
/// is left so. 0 or -errno.
int sandbox_limit_stdio(bool terminal = false);

/// Limits a directory's descriptor to looking files up in it and
/// reading them, mapping them and taking their status, and with `write`
/// also to writing them (not to making, removing or renaming one): a
/// file opened through it has no more. 0 or -errno.
int sandbox_limit_dir(int dirfd, bool write);

/// Limits a regular file's descriptor to writing it (and truncating it,
/// taking its status). 0 or -errno.
int sandbox_limit_write(int fd);

/// Limits a directory's descriptor to making a file in it and writing
/// that file (the output a command has yet to write). 0 or -errno.
int sandbox_limit_dir_create(int dirfd);

} // namespace budyk
