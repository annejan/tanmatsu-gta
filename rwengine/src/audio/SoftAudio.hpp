#ifndef _RWENGINE_SOFTAUDIO_HPP_
#define _RWENGINE_SOFTAUDIO_HPP_

// Software audio for builds without OpenAL and FFmpeg (RW_SOFT_AUDIO).
// A small mixer with one voice per SoundBuffer, and decoders that stream
// from the file: PCM and IMA ADPCM WAV, MP3 (minimp3). The platform pulls
// mixed stereo with mix(): an SDL audio callback on the host, the audio
// task on the badge.

#include <glm/vec3.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <vector>

namespace softaudio {

class Decoder {
public:
    virtual ~Decoder() = default;
    /// Writes up to frames frames (channels samples each), returns the count.
    virtual size_t read(int16_t* out, size_t frames) = 0;
    virtual bool rewind() = 0;

    uint32_t channels = 1;
    uint32_t rate = 22050;
};

/// WAV (PCM 16-bit or IMA ADPCM) or MP3, by content.
std::unique_ptr<Decoder> openFile(const std::filesystem::path& path);
/// Reads from pcm, which must outlive the decoder.
std::unique_ptr<Decoder> openMemory(const std::vector<int16_t>& pcm,
                                    uint32_t channels, uint32_t rate);

enum class VoiceState { Initial, Playing, Paused, Stopped };

struct Voice {
    static constexpr size_t kBufFrames = 512;

    std::unique_ptr<Decoder> decoder;
    glm::vec3 position{0.f};
    float gain = 1.f;
    float pitch = 1.f;
    float maxDistance = -1.f;  ///< -1: no distance attenuation
    bool looping = false;
    bool positional = false;   ///< mono effects are panned and attenuated
    VoiceState state = VoiceState::Initial;

    // Mixer state.
    int16_t buf[kBufFrames * 2];
    size_t bufFrames = 0;
    uint32_t pos = 0;  ///< 16.16 frame position in buf
    uint64_t played = 0;  ///< frames at the output rate since the start
};

/// Every call below and every change to a Voice that is attached takes this.
std::mutex& lock();

void attach(Voice* v);
void detach(Voice* v);

/// Restart from the start, or continue after pause.
void play(Voice* v);

void setListener(const glm::vec3& position, const glm::vec3& at,
                 const glm::vec3& up);
void setOutputRate(uint32_t rate);
uint32_t outputRate();

/// Mixes all playing voices into interleaved stereo; takes the lock.
void mix(int16_t* out, size_t frames);

}  // namespace softaudio

#endif
