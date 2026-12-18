#ifndef _RWENGINE_SOFTCREW_HPP_
#define _RWENGINE_SOFTCREW_HPP_

namespace soft {

/**
 * The two cores that draw. Either both start a job together (run()), or the
 * second core leads: it works through a whole frame by itself (lead()) while
 * the first does something else, until that one comes to help (join()). The
 * jobs in the frame are the same ones: each takes pieces of work from a
 * counter until there are none left, so a core may come late or not at all.
 */
class Crew {
public:
    using Job = void (*)(void*);

    /// start(job, arg) runs the job on the second core, wait() returns when it
    /// is done. Until this is called there is only one core.
    static void install(void (*start)(Job, void*), void (*wait)());
    static bool hasSecond();

    /// The job on both cores; returns when both are done with it. For
    /// Rasterizer::parallel.
    static void run(Job job, void* arg);

    /// The job on the second core. run() is the leader's until join().
    static void lead(Job job, void* arg);
    /// Help the leader, and return when its job is done.
    static void join();

    /// When set, it runs the jobs of run(): to measure them.
    static void (*perform)(Job job, void* arg);

    /// Milliseconds since the last call that the helper spent in join()
    /// without a job, and that the leader waited at the end of run() for the
    /// helper to finish its last piece.
    static void takeIdle(float& helperMs, float& leaderMs);
};

}  // namespace soft

#endif
