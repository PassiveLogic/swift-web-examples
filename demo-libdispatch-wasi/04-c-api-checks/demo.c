// A tour of basic Dispatch (libdispatch) features on single-threaded WASI.
//
// Each check prints one line that starts with "PASS [name]" or "FAIL [name]".
// The last line is a summary. The program exits with 0 only if every check
// passes. run.sh checks for the summary line, exit status 0, and no FAIL line.
//
// One rule explains most of this file. WASI gives the program one thread.
// So dispatch_async never runs a block before it returns, and a blocking wait
// runs no queued work. Queued work runs in dispatch_main().
// Because of this rule, each check runs as a main-queue block. A check that
// needs queued work ends in a callback, for example dispatch_group_notify, and
// not after a wait. The last step of each check calls next_check().

#include <dispatch/dispatch.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NSEC_PER_MSEC_I64 ((int64_t)NSEC_PER_MSEC)

static int checks_run;
static int checks_failed;

static void report(bool ok, const char *name, const char *detail)
{
	checks_run++;
	if (!ok) {
		checks_failed++;
	}
	printf("%s [%s] %s\n", ok ? "PASS" : "FAIL", name, detail);
}

// Milliseconds on the monotonic clock. We use it to check timer delays.
static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// A deadline some milliseconds from now, for timed waits and timers.
static dispatch_time_t in_ms(int64_t ms)
{
	return dispatch_time(DISPATCH_TIME_NOW, ms * NSEC_PER_MSEC_I64);
}

// Queue the next check on the main queue.
static void next_check(void);

// 1. dispatch_async to a global queue.
//    The block must not run before dispatch_async returns.
static void check_async(void)
{
	static bool ran, ran_too_early;
	dispatch_queue_t global = dispatch_get_global_queue(
			DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);

	dispatch_async(global, ^{
		ran = true;
		dispatch_async(dispatch_get_main_queue(), ^{
			report(ran && !ran_too_early, "async",
					"global-queue block ran later, not inside dispatch_async");
			next_check();
		});
	});
	ran_too_early = ran;
}

// 2. A serial queue runs blocks one at a time, in FIFO order.
static void check_serial_fifo(void)
{
	enum { COUNT = 8 };
	static int order[COUNT];
	static int next = 0;
	dispatch_queue_t serial = dispatch_queue_create("demo.serial", NULL);
	dispatch_group_t group = dispatch_group_create();

	for (int i = 0; i < COUNT; i++) {
		dispatch_group_async(group, serial, ^{
			order[next++] = i;
		});
	}
	dispatch_group_notify(group, dispatch_get_main_queue(), ^{
		bool in_order = (next == COUNT);
		for (int i = 0; in_order && i < COUNT; i++) {
			in_order = (order[i] == i);
		}
		report(in_order, "serial-fifo",
				"8 blocks on a serial queue ran in order");
		next_check();
	});
	dispatch_release(group);
	dispatch_release(serial);
}

// 3. dispatch_sync on an idle queue runs the block before it returns.
//    A dispatch_sync behind queued work must wait for that work. On one thread
//    it can never end, so libdispatch stops the program with a message.
static void check_sync(void)
{
	dispatch_queue_t outer = dispatch_queue_create("demo.outer", NULL);
	dispatch_queue_t inner = dispatch_queue_create("demo.inner", NULL);
	__block int value = 0;

	dispatch_sync(outer, ^{
		value = 1;
		dispatch_sync(inner, ^{
			value += 1;
		});
	});

	report(value == 2, "sync",
			"dispatch_sync ran inline, also inside another dispatch_sync");
	dispatch_release(inner);
	dispatch_release(outer);
	next_check();
}

// 4. A group tracks several blocks. dispatch_group_notify runs a block after
//    all of them finish. The group is then empty, so dispatch_group_wait
//    returns at once.
static void check_group(void)
{
	static int finished = 0;
	dispatch_group_t group = dispatch_group_create();
	dispatch_queue_t global = dispatch_get_global_queue(
			DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);

	for (int i = 0; i < 4; i++) {
		dispatch_group_async(group, global, ^{
			finished++;
		});
	}
	dispatch_group_notify(group, dispatch_get_main_queue(), ^{
		long wait_result = dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
		report(finished == 4 && wait_result == 0, "group",
				"notify ran after 4 blocks, then group wait returned at once");
		dispatch_release(group);
		next_check();
	});
}

// 5. Semaphores: a signal lets one wait go through at once.
//    A timed wait with no signal returns nonzero after its deadline.
static void check_semaphore(void)
{
	dispatch_semaphore_t sema = dispatch_semaphore_create(0);

	dispatch_semaphore_signal(sema);
	long first = dispatch_semaphore_wait(sema, DISPATCH_TIME_NOW);

	int64_t start = now_ms();
	long second = dispatch_semaphore_wait(sema, in_ms(50));
	int64_t waited = now_ms() - start;

	char detail[128];
	snprintf(detail, sizeof(detail),
			"signal then wait returned 0, timed wait timed out after %lld ms",
			(long long)waited);
	report(first == 0 && second != 0 && waited >= 50, "semaphore", detail);
	dispatch_release(sema);
	next_check();
}

// 6. dispatch_after runs a block no earlier than its deadline.
static void check_after(void)
{
	int64_t start = now_ms();

	dispatch_after(in_ms(100), dispatch_get_main_queue(), ^{
		int64_t delay = now_ms() - start;
		char detail[128];
		snprintf(detail, sizeof(detail),
				"block asked for 100 ms, ran after %lld ms", (long long)delay);
		report(delay >= 100, "after", detail);
		next_check();
	});
}

// 7. A repeating timer source fires every 20 ms.
//    After 5 fires it cancels itself. The cancel handler then runs.
static void check_timer(void)
{
	static int fires = 0;
	dispatch_queue_t queue = dispatch_queue_create("demo.timer", NULL);
	dispatch_source_t timer = dispatch_source_create(
			DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
	int64_t start = now_ms();

	dispatch_source_set_timer(timer, in_ms(20), 20 * NSEC_PER_MSEC, 0);
	dispatch_source_set_event_handler(timer, ^{
		fires++;
		if (fires == 5) {
			dispatch_source_cancel(timer);
		}
	});
	dispatch_source_set_cancel_handler(timer, ^{
		int64_t elapsed = now_ms() - start;
		dispatch_release(timer);
		dispatch_async(dispatch_get_main_queue(), ^{
			char detail[128];
			snprintf(detail, sizeof(detail),
					"timer fired %d times in %lld ms, then cancelled itself",
					fires, (long long)elapsed);
			report(fires == 5 && elapsed >= 100, "timer", detail);
			next_check();
		});
	});
	dispatch_resume(timer);
	dispatch_release(queue);
}

// 8. dispatch_apply runs a block once per index and returns when all are done.
static void check_apply(void)
{
	enum { COUNT = 10 };
	int seen_storage[COUNT] = { 0 };
	int *seen = seen_storage;
	__block int sum = 0;
	dispatch_queue_t global = dispatch_get_global_queue(
			DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);

	dispatch_apply(COUNT, global, ^(size_t i) {
		seen[i]++;
		sum += (int)i;
	});

	bool each_once = true;
	for (int i = 0; i < COUNT; i++) {
		each_once = each_once && (seen[i] == 1);
	}
	report(each_once && sum == 45, "apply",
			"10 iterations each ran once, index sum is 45");
	next_check();
}

// 9. dispatch_once runs its block exactly one time.
static int once_calls;

static void run_once(void)
{
	static dispatch_once_t token;
	dispatch_once(&token, ^{
		once_calls++;
	});
}

static void check_once(void)
{
	run_once();
	run_once();
	run_once();
	report(once_calls == 1, "once", "3 calls, the block ran 1 time");
	next_check();
}

// 10. A user-data source with DATA_ADD adds up merged values.
//     All 3 merges happen in one main-queue block, and the handler cannot run
//     until that block returns. So it runs one time and sees the total.
static void check_data_add_source(void)
{
	static int calls = 0;
	dispatch_queue_t queue = dispatch_queue_create("demo.data-add", NULL);
	dispatch_source_t source = dispatch_source_create(
			DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, queue);

	dispatch_source_set_event_handler(source, ^{
		unsigned long total = dispatch_source_get_data(source);
		calls++;
		dispatch_source_cancel(source);
		dispatch_release(source);
		dispatch_async(dispatch_get_main_queue(), ^{
			char detail[128];
			snprintf(detail, sizeof(detail),
					"merged 1+2+3, handler saw %lu in %d call(s)", total, calls);
			report(total == 6 && calls == 1, "data-add-source", detail);
			next_check();
		});
	});
	dispatch_resume(source);

	dispatch_source_merge_data(source, 1);
	dispatch_source_merge_data(source, 2);
	dispatch_source_merge_data(source, 3);
	dispatch_release(queue);
}

// 11. dispatch_data: join two buffers, then map the result into one
//     contiguous buffer.
static void check_data(void)
{
	static const char hello[] = "Hello, ";
	static const char wasi[] = "WASI!";
	dispatch_data_t first = dispatch_data_create(hello, strlen(hello), NULL,
			DISPATCH_DATA_DESTRUCTOR_DEFAULT);
	dispatch_data_t second = dispatch_data_create(wasi, strlen(wasi), NULL,
			DISPATCH_DATA_DESTRUCTOR_DEFAULT);
	dispatch_data_t joined = dispatch_data_create_concat(first, second);

	const void *bytes = NULL;
	size_t size = 0;
	dispatch_data_t mapped = dispatch_data_create_map(joined, &bytes, &size);

	char text[32] = { 0 };
	bool ok = (size == 12 && size < sizeof(text));
	if (ok) {
		memcpy(text, bytes, size);
		ok = (strcmp(text, "Hello, WASI!") == 0);
	}

	char detail[128];
	snprintf(detail, sizeof(detail),
			"concat + map gave \"%s\" (%zu bytes)", text, size);
	report(ok, "data", detail);
	dispatch_release(mapped);
	dispatch_release(joined);
	dispatch_release(second);
	dispatch_release(first);
	next_check();
}

// 12. dispatch_main() runs the main queue. It also sleeps until the next
//     timer is due. It never returns. So the last main-queue block prints the
//     summary and calls exit(). If nothing is left to run, dispatch_main()
//     stops the program with "dispatch_main() with no work ...".
static int64_t main_start_ms;

static void finish(void *context)
{
	(void)context;
	int64_t waited = now_ms() - main_start_ms;
	char detail[128];
	snprintf(detail, sizeof(detail),
			"main-queue block ran %lld ms later, inside dispatch_main()",
			(long long)waited);
	report(waited >= 50, "dispatch-main", detail);

	int passed = checks_run - checks_failed;
	if (checks_failed == 0) {
		printf("ALL %d CHECKS PASSED\n", checks_run);
	} else {
		printf("%d of %d checks passed, %d FAILED\n", passed, checks_run,
				checks_failed);
	}
	exit(checks_failed == 0 ? 0 : 1);
}

static void check_dispatch_main(void)
{
	main_start_ms = now_ms();
	dispatch_after_f(in_ms(50), dispatch_get_main_queue(), NULL, finish);
}

static void (*const checks[])(void) = {
	check_async,
	check_serial_fifo,
	check_sync,
	check_group,
	check_semaphore,
	check_after,
	check_timer,
	check_apply,
	check_once,
	check_data_add_source,
	check_data,
	check_dispatch_main,
};

static void next_check(void)
{
	static size_t next = 0;
	void (*check)(void) = checks[next++];
	dispatch_async(dispatch_get_main_queue(), ^{
		check();
	});
}

int main(void)
{
	// Line buffering keeps the output if the program traps part way.
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("libdispatch on WASI: basic checks\n");

	next_check();
	dispatch_main();
}
