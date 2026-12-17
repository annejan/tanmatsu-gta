#ifndef _LIBRW_STREAMTIMES_HPP_
#define _LIBRW_STREAMTIMES_HPP_

#include <chrono>

/**
 * Where the time of streaming goes. A part that starts inside another one
 * stops the outer one's clock, so the parts add up to the whole. Only the game
 * thread counts, and only between begin() and end().
 */
class StreamTimes {
public:
    enum Part { Scan, Free, Read, Texture, Model, Body, Wait, PartCount };
    using Clock = std::chrono::steady_clock;

    float ms[PartCount]{};
    float worst = 0.f;  ///< the longest update, ms
    int loads = 0;      ///< files read
    int bodies = 0;     ///< instances that came in
    std::size_t bytes = 0;

    static StreamTimes& get() {
        static StreamTimes t;
        return t;
    }

    void begin() {
        active = true;
        first = mark = Clock::now();
        part = Scan;
    }
    void end() {
        change(Scan);
        active = false;
        const float all = std::chrono::duration<float, std::milli>(mark - first).count();
        if (all > worst) worst = all;
    }
    void clear() {
        *this = StreamTimes{};
    }

    /// The clock runs for this part as long as the object lives.
    class Scope {
    public:
        explicit Scope(Part p) : outer(get().part) {
            get().change(p);
        }
        ~Scope() {
            get().change(outer);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        Part outer;
    };

private:
    void change(Part next) {
        if (!active) return;
        const auto now = Clock::now();
        ms[part] += std::chrono::duration<float, std::milli>(now - mark).count();
        mark = now;
        part = next;
    }

    bool active = false;
    Part part = Scan;
    Clock::time_point first, mark;
};

#endif
