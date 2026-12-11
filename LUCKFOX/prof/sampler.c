// Minimal SIGPROF sampling profiler for boards without perf.
// Linked into kek with KEK_PROF=1. Records the PC and LR every ~1 ms of CPU time.
// "kill -USR2 <pid>" writes the samples to $KEK_PROF_OUT (default /tmp/kek-prof.bin)
// as pairs of little-endian uint32 (pc, lr), and resets the buffer.
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#define MAX_SAMPLES (1 << 20)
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

static void on_dump(int sig)
{
	(void)sig;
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

__attribute__((constructor)) static void sampler_start(void)
{
	out_path = getenv("KEK_PROF_OUT");
	if (!out_path) out_path = "/tmp/kek-prof.bin";

	struct sigaction sa = { 0 };
	sa.sa_sigaction = on_prof;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGPROF, &sa, NULL);
	signal(SIGUSR2, on_dump);

	struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
	setitimer(ITIMER_PROF, &it, NULL);
}
