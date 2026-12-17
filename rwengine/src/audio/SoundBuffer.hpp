#ifndef _RWENGINE_SOUND_BUFFER_HPP_
#define _RWENGINE_SOUND_BUFFER_HPP_

#ifdef RW_SOFT_AUDIO
#include "audio/SoftAudio.hpp"
#else
#include <al.h>
#endif
#include <glm/vec3.hpp>

class SoundSource;

/// OpenAL tool for playing
/// sound instance.
struct SoundBuffer {
    SoundBuffer();
    virtual ~SoundBuffer();
    virtual bool bufferData(SoundSource& soundSource);

    bool isPlaying() const;
    bool isPaused() const;
    bool isStopped() const;

    virtual void play();
    virtual void pause();
    virtual void stop();

    void setPosition(const glm::vec3& position);
    void setLooping(bool looping);
    void setPitch(float pitch);
    void setGain(float gain);
    void setMaxDistance(float maxDist);

    enum class State {
        Created = 0,
        Stopped,
        Playing
    };

    State state = State::Created;
#ifdef RW_SOFT_AUDIO
    /// Seconds since the start, or below 0 when it does not play.
    float playedTime() const;
protected:
    softaudio::Voice voice;
#else
    ALuint source;
private:
    ALuint buffer;
#endif
};

#endif
