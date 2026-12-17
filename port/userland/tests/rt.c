// SPDX-License-Identifier: GPL-2.0
/*
 * rt.c - run a command at SCHED_FIFO realtime priority
 *
 * A SCHED_FIFO userspace spinner starves every SCHED_OTHER task and the
 * hung-task/softlockup detector kthreads, with no report.  A watchdog at
 * higher realtime priority still runs, so /init starts /bin/heartbeat
 * through this helper: if it keeps counting while everything else stops,
 * userspace is starving the CPU, and the heartbeat names the top thread.
 *
 * Usage: rt <priority> <command> [args...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <errno.h>

int main(int argc, char **argv)
{
	struct sched_param sp;
	int prio;

	if (argc < 3) {
		fprintf(stderr, "usage: rt <priority> <command> [args...]\n");
		return 2;
	}

	prio = atoi(argv[1]);
	memset(&sp, 0, sizeof(sp));
	sp.sched_priority = prio;

	if (sched_setscheduler(0, SCHED_FIFO, &sp) < 0)
		fprintf(stderr, "rt: sched_setscheduler(SCHED_FIFO, %d): %s\n",
			prio, strerror(errno));
	else
		printf("rt: %s now SCHED_FIFO priority %d\n", argv[2], prio);

	execv(argv[2], &argv[2]);
	fprintf(stderr, "rt: exec %s: %s\n", argv[2], strerror(errno));
	return 127;
}
