# Builtin execution time

For crypto, `kphp_builtin_time` measures wall time from entry into
the builtin body to completion.
This is not CPU time or a sum of active coroutine polls. Internal mutex
contention, queueing, coroutine scheduling, IPC, serialization, component
execution and response parsing stay in the measurement. OS preemption stays
in it too. With concurrent calls this is a sum of per-call durations, not
exclusive thread utilization; overlapping calls can contribute overlapping time.

A sample is accumulated nanoseconds for one PHP request, tagged with
`is_K2`, `group` and `method`. `method=total` sums the methods in the group.
Requests that do not use a method/group emit no sample for it.
Use `avg` with `method=total` for a whole group, or choose one method.
Without a method filter, `total` and method samples are mixed; that is not
the group's average time. A method's average is per participating PHP request,
not per invocation. Workloads and call counts must match.

## Crypto

One continuous caller-side timer covers local code and the internal crypto
component. The crypto component does not perform external network I/O.
Do not pause the caller on IPC or add component time: both would change the
meaning of the metric. Crypto request/response bytes are exactly master's;
there is no timing trailer and no component-side measurement mutex.

The purpose is to measure the existing implementations, not equalize them.
Master's RSA blinding, X509 fields, cipher catalogue and other implementation
differences are deliberately preserved. No adjustment factor is applied.

In the optimized K2 implementation crypto builtins are plain synchronous calls into the
K2 platform OpenSSL API (no internal crypto component, no IPC), so the same caller-side
timer wraps the whole builtin body. `f$openssl_public_encrypt`/`f$openssl_private_decrypt`
are timed in the `mixed&` overload only, and `hash_hmac_algos` shares its implementation
with `hash_algos`, so nested builtins are never counted twice.

## Memory

K2 only. Group `memory` measures wall time spent in the coroutine frame allocator
for `kphp::coro::task`: `task_new` is the promise `operator new` (both the plain and
the aligned overloads), `task_delete` is the promise `operator delete`. Both are reported
as separate methods, `method=total` is their sum. Other coroutine types (`shared_task`,
await-set, `when_all`/`when_any`) are not measured. The timer itself (two clock reads
per call) is part of the measured interval, so it inflates the absolute numbers; compare
branches measured with the same instrumentation.

## Rebuild requirements

Rebuild K2, KPHP and generated PHP application artifacts together.
