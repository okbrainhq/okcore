# BreadMix port waves after K3d

Read-only plan, 2026-12-24. Read: BreadMix `oklang-port` at `0b128da`; OkCore `oklang-v08` at `6205def`; the unmerged K3b (`9588b26`) and K3c (`db2a898`); proposal v2; the notes of K3a to K3c; the reviews named in the task, plus the reviews of P2d and P2e and the REC-1 report. K3d does not exist yet: what it can do is taken from L13 of the proposal.

**(E)** marks an estimate. "Lines" are code lines without comments and blank lines, counted today on `oklang-port`.

## 0. Answer

- **No port package has to wait for a compiler package.** After K3d every remaining module can be written. What K4a, K4b, K5 and K6 add are checks, shorter spelling and thinner C, not abilities the ports lack.
- **The one real gap, sharing helper functions between `.ok` files, has a stand-in I tried:** several `.ok` files composed into one C file by a small root file. No source is duplicated.
- **What does wait** is evidence and decisions: the unit half of P3b, the counting numbers of G1 (P7c), P28 and P29; and P21 to P26, which wait for the owner's word at G2.
- **Start:** two C-only packages now (PREP, REC-1), then vendor K3d (V3d), then **wave 1: K3d-G0, P3b, P10a, P11b.**
- **At most 4 chats at once.** Eight waves to G2. The gates limit the speed, not the number of packages.
- **Cut over to K4a and K4b in one step (U1), between two waves, as soon as K4b is merged.** Ports written after that use the final form at once.

### Three facts behind this

| Fact | Evidence |
|---|---|
| Calls **between** BreadMix modules go through the public C name with `extern fn`, by design (L14, ARCHITECTURE §14 rule 6). That is K3d, not `ok unit` | proposal, L14 "Who calls what" |
| A shared file with only views, constants and states may be `use`d by several `.ok` files that are translated one by one. A shared file **with functions** may not: the linker reports a double definition | tried with the K3c compiler |
| A root file that `use`s several modules gives one C file with all of them, and each module still gets its own header from `ok header` | tried: compiles with BreadMix's kind of warnings, links, right results |

Two limits of today's compiler that the build has to work around: `use` finds files only **in the same directory** (`-I` is K4a), and a file without any function **cannot be translated by itself** ("expected 'fn'"), while the Makefile translates every `.ok` file it finds.

## 1. Before wave 1

These three are not in the proposal. The first two need no new compiler and can run while K3d is built.

| ID | What | Owns | Gate |
|---|---|---|---|
| **PREP** | Build and lint for the time without units, section 3 (S1, S3, S4, S8, S10); checksum of `third_party/oklang/` in `make lint` (D5); debug counter of A15 (P3b-2, due before the first buffer field); **one new entry in `bm_fault.h`** for P10b (N2 of the P2d review) | `Makefile`, `tools/test/`, `include/breadmix/bm_fault.h` and its test | GB+T; `tools/test/selftest.sh` |
| **REC-1** | The finished C fix (`rec1/main.patch`): `recover.c`, `SESSION_FORMAT.md`, two tests; then `tests/ref_c/import.sh`. **It is not on `oklang-port` yet.** It goes to `main` first, so it needs the owner's word | `src/recorder/recover.c`, `tests/test_recover.c`, `tests/os/posix/test_recover_crash.c` | GB |
| **V3d** | Vendor the compiler with K3d; add the shared views `bm_types`, `bm_ctl`, `bm_meters`, `bm_model`, each with **all** fields that any port needs, about 200 lines (E) | `third_party/oklang/`, the view files | GB+T, every comparison (P0-1), `make macos-types` |

Wave 1 also has one package the proposal does not list: **K3d-G0**, the benchmark that Fable's G0 review asks for before K4a starts. It owns new files in `tests/bench/ok/` and lines in `kernels.def`. Its gate: every kernel at or below 1.25 in every layout, the like-for-like mean at or below 1.10, both compilers. A look is enough.

Why the views come first: two generated headers with different views of one struct stop the C compiler in any file that includes both (tried). If each port adds its own fields, parallel chats collide there.

## 2. The packages

38 packages of the proposal remain (49 minus the 11 done).

**Name clash:** the merged "P3c" was the GCC repair. The proposal's P3c, the codecs, is **not** done. It is called **P3c-codec** here.

Gates: **GB** = check plan to `CHECK PASSED`, `make san`, bit comparison, macOS types, lint. **GB+T** = plus `make tsan`. All with GCC and Clang. "+bench" = `make bench` for its kernels as a look (RT-B).

"Depends on" is mostly a good order, not a need: modules call each other by C names that a port does not change. **Hard** are only these: P6 on P4; P7b on P7a; P11a on P3c-codec and REC-1 (the same files); P19b, P20a, P20b on the server view of P19a; whatever names V3d on its views; and P22 to P26 on P21 and on each other as listed. Where the proposal names more, that was lane order.

### 2.1 What each package ports and owns

| ID | Ports (lines today; moving) | Owns | Main tests and comparison units | Depends on | Gate |
|---|---|---|---|---|---|
| **P3b** | `sha1.c` 50, `base64.c` 51, `utf8.c` 33, `ws.c` 198, `midi/parser.c` 49 (381; 336) | those files | `test_sha1 _base64 _ws _midi_parser _json`; units `sha1 base64`, new `utf8 ws midi_parser` | PREP | GB |
| **P3c-codec** | `meter_frame.c` 80; header and sample packing of `rf64.c`, about 190; log record in `autolog_format.h` 54 (352) | `src/server/meter_frame.*`, `src/recorder/rf64.c`, new `rf64_codec.ok`, `autolog_format.h` | `test_server_meter _rf64 _automation_log`; new units | V3d views | GB |
| **P4** | shared kernels (141 in `fx_private.h` and `fx.c`), `filter.c` 155, `contour.c` 120, `contour_spectrum.h` 94, `compressor.c` 117 (520) | those files, `fx.c`, `fx_private.h` | `test_fx _filter _contour _dynamics _sidechain _extension`; unit `fx_filter`, new for the others | K3d-G0 | GB+T +bench |
| **P6** | `glue.c` 230, `limiter.c` 185, `multiband.c` 227, `fxrack.c` 326, demo device 37 (820) | the rest of `src/fx/` | `test_fx_dynamics _limiter _fxrack _extension`, `fx-extension.mjs`; new units | P4 | GB+T +bench |
| **P5** | `resample.c` 195, `transport.c` 204 (342) | those files | `test_resample _resample_drift _transport`, `test_alsa_sim`; unit `resampler`, new `transport` | PREP | GB+T; **real `resampler` at or below 1.25 in every layout, both compilers** (P5-G0) |
| **P7a** | `mixer.c` 1: state, gains, pan, parameters, waiting changes, configuration (430 of 969) | `src/mixer/`, `tests/cmp/units_mixer.c`, the two fault tests of the mixer | `test_mixer*`, `test_fault_mixer _fault_app`; units `mixer mixer_floor mixer_pan` | V3d, K3d-G0 | GB+T +bench; N5 (frames from 2^63) and N6 of the P2e review |
| **P7b** | `mixer.c` 2: tracks, buses, segments, meters (520) | `src/mixer/` | the same, `test_mixer_soak` | P7a | GB+T +bench; stack check; slow path of the block (P7b-G0-2) |
| **P7c** cheap | nothing: the measurements for G1 | the report | all `make bench*` | P5, P6, P7b | a number or a reason in every row |
| **P8** | `model.c` 436, pure part of `util.c` 147 (435) | `src/core/model.*`, `util.*` | all programs; `test_model*`; new unit | V3d | GB |
| **P10a** | `drift_logic.c` **212** (proposal: 270) | `src/resample/drift*` | `test_resample_drift`; unit `drift` | PREP | GB+T |
| **P10b** | `engine_logic.c` **332** (proposal: 540) | `src/engine/engine*` | `test_engine _engine_fault _fault_app`; unit `engine` | V3d, PREP | GB+T +bench; N2, N3 of the P2d review; P10b-G0; stack check |
| **P9** | `json_read.c` 440, `json_write.c` 251 (438) | those files | `test_json`, 20 programs; new units | PREP | GB; benchmark row "control code" |
| **P11a** | file part of `rf64.c`, `recover.c` 326 (150) | `src/recorder/rf64*`, `recover.*` | `test_rf64 _recover`, `test_recover_crash`; a new unit with a file without a header | P3c-codec, **REC-1** | GB |
| **P11b** | `recorder_logic.c` **292**, not `recorder.c` (320) | `src/recorder/recorder*` | `test_recorder _recorder_logic`, `test_recover_crash`; unit `recorder` | PREP | GB+T |
| **P12a** | `replay_log.c` 353, `take_files.c` 239 (350) | those files | `test_playback_log _playback*`, `test_automation_replay` | P3c-codec | GB |
| **P12b** | `playback_logic.c` **357**, not `playback.c` (300) | `src/playback/playback*` | `test_playback* _playback_logic`; unit `playback` | V3d | GB+T |
| **P13a** | `capture.c` 404, `midi/control.c` 195 (298) | those files | `test_automation* _midi_control _midi_e2e`, `test_automation_kill`; new units | P3c-codec, V3d | GB+T |
| **P13b** | `autolog.c` 183, `midifile.c` 270 (251) | those files | `test_automation_log _automation_mid`; new units | P3c-codec | GB |
| **P14a** | `render.c` 757 (400) | `src/render/` | `test_render* _export*`; render equals playback | V3d; best after P7b, P12a | GB |
| **P14b** | `export.c` 705, `export_wav.c` 81, `export_render.c` 76 (290) | `src/export/` | `test_export _export_server` | P14a | GB+T |
| **P15a** | `peaks.c` 453 (270) | `src/arrange/peaks.*` | `test_arrange_peaks`; kernels `peaks_*` | P3c-codec | GB |
| **P15b** | `autoindex.c` 561 (270) | `src/arrange/autoindex.*` | `test_arrange_auto` | P3c-codec | GB+T |
| **P16** | `arrange.c` 1,034 (360) | `src/arrange/arrange.*` | `test_arrange*`, `arrange.mjs` | P9, P15a, P15b | GB+T, browser |
| **P17** | `session_file.c` 674, `model_json.c` 270 (670) | those files | `test_session* `, `test_session_kill` | P8, P9 | GB |
| **P18** | list 217, clone 140, delete 67, edits 199, mix 122 (360) | the rest of `src/session/` | `test_session _edits _take_mix` | P17 | GB |
| **P19a** | `messages.c` 577 (440) | that file, the view of `server_private.h` | `test_server*`, browser | P9, V3d | GB, browser |
| **P19b** | `arrange_routes.c` 210, `export_routes.c` 356 (285) | those files | `test_arrange_server _export_server`, `arrange.mjs` | P19a | GB, browser |
| **P20a** | `conn.c` 464, `http.c` 71, `dirs.c` 105 (275) | those files | `test_http _server`, `test_breadmixd` | P19a | GB |
| **P20b** | `server.c` 446 (225) | that file | `test_server*`, browser | P20a | GB+T, browser |
| **P27** | `dummy_audio.c` 504, `daemon/main.c` 485 (160) | those files | all programs, `test_dummy`, `test_breadmixd` | PREP | GB+T |
| **P21** (control plane) | C only: split `app.c` 4,893 (0) | `src/engine/app*` | all | **G2** | GB+T |
| **P22, P23** (control plane) | `commands.c` 1,542 (620, 610) | `src/server/commands*` | `test_server*`, browser | **G2**; P22 before P23 | GB, browser |
| **P24, P25, P26** (control plane) | `app.c` (870, 870, 860) | their files of P21 | `test_app*` | P21; P25 after P23; P26 after P24 | GB+T |
| **P28** | whole-daemon benchmark, release gate, documents | `docs/`, the report | everything | everything before it | `make test-full san tsan test-long`, both compilers |
| **P29** cheap | remove `tests/ref_c/` and the comparisons | those files | | G3 | GB |

**Files several packages append to:** `tests/cmp/units.def` and `tests/bench/kernels.def`, one line each. Each package puts its unit into a **new** `tests/cmp/units_<module>.c`, which the build finds by itself. Then only those one-line files can conflict, and that is trivial to merge.

### 2.2 What each package needs from the compiler, and the verdict

The same for **every** row, so not repeated:

- **There after K3d:** states, buffer fields, views, `Size`/`Char`, handles, `extern fn`. Enough for every port.
- **K4a:** `private`, `-I`, `ok graph`: stand-ins S1, S2, S8. **K4b:** trap location: S4; `+=` is only a spelling: S5. **K4c:** the frozen compiler; no construct.
- **K5:** `export fn` only makes the C wrappers disappear: S7.

The table names what is **special** to a package.

| ID | Needed and there after K3d | K4a | K4b | K5 / K6 | Verdict |
|---|---|---|---|---|---|
| P3b | table (`base64`), `wrap_add` and a local array (`sha1`), view of `bm_ws_rx`, `extern fn bm_utf8_valid`. `rx->data` and the growing buffer (`ws.c`) stay C | switching the three old files to units | | | **Start.** Unit half: **waits, U1** |
| P3c-codec | views of the meter snapshot, WAV format and ident. `bm_rf64_write` takes a pointer to pointers: C loops over the channels. `*into = s` in the meter merge copies a view: write it in place | | | | **Start** |
| P4 | view of `fx_base`, `state … as` for each device, F32 built-ins. The device callbacks stay C and return a trap | **shared kernels used by 7 devices**: S1; `inline` later | `rt` on tick/run/clear: S3 | | **Start with S1, S3** |
| P6 | the same; `limiter.c` has 3 `while` loops on the audio thread | S1 | S3 | bounded `while`: S6 | **Start with S1, S3, S6** |
| P5 | F64 built-ins, local `F64[128]`, buffer fields for table and work memory. **Output is planar:** scratch buffer or buffer fields, to be measured first | | S3 | | **Start with S3** |
| P7a | view of `bm_ctl_msg`, C accessor of its union, waiting changes as a plain state (N4), `extern handle mixer_own`, `extern fn bm_db_to_gain` | | S3 | | **Start with S3** |
| P7b | buffer fields `[2][64][2]`, the four `mixer_fx_*` functions, buffer fields as arguments of the kernels (P7-G0-1) | `ok graph` for the stack check: S9 | S3; count of checked copies: S10 | | **Start with S3, S9, S10** |
| P7c | | | location and range changes alter the measured code | | **Look now; the counting run waits for K4c and U1** |
| P8 | view of `bm_model`. Moving mappings, tracks and outputs copies views: C helpers. `extra_inserts` has no struct name: accessor | | | | **Start** |
| P10a | private states with F64. No C call at all | | S3 | | **Start with S3** |
| P10b | state, `extern const`, union accessor. `bm_fade_gain_after`, `bm_param_is_automatable` are `static inline` C: bind them | shared `inline fn` instead of the binding; S9 | S3 | | **Start with S3, S9** |
| P9 | local state with a stack of 32 levels, handles for nodes and output, C for arena, `strtod`, number printing | | | `while … limit`: S6. **The proposal's "needs K6" is only this** | **Start with S6** |
| P11a | `extern handle bm_file`, `bm_file_pread/pwrite/truncate/sync`, `Void[] len n` | | | S6 | **Start** |
| P11b | view of `bm_take_spec`, `Char[]`, text buffer with `len cap` | | | S6 | **Start** |
| P12a | handle field, file calls, hash table as state; `qsort` and opening stay C | | | S6 | **Start** |
| P12b | view of `bm_model` and `bm_auto_event`; states | | S3 for `bm_pb_rt_fade` | **K6 is no longer needed:** P2c left all locks in `playback.c`; `playback_logic.c` has none | **Start with S3** |
| P13a | plain state for the late values; queue and atomics through C | | S3 for the capture | lock of `control.c` stays C | **Start with S3** after a C-only split inside the package |
| P13b | file handle, buffers | | | S6 | **Start** |
| P14a | handles for mixer, log, readers, effects. A `bm_ctl_msg` cannot be a local (views are not plain): one C function sends a change | | | | **Start,** after a C-only split |
| P14b | file handles; LAME, thread, atomics stay C | | | locks stay C | **Start,** after a C-only split |
| P15a | file handle; `level_close` calls itself: a loop over the levels | | | S6 | **Start** |
| P15b | **A query releases the lock while it reads (`read_block`), and another thread may then move the tables.** That breaks the promise C owes a running call (L23). The query is cut into calls around each read | | | no; `defer` would not help | **Start,** cut in C first |
| P16 | JSON output handle, views of its lists; two threads, 31 lock lines stay C | | | locks stay C | **Start,** after a C-only split |
| P17 | `nullable` JSON handles; messages with formats stay C (A19). **Needs handles to `const bm_json`** (section 7) | | | S6 | **Start** |
| P18 | file and directory calls through C | | | | **Start** |
| P19a | about 20 bindings of `bm_json_*` | | | | **Start** |
| P19b, P20a, P20b | views of `bm_conn`, `bm_server`; sockets, poll loop, queue in C | | | locks stay C | **Start** |
| P27 | few; the 64-bit noise hash stays C | | S3 for the generators | | **Start with S3** |
| P21 | C only | | | | **Waits for G2** |
| P22, P23 | JSON handles, view of the server | | | | **Wait for G2,** not for the compiler |
| P24 to P26 | locks: 178 lock lines in `app.c` | `private` helps, not needed | | `defer` only if OkLang takes the lock itself; else a C function holds it | **Wait for G2;** by then K6 can be there |
| P28 | | | | | **Waits for K4c** (and K5, K6 if they are taken) |
| P29 | | | | | **Waits for G3** |

## 3. The stand-ins

| ID | Now | Later | Later change | Risk |
|---|---|---|---|---|
| **S1** groups for `ok unit` | The build copies all `.ok` files into one flat directory under `build/` and translates there, so `use` finds every module. Each file is its own object, except in a **group**: for `src/fx/` the build writes a root that `use`s all its files, one object results. View files are not translated alone. The lint allows `use` of view files, and of functions inside a group | `ok unit -I`, `ok deps` | about 100 build lines replaced (E); **no source line** | **Medium:** ranges of function results no longer cross files, and calls between files are no longer inlined unless marked. Measure `fx` and mixer again |
| **S2** names for `private` | Helpers carry the module's name (`mx_`, `rf_`); a clash is a link error, never silent | the word `private` | one word on 150 to 200 functions for waves 1 to 3 (E) | Low: a wrong one does not compile or link |
| **S3** symbol check for `rt fn` | `nm -u` on each realtime object against a short list (`memset`, `memmove`, libm, named accessors). It is close to a full check: without a `Host` the language has no `while` and no recursion, so only a call to C can break the realtime rules, and that is visible there. Inlined C accessors are not; review covers them | the words `rt fn`, `extern rt fn` | one word on about 150 functions and 20 bindings (E) | Low |
| **S4** trap code | One header with `BM_OK_TRAP(module, call)`, used at **every** call from C. Line stays 0 | the macro passes the code on; module numbers go | 1 header, about 20 constants, about 165 call sites unchanged (E) | Low **with** the macro. Without it, a forgotten `int status = ok_fn_…` still compiles and silently cuts the module off the 64-bit code |
| **S5** `x = x + y` | written out | `x += y` | about 200 places in waves 1 to 3 (E). **Do not make a package of it** | None; same meaning |
| **S6** bounded `for` with `break` | plus an explicit test after the loop that the limit was not used up | `while … limit N` | 40 to 60 loops in all (E), optional | Low; without the test after the loop it ends silently |
| **S7** thin C wrappers (A4) | as planned for v0.8 | `export fn` | about 250 wrappers, about 1,500 C lines less (E), optional | Medium: NULL arguments (41 test calls pass NULL) and fallback values |
| **S8** lint for `ok graph` | a script: each `extern state`, `state … as`, `extern fn` stands in one file only; the name check of A15 | `ok graph` | about 30 script lines (E) | Low |
| **S9** stack check | **`make stack-check` does not exist yet.** GCC's `-fcallgraph-info=su` gives the call graph with frame sizes (tried), Clang the sizes | `ok graph` | about 20 lines (E) | Low |
| **S10** slow loop copies | coverage, as P3a did | the counter of K4c-G0-1 | tests only | Low |

**Locks need no stand-in:** they stay in C around the call, for good.

**What duplication would cost without S1:** the shared effect kernels are 141 code lines. A copy in each device that uses them would be 437, so about 300 duplicated lines. The other way out, one file for all effects, would be about 1,300 lines and would stop parallel work. With S1 neither happens. In other modules the shared parts are small:

- The 24-byte log record is decoded in **four** places in C already (`autolog_format.h`, `replay_log.c`, `autoindex.c`, `recover.c`). P3c-codec makes one, called by its C name.
- Small inline functions of public headers (`bm_db_to_gain`, `bm_fade_gain_after`) are bound, not copied. A binding must be safe for every value; `fx_exp2` is not (it converts any float to `int`), so the effects need their own version.

## 4. Waves

| Wave | Packages (parallel) | Compiler merged | Notes |
|---|---|---|---|
| **0** now | PREP, REC-1 | none new | C and build only. Then V3d alone |
| **1** the moment K3d is vendored | **K3d-G0, P3b, P10a, P11b** | **K3d** | K3d-G0: mixer kernels behind buffer fields, resampler with its position in a state, meter loop, one filter; only `tests/bench/`. It measures last, when the other three are done |
| **2** | P3c-codec, P4, P5, P7a | K3d | **P4 and P7a only after K3d-G0 shows every kernel at or below 1.25.** P5 measures alone |
| **3** | P6, P7b, P8, P10b | K3d | Start after the reviewers' reading of K3a to K3d |
| **3b** alone, quiet machine | P7c as a look | K3d | A red row stops further realtime ports |
| **U1** alone | cut over to units and trap codes | **K4a and K4b** | At the first wave boundary after K4b. No port runs beside it |
| **4** | P9, P11a, P12a, P12b | K3d | |
| **5** | P13a, P13b, P14a, P15a | K3d | |
| **U2, then P7c again** alone | freeze, counting run for G1 | **K4c** | G1 can pass only now |
| **6** | P14b, P15b, P17, P19a | K3d | |
| **7** | P16, P18, P19b, P20a | K3d | |
| **8** | P20b, P27 | K3d | then G2 |
| **9 to 11** only after a yes at G2 | P21 + P22; P23 + P24; P25 + P26 | K3d; K6 useful | control plane |
| **last** alone | P28, G3, P29 | **K4c**, and K5, K6 if taken | |

U1 and U2 sit where I expect them. If K4b is late, the waves go on with stand-ins and U1 grows by what was ported meanwhile.

**Speed (E, from the merge times on the branch):**

- P2a to P2e, five packages with up to four chats, took 2 h 27 min. A wave of four ports is likely 2 to 3 hours, so waves 1 to 8 are about 16 to 24 hours.
- One GB+T run with both compilers took about 35 minutes on the idle machine. Four at once share that machine: **this is the limit, not the writing.**
- K1b to K3a took 1.8 to 4.8 hours each from merge to merge. K4a to K4c would then be done around wave 4 or 5.

## 5. The later update pass

| ID | When | Changes | Size (E) | Gate |
|---|---|---|---|---|
| **U0** | after the joint review of K3a to K3d | whatever the reviewers ask to change in the language, in the ports of waves 1 and 2 | unknown; at most about 2,500 ported lines exist then | GB+T |
| **U1** | K4a **and** K4b, one package | **Build:** `ok unit`, `ok header --unit`, `-I`, `ok deps`; groups, flat copy and `OK_NO_MAIN` go; the lint's ban on `use` goes; `ok graph` in lint and stack check. **Sources:** `private`, `inline` on the shared kernels, `rt` on functions and bindings. **Traps:** the macro, module numbers in every file with a wrapper, tests that expect line 0. **Conditions of P3b:** G0-1 (location reaches the hook), G0-2 (rows of A8 for fades and PCM), G0-3 (`make bench-g0` again), G0-4 (count of slow copies) | 130 lines of build and scripts, 350 to 400 one-word edits | GB+T, all comparisons, `make bench-g0`, `make bench` for `fx`, mixer, resampler |
| **U2** | K4c | vendor with `make vendor-oklang`; `ok unit --report` read for every realtime module; the strict float check of the toolchain (Clang 23 error); then **P7c again** | 30 lines | GB+T; all B6 rows of G1 |
| **U3a, U3b** | K5, optional | `export fn` where a whole thin C file disappears. a: `transport`, `model`, `sha1`, `base64`, `utf8`, `parser`, `meter_frame`, `drift`; b: `recorder_logic`, `playback_logic`, `json`, `session`. Not the realtime entry points with a latch, and not functions that open files | about 1,500 C lines less, 250 declarations | GB+T; NULL tests; the spies of `test_engine` |
| **U4** | K6, optional | `while … limit` for S6; `defer` nowhere needed | 40 to 60 loops | GB |
| none | K4b | `+=`: only where a file is edited anyway | | |

U1 is one package on purpose: each refresh of the compiler costs a full gate and a benchmark, and both K4a and K4b touch the same lines.

## 6. Risks of starting early

| Risk | What limits it |
|---|---|
| **The reviewers read K3a to K3d only now.** A change they want hits finished ports | They read during wave 1. Wave 1 uses little of K3: no buffer fields in a realtime path. Waves 1 and 2 are at most about 2,500 lines (E). Wave 3 waits for the review |
| **Kernels behind a `state` are slow.** G0 measured none | K3d-G0 in wave 1; P4 and P7a wait for it |
| **The speed changes at U1:** no ranges across files, less inlining, 64-bit trap codes | `inline` on shared kernels; benchmark in U1; G1 counts only after U2 |
| **A compiler defect found by a port** (K3b's gate found the GCC error, P3a two slow loop forms) | Own K package through GC, then a refresh; the port waits, the others go on. The minimal program goes into the compiler's tests |
| **`oklang-v08` gets K4a while ports need a K3d repair** | Vendor only merged commits; a repair goes in before the next K package merges |
| **No `rt` check for some weeks** | S3; `test_rt_faults`; ThreadSanitizer |
| **A trap has no line until U1** | function, module and status are there; one macro for all calls |
| **Frames are unsigned, OkLang reads `U64` as signed.** `BM_FRAME_NOW` is all ones and becomes -1; `mixer.c:938`, `playback_logic.c:216`, `replay_log.c:353` store or compare such numbers | N5 as a rule for P5, P7a, P11b, P12a, P12b, P14a: comparison cases from 2^63 up, one shared "less than" for unsigned numbers |
| **Modules that P2 never split** (P13a, P13b, P14a, P14b, P15b, P16 to P20b) are harder than their line count | First commit: C only, same behaviour, compared with the old C. If it grows, it becomes its own package |
| **Shared views collide in parallel chats** | V3d makes the four big ones complete; P19a does it for the server |
| **More unmerged work on `oklang-port`** while `main` moves | `main` changes only at a gate (A16); the drift report of `make cmp` |
| **Four benchmarks and gates on one machine** | one benchmark at a time, at the end of a wave |

## 7. Where proposal and code disagree, and what to ask

**Disagreements**

1. "P3c" was used for the GCC repair; the codecs are open.
2. After the P2 splits, P10a, P10b, P11b and P12b port the `*_logic.c` files, not the files the proposal names. `engine_transport.c` stays C for good.
3. P12b no longer needs K6. P9 needs it only for a loop form.
4. `make lint` refuses every `use`, and the K3c notes say views can be a module of their own. True when it is used; as a file translated alone it fails. PREP has to handle that.
5. L23 lists three places where C must cut work in two because memory grows. `autoindex.c` has a fourth problem, the lock released during a query (P15b).
6. `make stack-check`, the counter of A15 and the checksum check of the vendored compiler are conditions that nobody has built yet.
7. The proposal ports the demo device. `docs/INSERT_FX.md` tells authors to compile it with `fx.c` alone and to use the helpers of `fx_private.h`. **Recommendation: leave it in C,** and keep those C helpers for authors.

**For K3d, before it is finished**

- **Handles to `const` structs.** L13 defines a handle as `H *`, and the full C type is checked. `bm_json_get` and the other readers take and return `const bm_json *`. Without a form for that, P14a, P17, P19 and P22 need about ten more C adapters.
- Binding a `static inline` C function should have a test: P7a and P10b rely on it.

**For the owner**

- **G1.** The proposal lets nothing after P7c start before G1 passes, and K5 only after G1. This plan goes on past G1 and lets it count after U2. `main` stays untouched until then.
- **REC-1** changes `main`.
- The demo device (point 7).

## 8. What I tried

Scratch only, removed afterwards; nothing in a repository was changed. With the K3c compiler (`db2a898`):

- Shared view file used by two separately translated files: links and runs.
- Shared file with a function, used by two: "multiple definition".
- The same through a root file: one object, separate headers, right results.
- Different views of one struct in one C file: stopped by the guard.
- `private`, `rt`, `+=`, `while` without a `Host`, and `use` from another directory: refused.
- A file with only views: refused when translated alone.

Not tried: anything of K3d, any port, any timing.
