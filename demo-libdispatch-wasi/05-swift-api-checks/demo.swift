// The same tour as demo.c, written in Swift with `import Dispatch`.
//
// Each check prints one line that starts with "PASS [name]" or "FAIL [name]".
// The last line is a summary. The program exits with 0 only if every check
// passes.
//
// The rule from demo.c applies here too. WASI gives the program one thread.
// So `async` never runs a closure before it returns, and a blocking wait runs
// no queued work. Queued work runs in dispatchMain().
// So each check runs on the main queue, and a check that needs queued work
// ends in a callback, not after a wait. Each check calls nextCheck() last.

import Dispatch

#if canImport(WASILibc)
import WASILibc
#elseif canImport(Glibc)
import Glibc
#elseif canImport(Darwin)
import Darwin
#endif

var checksRun = 0
var checksFailed = 0

func report(_ ok: Bool, _ name: String, _ detail: String) {
    checksRun += 1
    if !ok {
        checksFailed += 1
    }
    print("\(ok ? "PASS" : "FAIL") [\(name)] \(detail)")
}

// Milliseconds on the monotonic clock.
func nowMs() -> Int64 {
    Int64(DispatchTime.now().uptimeNanoseconds / 1_000_000)
}

// A small box, so closures can change a value that the checks read later.
final class Box<Value> {
    var value: Value
    init(_ value: Value) { self.value = value }
}

// Line buffering keeps the output if the program traps part way.
setvbuf(stdout, nil, _IOLBF, 0)
print("libdispatch on WASI: basic checks (Swift)")

let global = DispatchQueue.global()

// 1. async to a global queue. The closure must not run before async returns.
func checkAsync() {
    let ran = Box(false)
    let ranTooEarly = Box(false)
    global.async {
        ran.value = true
        DispatchQueue.main.async {
            report(ran.value && !ranTooEarly.value, "async",
                   "global-queue closure ran later, not inside async")
            nextCheck()
        }
    }
    ranTooEarly.value = ran.value
}

// 2. A serial queue runs closures one at a time, in FIFO order.
func checkSerialFIFO() {
    let serial = DispatchQueue(label: "demo.serial")
    let group = DispatchGroup()
    let order = Box([Int]())
    for i in 0..<8 {
        serial.async(group: group) { order.value.append(i) }
    }
    group.notify(queue: .main) {
        report(order.value == Array(0..<8), "serial-fifo",
               "8 closures on a serial queue ran in order")
        nextCheck()
    }
}

// 3. sync on an idle queue runs the closure before it returns, and can return
//    a value. A sync behind queued work can never end on one thread, so
//    libdispatch stops the program with a message.
func checkSync() {
    let outer = DispatchQueue(label: "demo.outer")
    let inner = DispatchQueue(label: "demo.inner")
    let value: Int = outer.sync { 1 + inner.sync { 1 } }
    report(value == 2, "sync", "sync ran inline, also inside another sync")
    nextCheck()
}

// 4. A group tracks several closures. notify runs after they all finish. The
//    group is then empty, so wait returns at once.
func checkGroup() {
    let group = DispatchGroup()
    let finished = Box(0)
    for _ in 0..<4 {
        global.async(group: group) { finished.value += 1 }
    }
    group.notify(queue: .main) {
        group.wait()
        report(finished.value == 4, "group",
               "notify ran after 4 closures, then group wait returned at once")
        nextCheck()
    }
}

// 5. Semaphores: a signal lets one wait go through at once.
//    A timed wait with no signal times out after its deadline.
func checkSemaphore() {
    let sema = DispatchSemaphore(value: 0)
    sema.signal()
    let first = sema.wait(timeout: .now())
    let start = nowMs()
    let second = sema.wait(timeout: .now() + .milliseconds(50))
    let waited = nowMs() - start
    report(first == .success && second == .timedOut && waited >= 50, "semaphore",
           "signal then wait succeeded, timed wait timed out after \(waited) ms")
    nextCheck()
}

// 6. asyncAfter runs a closure no earlier than its deadline.
func checkAfter() {
    let start = nowMs()
    DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(100)) {
        let delay = nowMs() - start
        report(delay >= 100, "after",
               "closure asked for 100 ms, ran after \(delay) ms")
        nextCheck()
    }
}

// 7. A repeating timer source fires every 20 ms.
//    After 5 fires it cancels itself. The cancel handler then runs.
func checkTimer() {
    let timer = DispatchSource.makeTimerSource(queue: DispatchQueue(label: "demo.timer"))
    let fires = Box(0)
    let start = nowMs()
    timer.schedule(deadline: .now() + .milliseconds(20), repeating: .milliseconds(20))
    timer.setEventHandler {
        fires.value += 1
        if fires.value == 5 {
            timer.cancel()
        }
    }
    timer.setCancelHandler {
        let elapsed = nowMs() - start
        DispatchQueue.main.async {
            report(fires.value == 5 && elapsed >= 100, "timer",
                   "timer fired \(fires.value) times in \(elapsed) ms, then cancelled itself")
            nextCheck()
        }
    }
    timer.resume()
}

// 8. concurrentPerform (dispatch_apply in C) runs a closure once per index.
func checkApply() {
    let seen = Box([Int](repeating: 0, count: 10))
    DispatchQueue.concurrentPerform(iterations: 10) { i in
        seen.value[i] += 1
    }
    report(seen.value == [Int](repeating: 1, count: 10), "apply",
           "concurrentPerform ran each of 10 iterations once")
    nextCheck()
}

// 9. A user-data source with DATA_ADD adds up merged values.
//    All 3 merges happen in one main-queue closure, and the handler cannot run
//    until that closure returns. So it runs one time and sees the total.
func checkDataAddSource() {
    let source = DispatchSource.makeUserDataAddSource(queue: DispatchQueue(label: "demo.data-add"))
    let calls = Box(0)
    source.setEventHandler {
        let total = source.data
        calls.value += 1
        source.cancel()
        DispatchQueue.main.async {
            report(total == 6 && calls.value == 1, "data-add-source",
                   "merged 1+2+3, handler saw \(total) in \(calls.value) call(s)")
            nextCheck()
        }
    }
    source.resume()
    source.add(data: 1)
    source.add(data: 2)
    source.add(data: 3)
}

// 10. DispatchData: join two buffers and read the bytes back.
func checkData() {
    var joined = DispatchData.empty
    for part in ["Hello, ", "WASI!"] {
        Array(part.utf8).withUnsafeBytes { joined.append($0) }
    }
    let text = String(decoding: Array(joined), as: UTF8.self)
    report(text == "Hello, WASI!" && joined.count == 12, "data",
           "append + read gave \"\(text)\" (\(joined.count) bytes)")
    nextCheck()
}

// 11. dispatchMain() runs the main queue and sleeps until the next timer.
//     It never returns. The last main-queue closure prints the summary and
//     calls exit().
func checkDispatchMain() {
    let start = nowMs()
    DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(50)) {
        let waited = nowMs() - start
        report(waited >= 50, "dispatch-main",
               "main-queue closure ran \(waited) ms later, inside dispatchMain()")
        if checksFailed == 0 {
            print("ALL \(checksRun) CHECKS PASSED")
        } else {
            print("\(checksRun - checksFailed) of \(checksRun) checks passed, \(checksFailed) FAILED")
        }
        exit(checksFailed == 0 ? 0 : 1)
    }
}

var checks = [
    checkAsync, checkSerialFIFO, checkSync, checkGroup, checkSemaphore, checkAfter,
    checkTimer, checkApply, checkDataAddSource, checkData, checkDispatchMain,
]

// Queue the next check on the main queue.
func nextCheck() {
    DispatchQueue.main.async(execute: checks.removeFirst())
}

nextCheck()
dispatchMain()
