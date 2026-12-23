// SPDX-License-Identifier: BSD-3-Clause
//
/// @file
/// The path of the running program, for a run of budyk's own: the
/// dashboard's rule suggestions are `budyk suggest-rules`, a child of
/// the daemon.
#pragma once
#include <string>

namespace budyk {

/// The running program's path, as the kernel has it (Linux:
/// `/proc/self/exe`; FreeBSD: `kern.proc.pathname`). A binary replaced
/// since it started (an upgrade) is named by its path, the new one
/// there now (Linux marks the old one " (deleted)"). Empty when the
/// system does not say, with the errno in `err` (when given).
std::string self_exe_path(int* err = nullptr);

} // namespace budyk
