# Tanmatsu GTA: notes

## Human's answers

- 2026-12-14: Start with GTA 3 on OpenRW (https://github.com/rwengine/openrw). GTA 1 and 2 come later.
- GTA 3 data: the user's own Steam install, `~/.local/share/Steam/steamapps/common/Grand Theft Auto 3`.
- GTA 1, London 1969, London 1961 and GTA 2: later, with data that the user supplies.
- Never commit game data.

## Decisions

- 2026-12-14: stay on OpenRW (human's choice). ngagesdk/gta3 (dca3, re3-based) runs the whole game on an N-Gage at 12-20 fps in a 6.2 MB heap, but its game code is re3 (no licence file, Take-Two lawsuit), so it cannot be published. Take no code from it or from re3/dca3; its docs only as a hint of what fits (traffic caps, small baked textures, island-only buildings, a collision cache).

- Engine for GTA 3: OpenRW, commit 5c5f266b (2025-06-18).
- Host build: `host/build.sh` builds Bullet 3.25 and glm 1.0.1 from source into `build/host-deps` (the system has no `libbullet-devel` or `glm-devel`), then OpenRW into `build/host`. `host/run.sh [-n|-t|-b benchmarks/staunton.txt]` runs it against the Steam data.
- Engine: `engine/openrw` is a submodule at upstream 5c5f266b, with our changes on its local branch `tanmatsu`. That branch is not pushed anywhere; `patches/` holds the same commits (`git format-patch 5c5f266b..tanmatsu`) and is the durable copy. Refresh it after every engine commit.
- Streaming is an engine change (rule 4 cannot hold for this port): keep each change a small commit that could go upstream.

## Host baseline (2026-12-14, OpenRW 5c5f266b, Steam data)

- Build: Bullet and glm from source, then `cmake -DBUILD_VIEWER=OFF -DBUILD_TESTS=OFF`. It compiled with no errors on GCC 16.2.1.
- `rwgame -n` (new game): data loaded in 990 ms, the mission script runs and spawns cars, and there was no crash in 45 s. Two errors: `Failed to load cutscene anim: cat` and `col1`.
- The human played the heaptrack run: walked around a bit, then quit from the game. It is playable on the host.
- `rwgame -t` (test location), heaptrack, 59 s: the heap peak is 138.5 MB. The GL driver accounts for only 2.7 MB; the engine itself uses 135.8 MB:

  | MB | Where |
  |---|---|
  | 44.5 | Bullet (`btAlignedAllocDefault`): collision for the whole map |
  | 29.8 | `GameData::loadModel` |
  | 27.2 | `GameData::loadTextureArchive` |
  | 17.7 | unattributed |
  | 6.2 | `GameWorld::placeItems` |
  | 4.3 | animation tables |
  | 3.4 | OpenAL |

- Cause: `RWGame::newGame` calls `GameWorld::placeItems`, which calls `createInstance` and then `loadModel` for every IPL instance. OpenRW loads the whole city up front and does not stream it. The PS2 game streamed by sector in 32 MB.

## GTA 3 go/no-go (2026-12-14): go, with fog and a short draw distance

Measured on the host. A chance exists; the plan is below.

Memory, from `tools/stream_estimate.py` (raw DFF and TXD sizes from `gta3.img` of
the instances whose IDE draw distance reaches a point; 40 random points):

| IDE distance x | median MB | max MB | instances | triangles, 360 degrees |
|---|---|---|---|---|
| 1.0 | 14.3 | 17.3 | 615 | 86 k |
| 0.5 | 7.9 | 11.6 | 259 | 31 k |
| 0.3 | 4.8 | 7.2 | 82 | 16 k |

Textures are about 3/4 of that. Kept as 8-bit paletted and at half size, they shrink
about 4 times.

Triangles a frame in the built-in Staunton benchmark (`rwgame -b benchmarks/staunton.txt`,
patch `host/openrw-render-stats.patch`, `RW_DRAWSCALE` multiplies OpenRW's 1.5x
factor):

| RW_DRAWSCALE | all tris p50 | world objects p50 | p90 | draws p50 |
|---|---|---|---|---|
| 1.0 | 55.5 k | 22.4 k | 29.5 k | 527 |
| 0.5 | 41.6 k | 8.5 k | 11.8 k | 170 |
| 0.3 | 34.6 k | 1.4 k | 2.8 k | 47 |

About 33 k of each frame is the GL water grid and the sky. A software renderer
draws those as a few large polygons and a gradient. The benchmark is a camera
flight: cars and peds come on top of these numbers.

For comparison, Carmageddon (tanmatsu-dethrace) draws about 870 triangles a frame
at 20 fps at 320x200 on the badge.

Target: RW_DRAWSCALE about 0.35 to 0.4 with fog, 320x240, low-LOD cars and peds:
2 to 5 k triangles a frame, 5 to 8 MB of map data.

OpenRW has an abstract `Renderer` (rwengine/src/render/OpenGLRenderer.hpp:75).
GL also leaks into GameRenderer, WaterRenderer, MapRenderer, DebugDraw and the
`gl/` buffer and texture types.

### Plan, all on the host first

1. Streamer: load models and TXDs near the player, reference-count them, unload
   them when far away. Create Bullet bodies only near the player. Goal: an engine
   heap under 24 MB in heaptrack while driving.
2. Compact data: 8-bit paletted textures at half size; no GL copies.
3. A software `Renderer` backend at 320x240, run on the host and compared with GL.
4. Audio without OpenAL and FFmpeg; Boost and SDL2 out of rwengine.
5. Then the badge: port-kit scaffold, first boot.

## Host builds

1. 2026-12-14 `b6e40292`: triangle and draw counters, RW_DRAWSCALE.
2. 2026-12-14 `37695e73`: one quantized BVH per collision model. Bullet 44.5 -> 27.6 MB.
3. 2026-12-14 `a7c12eab`: Streamer. Staunton benchmark at RW_DRAWSCALE=0.4: heap 132 -> 60 MB, same world triangles. Of the 60 MB, about 17 MB is host only (benchmark stat vectors 8.6, GL shaders 5.6, window 2.8). `-n` and `-t` run 50 s without a crash. Fixed on the way: Payphone and Garage found their objects by "has a clump"; `LODcommyland` loads no atomic and was reloaded on every scan.

Playtest 2026-12-14 (human, 5 min, new game, on foot and driving through Portland, RW_DRAWSCALE=0.4, build 3): no crash, no fall-through; "some pop-ins, as expected". Heap peak 272 MB, of which 204 MB is OpenRW decoding a whole radio-station WAV into memory (`SoundSource::decodeAndResampleFrames`). The badge streams audio from the card, so that does not count. Without it and the host-only GL, window and OpenAL parts: about 42 MB. Largest: textures 7.6, animations 7.5 (cutscene animations included), Bullet 5.1, COL 3.9, instances 3.8, models 2.9. Up to 448 of 8689 instances and 342 models resident.

4. 2026-12-14: packed animation keyframes (ped.ifp 4.4 -> 1.8 MB); Bullet pools 4096 -> 256 (Bullet 5.1 -> 1.2 MB).

5. 2026-12-14: software renderer for the world (`RW_SOFT=1`, 400x240 RGB565, float 1/w depth). Matches GL in the Staunton screenshots (geometry, textures, alpha test, shadow decals, sky); no water or particles yet. 367 fps on the host, one thread, untuned (float per pixel, a divide per pixel, RGBA8 textures). On the host it reaches the window as a texture drawn with the screen-space rectangle shader: a glBlitFramebuffer into GameRenderer's FBO wrote nothing, because that FBO also has a GL_R16F attachment.

6. 2026-12-14 `5025f09a`: water in the soft renderer (one quad per 32 m water tile within fog range, drawn first without depth, UV = world x,y / 5 like the GL shader; fogged, unlike GL). A draw scale below 1 now scales fogStart and fogEnd too (both renderers), so far buildings fade.
7. 2026-12-14 `e9d8ed95`: soft speed and textures. Opaque near to far: pixels written p50 150k -> 117k at 400x240 (2.8 -> 1.2 per screen pixel). Span loop (exact perspective every 16 px, 16.16 colour/fog, depth before texel): 2.86 -> 1.91 ms a frame on the host, p50; PSNR 35-38 dB vs per-pixel. Paletted textures kept as indices + palette trimmed to the highest index used: bit-exact. `RW_TEXHALF=1`: every other texel from 64x64 up. Texels at the test location: 14.3 MB RGBA -> 3.7 MB.
8. 2026-12-14 `0aaa365c`: compact soft meshes (int16 position and UV per mesh, colour, uint16 indices: 14 B a vertex, was 36 + 2 x 4 B an index). 5.8 -> 2.5 MB. PSNR 38-49 dB.

9. 2026-12-14: `RW_NO_GL` build (`host/build.sh nogl`, `build/host-nogl`): generated GL stubs (rwcore/gl/gen_gl_stub.py), no OpenGL linked, soft renderer always on, frame to the window through an SDL surface. Same Staunton frames. Test location, RW_TEXHALF=1, RW_DRAWSCALE=0.4: peak 45.1 MB = 18.6 host only + 24.4 engine. Engine: textures 4.0, COL 3.9, models 3.8, InstanceObjects 3.75, other 2.3, IFP 1.8, Bullet 1.2, IMG dir 1.1, IDE 0.9, render list 0.6, 400x240 raster 0.55, GXT 0.4. Next cuts: stream COL, compact InstanceObject.
10. 2026-12-15 `11c7ccfd`: `RW_SOFT_AUDIO` (on in `host/build.sh nogl`): no OpenAL, no FFmpeg. A mixer with one voice per SoundBuffer; decoders stream from the file (PCM and IMA ADPCM WAV, MP3 with minimp3). The Steam audio is IMA ADPCM WAV (radio, mission clips, City.wav), MP3 (cutscenes) and PCM in sfx.RAW, so the badge can play it from the card as it is: no re-encode. Against FFmpeg: IMA 67-72 dB PSNR, MP3 bit-exact but the last frame (26 ms) is lost. New game, 45 s: the BET cutscene MP3 then City.wav play (`RW_AUDIODUMP` copy: scratchpad audiotest/newgame-soft-mix.wav), 67 clipped samples. Heap: SoundManager 204 MB -> 0.42 MB. New game peak 49.2 MB with about 19 MB host only; ScriptMachine 4.4 and cutscene animations raise it over the test location.
11. 2026-12-15: `RW_NO_BOOST` (on in `host/build.sh nogl`): rwengine's two `boost::iequals` became a local helper; rwgame's argument parser and INI reader/writer are generated from RWConfig.inc. `host/build.sh nogl` now links no OpenGL, OpenAL, FFmpeg or Boost (ldd). `host/build.sh` configures every time, so a new option reaches an old build folder. Left for the badge: SDL2 (25 calls in rwgame), ImGui (frames built, never drawn), std::thread/async in the streamer-free paths (check), Bullet.
12. 2026-12-15: soft 2D (engine commit after 4a12fdf4): menus, subtitles, HUD rectangles and icons, fades, splash screens and the cutscene letterbox draw into the raster without GL (`SoftRenderer::quad2D`). Main menu and the intro cutscene checked with `RW_SHOTS` frames (scratchpad shots/, shots3/). The radar and map (MapRenderer) followed in the next engine commit: tiles by inverse mapping per pixel, disc as a multiply, blips as rotated quads; checked at the test location (scratchpad shots4/last.png). In a cutscene the streamer now follows the camera: the intro showed an empty grey city before.
13. 2026-12-16: chase paths windowed (256 keyframes a car; the 14 opening-chase files took 3.7 MB), collision shapes and BVH read from the COL file when a physics body needs them and freed with the last one (about 3 MB; bounds stay in memory). No-GL build, RW_TEXHALF=1, RW_DRAWSCALE=0.4, 60 s, heaptrack peak: new game 49.4 -> 42.7 MB, test location 40.7 -> 37.2 MB, Staunton benchmark 36.3 MB. About 19 MB of each is host only (window, GL driver, loader), so a new game needs about 23 to 24 MB: an estimate, not a badge measurement. Checks: keyframes of all 14 files and the shapes of all COL files the game loads are equal to a separate parser's; AddressSanitizer + UBSan on the benchmark, 200 s new game and 200 s test location: clean. They found an upstream bug: land is 128 in waterpro.dat, and getWaterIndexAt's callers read waterHeights[128]; fixed. Not tested: the opening chase played to its end, and the extra SD reads (a COL file opened per model, one file kept open).
Test location (`-t`, RW_DRAWSCALE=0.4, 60 s) after build 4: heap peak 49.3 MB. Of that, host only: GL shaders, window and other GL about 9 MB, OpenAL 3.4 MB. The 8.3 MB under loadTextureArchive is Mesa's CPU copy, allocated from inside TextureLoader (libgallium frames). Model geometry 5.4 MB (4.1 MB CPU arrays). Estimate for the badge, with 8-bit paletted textures and no GL: about 20 to 22 MB of heap. Not yet measured as such: that needs the software renderer.

Left in the heap after streaming (benchmark): textures 7.7 MB, Bullet 5.2 (4.2 of it btDefaultCollisionConfiguration pools), animations (loadIFP) 4.4, all COL data 3.9, 8689 InstanceObjects 3.75, OpenAL 3.4, models 2.6.

## Questions for the human

1. (2026-12-15) Game data on the SD card: please copy the contents of the
   Steam folder `~/.local/share/Steam/steamapps/common/Grand Theft Auto 3`
   (data, models, anim, audio, txd, text, ...; 1.3 GB, or skip `audio/` for
   now: 632 MB of it) to `/gta3` on the badge's SD card, with a card reader.
   Over badgelink it would take far longer than one 10-minute claim. The
   port writes its log to `/openrw` on the card. Until then the badge can
   only show the "Game data not found" screen.
   Done 2026-12-15: the human put the card in the PC's reader; the whole
   Steam folder without .exe/.dll (1230 MB, audio included) went to
   `/gta3` with rsync, about 7 minutes at 3 MB/s. `/openrw` made for the log.

2. 2026-12-15 00:50: AppFS is full. OpenRW needs 36 pages of 64K (2,317,744 bytes since ImGui left the badge build; 42 before); 3 are free. Installed: com.annejan.themehospital 1895K, com.annejan.halflife 1794K, com.annejan.doom 1350K, com.annejan.ponycamp2027 955K, com.annejan.opendune 908K, com.annejan.doom-dg 768K. Which app may go for the first boot? Nothing was deleted; the claim was released.

- 2026-12-15, broker: remove your own app from AppFS at every release (`badgelink/tools/badgelink.sh appfs delete com.annejan.openrw`, under the claim); never another session's app. Check appfs_list before a claim.

## Badge builds

1. 2026-12-15: first badge build. Scaffold from tanmatsu-dethrace (Makefile, sdkconfigs, main.c) with port-kit f4ace9c as a submodule; Bullet 3.25 and glm 1.0.1 as submodules in engine/; components/openrw compiles rwcore, rwengine and rwgame from engine/openrw (RW_NO_GL, RW_SOFT_AUDIO, RW_NO_BOOST) with SDL 2.26.1 headers (from tanmatsu-fallout) and port/sdl2_rw.cpp: window = tpk_display (three 400x240 pictures), keyboard events (Fallout's table and drain task), audio device = tpk_audio pulling softaudio::mix. Game task: 256 KB stack in PSRAM, `rwgame --noconfig --gamedata /sd/gta3 -w 800 -h 480 -n`, RW_DRAWSCALE 0.4, RW_TEXHALF 1. Image 2,692,672 bytes (42 of the 50 AppFS pages), so the partition table is tanmatsu-scummvm's single 3200K slot. Engine fixes for RISC-V newlib (int32_t is long): engine 4a12fdf4. Not run yet: needs the game data on the card (question 1).

- Build 2 (2026-12-15 00:53, 2,317,744 bytes, 36 pages): first boot. Boot loop: a panic right after "spi_flash: flash io: qio", then "Panic handler entered multiple times. Abort panic handling. Rebooting ...", about once a second; the panel stayed light blue (the badge's boot screen). badge_recover with the ELF got it to the launcher; the app was deleted at release. Cause, by reading (not proven): stale flash cache lines from the AppFS bootloader's first mapping (skill symptoms/1-black-screen.md, last row; tanmatsu-halflife dd04b68). The segment headers were at file offsets 0x18, 0x806a0, 0x80730, 0x8f018, 0x90018, which after the remap are our IROM code. Fix: main/entry.c, an IRAM entry point that invalidates 4 MB of the flash window before call_start_cpu0.

- Build 3 (2026-12-15 00:58, 2,317,776 bytes, entry rw_call_start_cpu0): worse. The console showed only "cpu_start: Pro cpu start user code" (at 525 and then 595 ms, so probably more than one boot), never the "cpu freq" line that comes right after it in init_show_cpu_freq. The panel was dark. badge_recover twice set the PC, but no launcher, console or BadgeLink came back. The broker was told at 01:05 and the claim was released; see the JTAG entry below for how the broker got it back. com.annejan.openrw was deleted at 01:14 under a short claim (AppFS 82 pages free after). Open: why the entry from tanmatsu-halflife hangs here (512 KB L2 cache? the PSRAM stack options?). The Half Life session was asked. Do not install again until this is understood.

- Build 4, ready, not run (2026-12-15 01:08, `make build CACHE=256`, build/tanmatsu-cache256, 2,316,464 bytes): the entry of build 3 with ESP-IDF's 256 KB L2 cache and without sdkconfigs/cache512 (so also no HEAP_PLACE_FUNCTION_INTO_FLASH, panic handler back in IRAM). This is tanmatsu-halflife's setup, which started 15 builds with the same entry (Half Life session, 01:07). Run it only while the human is awake: build 3 needed a cold start.
- Build 4, run 2026-12-15 morning, human present, game data on the card: black screen. Console after app_start: `I (525) cpu_start: Pro cpu start user code`, then nothing for 45 s; `cpu freq: ... Hz`, the next line of the same init function (init_show_cpu_freq, startup_funcs.c:54), never came. /sd/openrw stayed empty. badge_recover worked at once this time (cpu0 sent to bsp_device_restart_to_launcher in flash, launcher came up), so flash and its mapping worked at that moment: a hang or a lost console, not a wrecked core. App deleted (59 pages free), badge released.
  Ruled out on the host: the AppFS bootloader maps every page of both flash segments (appfsBlMapRegions maps ceil(len/64K) pages from mapAddr & ~0xFFFF; no segment of ours crosses an extra page); 36 pages is under appfsBlMmap's 50; the IRAM and DRAM segments are smaller than Amiga's; the entry is Half-Life's, byte for byte. The sdkconfig differs from Half-Life's only in C++ exceptions, -O2 instead of -Os, SPIRAM_MALLOC_ALWAYSINTERNAL 512, FATFS fast-seek buffer, pax options, audio rate.
  Next run: tools/jtag_dump.sh while it hangs (both cores' pc, ra, sp, mcause, mepc, mtval and stack, then resume), then badge_recover.
- Build 4, second run (2026-12-15 ~10:10, human present): GDB over p4jtag.sh while it hung. cpu0 in __libc_init_array -> static constructor of AnimGroup.cpp (kBuiltInAnimGroups, "woman_idlestance") -> operator new -> multi_heap_internal_lock of the PSRAM heap (0x48000000), spinning on a lock at 0x4ff1cc34 that held garbage. sp 0x4ff0f720. Cause: that static constructor's frame was 185,088 bytes (addi sp,-768 plus lui t0,0xfffd3; add sp,t0), and static constructors run on the 8 KB start-up stack (0x4ff3afc0-0x4ff3cfc0, ESP-IDF bootloader.memory.ld.in), so it wrote down over the heap and IRAM. Build 3's panic loop with sp 0x4feffc10 was the same frame. My earlier "no frame above 2 KB" scan only read addi sp; this one reads lui + add sp too.
- Build 5 (2026-12-15 10:20, CACHE=256, 2,287,072 bytes): engine 'Built-in anim groups as constant data'. The table is now const POD data in .rodata (no static constructor); getBuiltInAnimGroup builds the one group it needs. Host: test location plays, idle animation shown. Largest static-constructor frame now 96 bytes; largest frames overall rwgame_main 24 KB, btGjkEpaSolver2::Penetration 20 KB, GameWindow::create 16 KB, all in the game task (256 KB stack).
  Run 2026-12-15 10:25 (human present, after Half-Life's run): two starts, each back in the launcher within a second. Console: `I (521) cpu_start: Pro cpu start user code`, then the launcher's own boot; /sd/openrw empty, so it never reached the SD log. Our console lines after the first are lost in every run (the USB console drops output until the host reattaches), so they say nothing. The deepest stack a static constructor can reach is now under 4 KB (call-graph scan of the ELF), so this is a different cause. App deleted, badge released.
- Build 5d (debug, `make build CACHE=256 ENTRY_WAIT=6000`, same build folder): the entry waits 6 s after the cache invalidate, so OpenOCD can attach; with a debugger attached ESP-IDF halts on a panic instead of rebooting. tools/catch_reset.sh: run right after app_start; hardware breakpoints on esp_panic_handler, esp_restart_noos, abort; backtrace where it stops; then badge_recover. Rebuild without ENTRY_WAIT before any release.
  Run 2026-12-15 ~13:45 (human present; Half-Life removed its own AppFS cache copy to make room): GDB caught it at once. assert in esp_startup_start_app (freertos/app_startup.c:83): xTaskCreatePinnedToCore(main_task, 8 KB) failed, so internal RAM was full after the static constructors. tpk_crashlog then restarts into the app once, which fails the same way, and the second panic goes to the launcher: the human saw blue, black, light blue (empty frame buffer), launcher. badge_recover sufficed (no rom_reset). App deleted, badge released.
  Host heaptrack before main: 341 KB in use; 72.9 KB in 1518 calls from ModelData.hpp's `const static std::unordered_set<std::string> doorModels` (a copy per including file, ~41), 49.5 KB in 1238 calls from the FontMap std::maps (FontMapGta3.cpp), 73.7 KB libstdc++'s emergency pool (1 KB on the badge), the rest host-only (dlopen).
- Build 6 (2026-12-15, CACHE=256, 2,227,008 bytes): door names as a constexpr table in isDoorModelName() (engine); SPIRAM_MALLOC_ALWAYSINTERNAL 512 -> 16 (sdkconfigs/tanmatsu), so map nodes and short strings go to PSRAM; app_main logs internal and PSRAM free at start. Host check (no-GL build, 30 s at the test location): runs (its 64.0 MB peak was measured without RW_TEXHALF and RW_DRAWSCALE, so it does not compare with the other figures; with them: 40.7 MB); the only engine heap held by static constructors is the font maps, 49.5 KB in map nodes larger than 16 bytes, so PSRAM on the badge. Not run on the badge yet.
- Build 7 (2026-12-16, CACHE=256, 2,151,808 bytes, 33 pages; replaces build 6, which never ran): engine memory cuts, see host build 13. Script opcodes, menus, save games and the IDE/IPL loaders with -Os: 2,237,088 -> 2,151,808 bytes, so it fits without removing another app.
- Build 7, run (2026-12-16 09:10, human said yes; console and SD log only, the camera saw a dark room): first run past start-up. app_main at 2.9 s with 366 KB internal and 31.9 MB PSRAM free. Loading took about 50 s; display opened at 53.8 s, first picture shown, PSRAM then 19.3 MB free. Internal RAM fell from 312 KB (8 s) to 65 KB (33 s, the reserve) and to 247 bytes (58 s). Then a load access fault in xQueueSemaphoreTake <- pthread_mutex_lock <- weak_ptr<CollisionModel::Shapes>::lock: ESP-IDF 6.0.2's libstdc++ gives each shared_ptr control block a pthread mutex in internal RAM (X-COM's finding, skill symptoms/3-crash-at-load.md). The crash record worked; the app went to the launcher by itself; BadgeLink came back at once. App deleted, AppFS 34 pages free.
- Build 8 (2026-12-16, CACHE=256, 2,151,824 bytes, 33 pages): atomic shared_ptr policy for the openrw component (-D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY). The directory iterators moved to rwcore/platform/DirectoryList.cpp, which keeps the library's policy; nm: no other object uses it. stdout.old.txt keeps the crashed run's text. Host no-GL new game, 45 s: runs. Not run on the badge yet.
- Build 8 run (2026-12-16 ~13:10): the atomic policy holds: 64 KB internal RAM free at the end of loading (build 7: 247 bytes), 52 KB in play. Loading 49.1 s. PSRAM free 21.1 MB at the first picture, 13.2 MB at 73 s, still falling. The intro cutscene BET was loaded, then 'Stack protection fault' in tpk-audio: mp3dec_decode_frame keeps 16 KB on a 12 KB stack. Only 2 pictures in 20 s. The crash restart and the return to the launcher worked. "Failed to load cutscene anim: cat" also appears on the host. stdout.txt stays empty: std::cout keeps the console's stream.
- Build 9 (2026-12-16, CACHE=256, 2,152,288 bytes, 33 pages): MP3 work data in the decoder object (deepest chain now about 2 KB, -fstack-usage); frame time limited before the sum (upstream added the whole load time, so the world caught up on it with no picture); a [Frame] line every 5 s with the time per part; the engine's log goes to log.txt. Host: 60 s new game runs, peak 42.7 MB; 8 MP3 files decode identically. Not run on the badge yet. The world ticks at 60 Hz: a tick costs 0.5 to 1 ms on the host, so expect it to be the limit on the badge.
- Build 10 (2026-12-16, CACHE=256, 2,153,600 bytes, 33 pages; holds all of build 9, which never ran on the badge): ticks and frames visit only streamed-in instances and the other objects (a tick: 51,500 -> 15,800 misses in a simulated 256 KB cache); hidden pixels step only the depth (bit-exact, 120,000 random triangles); RW_TICK_HZ=30 on the badge. Host counts at the test location: a frame 82.7M -> 73.4M x86 instructions, a tick 4.9M. A frame tests 780,000 pixels and draws 187,000 (400x240 has 96,000). ASan+UBSan at 30 ticks a second: 280 s new game through both intro cutscenes into play, and 100 s test location, clean; the object lists were compared with allObjects every 50 frames and never differed. Not run on the badge yet: the [Frame] line of the first run decides what comes next.
- Build 10 run (2026-12-16 15:50): FIRST RUN WITHOUT A CRASH. 193 s logged, 380 pictures, through the BET cutscene to the start of JB; ended by badge_recover, not by the game. Loading 49.4 s, then about 20 s of streaming before the first cutscene. 2.6 to 5.3 fps in the cutscene. A frame: render 154 to 348 ms, present 2.4 ms. A tick: physics 3 ms, objects 6.5 to 10 ms, stream under 1 ms when nothing loads. Every frame hits the 0.1 s limit (3 ticks), so the game runs at about 30 to 50% of its speed. The JB scene change stood still for 9.5 s. Memory: PSRAM free 13.6 MB in BET, 10.6 MB in JB; internal 52 KB, flat. The [Frame] triangle count is the last frame's, the times are averages: do not relate them. Nobody saw the picture: webcam black. Sound not checked. Half-Life taken out of AppFS for the run and put back (crc32 0x289172b3).
- Build 11 (2026-12-16, CACHE=256, 2,161,056 bytes, 33 pages): triangles are collected and drawn in bands of 16 rows, on both cores (task rw-raster, core 1, priority 4); a fast path for the normal case (no blending, vertex alpha 255: every textured world row at the test location), with colour and fog joined at the ends of 16-pixel runs; edges as slopes; the [Frame] line splits render into list, pixels and the rest (mostly vertices). Host counts at the test location: a frame 74.3M -> 55.7M x86 instructions, of which about 39M are pixel work that two cores share. Per frame there: 21,000 triangles in, 13,000 on the screen (14 visible pixels each), 57,000 rows tested, 19,000 with a visible pixel, 200,000 pixels textured. The bands alone are bit-exact (1.9 million random triangles, one and two threads, TSan clean); the fast path is not: 44.5 dB PSNR over 1800 game frames against the old code, 0.0002% of the pixels off by more than 16 of 255. ASan+UBSan on two threads: 240 s new game and 80 s test location, clean. Not run on the badge yet.
- Build 11 run (2026-12-16 23:40, the human watched): 390 s without a crash, through both intro cutscenes INTO PLAY; ended by badge_recover. 4.5 to 7 fps in BET, 3.4 in JB's first scene, 3 to 6 in play. A frame: render 47 to 238 ms, of that pixels 37 to 187 (on two cores), list 4 to 10, the rest vertices (20 to 110). A tick: physics 3 ms in BET, 12 to 21 ms from JB on (vehicles); objects 7 to 14 ms. Every frame still hits the 3-tick limit, so in play ticks cost about 90 ms a frame. Stand-still of 13.8 s at the JB change, later pauses of 0.5 to 5 s while streaming. PSRAM free 13 MB; internal 52 KB, flat.
  The human: light-blue blinks while loading and some in the cutscenes; about 5 fps; roads and other structures missing or blinking out of existence; in play lots of slowdown and pop-in, "but it works". Sound not mentioned. The webcam was black again.
- Volume: the human asked for start volume 40 in the next test build (2026-12-17); 15 was too soft to judge the sound.
- Found from that (2026-12-17): (1) the heartbeat's heap_caps_get_largest_free_block() walks the heap with interrupts off: the known cause of the blue blinks (Fallout, Half-Life); removed, not yet seen on the badge. (2) The missing structures: OpenRW divides the LOD distance by the draw distance factor twice; with our 0.6 a model vanished at 0.36 of its distance while its far stand-in hides until 0.6. (3) The off-screen test did not turn the bounding centre with the object. Both fixed in the engine; pictures on the host show the buildings, skyline and trees back; triangles at the test location +35%.
- Build 12 (2026-12-17, CACHE=256, 2,166,112 bytes, 34 pages): the two picture fixes, no heap walk in the heartbeat, vertices on both cores (list cut into parts of about 1024 triangles, each with its own batch; bit-exact with one batch on one core over 6300 frames), sleeping vehicles, idle characters step every fourth tick, start volume 40. rw-raster has 8 KB of stack. Not run under ASan yet.
- Build 12 run (2026-12-17 00:34, the human watched and listened): 275 s without a crash, ended by badge_recover. 4.7 to 6.1 fps in BET, 2.5 to 5 from JB on. A frame: render 125 to 178 ms in BET (pixels 78 to 124), up to 262 in JB (pixels 165); a tick: physics 9 to 24 ms with vehicles, objects 7 to 16. About as fast as build 11, with a third more triangles. Pixels on two cores are still the largest part, more than their instruction count explains: look at PSRAM traffic first. JB scene change: 9.9 s stand-still. PSRAM free 8.8 MB, internal 52 KB.
  The human: sound "very noisy", "but that might be the part of the game"; not glitchy, voices good. Checked on the host: the mixer's output (SDL disk driver) equals the decoded BET.mp3 and JB.mp3 sample for sample (gain 1.00, difference 0), 0.0008% clipped. So the noise is in the cutscene tracks. No light-blue blinks any more, and the picture "looked a lot better (good enough for now)": both fixes are confirmed on the badge.
- Where a badge tick goes (2026-12-17, estimate from a simulated 256 KB L2 cache at the test location, not measured on the badge): a physics step is 1.85M x86 instructions (about 5 ms at 360 MHz), 2,700 code misses of 64 bytes from flash at 80 MHz QIO (about 4 ms) and 7,900 data misses in PSRAM (2 to 4 ms): together about the 13 to 16 ms that the badge shows. A frame's drawing has 1,800 code misses and 127,000 data misses, so there the pixels' instructions and PSRAM data count, not flash.
  Running the code from PSRAM (CONFIG_SPIRAM_XIP_FROM_PSRAM) would save about 10 ms of a 250 ms frame. It does not work as it is: ESP-IDF's mmu_psram_flash_v2.c copies the image as one physical block of flash, and AppFS spreads an app over loose 64 KB pages. Not worth the work now.
- Next: the pixel time on the badge (memory or instructions?), then ticks in play (physics with vehicles), then the long stand-stills at scene changes.
- JTAG on build 3's hang (broker, 01:10): cpu0 at _panic_handler, mcause 0x30000007 (store access fault), sp 0x4feffc10, below RAM (0x4ff00000); IRAM at esp_restart_noos overwritten; cpu1 still in the ROM after call_start_cpu1. My reading: a panic handler that faults on its own stack save moves sp down on every new entry, through RAM and IRAM, so sp and IRAM are results, not the cause. No function in the image has a frame above 2 KB (objdump scan). The first fault is still unknown. The broker got the badge back without a cold start: cleared the launcher's start selection (0x5010800c), gave cpu0 a stack and jumped to the ROM's software_reset.
- Reading of builds 2 and 3: both died at a flash access early in start-up. The panic handler (flash, with cache512) and tpk_crashlog's `__wrap_esp_panic_handler` (flash, no IRAM_ATTR: port-kit src/tpk_crashlog.c:67) then panic again, which skips the wrapper's own loop guard. Not proven on the badge.

- Build 13 (2026-12-17, 2,172,016 bytes, 34 pages): 320x192 picture (RW_SOFTSIZE, PPA times 2.5), hidden test on blocks of 16x16 pixels, the sea drawn last, cars spawn only on loaded ground (481 of them fell through the world in a minute before).
- Build 13 run (01:55, the human watched): about 5 minutes, no crash. 4 to 7.8 fps; render 65 to 147 ms, one physics step 8 to 19 ms, three steps a frame. The human: "this looks a lot better", "the sound is perfect" (volume 10), "in later scenes the audio is gone". Cause: a scene advanced at most 0.1 s a frame, so at 5 fps it took twice as long as its sound.
- Build 14 (2,173,168 bytes): cutscenes follow the music's time, scripts, characters and objects step once a frame instead of once per physics step, AutoPlay (host: RW_AUTOPLAY=1; badge: a file /sd/openrw/autoplay, build 14 itself looked in the wrong folder).
- Build 14 run (02:30, the human drove a bit and quit from the menu): no crash. The human: "sound is going all the way now, great". Standing in the first mission 7.0 fps, driving 3.5 to 4.7 (physics 10 to 26 ms a step, three steps; stream 11 to 45 ms; render 103 to 145).
- Build 15 (2,226,416 bytes): all code and constants of OpenRW, Bullet and libm run from PSRAM (main/psram_code/). Returned to the launcher before app_main, with no log: the copy ran as constructor(101), after libstdc++'s constructor for cin, which calls ctype<char>::do_widen(), an inline function that the linker had taken from OpenRW.
- Build 16 (the same, the copy first of all constructors) run (02:59, nobody there): no crash, 5 minutes. Standing 8.2 fps (build 14: 7.0), a physics step 6.5 ms (10), cutscenes up to 11 fps, list 4 ms (6 to 9). Costs 1.06 MB of PSRAM.
- Build 17 (2,227,664 bytes): rasteriser sets up a triangle only when a pixel shows, vertices are lit only then too. Host, test location, 500 frames: 47.5 to 37.6 million instructions a frame. ASan and UBSan clean.
- Build 18 (2,227,264 bytes: build 17, and whole files are read into 128-byte-aligned buffers) run (2026-12-17 04:25, nobody there, AutoPlay drove): no crash in 5.5 minutes. Standing 7.8 to 8.2 fps, driving 5 to 6, 4.5 against a wall (pixels 96 ms). Physics 7 to 21 ms a step, 3 steps a frame. Loading 48.8 to 46.2 s; the stand-still at JB 11.7 to 7.0 s, others 2.3 to 1.1-1.6 s. Render 83 to 90 ms, pixels 44 ms: hardly faster than build 16, with 22% fewer instructions on the host. What limits it is not known yet; `make PERF=1` counts cycles, instructions and cache lines.
- After build 18 (host only so far): starting a game does not walk through all objects and models for each one. Host, valgrind with a 256 KB cache: 62.7 to 1.3 million cache misses, 1.9 to 0.6 billion instructions for a start.
- Build 21 (2,228,784 bytes with PERF=1; loading without walks, pickups beyond 300 m out of the physics world, physics ticks only for instances that need one) run (2026-12-17 05:04, nobody there, AutoPlay drove): no crash in 4 minutes. Loading 46.2 to 11.8 s. A physics step 4.4 to 6.2 ms in the car (7 to 21), 10.6 once at 20 m/s. Standing 8.1 to 9.1 fps, pushed against a wall 7.2 to 7.6 (4.5), cutscenes up to 12.2. First seconds of a new game still stand still for 10.4, 3.3 and 7.0 s (stream and objects).
- The counters of build 21, in the car: pixels 1.54 cycles per instruction (13.3 million instructions per core and frame), vertices 1.96, objects 2.23, physics 2.83. PSRAM lines read per 1000 instructions: 0.57, 1.54, 3.17, 3.19. So the pixel phase is bound mostly by its instructions, the world by cache misses.

### How builds are compared without a person

- Host: `RW_FRAMES=500 RW_FRAMETIME=0.1 RW_AUTOPLAY=1 RW_SOFTSIZE=320x192 tools/profile_host.sh OUT 900 -t`. Without the fixed number of frames two runs end at different places and cannot be compared: a rasteriser that cost 20 % more looked about equal.
- Pictures: the same variables with `RW_SHOTS=dir` write every 20th frame, so two builds give the same frames. At the test location (-t) parked cars get random colours; in a new game (-n) the first 800 frames are the same in every run.
- 20 physics steps a second instead of 30: cars jitter. It stays at 30.

## Badge protocol

(not yet: no badge work so far)

- Broker: the Tanmatsu skills session. Claim with badge_claim, install with
  appfs_install, release after.
- badge_look needs no claim. The room is dark: pass exposure 140 and time
  the picture from app_start (broker, 2026-12-14 23:54).

## Builds

(none for the badge yet)

## Lessons for the skill
- With -D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY, std::filesystem::directory_iterator and recursive_directory_iterator are unsafe in files built with it: they hold a __shared_ptr made inside libstdc++ with the mutex policy, and there the counts sit one word further (after _Mutex_base). Inlined copies and destructors then change the wrong word. Put the directory walk in one file compiled with -U of that macro, and check with nm that no other object has "_Lock_policy)1". Source: bits/fs_dir.h:471,586, bits/shared_ptr_base.h (class _Sp_counted_base); rwcore/platform/DirectoryList.cpp. Badge: no (read from the headers). Belongs: scaffold/toolchain.md.
- Run a host build with AddressSanitizer and UBSan before the badge: it found an out-of-bounds read in upstream OpenRW (water heights, index 128 of 48) in the first minutes of a new game. Source: GameData::getWaterIndexAt, 2026-12-16. Badge: no. Belongs: diagnostics.md, "Test on the host first".
- C++ static constructors run before the main task exists; with SPIRAM_MALLOC_ALWAYSINTERNAL=512 their small allocations (std::map nodes, std::string, sets) fill internal RAM, and esp_startup_start_app asserts at app_startup.c:83 (main task stack). Symptom: back to the launcher within a second, no app log, console silent. Find it: heaptrack the host build with an early exit (`--help`) and read the allocations under _GLOBAL__sub_I_*; watch for `static` containers in headers (one copy per file). Catch it: an entry that waits 6 s so OpenOCD attaches, then ESP-IDF halts on the panic (tanmatsu-gta main/entry.c ENTRY_WAIT, tools/catch_reset.sh). Source: tanmatsu-gta NOTES build 5. Badge: yes. Belongs: symptoms/2-boot-loop.md, storage-memory.md.
- C++ static constructors run on the ESP32-P4 start-up stack: 8 KB at 0x4ff3afc0-0x4ff3cfc0, with no guard, below it the app's heap and IRAM. A large initializer list of objects with std::string members (OpenRW's AnimGroup table) gave one constructor a 185 KB frame: a hang right after "Pro cpu start user code" (spin on a garbage heap lock), or a panic loop with sp below RAM, moving with every build. Find it: scan the ELF's prologues for addi sp AND lui+add sp, for _GLOBAL__sub_I_* and everything they call. Source: tanmatsu-gta NOTES build 4, engine commit "Built-in anim groups as constant data". Badge: yes (GDB backtrace). Belongs: symptoms/2-boot-loop.md, symptoms/4-hangs.md.
- tpk_crashlog's `__wrap_esp_panic_handler` and what it calls (memset, strlcpy, clear_app_slot) run from flash. A panic from a bad flash cache line, or with the cache off, panics again in the wrapper ("Panic handler entered multiple times"), and its loop guard never runs: the badge loops. Source: port-kit src/tpk_crashlog.c:67 (f4ace9c); confirmed by reading by the Half Life session. Badge: the loop yes (build 2), the cause not proven. Belongs: symptoms/2-boot-loop.md.

- To check a software renderer against GL on the host, put screenshots at fixed times in the engine's own benchmark flight (here `RW_DUMP`), and compare the two side by side. The same camera path gives the same frames. Source: rwgame/states/BenchmarkState.cpp. Badge: no. Belongs: diagnostics.md.

- OpenRW decodes a whole radio-station WAV into memory (204 MB on the host). Look at audio memory separately from the engine: a port streams it from the card anyway. Source: rwengine SoundSource::decodeAndResampleFrames, heaptrack 2026-12-14. Badge: no. Belongs: audio.md.

- An engine's triangle count can hide a fixed GL cost: OpenRW's water grid and sky are about 33 k of each frame's 35 to 55 k. Count the world render list on its own before you judge a 3D engine for the badge. Source: host/openrw-render-stats.patch, 2026-12-14. Badge: no. Belongs: choosing.md.

- OpenRW loads every map instance, model, texture and Bullet collision mesh at new game: 136 MB of engine heap. Getting under 32 MB of PSRAM needs a streamer, which is an engine change, not platform glue. Source: rwengine/GameWorld.cpp `placeItems`, heaptrack 2026-12-14. Badge: no. Belongs: choosing.md.
- A GL engine runs with no GPU behind a generated stub of its GL loader (glLoadGen header in, one stub per entry point out): names count up, compile/link/framebuffer status succeed, and limits it divides by (UBO alignment) get real values, or it dies of SIGFPE at start. Then the heap has no driver in it. Source: rwcore/gl/gen_gl_stub.py. Badge: no. Belongs: scaffold/patching.md.
- GTA 3's textures: 7730 of 8180 are 8-bit paletted, and the median one uses 16 of its 256 palette entries. Keep indices plus a palette trimmed to the highest index used; at half size the palette was half the memory before the trim. Source: tools/txd_stats.py, tools/pal_stats.py, rwcore/loaders/LoaderTXD.cpp (e9d8ed95). Badge: no. Belongs: storage-memory.md.
- On the host a big cache hides what a smaller texture format gains: 8-bit textures and half size changed the host frame time by under 2%. Judge them by bytes, and time them on the badge. Source: softbench runs, 2026-12-14. Badge: no. Belongs: diagnostics.md.
- A software renderer behind a GL engine wants the GL engine's sort reversed: OpenRW draws opaque far to near (fine with a GPU's early depth), soft wants near to far so the depth test skips the texel read. Source: GameRenderer.cpp soft branch (e9d8ed95). Badge: no. Belongs: symptoms/6-slow.md.
- Mesa's own heap is only about 3 MB of a GL game's peak. RSS (250 MB here) overstates the engine; use heaptrack's peak with the driver frames filtered out. Badge: no. Belongs: storage-memory.md.
- GTA 3 PC audio is IMA ADPCM WAV and MP3: a 4-bit ADPCM decoder (60 lines) and minimp3 replace FFmpeg, and the files stream from the card as shipped. OpenRW decoded a whole radio WAV into RAM (204 MB). Source: rwengine/src/audio/SoftAudio.cpp (11c7ccfd). Badge: no. Belongs: audio.md.
- Check a new decoder against FFmpeg on the real data, offset-searched PSNR, before anyone listens: tools/... in the scratchpad took a minute and showed MP3 bit-exact and IMA at 67-72 dB. Source: NOTES build 10. Badge: no. Belongs: diagnostics.md.
- On RISC-V newlib int32_t is long, not int. Code that mixes them compiles on the host and fails on the badge: a type declared twice (as int32_t and int), std::clamp(int32_t, 0, 255), and template specialisations for int32_t called with int (a link error). Source: engine 4a12fdf4. Badge: build only. Belongs: scaffold/toolchain.md.
- A host build "without Boost" can still use Boost headers from /usr/include; only the cross build shows it. Grep .inl files too. Source: GTA3ModuleImpl.inl (4a12fdf4). Badge: build only. Belongs: scaffold/toolchain.md.
- An engine setting read with getenv() in a static initialiser misses the setenv() of the badge's game task: read it at first use. Source: ObjectRenderer.cpp (1fd0141d). Badge: build only. Belongs: scaffold/patching.md.
- minimp3 keeps about 16 KB of work data on the caller's stack; tpk_audio's task has 12 KB. Give the decoder that data as a member. Source: external/minimp3/minimp3.h, SoftAudio.cpp (build 9). Badge: the crash yes, the fix no. Belongs: symptoms/3-crash-at-load.md.
- Look for a fixed-step loop that adds the frame time before it limits it: on a slow machine it catches up on a long load with no picture, and never finishes when a tick costs more than its step. Source: RWGame::run (build 9). Badge: no. Belongs: symptoms/6-slow.md.
- std::cout keeps the stream that stdout had at start-up: pointing stdout at a file on the card later does not move it. Send a C++ engine's log through ESP_LOG. Source: rwcore Logger.cpp (build 9). Badge: the empty file yes. Belongs: diagnostics.md.
- Count cache misses on the PC before the badge: valgrind --tool=callgrind --cache-sim=yes --D1=65536,2,64 --LL=262144,8,64 with --toggle-collect on the tick and the frame. It showed at once that 74% of a tick's misses came from loops over all map objects, which a PC's time profile hides. Source: build 10. Badge: no. Belongs: diagnostics.md, "Test on the host first".
- A draw distance factor below 1 is a setting the engine's authors never ran: look for every place that uses it, and compare pictures at factor 1 and at yours. OpenRW applied it twice, harmless at 1.5, a ring of missing buildings at 0.6. Source: ObjectRenderer.cpp (after build 11). Badge: yes (build 12). Belongs: symptoms/5-picture.md.
- CONFIG_SPIRAM_XIP_FROM_PSRAM is not safe for an AppFS app: ESP-IDF 6.0.2 copies text and rodata from contiguous physical flash (esp_psram/xip_impl/mmu_psram_flash_v2.c, s_do_load_from_flash), while AppFS pages are scattered. Source: reading the code, 2026-12-17. Badge: no. Belongs: scaffold/toolchain.md, "Where code runs".
- Count rows and pixels per triangle before you optimise a span loop: GTA 3 at 400x240 has 14 visible pixels per triangle and 3 hidden rows for every visible one, so the set-up of a row weighs as much as its pixels. Source: build 11. Badge: no. Belongs: symptoms/6-slow.md.
- Compare an inexact renderer change inside the real game: link a scratch build that draws each scene with the old and the new rasteriser and prints the PSNR. Source: build 11. Badge: no. Belongs: diagnostics.md, "Test on the host first".
- __builtin_ctz is a library call (__ctzsi2) on the ESP32-P4: work out a texture's shift once, not per row. Source: objdump of build 11's first try. Badge: build only. Belongs: scaffold/toolchain.md.
- A depth-tested span loop should skip hidden pixels on depth alone and set up the rest at the first visible one. Source: SoftRasterizer.cpp (build 10). Badge: no. Belongs: symptoms/6-slow.md.
- With a whole C++ engine linked to run from PSRAM, the copy has to be the very first constructor: a function pointer in section ".init_array.00010". constructor(101) runs after libstdc++'s own (priority 90), and the linker may have taken inline functions that those call from the engine's objects. Check the _ZTV* tables in flash for PSRAM addresses. Source: main/psram_code/psram_code.c, build 15. Badge: yes. Belongs: symptoms/6-slow.md.
- Cutscenes with their own sound file: let the scene's time follow the sound, not the sum of clamped frame times. A clamp of 0.1 s made scenes last twice as long as their sound at 5 fps, and the second half was silent. Source: RWGame::tickWorld, build 14. Badge: yes. Belongs: audio.md.
- A software rasteriser that collects triangles: count how many of them draw a pixel before you optimise the pixel loop. Here 4,000 of 17,800; setting up only those saved more than a faster loop. Source: SoftRasterizer.cpp, build 17. Badge: not yet. Belongs: symptoms/6-slow.md.
- Read a whole file into a buffer aligned to a 128-byte cache line: else the SD driver reads one sector per command. A stand-still while streaming went from 11.7 to 7.0 s. picolibc has ::aligned_alloc() (stdlib.h), not std::aligned_alloc(). Source: rwcore/platform/FileHandle.hpp, build 18. Badge: yes. Belongs: storage-memory.md, "Read speed".
- Fewer instructions on the host do not have to show on the badge: 22% fewer gave no measurable gain in build 18. Count cycles, instructions and cache lines on the chip before the next change to a loop. Source: NOTES build 18, components/openrw/port/rw_perf.cpp. Badge: yes. Belongs: symptoms/6-slow.md.
- The ESP32-P4 counts for you: mcycle and minstret (RV_READ_CSR), and the CACHE_L1/L2_*_ACS_NXTLVL_RD/WR_CNT registers in soc/cache_reg.h, after writing 0xFF and 0xFFFF to their CNT_CTRL registers. Cycles per instruction per phase tells whether to cut instructions (1.5) or cache misses (2.8). Source: components/openrw/port/rw_perf.cpp, build 21. Badge: yes. Belongs: diagnostics.md.
- Bullet never puts ghost objects to sleep: 240 pickups got a new bounding box in every step. DISABLE_SIMULATION for those that never move, and out of the world when far away. Source: PickupObject.cpp, build 21. Badge: yes. Belongs: symptoms/6-slow.md.
- Run callgrind with a small cache over the start of the game too, not only over a frame: one search for a free ID, from the start of a std::map for each of 8,689 objects, was 51 of 62.7 million misses. With the other searches of that kind gone too, loading took 11.8 s instead of 46.2. Source: GameWorld::ObjectPool::insert (c8fed9f), build 21. Badge: yes. Belongs: symptoms/6-slow.md.
- Compare builds over a fixed number of frames with a fixed frame time, with a script that presses the keys. Source: RW_FRAMES, RW_FRAMETIME, rwgame/AutoPlay.cpp. Badge: yes (AutoPlay). Belongs: diagnostics.md, "Test on the host first".
