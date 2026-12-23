# BreadMix C inventory for the OkLang port

Repository: BreadMix at commit `ce99fa9` (main; branch `okbrain/breadmix/045-5bc9cb62`, clean). Read-only survey, 2026-12-23. Nothing was built or changed in the repository.

**How the numbers were made.** A script read every tracked `.c .h .m .swift .def` file, removed comments and strings, and counted constructs by pattern; public headers, `Makefile`, `tools/test/check.sh` and the head comments of the main files were read by hand. Raw lines are exact (`wc -l`). Construct counts are pattern matches: good for "does this file use it, a little or a lot", not exact to the unit. Classes and thread columns are judgement, based on the code and `docs/ARCHITECTURE.md` section 3. Timings quoted are from the repo's own notes and were not measured again.

## 0. Summary

- **45,164 lines** of C / Objective-C / Swift / `.def` in `src/` (39,020 in 102 files) and `include/` (6,144 in 31 files).
- Outside that: `tests/` 53,556 lines of C/ObjC in 115 files, plus 6,974 lines of page tests and support in `tests/web/`; `third_party/okcore` 980 lines of C (2 files); `third_party/lame` a source archive, no unpacked C; `tools/` 79 lines of Swift, the rest shell / Python / JS (2,285 lines in all). All tracked C-family code: 99,779 lines.
- **95 test programs on Linux** (83 portable + 6 POSIX + 6 Linux), 93 on macOS (83 + 6 + 4), 671 `BM_TEST` cases. They link against one static library, `libbreadmix.a`, and call 484 of its 608 non-static functions directly.

### What stands out for the port

1. **OkLang v0.7 has no floating point, bit operators, unsigned types, function values, recursion, `break`/`continue`, structs with arrays or pointers, or string building.** Of the 104 files classed PORT or PORT-WITH-HOST, 66 mention `float`/`double` (30,145 lines in those files). "PORT" below means "pure logic, no OS need", assuming the language gains what the file uses. With v0.7 as it is, only small integer islands could move.
2. **`src/engine/app.c` is the big one**: 5,830 lines, 258 functions, 13% of everything. v0.7 allows 256 functions per file and 1,024 per program (host functions count). The non-KEEP-C `.c` files have 1,379 functions, all of `src/` 1,693. The port cannot be one OkLang program at today's limits.
3. **Runtime traps meet wrapping arithmetic and the audio thread.** Section 2 lists the places that rely on wrapping. A trap leaves output partly written, so each realtime entry point needs a defined fallback (silence, count it).
4. **Realtime code reaches C function pointers** (insert processors, `bm_insert.h:68-107`). A C trampoline is needed however much DSP moves.
5. **Link-time spies.** `tests/test_engine.c` defines six realtime functions itself and relies on the archive member that normally holds each one not being pulled in. Emitting many modules as one C file would create duplicate symbols (section 3).
6. **Bit-exact results are tested** (block-size independence, replay equals recording, renderer equals playback). Float evaluation order and `-ffp-contract=off` must survive translation.

### Totals per class

Rule used for files in `src/`: **PORT** = no direct use of atomics, locks, clocks, files, sockets, malloc/free or `bm_log`; **PORT-WITH-HOST** = logic worth moving, but the file needs at least one of those, or calls C function pointers; **KEEP-C** = the file *is* the OS / library / lock-free / function-table part. Headers take the class of the file that implements them.

| src/ + include/ | Files | Lines | % | Code lines* | % |
|---|--:|--:|--:|--:|--:|
| PORT | 33 | 4,522 | 10.0 | 3,225 | 9.4 |
| PORT-WITH-HOST | 71 | 32,402 | 71.7 | 24,867 | 72.5 |
| KEEP-C | 29 | 8,240 | 18.2 | 6,224 | 18.1 |
| total | 133 | 45,164 | 100 | 34,316 | 100 |

| src/ only | Files | Lines | % | Code lines* | % |
|---|--:|--:|--:|--:|--:|
| PORT | 28 | 3,472 | 8.9 | 2,750 | 8.6 |
| PORT-WITH-HOST | 50 | 28,493 | 73.0 | 23,532 | 73.3 |
| KEEP-C | 24 | 7,055 | 18.1 | 5,807 | 18.1 |
| total | 102 | 39,020 | 100 | 32,089 | 100 |

\* Code lines = lines left after removing comments and blank lines. Headline numbers use raw lines (`wc -l`).

**Inside the 44 PORT-WITH-HOST .c files** (23,148 code lines, 21,389 of them in function bodies): functions that directly touch an atomic, lock, clock, file/socket, malloc/free or `bm_log` hold **10,816** lines (51%); the other **10,573** (49%) are in functions that touch none. This is the refactoring exposure, not the amount of C that must remain: most of those functions are logic around one or two host calls.

## 1 and 2. Per-file inventory and language features

**Threads:** RT = realtime audio thread; capture = `bm-cap<n>` (realtime, one per extra card); disk = `bm-rec`, `bm-auto`, `bm-play`; SRV = server `bm-http`; MIDI = `bm-midi`; CTL = control side, that is whichever non-realtime thread calls in (server, MIDI, main) under `bm_app`'s locks; MAIN = `main()`; OFFLINE = the renderer, run on `bm-export`.

**Class:** PORT, PWH = PORT-WITH-HOST, KEEP = KEEP-C.

**Host fn** column = code lines in functions that directly touch an atomic, lock, clock, file/socket, malloc/free or `bm_log` / code lines in all functions of the file.

**Feature codes** (number = occurrences): FP float/double tokens, with the libm functions called; bit = bit operators and shifts; uns = unsigned and `size_t` types; union; fnptr = function-pointer declarations; icall = indirect calls through a vtable; atomic = stdatomic uses [orders named: acq(uire), rel(ease), rlx = relaxed; `seq_cst` = default order only]; thr = thread/mutex/cond calls; clk = clock/sleep calls; io = file, directory, socket and process calls; spsc = ring / control-queue calls; mem = allocations/frees; fmt = printf family; parse = strtod/strtoul/sscanf; str = `<string.h>` text functions; memcpy = memcpy/memset/memmove; flexarr = flexible array member; layout = `offsetof`, `_Alignas`, `_Static_assert`.

**True for the whole tree:**

- **No SIMD, no intrinsics, no `asm`, no packed structs, no `setjmp`, no thread-local storage, no VLAs** (`-Wvla`). The only `__attribute__` is `format(printf)` (`include/breadmix/bm_types.h:286`). Vector code is whatever the compiler makes of plain loops, helped by `restrict` in the mixer's inner loops (`src/mixer/mixer.c:166-191`).
- **Recursion:** only JSON, `parse_value` <-> `parse_container` (`src/json/json_read.c:265,330`, depth capped by `BM_JSON_MAX_DEPTH`) and `bm_json_put_value` (`:482`). Checked per file by call graph.
- **File formats are written byte by byte** with shifts (RF64, `.bmal`, peaks, `.mid`, meter frames, WebSocket), not by dumping structs. Layout matters in memory only: `bm_ctl_msg` (32 bytes, two unions, one a pointer: `bm_ctl.h`), the kernel and CoreAudio structs, and "first member" casts such as `bm_processor *` <-> `fx_base *` (`src/fx/fx_private.h`).
- **Structs:** 283 struct bodies in `src/` + `include/`; 136 contain arrays, 132 pointers, 86 floats. v0.7 records have only `Int` and `Bool` fields.
- **Control flow:** 283 `break` (some in the 56 `switch`es), 197 `continue`, 184 `while`, 986 `for`.
- **X-macros:** `src/fx/registry.def` and `src/fx/examples/catalog.def`, consumed by `src/fx/registry.c:12-21`; override with `-DBM_FX_CATALOG`.
- **Inline code in headers:** `bm_types.h` has 12 inline functions (dB, fader taper, S16/S24 conversion) using `powf log10f sqrtf lrintf`; `bm_ctl.h`, `bm_model.h`, `bm_meters.h`, `bm_source_fade.h` have more. A port needs these on both sides.

**Places that rely on unsigned wrapping or bit tricks** (a checked `Int` would trap or differ):

| Where | What |
|---|---|
| `src/core/ring.c`, `src/core/ctl.c` | free-running head/tail counters (KEEP-C) |
| `src/server/sha1.c:17-37` | u32 addition and rotates |
| `src/automation/autolog.c:166-169`, `src/playback/replay_log.c:243-245` | u32 multiplicative hashes |
| `src/export/export_wav.c:30`, `src/fx/fxrack.c:118` | u32 linear congruential generators (dither, delay seeds) |
| `src/backend/dummy_audio.c:78-108` | u32 sine phase, u64 noise hash |
| `src/engine/app.c:1131-1139` | u64 mix for take UUIDs |
| `src/fx/fx_private.h:150,164`; `src/mixer/mixer.c:282-289`; `src/arrange/autoindex.c:83`; `src/arrange/arrange.c:662` | float bits read as integers (union or memcpy) |
| `src/engine/engine.c:128-135`, `src/playback/playback.c:148-155`, `src/resample/drift.c:130-137` | float/double bits carried in atomics |
| `src/resample/resample.c` | 48-bit fixed-point position (no wrap, needs shifts and masks) |

### src/arrange (5 files, 2,564 lines, 2,143 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `arrange.c` | 1180 | 1034 | 882/935 | bm-peaks + bm-view (own threads); create/submit/collect from SRV | PWH | FP2; bit9; uns118; union1; thr80; clk3; io5; mem16/27; fmt3; str2; memcpy10 | two threads, job lists under a mutex; the layout/answer builders are pure |
| `autoindex.c` | 649 | 561 | 259/482 | bm-peaks writes, bm-view reads (mutex) | PWH | FP9 (isnan); bit30; uns152; union1; thr14; io5; mem14/18; str1; memcpy5 | float bits by union; malloc-grown index; log reading |
| `autoindex.h` | 90 | 48 | - | (header) | PWH | FP4; uns17 | with autoindex.c |
| `peaks.c` | 527 | 453 | 251/428 | bm-peaks (build), bm-view (query) | PWH | bit36; uns147; io21; mem5/5; fmt1; str1; memcpy5 | little-endian file format, min/max per bin; file I/O |
| `peaks.h` | 118 | 47 | - | (header) | PWH | uns22 | with peaks.c |

### src/automation (4 files, 1,106 lines, 904 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `autolog.c` | 226 | 183 | 107/162 | CTL / background (whoever reads the log) | PWH | bit15; uns41; io5; mem3/4; str1 | u32 wrapping hash (autolog.c:166-169); file window |
| `autolog_format.h` | 72 | 54 | 0/42 | (header, inline codec) | PORT | bit10; uns21; memcpy2 | 24-byte little-endian record codec; float bits by memcpy |
| `capture.c` | 485 | 397 | 202/339 | RT (bm_automation_rt_capture) + bm-auto writer + CTL | PWH | FP9; bit4; uns54; fnptr1; atomic8 [rlx]; thr14; clk4; io13; spsc19; mem1/1; memcpy6 | relaxed atomics, ctlq, thread, fsync cadence; function pointer param_fn (capture.c:326) |
| `midifile.c` | 323 | 270 | 110/239 | CTL or bm-mid (app.c:1588) | PWH | libm (lrintf); bit15; uns81; io9; mem2/2; fmt3; str2; memcpy8 | two-pass .mid writer; file I/O |

### src/backend (3 files, 792 lines, 665 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `backends.c` | 48 | 40 | 0/36 | CTL | KEEP | str8 | #ifdef factory returning C vtable objects; 48 lines |
| `dummy_audio.c` | 600 | 504 | 331/455 | RT stand-in (bm-audio thread) + CTL | PWH | FP19; bit12; uns103; atomic67 [acq/rlx/rel]; thr3; clk7; mem4/4; fmt2; str1; memcpy10 | signal generators are pure (wrapping u32/u64 phase and hash, :78-118); atomics and thread stay in C |
| `dummy_midi.c` | 144 | 121 | 89/95 | bm-midi-file follower + CTL | KEEP | uns8; atomic4 [seq_cst]; thr10; clk1; io3; mem1/2; fmt2 | 89 of 95 function lines touch atomics, locks, files or malloc |

### src/core (5 files, 1,146 lines, 967 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `ctl.c` | 128 | 103 | 76/88 | RT + CTL + disk reader (SPSC) | KEEP | bit5; uns38; atomic38 [acq/rlx/rel]; spsc12; mem2/3 | lock-free SPSC queue: acquire/release atomics, free-running u32 counters, pointer payload |
| `insert.c` | 90 | 79 | 0/77 | RT | PWH | FP1; uns12; icall5 | no OS use, but its job is calling bm_processor function pointers (5 indirect calls): needs a C trampoline |
| `model.c` | 498 | 436 | 0/431 | CTL (under bm_app locks) | PORT | FP8 (roundf); uns83; fmt3; str2; memcpy12 | plain nested-array struct edits; snprintf names; roundf |
| `ring.c` | 260 | 202 | 135/186 | RT + disk threads (SPSC) | KEEP | bit5; uns65; atomic70 [acq/rlx/rel]; spsc22; mem2/3; memcpy5 | lock-free byte ring: acquire/release atomics, wrapping size_t, cache-line padding, raw memcpy |
| `util.c` | 170 | 147 | 68/139 | any (bm_log not RT) | PWH | bit2; uns17; atomic3 [seq_cst]; io15; mem1/1; fmt4; str3; memcpy1; variadic; volatile | bm_log is variadic and bm_mem_touch is volatile: those stay C; error tables, path join, atomic-write sequence port |

### src/daemon (1 file, 556 lines, 477 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `main.c` | 556 | 477 | 312/438 | MAIN | PWH | FP16; bit4; uns58; icall2; clk4; io7; mem1/1; fmt7; parse2; str33; memcpy6; goto5 | argument parsing (strtoul/strtod), run loop; stdout/argv/exit in C; 5 goto; main() alone is 341 lines |

### src/engine (2 files, 6,871 lines, 5,706 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `app.c` | 5830 | 4893 | 2814/4663 | CTL: SRV, MIDI and MAIN call in; also bm-mid, bm-clone, bm-idle | PWH | FP34; bit69; uns657; fnptr2; icall17; atomic44 [acq_rel/acq/rlx/rel]; thr215; clk28; io15; spsc26; mem29/52; fmt4; str42; memcpy56; variadic; flexarr | 3 ordered mutexes, 215 lock/thread call sites, undo history with flexible arrays; largest file, must be split |
| `engine.c` | 1041 | 813 | 283/725 | RT (bm_engine_process); create/prepare/stats CTL | PWH | FP16; bit67; uns126; atomic62 [rlx]; clk2; spsc22; mem3/7; memcpy24 | statistics atomics (relaxed) and queue pops at the edge; the block state machine is pure |

### src/export (5 files, 1,202 lines, 992 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `export.c` | 804 | 705 | 494/652 | bm-export + SRV | PWH | FP9 (fabsf); bit3; uns80; atomic16 [seq_cst]; thr34; clk4; io14; mem6/10; fmt8; str5; memcpy9; variadic | one mutex, cancel atomics, files; variadic failure text (:510) |
| `export_mp3.c` | 125 | 100 | 57/85 | bm-export | KEEP | FP1; bit2; uns15; io5; mem1/4; lame.h | LAME API (lame.h) wrapper, 125 lines |
| `export_private.h` | 67 | 30 | 4/8 | (header) | PWH | FP2; uns16; fnptr2; icall2; io1 | writer vtable of 2 function pointers |
| `export_render.c` | 102 | 76 | 0/68 | bm-export | PORT | FP2; uns4; fmt7; memcpy2 | adapter from export to renderer; a 3-pointer callback table stays as a C stub; #ifdef BM_HAVE_RENDER |
| `export_wav.c` | 104 | 81 | 33/69 | bm-export | PWH | FP5; bit2; uns19; mem1/2; memcpy1 | TPDF dither with a wrapping u32 LCG (:30); one malloc |

### src/fx (14 files, 2,341 lines, 1,895 code)

`gain_demo.c` and `catalog.def` are in `src/fx/examples/`.

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `compressor.c` | 148 | 117 | 0/89 | RT (tick/run), CTL (create) | PORT | FP29 (fabsf); bit4; uns13 | float state per channel |
| `contour.c` | 130 | 120 | 0/88 | RT, CTL (create) | PORT | FP14 (fmaxf, fminf, powf, sqrtf, tanf); uns8; memcpy3 | float EQ |
| `contour_spectrum.h` | 106 | 94 | 0/79 | RT | PORT | FP21 (ceil, cos, floor, fmax, fmaxf, fmin, fminf, log10f, pow, sin); bit6; uns22; layout | incremental FFT analyser spread over samples; _Static_assert (:10) |
| `catalog.def` | 3 | 2 | - | build time | KEEP | - | X-macro list for the example catalog |
| `gain_demo.c` | 47 | 37 | 0/21 | RT | PORT | FP4; bit2; uns6 | example device (test_fx_extension) |
| `filter.c` | 191 | 155 | 0/113 | RT, CTL (create) | PORT | FP21 (exp2f, log2f); bit4; uns18; memcpy3 | SVF cascades |
| `fx.c` | 210 | 183 | 19/181 | RT (fx_process_all, SVF kernels), CTL (new/prepare) | PWH | FP25 (floorf, isnan, tanf); bit3; uns31; icall7; mem1/1 | the one calloc for devices and the fx_ops dispatch stay C; SVF kernels port |
| `fx_private.h` | 270 | 167 | 0/84 | RT (inline kernels) | PORT | FP63 (expf, fabsf, powf); bit5; uns37; union2; fnptr5 | float-bit unions in fx_log2/fx_exp2 (:150,:164); the fx_ops / vtbl macros stay C |
| `fxrack.c` | 363 | 325 | 71/263 | RT, CTL (alloc) | PWH | FP72 (ceilf, copysignf, cosf, expf, expm1f, fabsf, fmaxf, log1pf, powf, sinf, sqrtf, tanhf); bit10; uns52; mem1/1; memcpy1; volatile | delay/reverb lines malloc-ed at prepare; wrapping LCG seed (:118); most libm use |
| `glue.c` | 295 | 230 | 0/178 | RT, CTL (create) | PORT | FP50 (exp2f, expf, expm1f, fabsf, log2f); bit6; uns15; memcpy3 | feedback compressor, soft clip |
| `limiter.c` | 244 | 185 | 23/141 | RT, CTL (alloc) | PWH | FP29 (fabsf); bit20; uns38; mem1/1; memcpy1 | look-ahead ring malloc-ed at prepare |
| `multiband.c` | 268 | 227 | 0/162 | RT, CTL (create) | PORT | FP44 (exp2f, fabsf, log2f, sqrtf); bit4; uns20; memcpy3 | crossover + band gains |
| `registry.c` | 57 | 45 | 0/31 | CTL | KEEP | uns5; str1 | X-macro table of module pointers (function-pointer tables), 57 lines |
| `registry.def` | 9 | 8 | - | build time | KEEP | - | X-macro list of the 8 devices |

### src/json (4 files, 865 lines, 731 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `json_read.c` | 512 | 440 | 120/403 | SRV, CTL | PWH | FP4 (isfinite); bit22; uns44; mem3/3; fmt3; parse1; str4; memcpy4; flexarr; recursion | recursive descent (parse_value <-> parse_container), arena malloc, strtod (:133), flexible array (:38) |
| `json_write.c` | 295 | 251 | 30/233 | SRV, CTL | PWH | FP6 (fabs, floor, isfinite); uns22; mem2/2; fmt5; parse2; str3; memcpy1 | growing buffer; shortest number by snprintf %.*g + strtod loop (:233-262) |
| `utf8.c` | 37 | 33 | 0/32 | SRV, CTL | PORT | uns14 | byte checks |
| `utf8.h` | 21 | 7 | - | (header) | PORT | uns3 | with utf8.c |

### src/midi (2 files, 315 lines, 244 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `control.c` | 247 | 195 | 96/171 | MIDI + CTL | PWH | FP3; bit2; uns17; icall6; thr10; mem2/3; str3; memcpy2 | one mutex; sink callbacks (function pointers) |
| `parser.c` | 68 | 49 | 0/47 | MIDI | PORT | bit2; uns7; memcpy1 | byte state machine, 68 lines: good first port |

### src/mixer (1 file, 1,610 lines, 1,253 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `mixer.c` | 1610 | 1253 | 61/1137 | RT; create/destroy CTL and OFFLINE (renderer) | PWH | FP107 (cos, fabsf, sin, sqrt); bit95; uns214; icall3; mem2/3; memcpy22 | only create/destroy memory and 3 indirect calls (insert processors) need C; float-bit tricks in meters (:282-289) |

### src/os/linux/audio (5 files, 2,642 lines, 2,032 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `alsa_backend.c` | 1602 | 1280 | 980/1169 | RT audio thread, bm-cap<n>, bm-alsa supervisor, CTL | KEEP | FP13; bit11; uns186; icall4; atomic134 [acq/rlx/rel]; thr24; clk9; io10; mem12/17; fmt3; str7; memcpy17; volatile | RT device loop, 134 atomic uses, thread creation; device choice/timing statistics could be split out later |
| `alsa_io.h` | 168 | 76 | - | (header) | KEEP | uns26; fnptr18 | ops tables of PCM and syscall function pointers, used by the simulators |
| `alsa_kernel.c` | 701 | 553 | 318/504 | RT + CTL | KEEP | bit26; uns40; union1; atomic2 [seq_cst]; io29; mem2/2; fmt7; parse2; str12; memcpy13; OS: fcntl.h, poll.h, sound/asound.h, sys/ioctl.h, time.h, unistd.h | SNDRV ioctls, kernel structs/unions, poll, sscanf of /proc |
| `pcm_convert.c` | 123 | 106 | 0/104 | RT, capture threads | PORT | FP3 (lrint); bit22; uns51 | strided int16/24/32 <-> float, lrint; shifts |
| `pcm_convert.h` | 48 | 17 | - | (header) | PORT | uns7 | with pcm_convert.c |

### src/os/linux/midi (3 files, 606 lines, 477 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `rawmidi.c` | 429 | 352 | 234/303 | MIDI | KEEP | bit12; uns16; thr12; clk7; io7; mem2/4; fmt3; parse1; str6; memcpy2; layout; qsort; OS: fcntl.h, poll.h, sys/inotify.h, unistd.h | poll + inotify loop, alignment cast of inotify_event |
| `rawmidi.h` | 40 | 21 | - | (header) | KEEP | uns3; fnptr3 | 3 function pointers |
| `rawmidi_kernel.c` | 137 | 104 | 82/89 | MIDI, CTL | KEEP | bit5; uns9; io12; fmt2; memcpy8; OS: fcntl.h, sound/asound.h, sys/ioctl.h, time.h, unistd.h | rawmidi ioctls |

### src/os/macos/audio (3 files, 1,377 lines, 1,250 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `coreaudio.c` | 748 | 681 | 433/632 | CoreAudio IOProc (RT) + bm-ca-silence + bm-ca-monitor | KEEP | FP1 (fabs); bit28; uns125; atomic102 [rlx]; thr4; clk12; io1; mem2/9; fmt2; str8; memcpy13; layout; goto12; OS: CommonCrypto/CommonDigest.h, mach/mach_time.h | CoreAudio, 102 atomic uses, mach time |
| `coreaudio_hal.c` | 570 | 525 | 337/485 | RT callback + CTL | KEEP | libm (fabs, round); bit6; uns50; atomic14 [seq_cst]; thr4; clk2; mem5/14; str1; memcpy3; layout; goto10; OS: CoreFoundation/CoreFoundation.h, pthread.h, unistd.h | CoreAudio HAL / aggregate devices, CoreFoundation, pthread |
| `coreaudio_io.h` | 59 | 44 | - | (header) | KEEP | uns7; fnptr6; atomic1 [seq_cst]; OS: CoreAudio/CoreAudio.h | driver vtable, AudioBufferList |

### src/os/macos/desktop (2 files, 227 lines, 205 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `Daemon.swift` | 124 | 112 | - | menu bar app process | KEEP | - | Swift |
| `MenuApp.swift` | 103 | 93 | - | menu bar app process | KEEP | - | Swift |

### src/os/macos/midi (1 file, 430 lines, 366 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `coremidi.c` | 430 | 366 | 282/312 | MIDI + CoreMIDI callback | KEEP | uns22; thr28; clk6; mem2/6; fmt1; str2; memcpy2; layout; qsort; OS: CoreMIDI/CoreMIDI.h, mach/mach_time.h, pthread.h, time.h | CoreMIDI, pthread cond |

### src/os/macos/privacy (3 files, 155 lines, 127 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `capture_auth.h` | 9 | 4 | - | (header) | KEEP | - | Objective-C adapter |
| `capture_auth.m` | 61 | 52 | 23/43 | CTL | KEEP | bit2; str1; OS: Security/AuthSession.h, unistd.h | AVFoundation, Security, blocks |
| `capture_auth_internal.h` | 85 | 71 | 39/61 | (header) | KEEP | fnptr4 | Objective-C blocks |

### src/os/posix (1 file, 1,015 lines, 852 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `platform_posix.c` | 1015 | 852 | 713/789 | all | KEEP | bit42; uns69; atomic10 [acq]; thr50; clk6; io58; mem5/9; fmt1; str5; memcpy8; flexarr; volatile; OS: arpa/inet.h, dirent.h, fcntl.h, ifaddrs.h, net/if.h, netinet/in.h, netinet/tcp.h, poll.h, pthread.h, sched.h, signal.h, sys/mman.h, sys/resource.h, sys/socket.h, sys/stat.h, sys/statvfs.h, sys/types.h, time.h, unistd.h | pthreads, signals, mlockall, sockets, files: this IS the host layer |

### src/playback (3 files, 1,810 lines, 1,472 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `playback.c` | 1098 | 880 | 641/789 | bm-play reader + RT (bm_playback_rt_read) + CTL | PWH | FP17; bit2; uns124; atomic92 [acq/rlx/rel]; thr46; clk4; spsc22; mem5/9; str1; memcpy11; goto3 | mutex/cond + 92 atomic uses; the reader and the fades/loop maths separate cleanly only after a split |
| `replay_log.c` | 429 | 353 | 111/320 | bm-play, OFFLINE | PWH | bit21; uns70; io8; mem3/6; str1; memcpy2 | binary search over 24-byte records; wrapping hash (:243) |
| `take_files.c` | 283 | 239 | 125/221 | CTL (open); bm-play / OFFLINE (fades) | PWH | FP7; bit3; uns40; io5; mem1/2; fmt2; str9; memcpy6; qsort | qsort; fade functions (:240-283) are pure |

### src/recorder (3 files, 1,968 lines, 1,553 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `recorder.c` | 948 | 743 | 493/679 | RT (bm_recorder_rt_write) + bm-rec + CTL | PWH | FP9; bit12; uns132; atomic71 [acq/rlx]; thr12; clk2; io24; spsc16; mem5/5; fmt4; str5; memcpy5 | ring transactions, 71 atomic uses, marker files, small JSON writer (sb_*) |
| `recover.c` | 411 | 326 | 282/310 | CTL (session open) | PWH | bit13; uns67; clk1; io24; mem3/8; fmt1; str8; memcpy4; qsort | file sequence, qsort |
| `rf64.c` | 609 | 484 | 236/456 | bm-rec, bm-export, bm-play, OFFLINE | PWH | bit31; uns143; io23; mem4/9; str8; memcpy10 | header build/parse are pure byte code (:84-:180); pwrite/fsync |

### src/render (1 file, 915 lines, 744 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `render.c` | 915 | 744 | 330/689 | OFFLINE (bm-export) | PWH | FP6; bit33; uns108; icall6; mem7/13; fmt5; memcpy5 | drives mixer.c; calls processors through vtables; malloc |

### src/resample (2 files, 865 lines, 649 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `drift.c` | 599 | 454 | 255/378 | capture thread (push) + RT (pull) | PWH | FP64 (fabs, floor); bit1; uns70; atomic88 [rlx]; spsc10; mem2/2; memcpy6; volatile | DLL/PI controller in double is pure; seqlock of atomics (:208-245) and ring stay C |
| `resample.c` | 266 | 195 | 26/176 | RT; create CTL | PWH | FP56 (fabs, llrint, pow, sin, sqrt); bit13; uns70; mem3/3; memcpy4; volatile | 3 allocations in create; 48-bit fixed-point position |

### src/server (18 files, 5,320 lines, 4,421 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `arrange_routes.c` | 255 | 210 | 87/194 | SRV | PWH | bit1; uns37; mem2/3; str2; memcpy2 | malloc |
| `base64.c` | 56 | 51 | 0/49 | SRV | PORT | bit23; uns20 | shifts and masks |
| `base64.h` | 24 | 8 | - | (header) | PORT | uns4 | with base64.c |
| `commands.c` | 1776 | 1542 | 23/1443 | SRV | PWH | FP16 (floor); bit39; uns142; fnptr1; io2; fmt3; str22; memcpy10; variadic | only 2 platform calls (:1271-1272); dispatch table {name, fn} (:1558); variadic error reply (:51) |
| `conn.c` | 547 | 464 | 280/456 | SRV | PWH | bit2; uns44; io14; mem4/7; fmt2; str2; memcpy4 | sockets, output queue (malloc), file streaming, OkCore http.h |
| `dirs.c` | 125 | 105 | 57/94 | SRV | PWH | uns11; io3; mem1/1; str3; memcpy3; qsort | directory listing callback, qsort |
| `export_routes.c` | 408 | 356 | 126/338 | SRV | PWH | FP1; uns29; mem5/5; fmt15; str2; memcpy2 | malloc; 15 snprintf |
| `http.c` | 85 | 71 | 0/68 | SRV | PORT | uns14; fmt2; str3 | Host/Origin policy: text comparison |
| `http.h` | 32 | 8 | - | (header) | PORT | uns2 | with http.c |
| `messages.c` | 644 | 565 | 143/557 | SRV | PWH | FP5 (floor, isfinite, log10f); bit2; uns31; io1; mem6/6; str8; memcpy1 | builds JSON; malloc for listings; 1 bm_fs_home |
| `meter_frame.c` | 88 | 80 | 0/78 | SRV | PORT | FP2 (log10f, lrintf); bit2; uns20; memcpy1 | binary frame; log10f + lrintf |
| `meter_frame.h` | 36 | 19 | - | (header) | PORT | FP1; uns6 | with meter_frame.c |
| `server.c` | 547 | 444 | 182/433 | SRV (bm-http) | PWH | bit6; uns32; atomic4 [seq_cst]; thr2; clk4; io8; mem6/7; str3; memcpy2 | poll loop, thread start, connection list |
| `server_private.h` | 305 | 196 | - | (header) | PWH | FP2; uns49; atomic1 [seq_cst]; flexarr | connection/server structs, 1 atomic flag, flexible array (:64) |
| `sha1.c` | 59 | 50 | 0/48 | SRV | PORT | bit26; uns25; memcpy1 | wrapping u32 add, rotates |
| `sha1.h` | 13 | 6 | - | (header) | PORT | uns2 | with sha1.c |
| `ws.c` | 233 | 196 | 36/190 | SRV | PWH | bit20; uns47; mem1/1; str1; memcpy5 | frame parser is pure; one allocation and free for the message buffer |
| `ws.h` | 87 | 50 | - | (header) | PWH | uns22 | with ws.c |

### src/session (9 files, 2,027 lines, 1,725 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `model_json.c` | 310 | 270 | 0/262 | SRV, CTL | PORT | FP1; uns27; str6; memcpy1 | writes model parts through bm_json_out |
| `model_json.h` | 50 | 23 | - | (header) | PORT | uns8 | with model_json.c |
| `session_clone.c` | 156 | 140 | 102/123 | bm-clone | PWH | bit3; uns2; io24; mem2/3; str15 | file copy tree |
| `session_file.c` | 776 | 674 | 366/653 | CTL | PWH | FP6; uns89; clk1; io13; mem0/2; fmt2; str8; memcpy4; variadic | model <-> JSON; variadic warning (:190) |
| `session_list.c` | 261 | 217 | 106/201 | CTL, SRV | PWH | uns19; io8; mem1/2; fmt1; str6; memcpy3; qsort | directory listing, qsort |
| `session_private.h` | 22 | 13 | - | (header) | PWH | uns1 | shared by the session files |
| `take_delete.c` | 86 | 67 | 55/55 | CTL | PWH | uns8; clk1; io7; mem1/2; fmt2; str1 | rename to trash, remove |
| `take_edits.c` | 231 | 199 | 134/191 | CTL | PWH | bit1; uns23; io2; mem4/3; str1; memcpy7; qsort | span algebra is pure; malloc-grown lists, qsort |
| `take_mix.c` | 135 | 122 | 54/111 | CTL | PWH | FP3 (fabs, isfinite); bit1; uns26; io3; mem0/1; memcpy1 | small table + JSON file |

### src/transport (2 files, 295 lines, 239 code)

| File | Lines | Code | Host fn | Thread | Class | Features | Notes |
|---|--:|--:|--:|---|---|---|---|
| `source_fade.c` | 42 | 35 | 0/33 | RT | PORT | FP7; uns9; memcpy1 | crossfade kernel, 42 lines: good first float kernel |
| `transport.c` | 253 | 204 | 0/201 | CTL | PORT | FP1; uns10; memcpy4 | pure state machine: best integer-only first port |

### include/breadmix (31 files, 6,144 lines, 2,227 code)

Class follows the implementing file. Whatever its class, a header must stay available as C while tests or KEEP-C code include it.

| Header | Lines | Code | Module | Class | Features |
|---|--:|--:|---|---|---|
| `bm_app.h` | 775 | 266 | engine | PWH | FP13; uns121; fnptr1 |
| `bm_arrange.h` | 125 | 61 | arrange | PWH | uns20 |
| `bm_audio_backend.h` | 213 | 101 | backend / os | KEEP | FP1; bit3; uns31; fnptr8 |
| `bm_audio_dummy.h` | 125 | 48 | backend | PWH | FP3; uns17; fnptr1 |
| `bm_automation.h` | 177 | 51 | automation | PWH | FP2; bit2; uns13 |
| `bm_ctl.h` | 378 | 100 | core | KEEP | FP2; bit1; uns21; union2; queue API |
| `bm_edits.h` | 83 | 36 | session | PWH | uns7 |
| `bm_engine.h` | 125 | 50 | engine | PWH | FP2; uns10 |
| `bm_export.h` | 208 | 113 | export | PWH | FP3; bit1; uns33; fnptr3 |
| `bm_fx.h` | 157 | 32 | fx | PWH | FP1; uns3; fnptr1 |
| `bm_insert.h` | 172 | 71 | core | PWH | FP4; uns25; fnptr8 |
| `bm_json.h` | 126 | 53 | json | PWH | FP4; bit1; uns9 |
| `bm_meters.h` | 90 | 50 | core | PORT | FP8; uns10 |
| `bm_midi.h` | 120 | 41 | midi | PWH | FP2; uns10; fnptr3 |
| `bm_midi_backend.h` | 105 | 39 | backend / os | KEEP | uns6; fnptr6 |
| `bm_mixer.h` | 272 | 40 | mixer | PWH | FP3; uns6 |
| `bm_model.h` | 379 | 163 | core | PORT | FP14; uns67 |
| `bm_platform.h` | 354 | 137 | os/posix | KEEP | bit10; uns35; fnptr3; 60 host functions |
| `bm_playback.h` | 352 | 119 | playback | PWH | FP3; uns46 |
| `bm_recorder.h` | 206 | 68 | recorder | PWH | FP4; uns33 |
| `bm_render.h` | 208 | 60 | render | PWH | FP1; uns14; fnptr1 |
| `bm_resample.h` | 178 | 58 | resample | PWH | FP6; uns27 |
| `bm_rf64.h` | 162 | 46 | recorder | PWH | bit1; uns19 |
| `bm_ring.h` | 135 | 40 | core | KEEP | uns22; ring API |
| `bm_server.h` | 88 | 28 | server | PWH | uns6 |
| `bm_session.h` | 113 | 40 | session | PWH | uns6 |
| `bm_source_fade.h` | 76 | 29 | transport | PORT | FP9; uns8 |
| `bm_take_mix.h` | 65 | 31 | session | PWH | FP2; uns17 |
| `bm_transport.h` | 208 | 65 | transport | PORT | uns16 |
| `bm_types.h` | 297 | 168 | core | PORT | FP21 (log10f, lrintf, powf, sqrtf); uns4 |
| `bm_util.h` | 72 | 23 | core | PWH | uns6 |

### Feature totals over the non-KEEP-C files (src + include)

| Feature | Files | Raw lines in those files |
|---|--:|--:|
| float / double | 66 | 30,145 |
| bit operators or shifts | 54 | 28,227 |
| unsigned / size_t types | 104 | 36,924 |
| function-pointer declarations | 12 | 10,193 |
| unions | 3 | 2,099 |
| stdatomic | 11 | 12,427 |
| malloc family | 40 | 25,027 |
| printf family | 23 | 17,893 |
| strtod / strtoul / sscanf | 3 | 1,363 |
| C string functions | 35 | 22,635 |
| memcpy / memset / memmove | 52 | 29,412 |
| own variadic functions | 5 | 9,356 |
| flexible array members | 3 | 6,647 |
| goto | 2 | 1,654 |
| qsort | 5 | 1,311 |

## 3. Public contracts and tests

### Contracts

31 headers in `include/breadmix/`, all plain C with `extern "C"` guards. Handles are opaque pointers (`bm_mixer *`, `bm_ring *`, ...), results are `BM_OK` or a negative `bm_err`, and output goes through pointers. Functions marked `GLUE` in a header are called across modules and "their names, parameters and meaning stay" (ARCHITECTURE.md section 14, rule 2).

Not opaque, so layout is part of the contract: `bm_model` and its parts (`bm_model.h`), `bm_ctl_msg`, `bm_mix_io`, `bm_mixer_config`, `bm_meter_snapshot`, `bm_audio_block`, `bm_insert_chain` / `bm_processor` / `bm_processor_vtbl`, `bm_wav_format`, `bm_take_files`, `bm_edits`, `bm_auto_event`, `bm_ws_rx`.

| Module | Non-static functions in `.c` | Called by tests | Called by other modules | Headers |
|---|--:|--:|--:|---|
| core | 77 | 76 | 68 | `bm_types bm_util bm_ring bm_ctl bm_model bm_insert bm_meters` |
| os/posix | 60 | 55 | 52 | `bm_platform` |
| engine | 88 | 81 | 70 | `bm_app bm_engine` |
| mixer | 9 | 9 | 7 | `bm_mixer` |
| resample | 14 | 13 | 7 | `bm_resample` |
| fx | 20 | 6 | 7 | `bm_fx`, private `fx_private.h` |
| recorder | 28 | 27 | 18 | `bm_recorder bm_rf64` |
| playback | 28 | 23 | 23 | `bm_playback` |
| transport | 18 | 18 | 17 | `bm_transport bm_source_fade` |
| automation | 16 | 14 | 9 | `bm_automation`, private `autolog_format.h` |
| midi | 10 | 10 | 7 | `bm_midi` |
| arrange | 32 | 30 | 8 | `bm_arrange`, private `peaks.h autoindex.h` |
| render | 5 | 5 | 3 | `bm_render` |
| export | 20 | 11 | 13 | `bm_export`, private `export_private.h` |
| json | 33 | 30 | 30 | `bm_json`, private `utf8.h` |
| session | 45 | 26 | 40 | `bm_session bm_edits bm_take_mix`, private `model_json.h` |
| server | 74 | 21 | 4 | `bm_server`, private `http.h ws.h sha1.h base64.h meter_frame.h` |
| backend | 15 | 14 | 6 | `bm_audio_backend bm_audio_dummy bm_midi_backend` |
| os/linux (audio + midi) | 11 | 10 | 2 | private `alsa_io.h pcm_convert.h rawmidi.h` |
| os/macos (audio + midi, `.c` only) | 5 | 5 | 2 | private `coreaudio_io.h` |
| **total** (without `main`) | **608** | **484** | | |

### How tests link

- Each `tests/test_*.c`, `tests/os/<os>/test_*.c` (and `.m` on macOS) is one program: `cc ... -Itests test.c libbreadmix.a libbreadmix-lame ... -lm` (`Makefile`, rule `$(BUILD)/tests/%`). All objects of `src/` except `src/daemon` are in `libbreadmix.a`.
- So a port must keep **C symbols with the same names, signatures and struct layouts**. OkLang exports `int ok_fn_<name>(..., T *ok_out)`; every ported public function needs a C wrapper named `bm_*`, or the emitter needs an export-name option.
- **14 of the 95 Linux test programs include private headers** from `src/`: `test_ws test_http test_sha1 test_base64 test_server_meter` (server), `test_arrange test_arrange_auto test_arrange_long test_arrange_peaks` (arrange), `os/linux/test_alsa test_alsa_convert test_alsa_kernel test_alsa_sim test_rawmidi`. On macOS also `test_coreaudio_sim test_coreaudio_list test_capture_auth`. Their private functions are contract too.
- **Link-time spies**, three programs replace library functions by defining them:
  - `tests/test_engine.c`: `bm_mixer_rt_apply`, `bm_mixer_rt_process`, `bm_mixer_rt_collect_meters`, `bm_recorder_rt_write`, `bm_automation_rt_capture`, `bm_playback_rt_read`
  - `tests/test_automation_replay.c`: `bm_playback_rt_read`
  - `tests/test_playback_roundtrip.c`: `bm_automation_rt_capture`

  This works only while those functions live in archive members nothing else in the test pulls in. Keep one object per module.
- `tests/test_fx_extension.c` checks that a device works from only `fx.c` and its own file, without registry or engine.
- Several tests run the real daemon binary (`os/posix/test_breadmixd`, `test_integration_kill`).

### Which tests cover which module

From `FILES=<path> tools/test/check.sh plan` (dry run) on this commit. Any path under `src/core/ src/engine/ src/backend/ src/os/posix/` routes to **all** tests.

| Module changed | Programs | Named for the module (the rest reach it through headers) |
|---|--:|---|
| mixer | 11 | `test_mixer` `test_mixer_bench` `test_mixer_buses` `test_mixer_groups` `test_mixer_inserts` `test_mixer_sidechain` `test_mixer_soak` |
| resample | 3 | `test_resample` `test_resample_drift` `os/linux/test_alsa_sim` |
| recorder | 32 | `test_recorder` `test_recorder_long` `test_recover` `test_rf64` `os/posix/test_recover_crash` |
| json | 20 | `test_json` |
| session | 31 | `test_session` `test_session_buses` `test_session_groups` `test_session_inserts` `test_edits` `test_take_mix` `os/posix/test_session_kill` |
| arrange | 6 + `arrange.mjs` | `test_arrange` `test_arrange_auto` `test_arrange_long` `test_arrange_peaks` `test_arrange_rig` `test_arrange_server` |
| export | 2 | `test_export` `test_export_server` |
| fx | 55 | `test_fx` `test_fx_contour` `test_fx_dynamics` `test_fx_extension` `test_fx_filter` `test_fx_fxrack` `test_fx_limiter` `test_fx_sidechain` |
| render | 8 | `test_render` `test_render_buses` `test_render_groups` `test_render_inserts` `test_render_playback` `test_render_sidechain` |
| server, third_party/okcore | 18 | `test_server` `test_server_buses` `test_server_groups` `test_server_inserts` `test_server_meter` `test_server_sidechain` `test_http` `test_ws` `test_sha1` `test_base64` `os/posix/test_breadmixd` |
| midi | 6 | `test_midi_control` `test_midi_e2e` `test_midi_parser` `os/linux/test_rawmidi` |
| automation | 28 | `test_automation_log` `test_automation_mid` `test_automation_replay` `os/posix/test_automation_kill` `os/posix/test_automation_long` |
| playback | 18 | `test_playback` `test_playback_app` `test_playback_log` `test_playback_long` `test_playback_loop` `test_playback_roundtrip` `test_playback_server` `test_playback_slow` |
| transport | 4 | `test_transport` `test_source_fade` |
| daemon | 2 | `os/posix/test_breadmixd`, `os/posix/test_integration_kill` |
| Linux audio | 4 | `os/linux/test_alsa test_alsa_convert test_alsa_kernel test_alsa_sim` |
| Linux MIDI | 1 | `os/linux/test_rawmidi` |
| core, engine, backend, os/posix | 95 | everything |

## 4. Measuring tools and benchmarks

### What exists

| Tool | What it gives | Use for C vs OkLang |
|---|---|---|
| `tests/test_mixer_bench.c` | us/block, worst, ns/frame, load for 64 tracks + 8 buses, blocks 64-2048, 48 and 96 kHz, three loads; `BM_BENCH_MS=500` for steadier runs | **Ready as it is**; best single benchmark |
| `tests/test_resample.c`, `resampler_speed` (:414) | x real time, 8 channels, 48 taps | ready, short run |
| `tests/test_fx.c`, `devices_run_faster_than_realtime` (:471) | x real time for each of the 8 devices, stereo 48 kHz | ready, one second of audio: lengthen it for a comparison |
| `tests/test_resample_drift.c` | wall time of simulated hours (`BM_TEST_DRIFT_HOURS`) | accuracy rather than speed |
| `tests/test_mixer_soak.c` | NaN/denormal/slowdown checks and bit-equality at checkpoints; `BM_SOAK_HOURS`, `BM_SOAK_TRACKS` | equivalence |
| `make soak` | 8 h x 16 tracks, `breadmixd --backend dummy --mode fast --duration 28800 --tracks 16 --exercise --no-server` | whole engine throughput (`time` it) |
| `make test`'s smoke run, `make smoke` | the same for 600 s of audio | quick regression |
| `make test-long`, `BM_TEST_LONG=1` | recorder, playback, automation, arrangement and daemon at 8 h, block-time percentiles in `test_integration_long`; ~15 min, ~80 GB | disk path and memory |
| `tests/os/linux/test_rt_faults.c` | page faults on the audio thread must be 0 | essential: catches hidden allocation or untouched memory |
| `bm_engine_get_stats` (`load`, `load_peak`), status message | live block load | on real cards |
| `tools/hw/run.sh hwrun.mjs wavstat.py clockwatch.py load.sh` | runs on real sound cards | final check by hand |

Recorded baselines (GCC 16 `-O2`, Core Ultra 9 275HX, busy machine): mixer at 48 kHz / 256 frames **43.9 us** typical, **78.1 us** full, **175.2 us** moving (`docs/notes/b-mixer.md`; Clang 23 is noted as 1.3-1.6x faster when nothing moves). Resampler 640-750x real time for 8 channels (`docs/notes/a-resampler.md`). Whole audio-thread block in 8 h runs: mean 16.7 and 21.8 us (`docs/notes/integration.md`).

There is **no benchmark today** for PCM conversion, ring, JSON, meter frames, RF64 or peaks.

### Kernels worth benchmarking

| # | Kernel | Entry point | Drive it alone with | Stresses |
|---|---|---|---|---|
| 1 | Source fade | `bm_fade_mix` `src/transport/source_fade.c:8` | two buffers of noise | smallest real float loop; `test_source_fade` |
| 2 | PCM conversion | `bm_pcm_to_float` / `bm_pcm_from_float` `src/os/linux/audio/pcm_convert.c:39,81` | strided buffers, all formats and channel counts; pure functions | int/float conversion, shifts, `lrint`, strides; `test_alsa_convert` |
| 3 | Mixer block | `bm_mixer_rt_process` `src/mixer/mixer.c:1561`; inner loops `k_add k_add_ramp k_set k_scale` `:166-:213`, `k_sanitize :258`, `meter_acc :329` | `test_mixer_bench.c` | vectorised float loops, ramps |
| 4 | Resampler | `bm_resampler_process` `src/resample/resample.c:199` with `bm_resampler_needed` `:171` | `resampler_speed` | FIR dot product, fixed point |
| 5 | SVF / EQ | `fx_svf_hp/lp/ap/split` `src/fx/fx.c:161-:199`; `cut_tick`, `filter_run` `src/fx/filter.c:59,156`; `run` `src/fx/contour.c:82` | `fxt_make` / `fxt_run` in `tests/test_fx_util.h`, types `filter`, `contour` | recursive float state, not vectorisable |
| 6 | Compressor | `compressor_run` `src/fx/compressor.c:81` (also `glue_run` `glue.c:171`, `multiband_run` `multiband.c:214`) | same, type `compressor` | fast log2/exp2 with float bits, branches |
| 7 | Limiter | `limiter_run` `src/fx/limiter.c:199` | same, type `limiter` | look-ahead ring, masks |
| 8 | Ring buffer | `bm_ring_write` / `read` / `wtx_*` / `rtx_*` `src/core/ring.c:121-:216` | one thread, then producer + consumer as in `test_ring` | cost of the host-call boundary if the ring stays C |
| 9 | JSON | `bm_json_parse` `src/json/json_read.c:356`; writer `src/json/json_write.c` | a `session.json` and a `state` message in memory | recursion, text, number formatting |
| 10 | Meter frame | `bm_meter_merge`, `bm_meter_frame` `src/server/meter_frame.c:28,61` | a filled `bm_meter_snapshot`; `test_server_meter` | `log10f`, byte packing |
| 11 | RF64 | `bm_rf64_build_header` / `parse_header` `src/recorder/rf64.c:84,129` (pure); `bm_rf64_write` + `drain` `:348,:337` | header in memory; writer on tmpfs, 16 writers x 256 frames | S24 packing, 64-bit sizes, host I/O |
| 12 | Peaks | `scan` `src/arrange/peaks.c:61` (static), `bm_pk_feed` `:321`, `bm_pk_query` `:472` | a generated RF64 on tmpfs | integer min/max over sample bytes: fits the v0.7 `Bytes` model best |
| 13 | Protocol bytes | `bm_sha1` `sha1.c:40`, `bm_base64_encode` `base64.c:6`, `bm_ws_rx_feed` `ws.c:161` | memory buffers | wrapping u32, XOR unmasking |
| 14 | Engine block | `bm_engine_process` `src/engine/engine.c:874` | `breadmixd --mode fast`, or `bm_audio_dummy_step` | end to end, with real queues |

Compare outputs bit for bit first (same input, C and OkLang), then time; both compilers, `-O2 -ffp-contract=off` as in the Makefile. Existing exact-value tests (`test_mixer`, `test_resample`, `test_alsa_convert`, `test_fx*`) work as the oracle.

## 5. Classification: reasons and borderline cases

The class of every file is in the tables of section 1; totals are in section 0.

**Why each KEEP-C group stays**

| Group | Reason |
|---|---|
| `src/os/posix` | pthreads, signals, `mlockall`, sockets, files, clocks: this is the host layer everything else calls |
| `src/os/linux` (except `pcm_convert`) | SNDRV and rawmidi ioctls and kernel structs, poll, inotify, realtime device loop with atomics |
| `src/os/macos` | CoreAudio, CoreMIDI, CoreFoundation, Objective-C, Swift |
| `src/core/ring.c`, `ctl.c` | lock-free SPSC queues with explicit memory order |
| `src/export/export_mp3.c` | LAME API |
| `src/fx/registry.c` + `.def` | table of C function pointers built by X-macro |
| `src/backend/backends.c`, `dummy_midi.c` | factories returning C vtables; `dummy_midi.c` is almost all locks and atomics |

**How sensitive the split is:** 13 PORT-WITH-HOST files need C only for malloc/free or for calling processor function pointers: `core/insert.c`, `export/export_wav.c`, `fx/fx.c`, `fx/fxrack.c`, `fx/limiter.c`, `json/json_read.c`, `json/json_write.c`, `mixer/mixer.c`, `render/render.c`, `resample/resample.c`, `server/arrange_routes.c`, `server/export_routes.c`, `server/ws.c`. Together 5,505 lines, of which 962 code lines are in functions that allocate. If OkLang or its platform library provides buffers and records on the heap, these become plain PORT (apart from the indirect calls) and the PORT share of src/ + include/ rises from 10.0% to 22.2%.

**Borderline calls to revisit**

- `src/os/linux/audio/alsa_backend.c` (1,602 lines, KEEP-C): device choice, common rates and timing quantiles are pure and could be split out; the realtime loop is not.
- `src/backend/dummy_audio.c` (600, PORT-WITH-HOST): 331 of 455 function lines touch the host. Leaving it in C is reasonable; the generators must stay bit-identical either way, tests depend on them.
- `src/playback/playback.c`, `src/recorder/recorder.c`, `src/resample/drift.c`: atomics and logic are interleaved. Plan a C-side split first, then port the logic half.
- `src/engine/app.c`: 2,814 of 4,663 function lines sit in functions that lock, allocate, sleep, log or touch files. Many are small public wrappers (lock, call, unlock) that could stay as the C face of an OkLang core.
- `src/fx/registry.c`: ports easily if OkLang gets function values or static tables.

**A sensible order, from what the code allows:** `transport.c`, `midi/parser.c`, `sha1.c`, `base64.c`, `utf8.c`, `ws.c` (integers and bytes) -> `source_fade.c`, `pcm_convert.c`, `meter_frame.c` (first floats, small, exact tests) -> `fx/*`, `resample.c`, `mixer.c` -> `rf64.c`, `peaks.c`, logs -> `json`, `session`, `server` -> `engine.c`, `recorder.c`, `playback.c` -> `app.c`, `main.c`.

## 6. Build facts a port must preserve

- **One Makefile, sources by wildcard.** `find src -name '*.c'` minus `src/os/*` and `src/daemon/*`, plus `src/os/posix` and `src/os/linux` or `src/os/macos` by `uname -s`, plus `third_party/okcore/src/ok_web.c`, go into `build/libbreadmix.a`; the daemon is `build/breadmixd`. `.ok` sources need a new rule (`ok emit` to C under `$(BUILD)`, then compile); nothing in the Makefile knows generated sources yet.
- **Flags:** `-std=c11 -O2 -g -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla -Werror -ffp-contract=off -pthread`. No `-march`, no `-ffast-math`. Checked in a scratch directory: the C that `ok` and `ok-opt` v0.7 emit for `systems/base/{audio,image,disk}.ok` compiles cleanly with these warning flags and `-DOK_NO_MAIN` under GCC 16.2.1 and Clang 23.1.5.
- **Eager binding:** `-Wl,-z,now` on Linux so the audio thread never resolves `sin` or `powf` at first call. Runtime helpers of the port must not undo this.
- **Offline build:** no downloads, no package manager. Vendored inputs only, pinned by checksum: OkCore 0.5.0 (`include/ok/http.h`, `src/ok_web.c`, `LICENSE`, `VERSION`, `SHA256SUMS`, `NOTICE.md`; upstream commit `4c4dd84a...`; refreshed with OkCore's `make vendor-http DEST=...`, which refuses to overwrite edited files) and LAME 3.100 (archive + `SHA256`, built by `tools/build/lame.sh` as `libbreadmix-lame`). The OkLang compiler is one C file without dependencies, so the same pattern fits (`third_party/oklang/`, built with the host `cc`). "No external build dependencies beyond the system toolchain" is hard rule 1.
- **Lint:** `make lint` (inside `make test` and `make check`) fails on OS headers in `include src tests third_party/okcore` outside `src/os/` and `tests/os/`. It does not scan `build/`. Emitted C for programs using `File` includes `<unistd.h>` and `<sys/types.h>`, so it would fail lint if checked in under `src/`; the pure example includes only standard headers. `bm_file_*` through host functions also keeps the test fault hooks (`bm_fs_set_fault_hook`), which direct `read_at` / `write_at` would bypass.
- **Compilers:** GCC and Clang must both pass without warnings (`make CC=clang BUILD=build-clang test`).
- **Sanitizers:** `make san` (`-O1`, address + undefined, no recovery, `build-san/`) and `make tsan` (`-O1`, thread, `build-tsan/`) run the whole of `make test`. Generated C must be clean, and all allocation and atomics must stay visible to them.
- **macOS:** Darwin uses the `posix` + `macos` directories, `.m` with `-fobjc-arc -fblocks`, eight frameworks, `-DBM_HAVE_COREAUDIO` / `-DBM_HAVE_COREMIDI` by presence of the files, and an Info.plist section in the binary. `make build` makes the menu bar app for macOS 13+ with a nested make using `MACOSX_DEPLOYMENT_TARGET`: generated C must respect that, and the `ok` compiler itself must build and run on macOS (its README says it was tested on Linux x86_64 only).
- **Conditional compilation:** `-DBM_HAVE_RENDER` for `export_render.c` when `src/render/*.c` exists. **That wildcard looks for `.c` files**: moving `render.c` to `.ok` without changing it would silently make exports answer `unsupported`.
- **`make dist`** ships the daemon, `lib/`, `web/`, `docs/` and third-party notices; an OkLang licence notice joins them if its code is embedded.
- **`make check-plan` routing** (`tools/test/check.sh`, `route_path`): module directory or header -> its tests plus every program including its headers; `src/core`, `src/engine`, `src/backend`, `src/os/posix`, shared headers, `Makefile` and **any unknown path** -> all 95 programs. A `src/mixer/*.ok` file routes to the mixer already, because the patterns match by directory. A vendored compiler directory is unknown, so it runs everything, which is right until a rule and a `selftest.sh` line are added.
- **Realtime rules** (ARCHITECTURE.md section 2, rule 3): no lock, allocation, blocking call or logging on the audio thread; all memory allocated and touched before start (`bm_mem_touch`, checked by `test_rt_faults`).

## 7. Limits of this inventory

- Construct counts come from patterns after stripping comments and strings, not from a compiler's syntax tree. Bit-operator counts are the least exact.
- "Host fn" counts a whole function once it contains one host call, so it overstates what must stay C; it also misses functions that reach the host only through another function.
- Thread labels name where the code is meant to run. Files with create/destroy and realtime entry points run on both.
- macOS files were read and counted, not built or tested.
- PORT means "no OS need". It does not mean "expressible in OkLang v0.7".
