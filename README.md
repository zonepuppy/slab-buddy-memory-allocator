# Slab & Buddy Memory Allocator

![License](https://img.shields.io/badge/license-MIT-blue.svg) ![C](https://img.shields.io/badge/language-C-00599C.svg) ![Performance](https://img.shields.io/badge/latency-low-brightgreen.svg)

## Overview
A custom low-latency memory allocator designed to mitigate external fragmentation in long-running processes. This implementation combines **Slab Allocation** for small, fixed-size objects (similar to the Linux Kernel's `kmem_cache`) with a **Buddy System** for managing larger pages.

This project was built to understand the low-level memory management primitives required for high-performance computing and tensor storage, where standard `libc` `malloc` introduces unacceptable overhead and fragmentation.

## Architecture
*   **Slab Cache:** Dedicated pools for frequent small allocations (32B, 64B, 128B), drastically reducing cache misses.
*   **Buddy System:** Efficiently splits and coalesces memory blocks using power-of-two logic to maximize contiguous memory usage.
*   **Coalescing:** Aggressive merging of free buddies to reclaim large contiguous regions for heavy workloads.

## Why This Matters
Memory fragmentation is a critical bottleneck in long-running systems and high-performance applications. This allocator demonstrates the fundamental mechanics behind **Kernel Memory Management**—managing contiguous blocks efficiently to keep compute units fed without waiting for OS-level page walks. It serves as a practical implementation of concepts found in modern operating system kernels.

## Build & Run
```bash
# Build the library
make

# Run the test suite
./test_allocator
```
