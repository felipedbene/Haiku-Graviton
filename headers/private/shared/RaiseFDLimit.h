/*
 * Copyright 2026, DeBeOS. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _RAISE_FD_LIMIT_H
#define _RAISE_FD_LIMIT_H


#ifndef __cplusplus
#	error RaiseFDLimit.h is C++ only
#endif

#include <sys/resource.h>


namespace BPrivate {


/*!	Raises the soft RLIMIT_NOFILE of the calling team to at least \a minimum,
	clamped to the current hard limit. Never lowers either limit: children
	inherit the soft limit, so lowering it here (as the old fixed
	"rlim_cur = 512" did once the kernel default became 1024, #1301) would
	cap every program started from this team.
	Returns 0, or -1 with errno set when getrlimit() or setrlimit() fails.
	C++ only (namespace BPrivate); header-only and otherwise plain POSIX, so
	graviton/scripts/fd-limit-selftest compiles it on the build host.
*/
static inline int
raise_fd_limit(rlim_t minimum)
{
	struct rlimit rl;
	if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
		return -1;

	rlim_t target = minimum;
	if (rl.rlim_max != RLIM_INFINITY && target > rl.rlim_max)
		target = rl.rlim_max;
	if (rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur >= target)
		return 0;

	rl.rlim_cur = target;
		// rlim_max stays as it is: neither lowered nor raised
	if (setrlimit(RLIMIT_NOFILE, &rl) != 0)
		return -1;
	return 0;
}


}	// namespace BPrivate


using BPrivate::raise_fd_limit;


#endif	// _RAISE_FD_LIMIT_H
