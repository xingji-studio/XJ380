# QuickJS browser integration

Upstream: https://bellard.org/quickjs/quickjs-2026-06-04.tar.xz
Version: 2026-06-04
Archive SHA-256: b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a

Only the MIT-licensed engine, regular expression, Unicode and dtoa core is linked.
The libc, shell, compiler, filesystem, process and module-loader bindings are not
imported. The core adds CONFIG_XJ380_SINGLE_THREAD guards to disable OS
Atomics/pthreads and malloc_usable_size; browser allocation accounting uses
a private size header with JS_NewRuntime2. Stack and interrupt checks remain enabled. Browser host bindings live in
user/browser/browser_js.cpp. Runtime memory, stack and evaluation work are bounded.

`build_backtrace` pins its error object while formatting and releases it on every
exit. Callers can pass a borrowed `rt->current_exception`; an allocation failure
can replace that exception during formatting. The pin prevents a use after free,
and failed string construction exits without passing `JS_EXCEPTION` as a property
value. The buffer is also released on filename/property failures.
