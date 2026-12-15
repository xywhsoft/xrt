/* Real Worker traffic, with a zero-delay timer and a user event in each burst. */
#define XRT_MODULE_NET_ENGINE
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { SAMPLES = 512, BURST = 512 };
static xatomic32 done;
static unsigned posts;
static double timers[SAMPLES], events[SAMPLES];

static int compare(const void* a, const void* b)
{
	double x = *(const double*)a, y = *(const double*)b;
	return (x > y) - (x < y);
}

static void task(xnetworker* worker, ptr arg)
{
	(void)worker;
	(void)arg;
	if (!(++posts % BURST)) xrtAtomic32FetchAdd(&done, 1, XMEMORY_RELEASE);
}

static void record(ptr arg)
{
	double* sample = arg;
	*sample = (xrtTimer() - *sample) * 1e6;
	xrtAtomic32FetchAdd(&done, 1, XMEMORY_RELEASE);
}

static void userEvent(xnetworker* worker, const xnetportevent* event, ptr arg)
{
	(void)worker;
	CHECK(event && event->Type == XNET_PORT_EVENT_USER);
	record(arg);
}

static void timerTask(xnetworker* worker, uint64 id, xnetresult result, ptr arg)
{
	(void)worker;
	CHECK(id && result == XNET_RESULT_OK);
	record(arg);
}

int main(void)
{
	xnetengineconfig config;
	xnetenginestats stats;
	xnetcompletion probes[SAMPLES];
	xrtNetEngineConfigInit(&config);
	config.Workers = 1;
	config.Backend = XNET_PORT_SELECT;
	config.CommandCapacity = 1024;
	xnetengine* engine = xrtNetEngineCreate(&config);
	CHECK(engine && xrtNetEngineStart(engine));
	xnetport* port = xrtNetWorkerPort(xrtNetEngineWorker(engine, 0));
	CHECK(port);
	xrtAtomic32Init(&done, 0);
	double begin = xrtTimer();
	for (unsigned i = 0; i < SAMPLES; ++i) {
		xrtNetCompletionInit(&probes[i], userEvent, &events[i]);
		for (unsigned j = 0; j < BURST; ++j) {
			if (j == BURST / 2) {
				timers[i] = xrtTimer();
				CHECK(xrtNetEngineAfter(engine, 0, 0, timerTask, &timers[i]));
				events[i] = xrtTimer();
				CHECK(xrtNetPortPost(port, 1, &probes[i]));
			}
			CHECK(xrtNetEnginePost(engine, 0, task, NULL));
		}
		while (xrtAtomic32Load(&done, XMEMORY_ACQUIRE) != 3 * (i + 1)) {
			CHECK(xrtTimer() - begin < 60);
			xrtThreadYield();
		}
	}
	double elapsed = xrtTimer() - begin;
	CHECK(xrtNetEngineStop(engine));
	CHECK(posts == SAMPLES * BURST && xrtNetEngineStats(engine, &stats));
	CHECK(!stats.PendingCommands && !stats.ActiveTimers && stats.PostsExecuted == posts);
	double deadline = xrtTimer() + 5;
	for (;;) {
		xnetretireresult result = xrtNetEngineTryDestroy(engine);
		if (result == XNET_RETIRE_READY) break;
		CHECK(result == XNET_RETIRE_BUSY && xrtTimer() < deadline);
		xrtThreadYield();
	}
	qsort(events, SAMPLES, sizeof(double), compare);
	qsort(timers, SAMPLES, sizeof(double), compare);
	printf("posts_per_s=%.0f\nevent_p99_us=%.3f\ntimer_p99_us=%.3f\n",
		posts / elapsed, events[SAMPLES * 99 / 100], timers[SAMPLES * 99 / 100]);
	return 0;
}
