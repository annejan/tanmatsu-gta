// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Runs one bare-metal RV32IMAFC program and counts: instructions per function,
// and the cache lines that the ESP32-P4's caches would fetch (L1 data 64 KB in
// 2 ways of 64-byte lines, L2 256 KB in 8 ways of 64-byte lines). It answers
// "is this loop shorter on the badge?" on the PC, with the badge's compiler.
// The tests for correct results are the program's own.
//
// Usage: rvsim program.elf [input file, mapped at 0x20000000]
// The program ends with ecall; a7 = 1 writes a0 as a number first, a7 = 2 the
// string at a0, a7 = 3 starts the counts, a7 = 4 stops them, a7 = 0 ends.
#include <elf.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_BASE 0x10000000u
#define RAM_SIZE 0x04000000u
#define IN_BASE 0x20000000u

static uint8_t *ram, *in;
static uint32_t in_size;
static uint32_t x[33];
static union { uint32_t u; float f; } f[32];
static uint64_t count, mem_reads, mem_writes, l1_miss, l2_miss, fdivs, branches_taken;
static uint32_t* hist;  // one counter per half-word of RAM
static uint32_t* hist_miss;
static int counting;

typedef struct { uint32_t tag[8]; uint32_t age[8]; } Set;
static Set l1[512], l2[512];
static uint32_t tick;
static int touch(Set* sets, unsigned nsets, unsigned ways, uint32_t line) {
    Set* s = &sets[line % nsets];
    unsigned old = 0;
    for (unsigned w = 0; w < ways; ++w) {
        if (s->tag[w] == line + 1) { s->age[w] = ++tick; return 1; }
        if (s->age[w] < s->age[old]) old = w;
    }
    s->tag[old] = line + 1; s->age[old] = ++tick;
    return 0;
}
static uint32_t pc;
static void* at(uint32_t a, unsigned n, int write) {
    if (counting) {
        if (write) ++mem_writes; else ++mem_reads;
        if (!touch(l1, 512, 2, a >> 6)) {
            ++l1_miss;
            if (!touch(l2, 512, 8, a >> 6)) { ++l2_miss; ++hist_miss[(pc - RAM_BASE) >> 1]; }
        }
    }
    if (a - RAM_BASE <= RAM_SIZE - n) return ram + (a - RAM_BASE);
    if (a - IN_BASE < in_size) return in + (a - IN_BASE);
    fprintf(stderr, "bad address %08x at pc %08x\n", a, pc); exit(2);
}
static uint32_t ld(uint32_t a, int fn) {
    switch (fn) {
        case 0: return (uint32_t)(int32_t) * (int8_t*)at(a, 1, 0);
        case 1: { int16_t v; memcpy(&v, at(a, 2, 0), 2); return (uint32_t)(int32_t)v; }
        case 2: { uint32_t v; memcpy(&v, at(a, 4, 0), 4); return v; }
        case 4: return *(uint8_t*)at(a, 1, 0);
        case 5: { uint16_t v; memcpy(&v, at(a, 2, 0), 2); return v; }
    }
    fprintf(stderr, "bad load at %08x\n", pc); exit(2);
}
static void st(uint32_t a, uint32_t v, int fn) { memcpy(at(a, 1u << fn, 1), &v, 1u << fn); }
static int32_t sx(uint32_t v, int bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
#define B(i, h, l) (((i) >> (l)) & ((1u << ((h) - (l) + 1)) - 1))
static void bad(uint32_t i) { fprintf(stderr, "bad instruction %08x at %08x\n", i, pc); exit(2); }

static uint32_t alu(uint32_t a, uint32_t b, int fn, int alt) {
    switch (fn) {
        case 0: return alt ? a - b : a + b;
        case 1: return a << (b & 31);
        case 2: return (int32_t)a < (int32_t)b;
        case 3: return a < b;
        case 4: return a ^ b;
        case 5: return alt ? (uint32_t)((int32_t)a >> (b & 31)) : a >> (b & 31);
        case 6: return a | b;
        default: return a & b;
    }
}
static uint32_t muldiv(uint32_t a, uint32_t b, int fn) {
    const int32_t sa = (int32_t)a, sb = (int32_t)b;
    switch (fn) {
        case 0: return a * b;
        case 1: return (uint32_t)(((int64_t)sa * sb) >> 32);
        case 2: return (uint32_t)(((int64_t)sa * (uint64_t)b) >> 32);
        case 3: return (uint32_t)(((uint64_t)a * b) >> 32);
        case 4: return b == 0 ? ~0u : (a == 0x80000000u && b == ~0u) ? a : (uint32_t)(sa / sb);
        case 5: return b == 0 ? ~0u : a / b;
        case 6: return b == 0 ? a : (a == 0x80000000u && b == ~0u) ? 0 : (uint32_t)(sa % sb);
        default: return b == 0 ? a : a % b;
    }
}
static int branch(uint32_t a, uint32_t b, int fn) {
    switch (fn) {
        case 0: return a == b;
        case 1: return a != b;
        case 4: return (int32_t)a < (int32_t)b;
        case 5: return (int32_t)a >= (int32_t)b;
        case 6: return a < b;
        default: return a >= b;
    }
}
static uint32_t toint(float v, int rm, int uns) {
    double d = v;
    if (isnan(v)) return uns ? ~0u : 0x7fffffffu;
    d = rm == 1 ? trunc(d) : rm == 2 ? floor(d) : rm == 3 ? ceil(d) : rm == 4 ? round(d) : nearbyint(d);
    if (uns) return d <= 0 ? 0 : d >= 4294967295.0 ? ~0u : (uint32_t)d;
    return d <= -2147483648.0 ? 0x80000000u : d >= 2147483647.0 ? 0x7fffffffu : (uint32_t)(int32_t)d;
}
static void fop(uint32_t i) {
    const int rd = B(i, 11, 7), r1 = B(i, 19, 15), r2 = B(i, 24, 20), rm = B(i, 14, 12);
    const float a = f[r1].f, b = f[r2].f;
    switch (B(i, 31, 25)) {
        case 0x00: f[rd].f = a + b; return;
        case 0x04: f[rd].f = a - b; return;
        case 0x08: f[rd].f = a * b; return;
        case 0x0c: f[rd].f = a / b; fdivs += counting; return;
        case 0x2c: f[rd].f = sqrtf(a); fdivs += counting; return;
        case 0x10: {
            const uint32_t s = f[r2].u & 0x80000000u, v = f[r1].u;
            f[rd].u = rm == 0 ? ((v & 0x7fffffffu) | s)
                    : rm == 1 ? ((v & 0x7fffffffu) | (s ^ 0x80000000u)) : (v ^ s);
            return;
        }
        case 0x14: f[rd].f = isnan(a) ? b : isnan(b) ? a : rm ? (a > b ? a : b) : (a < b ? a : b); return;
        case 0x50: x[rd ? rd : 32] = rm == 2 ? a == b : rm == 1 ? a < b : a <= b; return;
        case 0x60: x[rd ? rd : 32] = toint(a, rm, r2); return;
        case 0x68: f[rd].f = r2 ? (float)x[r1] : (float)(int32_t)x[r1]; return;
        case 0x70:
            if (rm) bad(i);
            x[rd ? rd : 32] = f[r1].u; return;
        case 0x78: f[rd].u = x[r1]; return;
    }
    bad(i);
}

static void report(void) {
    printf("instructions %llu loads %llu stores %llu L1 misses %llu L2 misses %llu fdiv %llu taken %llu\n",
           (unsigned long long)count, (unsigned long long)mem_reads, (unsigned long long)mem_writes,
           (unsigned long long)l1_miss, (unsigned long long)l2_miss, (unsigned long long)fdivs,
           (unsigned long long)branches_taken);
}

int main(int argc, char** argv) {
    ram = calloc(1, RAM_SIZE);
    hist = calloc(RAM_SIZE / 2, 4);
    hist_miss = calloc(RAM_SIZE / 2, 4);
    FILE* e = fopen(argv[1], "rb");
    if (!e || !ram || !hist) return 1;
    fseek(e, 0, SEEK_END); long n = ftell(e); rewind(e);
    uint8_t* elf = malloc(n); if (fread(elf, 1, n, e) != (size_t)n) return 1;
    Elf32_Ehdr* h = (Elf32_Ehdr*)elf;
    for (int k = 0; k < h->e_phnum; ++k) {
        Elf32_Phdr* p = (Elf32_Phdr*)(elf + h->e_phoff) + k;
        if (p->p_type == PT_LOAD && p->p_memsz)
            memcpy(ram + (p->p_vaddr - RAM_BASE), elf + p->p_offset, p->p_filesz);
    }
    if (argc > 2) {
        FILE* g = fopen(argv[2], "rb"); if (!g) return 1;
        fseek(g, 0, SEEK_END); in_size = ftell(g); rewind(g);
        in = malloc(in_size); if (fread(in, 1, in_size, g) != in_size) return 1;
    }
    pc = h->e_entry;
    x[2] = RAM_BASE + RAM_SIZE - 16; x[10] = IN_BASE; x[11] = in_size;
    for (;;) {
        uint32_t i; memcpy(&i, ram + (pc - RAM_BASE), 4);
        uint32_t next = pc + 4;
        if (counting) { ++count; ++hist[(pc - RAM_BASE) >> 1]; }
        x[0] = 0;
        if ((i & 3) != 3) {  // compressed
            i &= 0xffff; next = pc + 2;
            const int rd = B(i, 11, 7), r2 = B(i, 6, 2), c1 = 8 + B(i, 9, 7), c2 = 8 + B(i, 4, 2), fn = B(i, 15, 13);
            const int32_t imm6 = sx(B(i, 12, 12) << 5 | B(i, 6, 2), 6);
            const uint32_t lwoff = B(i, 12, 10) << 3 | B(i, 6, 6) << 2 | B(i, 5, 5) << 6;
            const int32_t joff = sx(B(i, 12, 12) << 11 | B(i, 11, 11) << 4 | B(i, 10, 9) << 8 | B(i, 8, 8) << 10 |
                                    B(i, 7, 7) << 6 | B(i, 6, 6) << 7 | B(i, 5, 3) << 1 | B(i, 2, 2) << 5, 12);
            const int32_t boff = sx(B(i, 12, 12) << 8 | B(i, 11, 10) << 3 | B(i, 6, 5) << 6 | B(i, 4, 3) << 1 | B(i, 2, 2) << 5, 9);
            switch ((i & 3) << 3 | fn) {
                case 0: x[c2] = x[2] + (B(i, 12, 11) << 4 | B(i, 10, 7) << 6 | B(i, 6, 6) << 2 | B(i, 5, 5) << 3); if (!i) bad(i); break;
                case 2: x[c2] = ld(x[c1] + lwoff, 2); break;
                case 3: f[c2].u = ld(x[c1] + lwoff, 2); break;
                case 6: st(x[c1] + lwoff, x[c2], 2); break;
                case 7: st(x[c1] + lwoff, f[c2].u, 2); break;
                case 8: x[rd] += imm6; break;
                case 9: x[1] = next; next = pc + joff; branches_taken += counting; break;
                case 10: x[rd] = imm6; break;
                case 11:
                    if (rd == 2) x[2] += sx(B(i, 12, 12) << 9 | B(i, 6, 6) << 4 | B(i, 5, 5) << 6 | B(i, 4, 3) << 7 | B(i, 2, 2) << 5, 10);
                    else x[rd] = (uint32_t)imm6 << 12;
                    break;
                case 12:
                    switch (B(i, 11, 10)) {
                        case 0: x[c1] >>= imm6 & 31; break;
                        case 1: x[c1] = (uint32_t)((int32_t)x[c1] >> (imm6 & 31)); break;
                        case 2: x[c1] &= imm6; break;
                        default:
                            switch (B(i, 6, 5)) {
                                case 0: x[c1] -= x[c2]; break;
                                case 1: x[c1] ^= x[c2]; break;
                                case 2: x[c1] |= x[c2]; break;
                                default: x[c1] &= x[c2]; break;
                            }
                    }
                    break;
                case 13: next = pc + joff; branches_taken += counting; break;
                case 14: if (!x[c1]) { next = pc + boff; branches_taken += counting; } break;
                case 15: if (x[c1]) { next = pc + boff; branches_taken += counting; } break;
                case 16: x[rd] <<= imm6 & 31; break;
                case 18: x[rd] = ld(x[2] + (B(i, 12, 12) << 5 | B(i, 6, 4) << 2 | B(i, 3, 2) << 6), 2); break;
                case 19: f[rd].u = ld(x[2] + (B(i, 12, 12) << 5 | B(i, 6, 4) << 2 | B(i, 3, 2) << 6), 2); break;
                case 20:
                    if (!B(i, 12, 12)) { if (r2) x[rd] = x[r2]; else { next = x[rd] & ~1u; branches_taken += counting; } }
                    else if (r2) x[rd] += x[r2];
                    else { const uint32_t t = x[rd] & ~1u; x[1] = next; next = t; branches_taken += counting; }
                    break;
                case 22: st(x[2] + (B(i, 12, 9) << 2 | B(i, 8, 7) << 6), x[r2], 2); break;
                case 23: st(x[2] + (B(i, 12, 9) << 2 | B(i, 8, 7) << 6), f[r2].u, 2); break;
                default: bad(i);
            }
            pc = next;
            continue;
        }
        const int rd = B(i, 11, 7), r1 = B(i, 19, 15), r2 = B(i, 24, 20), fn = B(i, 14, 12);
        const int w = rd ? rd : 32;
        const int32_t iimm = (int32_t)i >> 20;
        const int32_t simm = sx(B(i, 31, 25) << 5 | rd, 12);
        switch (i & 0x7f) {
            case 0x37: x[w] = i & 0xfffff000u; break;
            case 0x17: x[w] = pc + (i & 0xfffff000u); break;
            case 0x6f: { const int32_t o = sx(B(i, 31, 31) << 20 | B(i, 30, 21) << 1 | B(i, 20, 20) << 11 | B(i, 19, 12) << 12, 21);
                x[w] = next; next = pc + o; branches_taken += counting; break; }
            case 0x67: { const uint32_t t = (x[r1] + iimm) & ~1u; x[w] = next; next = t; branches_taken += counting; break; }
            case 0x63: if (branch(x[r1], x[r2], fn)) {
                next = pc + sx(B(i, 31, 31) << 12 | B(i, 30, 25) << 5 | B(i, 11, 8) << 1 | B(i, 7, 7) << 11, 13); branches_taken += counting; } break;
            case 0x03: x[w] = ld(x[r1] + iimm, fn); break;
            case 0x23: st(x[r1] + simm, x[r2], fn); break;
            case 0x13: x[w] = alu(x[r1], iimm, fn, fn == 5 && B(i, 30, 30)); break;
            case 0x33: x[w] = B(i, 31, 25) == 1 ? muldiv(x[r1], x[r2], fn) : alu(x[r1], x[r2], fn, B(i, 30, 30)); break;
            case 0x0f: break;
            case 0x07: f[rd].u = ld(x[r1] + iimm, 2); break;
            case 0x27: st(x[r1] + simm, f[r2].u, 2); break;
            case 0x43: f[rd].f = fmaf(f[r1].f, f[r2].f, f[B(i, 31, 27)].f); break;
            case 0x47: f[rd].f = fmaf(f[r1].f, f[r2].f, -f[B(i, 31, 27)].f); break;
            case 0x4b: f[rd].f = fmaf(-f[r1].f, f[r2].f, f[B(i, 31, 27)].f); break;
            case 0x4f: f[rd].f = fmaf(-f[r1].f, f[r2].f, -f[B(i, 31, 27)].f); break;
            case 0x53: fop(i); break;
            case 0x2f: {  // atomics, one core
                const uint32_t a = x[r1], s = x[r2], op = B(i, 31, 27);
                if (op == 2) { x[w] = ld(a, 2); break; }
                if (op == 3) { st(a, s, 2); x[w] = 0; break; }
                const uint32_t o = ld(a, 2);
                st(a, op == 0 ? o + s : op == 1 ? s : op == 4 ? (o ^ s) : op == 8 ? (o | s) : op == 12 ? (o & s) : (bad(i), 0), 2);
                x[w] = o; break;
            }
            case 0x73:
                if (fn) { x[w] = 0; break; }  // CSRs
                switch (x[17]) {
                    case 1: printf("%d\n", (int32_t)x[10]); break;
                    case 2: printf("%s\n", (char*)at(x[10], 1, 0)); break;
                    case 3: counting = 1; break;
                    case 4: counting = 0; break;
                    default: {
                        report();
                        for (int k = 0; k < h->e_shnum; ++k) {
                            Elf32_Shdr* s = (Elf32_Shdr*)(elf + h->e_shoff) + k;
                            if (s->sh_type != SHT_SYMTAB) continue;
                            const char* str = (char*)elf + ((Elf32_Shdr*)(elf + h->e_shoff))[s->sh_link].sh_offset;
                            for (uint32_t q = 0; q < s->sh_size / sizeof(Elf32_Sym); ++q) {
                                Elf32_Sym* y = (Elf32_Sym*)(elf + s->sh_offset) + q;
                                if (ELF32_ST_TYPE(y->st_info) != STT_FUNC || !y->st_size) continue;
                                uint64_t t = 0, m = 0;
                                for (uint32_t a = y->st_value; a < y->st_value + y->st_size; a += 2)
                                    t += hist[(a - RAM_BASE) >> 1], m += hist_miss[(a - RAM_BASE) >> 1];
                                if (t) printf("F %10llu %8llu %s\n", (unsigned long long)t, (unsigned long long)m, str + y->st_name);
                            }
                        }
                        FILE* o = fopen("rvsim.hist", "w");
                        for (uint32_t a = 0; o && a < RAM_SIZE / 2; ++a)
                            if (hist[a]) fprintf(o, "%x %u %u\n", RAM_BASE + a * 2, hist[a], hist_miss[a]);
                        return 0;
                    }
                }
                break;
            default: bad(i);
        }
        pc = next;
    }
}
