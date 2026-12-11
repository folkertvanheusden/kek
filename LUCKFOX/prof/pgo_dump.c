// For profile-guided optimisation (KEK_PGO=gen). kek is normally stopped with a signal and never
// reaches exit(), where the profile counters would be written. This helper thread writes them
// (__gcov_dump) whenever the file $KEK_PGO_CTL (default /tmp/kek-pgo.ctl) appears, then removes it.
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

extern void __gcov_dump(void);
extern void __gcov_reset(void);

static void *pgo_thread(void *arg)
{
	const char *ctl = arg;
	for (;;) {
		usleep(500000);
		if (access(ctl, F_OK) == 0) {
			__gcov_dump();
			__gcov_reset();  // the next dump only adds what ran since this one
			unlink(ctl);
		}
	}
	return NULL;
}

__attribute__((constructor)) static void pgo_start(void)
{
	const char *ctl = getenv("KEK_PGO_CTL");
	pthread_t th;
	pthread_create(&th, NULL, pgo_thread, (void *)(ctl ? ctl : "/tmp/kek-pgo.ctl"));
	pthread_detach(th);
}
