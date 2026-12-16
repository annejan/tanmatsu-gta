#ifndef GAME_HPP
#define GAME_HPP

/// World ticks a second. 60 is upstream's; a slow machine can build with 30.
#ifndef RW_TICK_HZ
#define RW_TICK_HZ 60
#endif
#define GAME_TIMESTEP (1.f / float(RW_TICK_HZ))

#endif  // GAME_HPP
