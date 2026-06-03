#pragma once
// ============================================================
// arena_allocator.hpp
//
// A linear / bump-pointer arena allocator.
//
// Mental model:
//   - One large contiguous buffer, allocated once at construction
//   - current_ pointer starts at buffer begin
//   - allocate(n, align): align current_ up, return it, bump forward by n
//   - deallocate(): no-op — individual frees are not supported
//   - reset(): set current_ = begin_ — reclaims entire arena O(1)
//
// Key property: allocation is O(1). Deallocation of everything
// is O(1). Deallocation of individual objects: impossible by design.
//
// C++ Allocator requirements satisfied (C++17):
//   value_type, allocate(n), deallocate(p,n), operator==
// ============================================================

#include <cstddef>      // std::size_t, std::byte
#include <cassert>
#include <stdexcept>
#include <memory>       // std::align
#include <new>          // ::operator new, std::bad_alloc

namespace alloc {

// ---- Raw arena: owns the buffer, manages the bump pointer ----
class ArenaResource {
public:
    explicit ArenaResource(std::size_t capacity)
        : capacity_(capacity)
    {
        buffer_  = static_cast<std::byte*>(
            ::operator new(capacity_,
                           std::align_val_t{alignof(std::max_align_t)})
        );
        begin_   = buffer_;
        current_ = buffer_;
        end_     = buffer_ + capacity_;
    }

    ~ArenaResource() {
        ::operator delete(buffer_,
                          std::align_val_t{alignof(std::max_align_t)});
    }

    ArenaResource(const ArenaResource&)            = delete;
    ArenaResource& operator=(const ArenaResource&) = delete;

    // ---- allocate: O(1) bump pointer ----
    // bytes: how many bytes to allocate
    // align: required alignment (e.g. alignof(int) == 4)
    [[nodiscard]] void* allocate(std::size_t bytes, std::size_t align) {
        // std::align adjusts `ptr` forward to the next multiple of `align`
        // and reduces `space` accordingly.
        // This is the standard-library way to handle alignment arithmetic.
        void*       ptr   = current_;
        std::size_t space = static_cast<std::size_t>(end_ - current_);

        if (!std::align(align, bytes, ptr, space)) {
            return nullptr;   // not enough space (caller throws bad_alloc)
        }

        // Advance current_ past the allocated region
        current_ = static_cast<std::byte*>(ptr) + bytes;

        ++alloc_count_;
        bytes_used_ = static_cast<std::size_t>(current_ - begin_);

        return ptr;
    }

    // ---- deallocate: intentional no-op ----
    // Arena does not support individual deallocation.
    // All memory is reclaimed at once via reset().
    void deallocate(void* /*ptr*/) noexcept {
        // Intentionally empty.
        // This is correct behaviour for an arena.
    }

    // ---- reset: reclaim entire arena in O(1) ----
    // All pointers previously returned by allocate() are now INVALID.
    // The caller is responsible for ensuring no live objects remain.
    void reset() noexcept {
        current_     = begin_;
        alloc_count_ = 0;
        bytes_used_  = 0;
    }

    // ---- diagnostics ----
    [[nodiscard]] std::size_t capacity()    const noexcept { return capacity_;    }
    [[nodiscard]] std::size_t bytes_used()  const noexcept { return bytes_used_;  }
    [[nodiscard]] std::size_t bytes_free()  const noexcept {
        return static_cast<std::size_t>(end_ - current_);
    }
    [[nodiscard]] std::size_t alloc_count() const noexcept { return alloc_count_; }
    [[nodiscard]] std::byte*  begin_ptr()   const noexcept { return begin_;       }
    [[nodiscard]] std::byte*  current_ptr() const noexcept { return current_;     }

private:
    std::byte*  buffer_      = nullptr;
    std::byte*  begin_       = nullptr;
    std::byte*  current_     = nullptr;
    std::byte*  end_         = nullptr;
    std::size_t capacity_    = 0;
    std::size_t bytes_used_  = 0;
    std::size_t alloc_count_ = 0;
};


// ---- STL-compatible wrapper: ArenaAllocator<T> ----
//
// Usage:
//   auto arena = std::make_shared<ArenaResource>(1024 * 1024);
//   std::vector<int, ArenaAllocator<int>> v{ArenaAllocator<int>{arena}};
//   v.reserve(100);    // <-- IMPORTANT: reserve first!
//   v.push_back(42);   // uses arena memory, no system allocator
//   arena->reset();    // everything freed at once
//
// WARNING: after arena->reset(), all vector data is INVALID.
// This is intentional — arena lifetime must exceed vector lifetime.
template<typename T>
class ArenaAllocator {
public:
    using value_type = T;

    explicit ArenaAllocator(std::shared_ptr<ArenaResource> arena)
        : arena_(std::move(arena)) {}

    // Rebind constructor for STL internal types
    template<typename U>
    ArenaAllocator(const ArenaAllocator<U>& other) noexcept
        : arena_(other.arena_) {}

    // ---- allocate: asks arena for n * sizeof(T) bytes ----
    [[nodiscard]] T* allocate(std::size_t n) {
        void* ptr = arena_->allocate(n * sizeof(T), alignof(T));
        if (!ptr) throw std::bad_alloc{};
        return static_cast<T*>(ptr);
    }

    // ---- deallocate: no-op — arena doesn't free individually ----
    void deallocate(T* /*ptr*/, std::size_t /*n*/) noexcept {
        // Intentional no-op. Memory reclaimed by arena_->reset().
    }

    // Two ArenaAllocators are equal if they share the same arena.
    template<typename U>
    bool operator==(const ArenaAllocator<U>& other) const noexcept {
        return arena_ == other.arena_;
    }
    template<typename U>
    bool operator!=(const ArenaAllocator<U>& other) const noexcept {
        return !(*this == other);
    }

    // Public for rebind cross-instantiation access
    std::shared_ptr<ArenaResource> arena_;
};

} // namespace alloc
