#ifndef _LIBRW_SOFTINUSE_HPP_
#define _LIBRW_SOFTINUSE_HPP_

#include <atomic>
#include <cstdint>

#include <rw/StreamTimes.hpp>

/**
 * The software renderer can draw a frame on a second core while the world
 * ticks. Whatever it reads (meshes, texels, the table of textures) has to wait
 * for that frame before it goes away or changes.
 *
 * To wait costs time. Who has a lot to throw away can keep it instead: note
 * lastQueued(), and destroy the things under a Safe once isOver() says that
 * the pictures queued up to then are done.
 */
struct SoftInUse {
    /// Until the frame that is being drawn, if any, is done.
    static void wait() {
        if (busy().load(std::memory_order_acquire) && !safe()) {
            StreamTimes::Scope time(StreamTimes::Wait);
            finish()();
        }
    }
    /// Also under a Safe: for what every picture reads.
    static void waitAlways() {
        if (busy().load(std::memory_order_acquire)) {
            StreamTimes::Scope time(StreamTimes::Wait);
            finish()();
        }
    }
    static std::atomic<bool>& busy() {
        static std::atomic<bool> b{false};
        return b;
    }
    static void (*&finish())() {
        static void (*f)() = nullptr;
        return f;
    }

    /// The pictures are numbered as they are queued. Game thread only.
    static uint32_t& lastQueued() {
        static uint32_t n = 0;
        return n;
    }
    static uint32_t& lastDone() {
        static uint32_t n = 0;
        return n;
    }
    static bool isOver(uint32_t queued) {
        return int32_t(lastDone() - queued) >= 0;
    }

    /// While it lives, wait() does not wait: no picture that is queued or
    /// being drawn uses what goes away.
    class Safe {
    public:
        Safe() {
            safe() = true;
        }
        ~Safe() {
            safe() = false;
        }
        Safe(const Safe&) = delete;
        Safe& operator=(const Safe&) = delete;
    };

private:
    static bool& safe() {
        static bool s = false;
        return s;
    }
};

#endif
