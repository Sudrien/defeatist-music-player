/*
 * realtime.h -- 10022: a realtime priority for the thread that gives the
 * sound, so that nothing else that wants the processor makes it late.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <sys/types.h>

namespace platform {

/* Under PipeWire's own, 20, which must take what this gives. */
constexpr int kRealtime = 10;

/* For a thread of this process, by its number: of the system if it lets this
 * user, else of rtkit, which is asked over D-Bus and may take half a second.
 * False if neither will, and the thread is as it was. One at a time: a thread
 * that works 0.1 s without a rest is put back, since at 0.2 s the system would
 * end the program. */
bool make_realtime(pid_t thread);
/* The second way alone. */
bool ask_rtkit(pid_t thread);

} // namespace platform
