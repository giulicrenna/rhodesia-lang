---
title: thread
layout: default
parent: Standard Library
---

# thread

Run functions concurrently.

| Function | Description |
|---|---|
| `thread.spawn(fn, args...)` | Run `fn(args...)` on another thread. Arguments are positional |
| `thread.join([limit])` | Wait until at most `limit` threads started by the caller are running (default `0`: all) |

```rhodesia
map: done = mapping.create()

fun work(str: name) -> void {
    datetime.sleep(1)
    mapping.put(done, name, true)
}

thread.spawn(work, "a")
thread.spawn(work, "b")
thread.join()
println(done)       // both, after about one second
```

## Execution model

Threads overlap **while they wait**, not while they compute. Only one thread
runs Rhodesia code at a time, and it hands over only when it calls something
that blocks: `datetime.sleep`, the `net` functions that wait for the network, or
`thread.join`. Consequences:

- Code between two such calls runs without interruption, so updating a shared
  `map` or `arr` needs no lock.
- A global read before a blocking call may have changed after it.
- CPU-bound work does not get faster with more threads.

## Errors and program end

An uncaught error ends its thread only and is printed as `Error in thread:`.
A program waits for its threads before exiting. If the main program fails while
threads are running, it prints the error and exits.
