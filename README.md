# cpp-allocators

Custom memory allocators in C++20 — built for defense/embedded systems.

## What is inside

- **Pool Allocator** — fixed-block free-list allocator. O(1) allocate and free. No fragmentation. Double-free detection via sentinel.
- **Arena Allocator** — bump-pointer allocator. O(1) allocate. O(1) reset of entire arena. Used for per-frame and per-phase scratch memory.
- Both satisfy C++ Allocator requirements — plug directly into std::vector.
- 11 GoogleTest unit tests — all passing.

## Compile and run tests

```bash
sudo apt install libgtest-dev -y

g++ -Wall -Wextra -std=c++20 -O2 \
    -I include \
    tests/allocator_tests.cpp \
    -lgtest -lgtest_main -lpthread \
    -o allocator_tests

./allocator_tests
```

## Why this matters

Standard `new`/`delete` has unpredictable latency. In radar, flight control, and signal processing systems, this causes deadline misses. Pool and arena allocators ask the OS for memory once at startup, then manage it internally with guaranteed O(1) performance.
