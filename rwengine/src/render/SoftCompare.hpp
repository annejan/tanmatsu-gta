#ifndef _RWENGINE_SOFTCOMPARE_HPP_
#define _RWENGINE_SOFTCOMPARE_HPP_

namespace soft {

/// RW_COMPARE=1: the game sets this by turns of 16 frames (CompareFrames in
/// RWGame.cpp) and logs the time of a frame for each way, so the renderer
/// can try two ways on the same scenes in one run.
inline bool compareWay = false;

}  // namespace soft

#endif
