/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * One process-lifetime serial deferred-close worker with a fixed reservation
 * pool. There is no malloc, per-close thread, timer, VM-teardown join or
 * synchronous close fallback: a connected connection reserves capacity before
 * its descriptor exists, and defer() only moves a reserved fd to the worker.
 */
#include "fplinux-pm-l2cap-close.h"

#include <pthread.h>
#include <stdbool.h>
#include <unistd.h>

#define CLOSE_CAPACITY 32

struct close_node {
	int fd;
	struct close_node *next;
};

static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t state_changed = PTHREAD_COND_INITIALIZER;
static pthread_t worker;
static struct close_node pool[CLOSE_CAPACITY];
static struct close_node *free_list;
static struct close_node *head;
static struct close_node *tail;
static int reserved;
static int queued;
static bool initialized;
static bool stopping;

static void *close_worker(void *context)
{
	(void)context;
	pthread_mutex_lock(&state_lock);
	for (;;) {
		struct close_node *node;

		while (!head && !stopping)
			pthread_cond_wait(&state_changed, &state_lock);
		if (!head)
			break;
		node = head;
		head = node->next;
		if (!head)
			tail = NULL;
		pthread_mutex_unlock(&state_lock);
		close(node->fd);
		pthread_mutex_lock(&state_lock);
		queued--;
		node->next = free_list;
		free_list = node;
	}
	pthread_mutex_unlock(&state_lock);
	return NULL;
}

/* Called with state_lock held. */
static int start_worker_locked(void)
{
	if (initialized)
		return 0;
	free_list = NULL;
	for (int i = CLOSE_CAPACITY - 1; i >= 0; i--) {
		pool[i].fd = -1;
		pool[i].next = free_list;
		free_list = &pool[i];
	}
	head = NULL;
	tail = NULL;
	reserved = 0;
	queued = 0;
	stopping = false;
	if (pthread_create(&worker, NULL, close_worker, NULL) != 0)
		return -1;
	initialized = true;
	return 0;
}

int fplinux_pm_l2cap_close_init(void)
{
	int result;

	pthread_mutex_lock(&state_lock);
	result = start_worker_locked();
	pthread_mutex_unlock(&state_lock);
	return result;
}

int fplinux_pm_l2cap_close_reserve(void)
{
	int result = 0;

	pthread_mutex_lock(&state_lock);
	if (start_worker_locked() == 0 && reserved + queued < CLOSE_CAPACITY) {
		reserved++;
		result = 1;
	}
	pthread_mutex_unlock(&state_lock);
	return result;
}

void fplinux_pm_l2cap_close_release(void)
{
	pthread_mutex_lock(&state_lock);
	if (reserved > 0)
		reserved--;
	pthread_mutex_unlock(&state_lock);
}

void fplinux_pm_l2cap_close_defer(int fd)
{
	struct close_node *node;

	if (fd < 0)
		return;
	pthread_mutex_lock(&state_lock);
	if (!initialized || reserved <= 0 || !free_list) {
		/* A violated reservation invariant must not block the VM or a
		 * worker. Leave this descriptor to process exit. */
		pthread_mutex_unlock(&state_lock);
		return;
	}
	node = free_list;
	free_list = node->next;
	reserved--;
	queued++;
	node->fd = fd;
	node->next = NULL;
	if (tail)
		tail->next = node;
	else
		head = node;
	tail = node;
	pthread_cond_signal(&state_changed);
	pthread_mutex_unlock(&state_lock);
}

#ifdef FPLINUX_PM_L2CAP_TEST
void fplinux_pm_l2cap_close_cleanup(void)
{
	pthread_mutex_lock(&state_lock);
	if (!initialized) {
		pthread_mutex_unlock(&state_lock);
		return;
	}
	stopping = true;
	pthread_cond_signal(&state_changed);
	pthread_mutex_unlock(&state_lock);
	pthread_join(worker, NULL);
	pthread_mutex_lock(&state_lock);
	initialized = false;
	stopping = false;
	reserved = 0;
	queued = 0;
	head = NULL;
	tail = NULL;
	free_list = NULL;
	pthread_mutex_unlock(&state_lock);
}
#endif
