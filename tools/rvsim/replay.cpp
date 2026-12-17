// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Draws one captured frame with the engine's rasteriser, in rvsim or on the
// PC. The same program for both: only start-up and output differ.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include "render/SoftRasterizer.hpp"

#ifdef __riscv
extern "C" {
extern char _end[];
static char* gTop;
static uint32_t call(uint32_t number, uint32_t value) {
    register uint32_t a0 __asm__("a0") = value;
    register uint32_t a7 __asm__("a7") = number;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return a0;
}
void* malloc(size_t n) {  // never freed
    if (!gTop) gTop = _end;
    uintptr_t p = (uintptr_t(gTop) + 127) & ~uintptr_t(127);
    gTop = reinterpret_cast<char*>(p + n);
    return reinterpret_cast<void*>(p);
}
void free(void*) {}
void abort() { call(2, uint32_t("abort")); call(0, 0); for (;;) {} }
void replay(const uint32_t* in, uint32_t size);
__attribute__((naked, section(".text.start"))) void _start() {
    __asm__(".option push\n.option norelax\nla gp, __global_pointer$\n.option pop\nj replay");
}
}
void* operator new(size_t n) { return malloc(n); }
void* operator new[](size_t n) { return malloc(n); }
void* operator new(size_t n, std::align_val_t) { return malloc(n); }
void* operator new[](size_t n, std::align_val_t) { return malloc(n); }
void operator delete(void*) noexcept {}
void operator delete[](void*) noexcept {}
void operator delete(void*, size_t) noexcept {}
void operator delete[](void*, size_t) noexcept {}
void operator delete(void*, std::align_val_t) noexcept {}
void operator delete[](void*, std::align_val_t) noexcept {}
void operator delete(void*, size_t, std::align_val_t) noexcept {}
void operator delete[](void*, size_t, std::align_val_t) noexcept {}
namespace std {
void __throw_length_error(const char*) { abort(); }
void __throw_bad_alloc() { abort(); }
void __throw_bad_array_new_length() { abort(); }
namespace chrono { inline namespace _V2 { steady_clock::time_point steady_clock::now() noexcept { return {}; } } }
}
static void number(int v) { call(1, uint32_t(v)); }
static void count(bool on) { call(on ? 3 : 4, 0); }
static void leave() { call(0, 0); }
#else
static void number(int v) { std::printf("%d\n", v); }
static void count(bool) {}
static void leave() {}
#endif

extern "C" void replay(const uint32_t* in, uint32_t) {
    const int w = int(*in++), h = int(*in++);
    std::vector<uint16_t> sky(size_t(h), 0);
    for (int y = 0; y < h; ++y) sky[size_t(y)] = uint16_t(*in++);
    auto& r = *new soft::Rasterizer(w, h);
    r.clearRows(sky.data());
    std::vector<soft::Texture> textures;
    std::vector<soft::Batch*> batches;
    for (;;) {
        const uint32_t kind = *in++;
        if (kind == 0) break;
        if (kind == 1) {
            soft::Texture t;
            t.width = int(*in++), t.height = int(*in++);
            const uint32_t n = uint32_t(t.width * t.height), colours = *in++;
            if (colours) {
                t.palette = in, in += colours, t.colours = int(colours);
                t.indices = reinterpret_cast<const uint8_t*>(in), in += (n + 3) / 4;
            } else {
                t.texels = in, in += n;
            }
            textures.push_back(t);
        } else if (kind == 2) {
            auto* batch = new soft::Batch(w, h);
            const uint32_t states = *in++, triangles = *in++;
            const uint32_t* const st = in;
            in += states * 5;
            uint32_t current = ~0u;
            std::vector<std::pair<soft::Vertex, uint16_t>> recent;
            for (uint32_t i = 0; i < triangles; ++i) {
                soft::Vertex v[3];
                std::memcpy(v, in, sizeof(v));
                in += sizeof(v) / 4;
                const uint32_t s = *in++;
                if (s != current) {
                    current = s;
                    const uint32_t* q = st + s * 5;
                    soft::State state;
                    if (q[0] != ~0u) state.texture = &textures[q[0]];
                    state.blend = soft::Blend(q[1] & 15);
                    state.depthTest = q[1] >> 4 & 1, state.depthWrite = q[1] >> 5 & 1;
                    state.alphaOnly = q[1] >> 6 & 1;
                    std::memcpy(&state.fogR, q + 2, 12);
                    batch->setState(state);
                }
                // The game's triangles share their vertices.
                uint16_t index[3];
                for (int k = 0; k < 3; ++k) {
                    int j = int(recent.size()) - 1;
                    const int first = std::max(0, j - 63);
                    while (j >= first && std::memcmp(&recent[size_t(j)].first, &v[k], sizeof(v[k]))) --j;
                    if (j >= first) {
                        index[k] = recent[size_t(j)].second;
                    } else {
                        index[k] = batch->vertex(v[k]);
                        recent.emplace_back(v[k], index[k]);
                    }
                }
                batch->add(index[0], index[1], index[2]);
            }
            batches.push_back(batch);
        } else {
            count(true);
            r.draw(batches.data(), batches.size());
            count(false);
            batches.clear();
        }
    }
    const uint16_t* picture = r.colour();
    uint32_t hash = 2166136261u;
    for (int i = 0; i < w * h; ++i) hash = (hash ^ picture[i]) * 16777619u;
    number(int(hash));
    number(int(r.stats.pixels));
    number(int(r.stats.triangles));
#ifndef __riscv
    if (FILE* f = std::fopen("replay.ppm", "wb")) {
        std::fprintf(f, "P6 %d %d 255\n", w, h);
        for (int i = 0; i < w * h; ++i) {
            const unsigned p = picture[i];
            const unsigned char c[3] = {uint8_t(p >> 11 << 3), uint8_t((p >> 5 & 63) << 2), uint8_t((p & 31) << 3)};
            std::fwrite(c, 1, 3, f);
        }
        std::fclose(f);
    }
#endif
    leave();
}

#ifndef __riscv
int main(int, char** argv) {
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) return 1;
    std::fseek(f, 0, SEEK_END);
    std::vector<uint32_t> data(size_t(std::ftell(f)) / 4);
    std::rewind(f);
    if (std::fread(data.data(), 4, data.size(), f) != data.size()) return 1;
    replay(data.data(), uint32_t(data.size() * 4));
}
#endif
