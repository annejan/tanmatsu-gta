#ifndef _LIBRW_SOFTINUSE_HPP_
#define _LIBRW_SOFTINUSE_HPP_

#include <atomic>

/**
 * The software renderer can draw a frame on a second core while the world
 * ticks. Whatever it reads (meshes, texels, the table of textures) has to wait
 * for that frame before it goes away or changes.
 */
struct SoftInUse {
    /// Until the frame that is being drawn, if any, is done.
    static void wait() {
        if (busy().load(std::memory_order_acquire)) {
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
};

#endif
