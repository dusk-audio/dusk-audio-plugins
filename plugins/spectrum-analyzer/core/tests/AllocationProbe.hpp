// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// AllocationProbe.hpp - test-only replacement of the global operator new
// family that counts allocations made on a thread while it is watched (GH #184).
// Include from exactly one translation unit per test executable.
#pragma once

#include <cstddef>
#include <cstdlib>
#include <new>

namespace allocation_probe
{
inline thread_local bool watching = false;
inline thread_local std::size_t calls = 0;

inline void* allocate(std::size_t bytes)
{
    if (watching)
        ++calls;
    if (void* memory = std::malloc(bytes == 0 ? 1 : bytes))
        return memory;
    throw std::bad_alloc();
}

// Counts this thread's allocations for its lifetime.
class Watch
{
public:
    Watch() noexcept { calls = 0; watching = true; }
    ~Watch() { watching = false; }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    std::size_t count() const noexcept { return calls; }
};

// The probe sees what it is meant to see: a scalar and an array allocation.
inline bool positiveControl()
{
    std::size_t seen = 0;
    {
        Watch watch;
        void* (*volatile scalar)(std::size_t) = ::operator new;
        void* (*volatile array)(std::size_t) = ::operator new[];
        ::operator delete(scalar(8));
        ::operator delete[](array(8));
        seen = watch.count();
    }
    return seen == 2;
}
} // namespace allocation_probe

void* operator new(std::size_t bytes) { return allocation_probe::allocate(bytes); }
void* operator new[](std::size_t bytes) { return allocation_probe::allocate(bytes); }
void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept
{
    try { return allocation_probe::allocate(bytes); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t bytes, const std::nothrow_t&) noexcept
{
    try { return allocation_probe::allocate(bytes); } catch (...) { return nullptr; }
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
