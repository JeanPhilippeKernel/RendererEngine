#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/ZEngineDef.h>
#include <atomic>
#include <new>

#define INVALID_HANDLE_INDEX -1

namespace ZEngine::Helpers
{
    template <typename T>
    struct Handle;

    template <typename T>
    class HandleManager;

    template <typename T>
    struct Handle
    {
        uint64_t Index                           = UINT64_MAX;
        uint64_t Generation                      = 0u;

        bool     operator==(const Handle&) const = default;

        bool     Valid() const
        {
            return Index != UINT64_MAX;
        }

        operator bool() const
        {
            return Valid();
        }
    };

    template <typename T>
    class HandleManager
    {
        static constexpr uint32_t EmptyFreeIndex = UINT32_MAX;

        static constexpr uint64_t PackFreeHead(uint32_t index, uint32_t tag)
        {
            return (static_cast<uint64_t>(tag) << 32) | index;
        }

        static constexpr uint32_t FreeIndex(uint64_t head)
        {
            return static_cast<uint32_t>(head);
        }

        static constexpr uint32_t FreeTag(uint64_t head)
        {
            return static_cast<uint32_t>(head >> 32);
        }

        uint32_t                                        m_count       = 0;
        PaddedAtomic<uint32_t>                          m_head        = {.value = 0};
        PaddedAtomic<uint64_t>                          m_live_count  = {.value = 0};
        PaddedAtomic<uint64_t>                          m_free_head   = {}; // FreeHead packed

        Core::Containers::Array<T>                      m_memory      = {};
        Core::Containers::Array<std::atomic<uint32_t>>  m_next        = {}; // free-list next pointers
        Core::Containers::Array<PaddedAtomic<uint64_t>> m_generations = {};

    public:
        void Initialize(Core::Memory::ArenaAllocator* arena, uint32_t count = 0)
        {
            m_count = count;
            m_memory.init(arena, count, count);
            m_next.init(arena, count, count);
            m_generations.init(arena, count, count);

            for (uint32_t i = 0; i < count; ++i)
            {
                new (&m_next[i]) std::atomic<uint32_t>{EmptyFreeIndex};
                new (&m_generations[i]) PaddedAtomic<uint64_t>{};
            }

            m_free_head.value.store(PackFreeHead(EmptyFreeIndex, 0), std::memory_order_relaxed);
            m_head.value.store(0, std::memory_order_relaxed);
            m_live_count.value.store(0, std::memory_order_relaxed);
        }

        T& operator[](const Handle<T>& handle)
        {
            ZENGINE_VALIDATE_ASSERT(IsLive(handle), "Trying to access an invalid handle")
            return *(&m_memory[handle.Index]);
        }

        Handle<T> Create()
        {
            Handle<T> handle = {};
            uint64_t  index  = TryPopFree();

            if (index == UINT64_MAX)
            {
                index = m_head.value.fetch_add(1, std::memory_order_acq_rel);
                if (index >= m_count)
                {
                    m_head.value.fetch_sub(1, std::memory_order_acq_rel);
                    return {};
                }
            }
            else
            {
                uint64_t gen = m_generations[index].value.load(std::memory_order_acquire);
                ZENGINE_VALIDATE_ASSERT((gen & 1) == 1, "Popped a slot that wasn't freed")

                m_generations[index].value.store(gen + 1, std::memory_order_release);
            }

            handle.Index      = index;
            handle.Generation = m_generations[index].value.load(std::memory_order_acquire);
            m_live_count.value.fetch_add(1, std::memory_order_acq_rel);
            return handle;
        }

        T* Access(const Handle<T>& handle)
        {
            T* ptr = nullptr;
            if (IsLive(handle))
            {
                ptr = &m_memory[handle.Index];
            }
            return ptr;
        }

        Handle<T> Add(const T& value)
        {
            Handle<T> handle = Create();

            if (handle)
            {
                T* ptr = &m_memory[handle.Index];
                *ptr   = value;
            }

            return handle;
        }

        Handle<T> Add(T&& value)
        {
            Handle<T> handle = Create();

            if (handle)
            {
                T* ptr = &m_memory[handle.Index];
                *ptr   = std::move(value);
            }

            return handle;
        }

        Handle<T> ToHandle(uint64_t index)
        {
            Handle<T> handle{};
            ZENGINE_VALIDATE_ASSERT(index != UINT64_MAX && index < m_count, "Handle Index is invalid")

            uint64_t gen = m_generations[index].value.load(std::memory_order_acquire);
            if ((gen & 1) == 0 && index < m_head.value.load(std::memory_order_acquire))
            {
                handle.Index      = index;
                handle.Generation = gen;
            }

            return handle;
        }

        void Update(Handle<T>& handle, T& data)
        {
            ZENGINE_VALIDATE_ASSERT(IsLive(handle), "Handle Index is invalid")

            T* ptr = &m_memory[handle.Index];
            *ptr   = data;
        }

        void Update(Handle<T>& handle, T&& data)
        {
            ZENGINE_VALIDATE_ASSERT(IsLive(handle), "Handle Index is invalid")

            T* ptr = &m_memory[handle.Index];
            *ptr   = std::move(data);
        }

        bool IsLive(const Handle<T>& handle) const
        {
            if (!handle || handle.Index >= m_count)
            {
                return false;
            }

            uint64_t gen = m_generations[handle.Index].value.load(std::memory_order_acquire);
            return (gen & 1) == 0 && gen == handle.Generation;
        }

        void Remove(Handle<T>& handle)
        {
            if (!IsLive(handle))
            {
                return;
            }

            uint64_t gen = m_generations[handle.Index].value.load(std::memory_order_acquire);
            ZENGINE_VALIDATE_ASSERT((gen & 1) == 0, "Trying to remove a handle that is already freed")
            m_generations[handle.Index].value.store(gen + 1, std::memory_order_release);

            PushFree(handle.Index);
            m_live_count.value.fetch_sub(1, std::memory_order_acq_rel);
            handle = Handle<T>{};
        }

        size_t Size() const
        {
            return m_live_count.value.load(std::memory_order_acquire);
        }

        uint32_t Head() const
        {
            return m_head.value.load(std::memory_order_acquire);
        }

        uint32_t Capacity() const
        {
            return m_count;
        }

        void PushFree(uint64_t index)
        {
            uint64_t expected = m_free_head.value.load(std::memory_order_acquire);
            uint64_t desired  = 0;
            do
            {
                m_next[index].store(FreeIndex(expected), std::memory_order_relaxed);
                desired = PackFreeHead(static_cast<uint32_t>(index), FreeTag(expected) + 1);
            } while (!m_free_head.value.compare_exchange_weak(expected, desired, std::memory_order_release, std::memory_order_relaxed));
        }

        uint64_t TryPopFree()
        {
            uint64_t expected = m_free_head.value.load(std::memory_order_acquire);
            uint64_t desired  = 0;
            do
            {
                const uint32_t index = FreeIndex(expected);
                if (index == EmptyFreeIndex)
                {
                    return UINT64_MAX;
                }
                desired = PackFreeHead(m_next[index].load(std::memory_order_relaxed), FreeTag(expected) + 1);
            } while (!m_free_head.value.compare_exchange_weak(expected, desired, std::memory_order_acquire, std::memory_order_acquire));

            return FreeIndex(expected);
        }

        void Dispose() {}
    };
} // namespace ZEngine::Helpers
