#pragma once
// ============================================================
// pool_allocator.hpp  — fixed-block free-list pool allocator
// ============================================================
#include <cstddef>
#include <cstdint>
#include <cassert>
#include <stdexcept>
#include <memory>
#include <new>

namespace alloc {

class PoolResource {
public:
    // Sentinel stored at offset sizeof(FreeBlock*) inside each free block.
    // This offset is PAST the next-pointer so they never collide.
    // Block must be >= sizeof(FreeBlock*) + sizeof(uint64_t) = 16 bytes.
    static constexpr uint64_t FREED_SENTINEL  = 0xDEAD'C0DE'DEAD'C0DEull;
    static constexpr std::size_t SENTINEL_OFFSET = sizeof(void*);
    static constexpr std::size_t MIN_BLOCK_SIZE  = SENTINEL_OFFSET + sizeof(uint64_t);

    PoolResource(std::size_t block_size, std::size_t block_count)
        : block_size_ (std::max(block_size, MIN_BLOCK_SIZE))
        , block_count_(block_count)
        , used_count_ (0)
    {
        buffer_ = static_cast<std::byte*>(
            ::operator new(block_size_ * block_count_,
                           std::align_val_t{alignof(std::max_align_t)})
        );
        build_free_list();
    }

    ~PoolResource() {
        ::operator delete(buffer_, std::align_val_t{alignof(std::max_align_t)});
    }

    PoolResource(const PoolResource&)            = delete;
    PoolResource& operator=(const PoolResource&) = delete;

    [[nodiscard]] void* allocate() {
        if (!free_head_) return nullptr;
        FreeBlock* block = free_head_;
        free_head_ = block->next;
        // Clear the sentinel we left at SENTINEL_OFFSET
        *sentinel_of(block) = 0ull;
        ++used_count_;
        return block;
    }

    void deallocate(void* ptr) {
        if (!ptr) return;

        auto* bp = static_cast<std::byte*>(ptr);
        assert(bp >= buffer_ &&
               bp <  buffer_ + block_size_ * block_count_ &&
               "pointer not from this pool");
        assert((bp - buffer_) % block_size_ == 0 &&
               "misaligned pool pointer");

        // Check sentinel at SENTINEL_OFFSET — after the next pointer
        uint64_t* sent = sentinel_of(ptr);
        if (*sent == FREED_SENTINEL) {
            throw std::runtime_error(
                "PoolResource::deallocate: double-free detected");
        }

        // Write sentinel BEFORE updating next pointer
        *sent = FREED_SENTINEL;

        // Push onto free list (next pointer at offset 0 — does not touch sentinel)
        auto* block = static_cast<FreeBlock*>(ptr);
        block->next = free_head_;
        free_head_  = block;
        --used_count_;
    }

    [[nodiscard]] std::size_t block_size()  const noexcept { return block_size_;  }
    [[nodiscard]] std::size_t block_count() const noexcept { return block_count_; }
    [[nodiscard]] std::size_t used_count()  const noexcept { return used_count_;  }
    [[nodiscard]] std::size_t free_count()  const noexcept { return block_count_ - used_count_; }
    [[nodiscard]] bool full()  const noexcept { return free_head_ == nullptr; }
    [[nodiscard]] bool empty() const noexcept { return used_count_ == 0; }

private:
    struct FreeBlock { FreeBlock* next; };   // offset 0

    // Sentinel lives at SENTINEL_OFFSET inside each block — after next pointer
    static uint64_t* sentinel_of(void* block) noexcept {
        return reinterpret_cast<uint64_t*>(
            static_cast<std::byte*>(block) + SENTINEL_OFFSET
        );
    }

    void build_free_list() {
        free_head_ = nullptr;
        for (std::size_t i = block_count_; i > 0; --i) {
            auto* block = reinterpret_cast<FreeBlock*>(buffer_ + (i-1)*block_size_);
            block->next = free_head_;
            free_head_  = block;
        }
    }

    std::byte*  buffer_;
    FreeBlock*  free_head_ = nullptr;
    std::size_t block_size_;
    std::size_t block_count_;
    std::size_t used_count_;
};


template<typename T>
class PoolAllocator {
public:
    using value_type = T;

    explicit PoolAllocator(std::shared_ptr<PoolResource> pool)
        : pool_(std::move(pool))
    {
        assert(pool_->block_size() >= sizeof(T));
    }

    template<typename U>
    PoolAllocator(const PoolAllocator<U>& o) noexcept : pool_(o.pool_) {}

    [[nodiscard]] T* allocate(std::size_t n) {
        if (n != 1) throw std::bad_alloc{};
        void* p = pool_->allocate();
        if (!p) throw std::bad_alloc{};
        return static_cast<T*>(p);
    }

    void deallocate(T* p, std::size_t) noexcept { pool_->deallocate(p); }

    template<typename U>
    bool operator==(const PoolAllocator<U>& o) const noexcept { return pool_ == o.pool_; }
    template<typename U>
    bool operator!=(const PoolAllocator<U>& o) const noexcept { return !(*this == o); }

    std::shared_ptr<PoolResource> pool_;
};

} // namespace alloc
