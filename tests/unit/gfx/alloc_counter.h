// Process-wide C++ heap allocation counter for "no allocations after warmup" assertions. Include in exactly
// one translation unit of a test executable: it replaces the global operator new/delete. Counts allocations
// made through operator new by any thread (the overlay render thread included); allocations the D3D12/DXGI
// runtimes make through their own heaps are not visible here and are reported as such. Independently
// authored. Test-only.
#pragma once
#include <atomic>
#include <cstdlib>
#include <new>

namespace motchi::gfxtest {
inline std::atomic<unsigned long long> g_allocations{0};
inline unsigned long long allocations() { return g_allocations.load(std::memory_order_relaxed); }
}  // namespace motchi::gfxtest

void* operator new(std::size_t n) {
    motchi::gfxtest::g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) {
    motchi::gfxtest::g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    motchi::gfxtest::g_allocations.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(n ? n : 1);
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    motchi::gfxtest::g_allocations.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(n ? n : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
