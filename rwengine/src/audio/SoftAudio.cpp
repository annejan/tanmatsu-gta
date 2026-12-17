#include "audio/SoftAudio.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <glm/geometric.hpp>

#include <rw/debug.hpp>
#include <loaders/LoaderSDT.hpp>

#include "audio/SoundBuffer.hpp"
#include "audio/SoundBufferStreamed.hpp"
#include "audio/SoundSource.hpp"

#define MINIMP3_IMPLEMENTATION
#include <minimp3.h>

namespace softaudio {

namespace {

// ---------------------------------------------------------------- decoders

class MemoryDecoder final : public Decoder {
public:
    MemoryDecoder(const std::vector<int16_t>& pcm, uint32_t ch, uint32_t r)
        : pcm_(pcm) {
        channels = ch;
        rate = r;
    }
    size_t read(int16_t* out, size_t frames) override {
        size_t total = pcm_.size() / channels;
        size_t n = std::min(frames, total - pos_);
        std::memcpy(out, pcm_.data() + pos_ * channels,
                    n * channels * sizeof(int16_t));
        pos_ += n;
        return n;
    }
    bool rewind() override {
        pos_ = 0;
        return true;
    }

private:
    const std::vector<int16_t>& pcm_;
    size_t pos_ = 0;
};

struct FileCloser {
    void operator()(FILE* f) const {
        if (f) std::fclose(f);
    }
};
using FilePtr = std::unique_ptr<FILE, FileCloser>;

uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) |
                                 (static_cast<uint32_t>(p[3]) << 24));
}

const int16_t kImaStep[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,
    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
    337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
    876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
    5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const int8_t kImaIndex[16] = {-1, -1, -1, -1, 2, 4, 6, 8,
                              -1, -1, -1, -1, 2, 4, 6, 8};

struct ImaChannel {
    int predictor = 0;
    int index = 0;
    int16_t next(int nibble) {
        int step = kImaStep[index];
        int diff = step >> 3;
        if (nibble & 4) diff += step;
        if (nibble & 2) diff += step >> 1;
        if (nibble & 1) diff += step >> 2;
        predictor += (nibble & 8) ? -diff : diff;
        predictor = std::clamp(predictor, -32768, 32767);
        index = std::clamp(index + kImaIndex[nibble], 0, 88);
        return static_cast<int16_t>(predictor);
    }
};

/// PCM 16-bit or IMA ADPCM; reads one block at a time.
class WavDecoder final : public Decoder {
public:
    bool open(FilePtr f) {
        file_ = std::move(f);
        uint8_t h[12];
        if (std::fread(h, 1, 12, file_.get()) != 12 ||
            std::memcmp(h, "RIFF", 4) != 0 ||
            std::memcmp(h + 8, "WAVE", 4) != 0) {
            return false;
        }
        bool haveFmt = false;
        for (;;) {
            uint8_t c[8];
            if (std::fread(c, 1, 8, file_.get()) != 8) return false;
            uint32_t size = rd32(c + 4);
            if (std::memcmp(c, "fmt ", 4) == 0) {
                uint8_t f2[16];
                if (size < 16 || std::fread(f2, 1, 16, file_.get()) != 16) {
                    return false;
                }
                format_ = rd16(f2);
                channels = rd16(f2 + 2);
                rate = rd32(f2 + 4);
                blockAlign_ = rd16(f2 + 12);
                std::fseek(file_.get(), static_cast<long>((size - 16 + 1) & ~1u),
                           SEEK_CUR);
                haveFmt = true;
            } else if (std::memcmp(c, "data", 4) == 0) {
                dataStart_ = std::ftell(file_.get());
                dataSize_ = size;
                break;
            } else {
                std::fseek(file_.get(), static_cast<long>((size + 1) & ~1u),
                           SEEK_CUR);
            }
        }
        if (!haveFmt || channels < 1 || channels > 2 || rate == 0) {
            return false;
        }
        if (format_ == 0x11) {
            if (blockAlign_ <= 4 * channels) return false;
            block_.resize(blockAlign_);
            frames_.resize(framesInBlock(blockAlign_) * channels);
        } else if (format_ != 1) {
            RW_ERROR("WAV format " << format_ << " not supported");
            return false;
        }
        return rewind();
    }

    size_t read(int16_t* out, size_t frames) override {
        if (format_ == 1) {
            size_t want = std::min<size_t>(frames * channels * 2, left_);
            size_t got = std::fread(out, 1, want, file_.get());
            left_ -= got;
            return got / (channels * 2);
        }
        size_t done = 0;
        while (done < frames) {
            if (have_ == used_ && !decodeBlock()) break;
            size_t n = std::min(frames - done, have_ - used_);
            std::memcpy(out + done * channels, frames_.data() + used_ * channels,
                        n * channels * sizeof(int16_t));
            used_ += n;
            done += n;
        }
        return done;
    }

    bool rewind() override {
        left_ = dataSize_;
        have_ = used_ = 0;
        return std::fseek(file_.get(), dataStart_, SEEK_SET) == 0;
    }

private:
    size_t framesInBlock(size_t bytes) const {
        return (bytes - 4 * channels) * 2 / channels + 1;
    }

    bool decodeBlock() {
        size_t want = std::min<size_t>(blockAlign_, left_);
        if (want <= 4 * channels) return false;
        size_t got = std::fread(block_.data(), 1, want, file_.get());
        left_ -= got;
        if (got <= 4 * channels) return false;
        // Whole 4-byte words per channel only.
        size_t body = (got - 4 * channels) / (4 * channels) * (4 * channels);
        have_ = framesInBlock(body + 4 * channels);
        used_ = 0;

        ImaChannel ch[2];
        const uint8_t* p = block_.data();
        for (uint32_t c = 0; c < channels; ++c, p += 4) {
            ch[c].predictor = static_cast<int16_t>(rd16(p));
            ch[c].index = std::min<int>(p[2], 88);
            frames_[c] = static_cast<int16_t>(ch[c].predictor);
        }
        // Per channel 4 bytes (8 samples), channels interleaved word by word.
        size_t frame = 1;
        for (size_t off = 0; off < body; off += 4 * channels, frame += 8) {
            for (uint32_t c = 0; c < channels; ++c) {
                const uint8_t* w = p + off + 4 * c;
                for (int i = 0; i < 4; ++i) {
                    frames_[(frame + 2 * i) * channels + c] =
                        ch[c].next(w[i] & 0x0f);
                    frames_[(frame + 2 * i + 1) * channels + c] =
                        ch[c].next(w[i] >> 4);
                }
            }
        }
        return true;
    }

    FilePtr file_;
    uint16_t format_ = 0;
    uint16_t blockAlign_ = 0;
    long dataStart_ = 0;
    size_t dataSize_ = 0;
    size_t left_ = 0;
    std::vector<uint8_t> block_;
    std::vector<int16_t> frames_;
    size_t have_ = 0;
    size_t used_ = 0;
};

class Mp3Decoder final : public Decoder {
public:
    bool open(FilePtr f) {
        file_ = std::move(f);
        if (!rewind()) return false;
        // The first frame gives channels and rate.
        if (!decodeFrame()) return false;
        return true;
    }

    size_t read(int16_t* out, size_t frames) override {
        size_t done = 0;
        while (done < frames) {
            if (have_ == used_ && !decodeFrame()) break;
            size_t n = std::min(frames - done, have_ - used_);
            std::memcpy(out + done * channels, pcm_ + used_ * channels,
                        n * channels * sizeof(int16_t));
            used_ += n;
            done += n;
        }
        return done;
    }

    bool rewind() override {
        mp3dec_init(&dec_);
        inLen_ = 0;
        eof_ = false;
        have_ = used_ = 0;
        return std::fseek(file_.get(), 0, SEEK_SET) == 0;
    }

private:
    bool decodeFrame() {
        for (;;) {
            if (!eof_ && inLen_ < kIn) {
                size_t got = std::fread(in_ + inLen_, 1, kIn - inLen_,
                                        file_.get());
                if (got == 0) eof_ = true;
                inLen_ += got;
            }
            if (inLen_ == 0) return false;
            mp3dec_frame_info_t info;
            int samples = mp3dec_decode_frame(&dec_, &work_, in_, static_cast<int>(inLen_),
                                              pcm_, &info);
            size_t consumed = static_cast<size_t>(info.frame_bytes);
            if (consumed == 0) {
                if (eof_) return false;
                // Not enough data for a frame: read more.
                if (inLen_ == kIn) inLen_ = 0;
                continue;
            }
            std::memmove(in_, in_ + consumed, inLen_ - consumed);
            inLen_ -= consumed;
            if (samples > 0) {
                if (info.channels != static_cast<int>(channels) && have_ == 0 &&
                    used_ == 0) {
                    channels = static_cast<uint32_t>(info.channels);
                }
                rate = static_cast<uint32_t>(info.hz);
                if (info.channels == 2 && channels == 1) {
                    for (int i = 0; i < samples; ++i) {
                        pcm_[i] = static_cast<int16_t>(
                            (pcm_[2 * i] + pcm_[2 * i + 1]) / 2);
                    }
                } else if (info.channels == 1 && channels == 2) {
                    for (int i = samples - 1; i >= 0; --i) {
                        pcm_[2 * i] = pcm_[2 * i + 1] = pcm_[i];
                    }
                }
                have_ = static_cast<size_t>(samples);
                used_ = 0;
                return true;
            }
        }
    }

    static constexpr size_t kIn = 16 * 1024;
    FilePtr file_;
    mp3dec_t dec_{};
    mp3dec_scratch_t work_;  // 16 KB: too large for the audio task's stack
    uint8_t in_[kIn];
    size_t inLen_ = 0;
    bool eof_ = false;
    mp3d_sample_t pcm_[MINIMP3_MAX_SAMPLES_PER_FRAME];
    size_t have_ = 0;
    size_t used_ = 0;
};

// ---------------------------------------------------------------- mixer

std::mutex gLock;
std::vector<Voice*> gVoices;
uint32_t gRate = 44100;
glm::vec3 gListener{0.f};
glm::vec3 gRight{0.f, -1.f, 0.f};

void restart(Voice* v) {
    v->bufFrames = 0;
    v->pos = 0;
    v->played = 0;
    if (v->decoder) v->decoder->rewind();
}

/// Makes frames idx and idx + 1 available; false at the end.
bool refill(Voice* v) {
    Decoder& d = *v->decoder;
    size_t idx = v->pos >> 16;
    size_t keep = idx < v->bufFrames ? v->bufFrames - idx : 0;
    std::memmove(v->buf, v->buf + idx * d.channels,
                 keep * d.channels * sizeof(int16_t));
    v->pos &= 0xffff;
    v->bufFrames = keep;
    while (v->bufFrames < 2) {
        size_t got = d.read(v->buf + v->bufFrames * d.channels,
                            Voice::kBufFrames - v->bufFrames);
        if (got == 0) {
            if (!v->looping || !d.rewind()) return false;
            got = d.read(v->buf + v->bufFrames * d.channels,
                         Voice::kBufFrames - v->bufFrames);
            if (got == 0) return false;
        }
        v->bufFrames += got;
    }
    return true;
}

void mixVoice(Voice* v, int32_t* acc, size_t frames) {
    Decoder& d = *v->decoder;
    float g = v->gain;
    float gl = g, gr = g;
    if (v->positional) {
        glm::vec3 rel = v->position - gListener;
        float dist = glm::length(rel);
        if (v->maxDistance > 1.f) {
            float dc = std::clamp(dist, 1.f, v->maxDistance);
            g *= 1.f - (dc - 1.f) / (v->maxDistance - 1.f);
        }
        float x = dist > 0.001f ? glm::dot(rel / dist, gRight) : 0.f;
        gl = g * std::min(1.f, 1.f - x);
        gr = g * std::min(1.f, 1.f + x);
    }
    int32_t il = static_cast<int32_t>(gl * 256.f);
    int32_t ir = static_cast<int32_t>(gr * 256.f);
    uint32_t step = static_cast<uint32_t>(
        static_cast<double>(d.rate) * v->pitch / gRate * 65536.0);
    if (step == 0) step = 1;

    for (size_t i = 0; i < frames; ++i) {
        size_t idx = v->pos >> 16;
        if (idx + 1 >= v->bufFrames) {
            if (!refill(v)) {
                v->state = VoiceState::Stopped;
                return;
            }
            idx = v->pos >> 16;
        }
        // 15-bit fraction: (b - a) * f stays inside int32.
        int32_t f = static_cast<int32_t>((v->pos & 0xffff) >> 1);
        const int16_t* a = v->buf + idx * d.channels;
        const int16_t* b = a + d.channels;
        int32_t l = a[0] + (((b[0] - a[0]) * f) >> 15);
        int32_t r = l;
        if (d.channels == 2) r = a[1] + (((b[1] - a[1]) * f) >> 15);
        acc[2 * i] += (l * il) >> 8;
        acc[2 * i + 1] += (r * ir) >> 8;
        v->pos += step;
    }
}

}  // namespace

std::unique_ptr<Decoder> openFile(const std::filesystem::path& path) {
    FilePtr f(std::fopen(path.string().c_str(), "rb"));
    if (!f) {
        RW_ERROR("Cannot open audio file " << path.string());
        return nullptr;
    }
    uint8_t magic[4] = {};
    std::fread(magic, 1, 4, f.get());
    std::fseek(f.get(), 0, SEEK_SET);
    if (std::memcmp(magic, "RIFF", 4) == 0) {
        auto d = std::make_unique<WavDecoder>();
        if (d->open(std::move(f))) return d;
    } else {
        auto d = std::make_unique<Mp3Decoder>();
        if (d->open(std::move(f))) return d;
    }
    RW_ERROR("Cannot decode audio file " << path.string());
    return nullptr;
}

std::unique_ptr<Decoder> openMemory(const std::vector<int16_t>& pcm,
                                    uint32_t channels, uint32_t rate) {
    return std::make_unique<MemoryDecoder>(pcm, channels, rate);
}

std::mutex& lock() {
    return gLock;
}

void attach(Voice* v) {
    gVoices.push_back(v);
}

void detach(Voice* v) {
    gVoices.erase(std::remove(gVoices.begin(), gVoices.end(), v),
                  gVoices.end());
}

void play(Voice* v) {
    if (v->state != VoiceState::Paused) restart(v);
    v->state = VoiceState::Playing;
}

void setListener(const glm::vec3& position, const glm::vec3& at,
                 const glm::vec3& up) {
    std::lock_guard<std::mutex> l(gLock);
    gListener = position;
    glm::vec3 r = glm::cross(at, up);
    float len = glm::length(r);
    if (len > 0.001f) gRight = r / len;
}

void setOutputRate(uint32_t rate) {
    std::lock_guard<std::mutex> l(gLock);
    gRate = rate ? rate : 44100;
}

uint32_t outputRate() {
    return gRate;
}

void mix(int16_t* out, size_t frames) {
    static std::vector<int32_t> acc;
    std::lock_guard<std::mutex> l(gLock);
    acc.assign(frames * 2, 0);
    for (Voice* v : gVoices) {
        if (v->state == VoiceState::Playing && v->decoder) {
            mixVoice(v, acc.data(), frames);
            v->played += frames;
        }
    }
    for (size_t i = 0; i < frames * 2; ++i) {
        out[i] = static_cast<int16_t>(std::clamp<int32_t>(acc[i], -32768, 32767));
    }
}

}  // namespace softaudio

// ------------------------------------------------- SoundSource, SoundBuffer

void SoundSource::loadFromFile(const std::filesystem::path& filePath,
                               bool streaming) {
    RW_UNUSED(streaming);  // files always stream
    path = filePath;
    positional = false;
    if (auto d = softaudio::openFile(path)) {
        channels = d->channels;
        sampleRate = d->rate;
        valid = true;
    }
}

void SoundSource::loadSfx(LoaderSDT& sdt, size_t index, bool asWave,
                          bool streaming) {
    RW_UNUSED(asWave);
    RW_UNUSED(streaming);
    auto raw = sdt.loadToMemory(index, false);
    if (!raw) return;
    data.resize(sdt.assetInfo.size / sizeof(int16_t));
    std::memcpy(data.data(), raw.get(), data.size() * sizeof(int16_t));
    channels = 1;
    sampleRate = sdt.assetInfo.sampleRate;
    positional = true;
    valid = true;
}

std::unique_ptr<softaudio::Decoder> SoundSource::openDecoder() const {
    if (!valid) return nullptr;
    if (!data.empty()) {
        return softaudio::openMemory(data, channels, sampleRate);
    }
    return softaudio::openFile(path);
}

SoundBuffer::SoundBuffer() {
    std::lock_guard<std::mutex> l(softaudio::lock());
    softaudio::attach(&voice);
}

SoundBuffer::~SoundBuffer() {
    std::lock_guard<std::mutex> l(softaudio::lock());
    softaudio::detach(&voice);
}

bool SoundBuffer::bufferData(SoundSource& soundSource) {
    auto d = soundSource.openDecoder();
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.decoder = std::move(d);
    voice.positional = soundSource.positional;
    voice.state = softaudio::VoiceState::Initial;
    voice.bufFrames = 0;
    voice.pos = 0;
    return voice.decoder != nullptr;
}

bool SoundBuffer::isPlaying() const {
    std::lock_guard<std::mutex> l(softaudio::lock());
    return voice.state == softaudio::VoiceState::Playing;
}

float SoundBuffer::playedTime() const {
    std::lock_guard<std::mutex> l(softaudio::lock());
    if (voice.state != softaudio::VoiceState::Playing) return -1.f;
    return float(double(voice.played) / softaudio::outputRate());
}

bool SoundBuffer::isPaused() const {
    std::lock_guard<std::mutex> l(softaudio::lock());
    return voice.state == softaudio::VoiceState::Paused;
}

bool SoundBuffer::isStopped() const {
    std::lock_guard<std::mutex> l(softaudio::lock());
    return voice.state == softaudio::VoiceState::Stopped;
}

void SoundBuffer::play() {
    state = State::Playing;
    std::lock_guard<std::mutex> l(softaudio::lock());
    softaudio::play(&voice);
}

void SoundBuffer::pause() {
    state = State::Stopped;
    std::lock_guard<std::mutex> l(softaudio::lock());
    if (voice.state == softaudio::VoiceState::Playing) {
        voice.state = softaudio::VoiceState::Paused;
    }
}

void SoundBuffer::stop() {
    state = State::Stopped;
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.state = softaudio::VoiceState::Stopped;
}

void SoundBuffer::setPosition(const glm::vec3& position) {
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.position = position;
}

void SoundBuffer::setLooping(bool looping) {
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.looping = looping;
}

void SoundBuffer::setPitch(float pitch) {
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.pitch = pitch;
}

void SoundBuffer::setGain(float gain) {
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.gain = gain;
}

void SoundBuffer::setMaxDistance(float maxDist) {
    std::lock_guard<std::mutex> l(softaudio::lock());
    voice.maxDistance = maxDist;
}
