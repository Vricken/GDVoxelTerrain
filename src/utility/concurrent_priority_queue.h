#ifndef CONCURRENT_PRIORITY_QUEUE_H
#define CONCURRENT_PRIORITY_QUEUE_H

#include <atomic>
#include <functional>
#include <thread>
#include <tbb/concurrent_priority_queue.h>

namespace godot
{

    template <typename T, typename Compare = std::less<T>>
    class ConcurrentPriorityQueue
    {
    public:
        void push(T value)
        {
            q.push(std::move(value));
            count.fetch_add(1, std::memory_order_relaxed);
        }

        bool try_pop(T &result)
        {
            if (!q.try_pop(result))
                return false;
            count.fetch_sub(1, std::memory_order_relaxed);
            return true;
        }

        T wait_and_pop()
        {
            T value;
            while (!try_pop(value))
            {
                std::this_thread::yield();
            }
            return value;
        }

        bool empty() const
        {
            return count.load(std::memory_order_relaxed) == 0;
        }

    private:
        tbb::concurrent_priority_queue<T, Compare> q;
        std::atomic<size_t> count{0};
    };
}

#endif // CONCURRENT_PRIORITY_QUEUE_H