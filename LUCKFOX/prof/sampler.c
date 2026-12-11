// Minimal sampling profiler for boards without perf. Linked into kek with KEK_PROF=1.
// A helper thread sends SIGPROF every $KEK_PROF_US (default 500) microseconds to the busiest
// thread (re-chosen every second from /proc/self/task), which is the emulated CPU. Only that
// thread is interrupted, so the blocking socket calls of the other threads are not disturbed.
// The handler records the PC and LR. Control without signals (a signal would land on a random
// thread and break its socket calls): write "reset" or "dump" to $KEK_PROF_OUT.ctl; it is acted
// on within a second and removed. dump writes $KEK_PROF_OUT (default /tmp/kek-prof.bin) as pairs
// of little-endian uint32 (pc, lr) and resets the buffer.
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define MAX_SAMPLES (1 << 20)
#define MAX_TASKS 64
static uint32_t samples[MAX_SAMPLES][2];
static volatile unsigned n_samples;
static const char *out_path;

static void on_prof(int sig, siginfo_t *si, void *ctx)
{
	(void)sig; (void)si;
	ucontext_t *uc = ctx;
	unsigned i = __atomic_fetch_add(&n_samples, 1, __ATOMIC_RELAXED);
	if (i < MAX_SAMPLES) {
		samples[i][0] = uc->uc_mcontext.arm_pc;
		samples[i][1] = uc->uc_mcontext.arm_lr;
	}
}

static void do_dump(void)
{
	unsigned n = n_samples < MAX_SAMPLES ? n_samples : MAX_SAMPLES;
	int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		const char *p = (const char *)samples;
		size_t left = n * sizeof samples[0];
		while (left) { ssize_t w = write(fd, p, left); if (w <= 0) break; p += w; left -= w; }
		close(fd);
	}
	n_samples = 0;
}

static long task_cpu(int tid)
{
	char path[64], buf[512];
	snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0) return -1;
	buf[n] = 0;
	char *p = strrchr(buf, ')');  // skip "pid (comm)"
	if (!p) return -1;
	long utime = 0, stime = 0;
	// fields after ')': state(3) ... utime(14) stime(15)
	if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &utime, &stime) != 2) return -1;
	return utime + stime;
}

static int busiest_tid(int self)
{
	static int  tids[MAX_TASKS];
	static long prev[MAX_TASKS];
	static int  n_prev;
	int best = -1; long best_d = -1;
	DIR *d = opendir("/proc/self/task");
	if (!d) return -1;
	struct dirent *e;
	while ((e = readdir(d))) {
		int tid = atoi(e->d_name);
		if (tid <= 0 || tid == self) continue;
		long c = task_cpu(tid);
		long p = 0;
		for (int i = 0; i < n_prev; i++) if (tids[i] == tid) p = prev[i];
		if (c - p > best_d) { best_d = c - p; best = tid; }
		int i;
		for (i = 0; i < n_prev && tids[i] != tid; i++) ;
		if (i == n_prev && n_prev < MAX_TASKS) n_prev++;
		if (i < MAX_TASKS) { tids[i] = tid; prev[i] = c; }
	}
	closedir(d);
	return best;
}

static char ctl_path[256];
static volatile int enabled;  // nothing is signalled before "reset": startup code does blocking calls

static void check_ctl(void)
{
	char c = 0;
	int fd = open(ctl_path, O_RDONLY);
	if (fd < 0) return;
	if (read(fd, &c, 1) != 1) c = 0;
	close(fd);
	unlink(ctl_path);
	if (c == 'd') do_dump();
	else if (c == 'r') { n_samples = 0; enabled = 1; }
}

static void *sampler_thread(void *arg)
{
	(void)arg;
	long us = getenv("KEK_PROF_US") ? atol(getenv("KEK_PROF_US")) : 500;
	int self = syscall(SYS_gettid), pid = getpid(), target = -1;
	struct timespec next;
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (unsigned long k = 0;; k++) {
		if (k % (1000000 / us) == 0) {
			check_ctl();
			target = busiest_tid(self);
		}
		next.tv_nsec += us * 1000;
		while (next.tv_nsec >= 1000000000) { next.tv_nsec -= 1000000000; next.tv_sec++; }
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
		if (enabled && target > 0)
			syscall(SYS_tgkill, pid, target, SIGPROF);
	}
	return NULL;
}

__attribute__((constructor)) static void sampler_start(void)
{
	out_path = getenv("KEK_PROF_OUT");
	if (!out_path) out_path = "/tmp/kek-prof.bin";

	struct sigaction sa = { 0 };
	sa.sa_sigaction = on_prof;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGPROF, &sa, NULL);
	snprintf(ctl_path, sizeof ctl_path, "%s.ctl", out_path);

	pthread_t th;
	int rc = pthread_create(&th, NULL, sampler_thread, NULL);
	if (rc == 0)
		pthread_detach(th);
	dprintf(2, "kek-prof: sampler thread %s, control file %s\n", rc == 0 ? "started" : strerror(rc), ctl_path);
}
