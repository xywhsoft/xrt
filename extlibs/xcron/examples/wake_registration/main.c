#include <xcron.h>
#include <xrt/sync.h>
#include <xrt/thread.h>
#include <xrt/time.h>
#include <stdio.h>

enum { WAIT_MS = 5000 };

typedef struct application {
	xcronscheduler* Scheduler;
	xevent TaskRan;
	unsigned Calls;
	unsigned LaterCalls;
	bool Notified;
} application;

static int32 request(ptr Context)
{
	application* App = Context;
	/* Request one registration, then wake the owner again after it runs. */
	if (!xcronSchedulerWake(App->Scheduler) || xrtEventWaitFor(&App->TaskRan, WAIT_MS) != XWAIT_OK)
		return 1;
	return xcronSchedulerWake(App->Scheduler) ? 0 : 1;
}

static void tick(void* Context)
{
	application* App = Context;
	++App->Calls;
	App->Notified = xrtEventSet(&App->TaskRan);
}

static void laterTick(void* Context)
{
	++*(unsigned*)Context;
}

static bool drive(application* App)
{
	xcronscheduler* Scheduler = App->Scheduler;
	xtime Now = xrtNow();
	if (Now <= 0 || Now > INT64_MAX - 30000) return false;
	xtime Later = (Now / 1000 + 30) * 1000;
	char Expression[24];
	int Length = snprintf(Expression, sizeof(Expression), "%u * * * * *", (unsigned)(Later / 1000 % 60));
	if (Length < 1 || (size_t)Length >= sizeof(Expression)) return false;
	xcronjobid Scheduled, Requested;
	xcronpoll Report;
	/* Only the owner applies the request and runs the callbacks. */
	return xcronSchedulerAdd(Scheduler, (xstrview){Expression, (size_t)Length},
			laterTick, &App->LaterCalls, &Scheduled) &&
		xcronSchedulerWait(Scheduler, WAIT_MS, &Report) == XCRON_SCHEDULE_WOKEN &&
		Report.HasNext && Report.Next == Later &&
		xcronSchedulerAdd(Scheduler, XRT_STR_LITERAL("* * * * * *"), tick, App, &Requested) &&
		xcronSchedulerWait(Scheduler, WAIT_MS, &Report) == XCRON_SCHEDULE_DISPATCHED &&
		Report.Count == 1 && App->Calls == 1 && App->Notified &&
		xcronSchedulerRemove(Scheduler, Requested) &&
		xcronSchedulerWait(Scheduler, WAIT_MS, &Report) == XCRON_SCHEDULE_WOKEN &&
		Report.Count == 0 && Report.HasNext && Report.Next == Later && App->LaterCalls == 0 &&
		xcronSchedulerRemove(Scheduler, Scheduled);
}

int main(void)
{
	application App = {0};
	if (!xrtEventInit(&App.TaskRan, false, false)) return 1;
	if (!xcronSchedulerCreate(2, XCRON_SECONDS6, &App.Scheduler)) {
		(void)xrtEventUnit(&App.TaskRan);
		return 1;
	}
	xthread* Thread = xrtThreadCreate(request, &App, 0);
	bool OK = Thread && drive(&App);
	if (Thread) {
		/* Retire all Wake callers before releasing the scheduler handle. */
		if (xrtThreadWait(Thread) != XWAIT_OK) return 2;
		OK = xrtThreadExitCode(Thread) == 0 && OK;
		xrtThreadDestroy(Thread);
	}
	bool Destroyed = xcronSchedulerDestroy(App.Scheduler);
	bool Released = xrtEventUnit(&App.TaskRan);
	if (!OK || !Destroyed || !Released) return 2;
	puts("owner registered, dispatched and retired one requested task");
	return 0;
}
