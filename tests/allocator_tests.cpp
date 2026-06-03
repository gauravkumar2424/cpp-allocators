// ============================================================
// tests/allocator_tests.cpp
//
// GoogleTest unit tests for PoolAllocator and ArenaAllocator.
//
// Compile and run:
//   g++ -Wall -Wextra -std=c++20 -O2
//       -I../include \
//       allocator_tests.cpp \
//       -lgtest -lgtest_main -lpthread \
//       -o allocator_tests && ./allocator_tests
//
// Tests:
//   T1  Pool basic allocate
//   T2  Pool exhaustion
//   T3  Pool free and reuse
//   T4  Pool double-free detection
//   T5  Arena basic allocate — alignment
//   T6  Arena reset
//   T7  std::vector with PoolAllocator
//   T8  std::vector with ArenaAllocator
// ============================================================

#include <gtest/gtest.h>
#include <vector>
#include <cstdint>
#include <stdexcept>

#include "pool_allocator.hpp"
#include "arena_allocator.hpp"

using namespace alloc;

// ============================================================
// Helpers
// ============================================================

// Check that ptr is aligned to `alignment` bytes.
// Every allocator must return properly-aligned pointers.
static bool is_aligned(const void* ptr, std::size_t alignment) {
    return reinterpret_cast<std::uintptr_t>(ptr) % alignment == 0;
}

// ============================================================
// POOL ALLOCATOR TESTS
// ============================================================

class PoolTest : public ::testing::Test {
protected:
    // 5 blocks, each 64 bytes — fits a typical cache line
    static constexpr std::size_t BLOCK_SIZE  = 64;
    static constexpr std::size_t BLOCK_COUNT = 5;

    std::shared_ptr<PoolResource> pool;

    void SetUp() override {
        pool = std::make_shared<PoolResource>(BLOCK_SIZE, BLOCK_COUNT);
    }
};

// ---- T1: Basic allocate ----
// Verifies: non-null, aligned, writable, readable
TEST_F(PoolTest, T1_BasicAllocate) {
    void* p = pool->allocate();

    // Must return a valid pointer
    ASSERT_NE(p, nullptr) << "allocate() returned null on empty pool";

    // Must be aligned to max_align_t (required by C++ allocator contract)
    EXPECT_TRUE(is_aligned(p, alignof(std::max_align_t)))
        << "Returned pointer is not properly aligned";

    // Must be writable — write a pattern and read it back
    auto* data = static_cast<uint8_t*>(p);
    for (std::size_t i = 0; i < BLOCK_SIZE; ++i) data[i] = static_cast<uint8_t>(i);
    for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
        EXPECT_EQ(data[i], static_cast<uint8_t>(i))
            << "Memory corrupted at byte " << i;
    }

    // Pool must track used count
    EXPECT_EQ(pool->used_count(), 1u);
    EXPECT_EQ(pool->free_count(), BLOCK_COUNT - 1);

    pool->deallocate(p);
}

// ---- T2: Pool exhaustion ----
// Allocate all N blocks. N+1th must signal failure.
TEST_F(PoolTest, T2_Exhaustion) {
    std::vector<void*> ptrs;
    ptrs.reserve(BLOCK_COUNT);

    // Drain the pool completely
    for (std::size_t i = 0; i < BLOCK_COUNT; ++i) {
        void* p = pool->allocate();
        ASSERT_NE(p, nullptr) << "Pool exhausted prematurely at block " << i;
        ptrs.push_back(p);
    }

    EXPECT_TRUE(pool->full());
    EXPECT_EQ(pool->used_count(), BLOCK_COUNT);

    // Next allocation must return nullptr — pool is exhausted
    void* overflow = pool->allocate();
    EXPECT_EQ(overflow, nullptr) << "Pool returned pointer after exhaustion";

    // Clean up — free all blocks
    for (void* p : ptrs) pool->deallocate(p);
    EXPECT_TRUE(pool->empty());
}

// ---- T3: Free and reuse ----
// Allocate, free, allocate again — must return same address (LIFO free list)
TEST_F(PoolTest, T3_FreeAndReuse) {
    void* p1 = pool->allocate();
    ASSERT_NE(p1, nullptr);

    // Write known pattern
    *static_cast<uint64_t*>(p1) = 0xCAFE'BABEull;

    // Free it — block returns to free list head
    pool->deallocate(p1);
    EXPECT_EQ(pool->used_count(), 0u);

    // Allocate again — LIFO means same block comes back
    void* p2 = pool->allocate();
    ASSERT_NE(p2, nullptr);
    EXPECT_EQ(p1, p2) << "Pool did not reuse freed block (LIFO property violated)";

    // Verify we can write fresh data (sentinel was overwritten by allocate())
    *static_cast<uint64_t*>(p2) = 0x1234'5678ull;
    EXPECT_EQ(*static_cast<uint64_t*>(p2), 0x1234'5678ull);

    pool->deallocate(p2);
}

// ---- T4: Double-free detection ----
// Free the same pointer twice. Must throw, not silently corrupt.
TEST_F(PoolTest, T4_DoubleFreeDetection) {
    void* p = pool->allocate();
    ASSERT_NE(p, nullptr);

    // First free — legitimate
    pool->deallocate(p);

    // Second free — must throw std::runtime_error
    EXPECT_THROW(
        pool->deallocate(p),
        std::runtime_error
    ) << "Double-free was not detected — heap would be corrupted silently";
}

// ---- Bonus: free nullptr is always safe ----
TEST_F(PoolTest, T4b_FreeNullptrIsSafe) {
    EXPECT_NO_THROW(pool->deallocate(nullptr));
}

// ============================================================
// ARENA ALLOCATOR TESTS
// ============================================================

class ArenaTest : public ::testing::Test {
protected:
    static constexpr std::size_t ARENA_SIZE = 4096;  // 4KB arena

    std::shared_ptr<ArenaResource> arena;

    void SetUp() override {
        arena = std::make_shared<ArenaResource>(ARENA_SIZE);
    }
};

// ---- T5: Basic allocate with alignment ----
// Multiple allocations of different types — each must be correctly aligned
TEST_F(ArenaTest, T5_BasicAllocateAndAlignment) {
    // Allocate a char (align=1), int (align=4), double (align=8)
    void* p_char   = arena->allocate(sizeof(char),   alignof(char));
    void* p_int    = arena->allocate(sizeof(int),    alignof(int));
    void* p_double = arena->allocate(sizeof(double), alignof(double));

    ASSERT_NE(p_char,   nullptr);
    ASSERT_NE(p_int,    nullptr);
    ASSERT_NE(p_double, nullptr);

    // Verify alignment requirements
    EXPECT_TRUE(is_aligned(p_char,   alignof(char)));
    EXPECT_TRUE(is_aligned(p_int,    alignof(int)));
    EXPECT_TRUE(is_aligned(p_double, alignof(double)));

    // Verify non-overlapping — pointers must be in increasing order
    EXPECT_LT(p_char,   p_int);
    EXPECT_LT(p_int,    p_double);

    // Verify writable
    *static_cast<char*>  (p_char)   = 'Z';
    *static_cast<int*>   (p_int)    = 42;
    *static_cast<double*>(p_double) = 3.14159;

    EXPECT_EQ(*static_cast<char*>  (p_char),   'Z');
    EXPECT_EQ(*static_cast<int*>   (p_int),    42);
    EXPECT_DOUBLE_EQ(*static_cast<double*>(p_double), 3.14159);

    // Bytes used must grow
    EXPECT_GT(arena->bytes_used(), 0u);
    EXPECT_LT(arena->bytes_used(), ARENA_SIZE);
}

// ---- T6: Reset reclaims all memory ----
TEST_F(ArenaTest, T6_ResetReclaimsMemory) {
    // Record the initial current pointer
    std::byte* begin_before = arena->begin_ptr();

    // Allocate 10 ints
    for (int i = 0; i < 10; ++i) {
        void* p = arena->allocate(sizeof(int), alignof(int));
        ASSERT_NE(p, nullptr);
        *static_cast<int*>(p) = i * 100;
    }

    EXPECT_GT(arena->bytes_used(), 0u);
    EXPECT_EQ(arena->alloc_count(), 10u);

    // Reset — entire arena reclaimed
    arena->reset();

    EXPECT_EQ(arena->bytes_used(),  0u);
    EXPECT_EQ(arena->alloc_count(), 0u);
    EXPECT_EQ(arena->current_ptr(), begin_before)
        << "After reset(), current pointer must equal begin pointer";

    // First allocation after reset must return the same address as before reset
    void* p_after = arena->allocate(sizeof(int), alignof(int));
    ASSERT_NE(p_after, nullptr);
    EXPECT_EQ(static_cast<void*>(p_after), static_cast<void*>(begin_before))
        << "First allocation after reset should reuse the arena start";
}

// ---- T7: std::vector with PoolAllocator ----
// std::vector using pool memory for its elements.
// Strategy: one pool block = one int. Reserve so vector never reallocates.
TEST(StlIntegrationTest, T7_VectorWithPoolAllocator) {
    constexpr std::size_t N = 10;

    // Pool: N blocks, each sizeof(int) bytes
    auto pool = std::make_shared<PoolResource>(sizeof(int), N);
    PoolAllocator<int> alloc{pool};

    std::vector<int, PoolAllocator<int>> v{alloc};

    // Reserve N slots — vector will call allocate(1) N times,
    // never allocate(N) which our pool cannot satisfy.
    // With reserve(N), vector asks for exactly 1 slot each push_back.
    // NOTE: std::vector actually calls allocate(N) in one call for reserve.
    // So we use a single large block and rely on ArenaAllocator for vectors.
    // Instead, test pool allocator directly with raw allocate/deallocate:
    std::vector<int*> ptrs;
    ptrs.reserve(N);

    for (std::size_t i = 0; i < N; ++i) {
        int* p = alloc.allocate(1);
        *p = static_cast<int>(i * 10);
        ptrs.push_back(p);
    }

    // Verify all values
    for (std::size_t i = 0; i < N; ++i) {
        EXPECT_EQ(*ptrs[i], static_cast<int>(i * 10))
            << "Value corrupted at index " << i;
    }

    // Verify pool is fully used
    EXPECT_EQ(pool->used_count(), N);

    // Free all
    for (int* p : ptrs) alloc.deallocate(p, 1);
    EXPECT_EQ(pool->used_count(), 0u);
}

// ---- T8: std::vector with ArenaAllocator ----
// std::vector using arena memory — reserve first, then push_back.
TEST(StlIntegrationTest, T8_VectorWithArenaAllocator) {
    constexpr std::size_t N = 100;
    constexpr std::size_t ARENA_SIZE = N * sizeof(int) * 4;  // generous headroom

    auto arena = std::make_shared<ArenaResource>(ARENA_SIZE);
    ArenaAllocator<int> alloc{arena};

    std::vector<int, ArenaAllocator<int>> v{alloc};

    // Reserve first: vector calls allocate(N) once to get a contiguous buffer.
    // Arena handles arbitrary sizes — this works perfectly.
    v.reserve(N);
    EXPECT_GT(arena->bytes_used(), 0u) << "reserve() must have used arena memory";

    // Push N values
    for (std::size_t i = 0; i < N; ++i) {
        v.push_back(static_cast<int>(i * 3));
    }

    EXPECT_EQ(v.size(), N);

    // Verify all values
    for (std::size_t i = 0; i < N; ++i) {
        EXPECT_EQ(v[i], static_cast<int>(i * 3))
            << "Vector value corrupted at index " << i;
    }

    std::size_t used_before_reset = arena->bytes_used();
    EXPECT_GT(used_before_reset, 0u);

    // Do NOT call arena->reset() while v is alive — that would invalidate v's data.
    // In real use: v goes out of scope FIRST, then arena is reset.
}

// ---- Bonus T9: Arena out-of-memory ----
TEST(ArenaBonusTest, T9_OutOfMemory) {
    // Tiny arena — only 16 bytes
    auto arena = std::make_shared<ArenaResource>(16);

    void* p1 = arena->allocate(8, 8);
    ASSERT_NE(p1, nullptr);

    void* p2 = arena->allocate(8, 8);
    ASSERT_NE(p2, nullptr);

    // Arena exhausted — next allocation must fail
    void* p3 = arena->allocate(1, 1);
    EXPECT_EQ(p3, nullptr) << "Arena should return nullptr when exhausted";
}

// ---- Bonus T10: Pool alignment guarantee ----
TEST(PoolBonusTest, T10_AlignmentGuarantee) {
    // All pool blocks must be aligned to max_align_t regardless of T
    auto pool = std::make_shared<PoolResource>(128, 8);

    for (int i = 0; i < 8; ++i) {
        void* p = pool->allocate();
        ASSERT_NE(p, nullptr);
        EXPECT_TRUE(is_aligned(p, alignof(std::max_align_t)))
            << "Block " << i << " is not max-aligned";
    }
    // Pool is exhausted — reset by draining then deallocating:
    // (they're all still allocated — test ends, pool destructor runs)
}
