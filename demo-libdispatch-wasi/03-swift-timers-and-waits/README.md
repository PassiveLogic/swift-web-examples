# 03: Timers and waits in Swift

[main.swift](./main.swift) shows how timers and blocking waits behave when Dispatch has one thread.

```
./run.sh             # build, compile, and run with WasmKit
./run.sh --wasmtime  # also run it with wasmtime
```

Expected output (the time changes a little from run to run):

```
1. a wait after a signal returned at once
2. a timed wait returned .timedOut, and the queued closure ran: false
3. the group closure ran in dispatchMain()
3. notify ran after the group closure
4. timer tick 1
4. timer tick 2
4. timer tick 3
4. timer tick 4
5. asyncAfter ran after 150 ms, with 4 timer ticks
done
```

What each part shows:

1. A wait that is already satisfied returns at once.
2. A wait runs no queued work. The timed wait sleeps to its deadline and times out, although a closure is in the queue.
3. `group.notify` runs a closure after queued work is done. Use it instead of a wait. The work runs in `dispatchMain()`.
4. A repeating `DispatchSourceTimer` fires 4 times, then cancels itself.
5. A cancelled `DispatchWorkItem` never runs. `asyncAfter` runs after its deadline, then ends the program.

Do not use a wait without a timeout for queued work. It can never end, so it stops the program with a message that names the call, for example `Deadlock: semaphore wait on single-threaded WASI`.
