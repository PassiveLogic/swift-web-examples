// Timers, cancellation, and blocking waits with Dispatch on WASI.
//
// Part 1 shows how a blocking wait behaves on one thread, and what to use
// instead of one.
// Part 2 sets up timers, then calls dispatchMain() to run them.
import Dispatch

#if canImport(WASILibc)
import WASILibc
#endif

// MARK: Part 1: blocking waits

// A wait that is already satisfied returns at once.
let semaphore = DispatchSemaphore(value: 0)
semaphore.signal()
semaphore.wait()
print("1. a wait after a signal returned at once")

// A wait runs no queued work, because there is no other thread to run it. The
// queued closure below would signal the semaphore, but it cannot run yet. So
// the timed wait sleeps to its deadline and times out. The same wait without a
// timeout could never end, so it stops the program with a message that starts
// with "Deadlock:".
var closureRan = false
DispatchQueue.global().async { closureRan = true }
let result = semaphore.wait(timeout: .now() + .milliseconds(50))
print("2. a timed wait returned .\(result == .timedOut ? "timedOut" : "success"), "
    + "and the queued closure ran: \(closureRan)")

// To run code after queued work, use a callback and not a wait. The group
// calls notify when its closures are done.
var notified = false
let group = DispatchGroup()
DispatchQueue.global().async(group: group) {
    print("3. the group closure ran in dispatchMain()")
}
group.notify(queue: .main) {
    notified = true
    print("3. notify ran after the group closure")
}

// MARK: Part 2: timers

// A repeating timer source that fires 4 times, then cancels itself.
var ticks = 0
let timer = DispatchSource.makeTimerSource(queue: .main)
timer.schedule(deadline: .now() + .milliseconds(20), repeating: .milliseconds(20))
timer.setEventHandler {
    ticks += 1
    print("4. timer tick \(ticks)")
    if ticks == 4 { timer.cancel() }
}
timer.resume()

// A work item that is cancelled before its deadline never runs.
let cancelled = DispatchWorkItem { print("FAIL: the cancelled work item ran") }
DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(50), execute: cancelled)
cancelled.cancel()

// A one-shot closure after 150 ms checks the results and ends the program.
let start = DispatchTime.now()
DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(150)) {
    let elapsed = (DispatchTime.now().uptimeNanoseconds - start.uptimeNanoseconds) / 1_000_000
    print("5. asyncAfter ran after \(elapsed) ms, with \(ticks) timer ticks")
    print(ticks == 4 && closureRan && notified ? "done" : "FAIL: unexpected state")
    exit(0)
}

// dispatchMain() runs the closures that part 1 queued, then sleeps until each
// timer is due.
dispatchMain()
