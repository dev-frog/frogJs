# Performance

`make bench` runs each benchmark in a fresh process, a few times, and keeps the best time. The ratio is FrogJS's time divided by Node.js's, so below 1 means FrogJS is faster.

**Goal:** within 2x of Node.js for equivalent operations. **Result: all 23 benchmarks meet it.** The slowest is at 1.5x.

Measured 2026-12-19 on one Apple Silicon Mac, best of 5 runs: FrogJS 1.1.0 with V8 15.8.62.9 and libuv 1.53.0; Node.js v24.3.0. These are small benchmarks from one machine with no controlled load, so treat differences of a few tenths as noise. V8 versions differ too, which also matters for the JavaScript-heavy ones.

| Benchmark | FrogJS (ms) | Node.js (ms) | Ratio | What it does |
|-----------|-------------|--------------|-------|--------------|
| `startup` | 19.6 | 19.8 | 0.99 | Process start to exit of an empty script |
| `js-loop` | 155.7 | 153.0 | 1.02 | Plain JavaScript, the same V8 work: the control |
| `buffer-alloc` | 6.4 | 9.3 | 0.69 | `Buffer.alloc(64)` |
| `buffer-from-string` | 17.2 | 14.4 | 1.20 | `Buffer.from(string)` |
| `buffer-tostring` | 17.5 | 16.8 | 1.05 | `buf.toString()` |
| `buffer-hex-base64` | 15.9 | 26.9 | 0.59 | Hex and base64, both ways, 1 KB |
| `buffer-concat` | 38.8 | 36.6 | 1.06 | `Buffer.concat()` of 4 KB |
| `buffer-read-write` | 9.2 | 15.4 | 0.60 | `readUInt32LE`, `writeUInt32LE` |
| `events-emit` | 56.2 | 86.2 | 0.65 | `emit()` to two listeners |
| `util-inspect` | 95.3 | 92.7 | 1.03 | `util.inspect()` of a nested object |
| `path-ops` | 149.8 | 102.0 | 1.47 | `join`, `basename`, `resolve` |
| `sha256-small` | 35.3 | 31.1 | 1.14 | New hash, 5 bytes, hex digest |
| `sha256-large` | 24.4 | 21.2 | 1.15 | 64 MB through SHA-256 |
| `pbkdf2` | 29.4 | 28.2 | 1.04 | PBKDF2-SHA256, 200,000 iterations |
| `fs-sync` | 1000.9 | 1043.8 | 0.96 | Write, read, stat, sync |
| `fs-async` | 630.5 | 990.8 | 0.64 | Write, read, `fs.promises` |
| `fs-stream` | 87.8 | 124.6 | 0.70 | Read 256 MB through `createReadStream` |
| `stream-pipe` | 21.4 | 17.1 | 1.26 | Readable to Transform to Writable, 200,000 chunks |
| `timers` | 62.7 | 42.3 | 1.48 | 200,000 `setTimeout`s |
| `tcp-throughput` | 120.2 | 141.9 | 0.85 | 1 GB over loopback |
| `tcp-connections` | 90.7 | 122.2 | 0.74 | 3,000 connections |
| `http-requests` | 145.6 | 97.6 | 1.49 | 3,000 requests, 10 at a time |
| `http-body` | 67.4 | 90.8 | 0.74 | 100 POSTs of 1 MB |

The benchmarks are in `benchmark/bench.js`, and the same file runs under both runtimes.

## Closest to the goal

| Benchmark | Why | What could help |
|-----------|-----|-----------------|
| `http-requests` | The HTTP parser and the message classes are JavaScript; Node.js's parser is native | Profile |
| `timers` | One libuv timer per timeout. Node.js keeps one per distinct delay, with a list of timeouts on each | The same lists. Only a burst of many timers notices |
| `path-ops` | Not investigated | Profile |

## What was done for 1.1

Measured before and after on the same machine, with V8 15.8. The ratios are to Node.js 24.3:

| Change | Effect |
|--------|--------|
| NEON (arm64 SIMD) hex and base64, both ways. Other processors use the portable loops | `buffer-hex-base64` from 2.2x to 0.6x |
| `Hash` and `Hmac` create their stream state on first use, as in Node.js, and write hex and base64 digests without a Buffer in between | `sha256-small` from 3.6x to 1.1x |
| Stream ticks keep their arguments in the queue, and synchronous writes with the same callback share a tick, as in Node.js | `stream-pipe` from 2.8x to 1.3x |
| Whole runs of blocks per call to the SHA-256 code, with its loop unrolled | Part of `sha256-large` and `pbkdf2` |
| `Buffer.fill` with a string copies the pattern in doubling steps instead of byte by byte | The rest of `sha256-large`, from 2.1x to 1.2x: filling its input took about 40% of the time |
| PBKDF2 reuses its HMAC state instead of allocating one per iteration | `pbkdf2` from 2.1x to 1.0x |
| Timers are found by index instead of in a sorted map | `timers` from 2.2x to 1.5x |

## What was done for 1.0

Compared with the 0.9 code, measured while working on it:

| Change | Effect |
|--------|--------|
| `-O2` for the whole build | Was unoptimized, except for hashes |
| Recycling ArrayBuffer allocator | `Buffer.concat` from 73x slower than Node.js to about even, TCP from 10x to faster than Node.js. V8's allocator is slow when V8 is built with its sandbox, as Homebrew's is |
| `uv_try_write` before queuing a copy | Part of the TCP result |
| Buffer pool for small allocations, direct UTF-8 writes | `Buffer.from(string)` from 11x to about 1.4x |
| Integer reads and writes on the bytes, no `DataView` | From 9x to faster than Node.js |
| One microtask per burst of stream ticks | `stream-pipe` from 4.5x to 2.9x |
| ARMv8 SHA-2 instructions | SHA-256 from 8x to 2.2x, PBKDF2 from 3.4x to 1.8x |
| Lookup tables and direct decoding for hex and base64 | From 9x to 2.2x |
| `path` in JavaScript | From 3x to 1.7x: a native call each time cost more than the work |

## Without the sandboxed allocator

Homebrew's V8 is built with its sandbox, which is why allocation mattered so much. Another build of V8 would have different numbers: that hasn't been measured.
