# Build and test

C11, Linux x86-64, GNU make, GNU ld, libopus.so.0; Python 3.11+ for tests. Use the PengVIn SDK header at revision `2aba0df3a036603e61fdfbdd8408781f5c2bd4c9` (Radicle `rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b`). From the source directory:

```sh
sdk=/absolute/path/to/PengVIn/crates/pengvin-mod/include
make SDK="$sdk"
```

The runtime package goes in the Launcher's mods directory. The source copy of `mod.toml` is only for the test. Do not install a second copy of the library. Rebuild in a separate directory, not inside the live mods folder.

The header used for the build has SHA-256 `9be9b77241c192b2cdc000d1a1148cb75f6c11cb599849e76d465ef4db16b013` ([source](https://iris.radicle.network/raw/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b/2aba0df3a036603e61fdfbdd8408781f5c2bd4c9/crates/pengvin-mod/include/pengvin_mod.h)).

Run `make test-discovery` without game assets or SDK. It builds a temporary MGV1 index and four tiny packs containing Opus silence, checks matching through ID 255 and decoding, legacy priority, duplicates, ambiguity, gaps, non-regular files and invalid inputs. Use a writable source directory. The regular `test` target includes this check. Do not disable assertions for either test.

To reproduce `make SDK="$sdk" test`, create `fixture/` here with the supplied `voices.idx` (SHA-256 `8ef51f391c46354ef6a4dce93da396e7c64fe1a391b7ca4bfc3ef537150401ec`) and symlinks `voices.pak`, `voices_patch_001.pak`, `voices_patch_002.pak` to their corresponding 4 MiB `.sample` files, **not** to full game assets. Test outputs are local. `fixtures.py` creates temporary synthetic metadata and a sparse file (use ext4 or another sparse-capable filesystem). The ABI host includes intentional failures: unsupported title, damaged index, refused hook, unknown hash, bad slot and one corrupt packet (`stream_errors=1`). Matched runs compare every output sample to the real decoded stems, exercise repeated calls and shutdown. Tests do not start a game, use a real title audio block, or install anything. `asr.py /path/to/local/faster-whisper-model` optionally transcribes the PCM outputs using numpy and faster-whisper.

0.2.2 targets the supplied MGV1 schema. It uses PengVIn guarded reads/writes and `stage_patch` on the checked WavePlayer virtual slot 27, not a loaded ASI. Only the pointer is staged; the original getter remains intact. The virtual method and its original have the title's Win64 ABI, while the SDK callbacks use SysV. The host test uses an executable page for the original eight-byte getter (RW then RX), checks the inactive and applied states, invokes the actual staged pointer via the table and validates the getter result even after shutdown. It tests a copied table, failed backing-span checks, invalid and duplicate output slots, and 128 consecutive blocks with a zero pool header. Full clips run with zero and UINT32_MAX headers; the normal 4096 header is used for the mono fixture. The fallback readability probe checks mapping, not allocation ownership. The ABI is simulated, not the actual PengVIn runtime. The branch for 4-channel packets uses two coupled streams with identity mapping. At default settings channels 0/1 provide the bed and 2/3 the Russian voice; two-channel entries are two mono stems. 1-channel clips are aligned to the source timeline. No Windows binaries, index, voice packs, or game files are bundled.

Discovery runs at startup only, in the directory containing the index. It probes up to three distinct clips per pack by offset, checks frame totals and packet boundaries and decodes each first packet. It is not content authentication. If the index references pack 0, the plugin skips directories without a matching base. The standalone sample reader can test a partial set: the first indexed base clip is beyond the 4 MiB sample. `fixtures.py` tests the shared object four times with a generated sparse mono base and real patch fragments. It compares all three PCM outputs between classic names and arbitrary names (including reassigning pack 1 to 17 in the test index) and checks that an incomplete directory does not mask the game directory.

`tv_patch_<digits>.pak` and `.pack` are counted and logged separately by name, never routed to the voice mixer. The ABI test checks the four-file layout including a sparse file named `tv_patch_001.pak` with a deliberately matching voice prefix. This is a namespace isolation and discovery test only, not a TV asset, parser or playback test.

## Performance (0.3.3)

Fixes for joint/simultaneous dialogue handoffs, misaligned `NEXT_ID`/`PREV_ID` segment seams (32-sample overlap crossfade), non-48 kHz partial tails, reused `WavePlayer` continuity, long voice/TV seeks, short `tv_reset` and `NaN` clipping safety, plus hot-path reductions: skipping `outputs()` and rate calculation on duplicate getter calls and known unvoiced misses, branchless prefetching `lookup()`, unit-rate `direct_stereo()`, 64 KiB TLS hash scratch, canonical-first startup pack matching and relaxed statistics atomics.

Linux x86-64 (SteamOS Arch container), one pinned CPU (`taskset -c 2`), GCC 16.2.1 `-O2`, same ABI host, release `0.3.2` ELF vs `0.3.3`, alternating order across five pairs, profiling off (with one final instrumented verification pass confirming counters and `host_reads` reduction). Every output float byte matched `0.3.2` identically across all runs:

| Workload | 0.3.2 → 0.3.3 | Less time | `host_reads` |
|---|---:|---:|---:|
| `fixed` 2048×2 | 3.569 → 3.098 ms | 13.2% | 59,393 → 34,817 (-41.4%) |
| `reverse` 2049×2 | 3.638 → 3.092 ms | 15.0% | 59,423 → 34,839 (-41.4%) |
| `fallback` 256×384 (3.3M keys) | 156.617 → 138.984 ms | 11.3% | 1,474,561 → 1,081,345 (-26.7%) |
| `moving` 2049×32 (3.3M keys) | 96.303 → 84.260 ms | 12.5% | 983,552 → 721,280 (-26.7%) |
| `bench` 256:1 × 48 | 5.207 → 4.838 ms | 7.1% | -48.5% |
| `bench` 256:65 × 48 | 27.270 → 26.387 ms | 3.2% | 175,408 → 90,348 (-48.5%) |
| `bench` 128 / 129 / 256 × 48 | 46.4 / 46.8 / 93.5 → 45.4 / 45.8 / 92.1 ms | 1.5–2.2% | — |

Verified under Release `-O2` and ASan/UBSan on all unit/ABI suites plus real MGVDub 2.01+ packs (all 9 voice packs, 3,305,471-row index, 124 TV clips, misaligned `NEXT_ID` seams and 4-thread concurrent playback). These are stand and real-pack checks, not live in-game FPS measurements.

## Performance (0.3.1)

The immutable heap snapshot is still validated in key order. For ≥65,536 rows we build 65,537 `uint32_t` boundaries in the same pass (262,148 bytes). The top 16 bits select a half-open range; binary search still compares the **full** 64-bit ID, including for unavailable rows, PREV/NEXT and the 2048-byte fallback. Small indices and allocation failure use the old search. Pack summaries count all references, supported rows and the maximum supported end, saturating on overflow. Missing and complete packs need no second pass. A short pack triggers exact recounting of its usable rows. No changes to player lifetime, decoder ownership, guarded reads or writes.

### Full getter replay, not game FPS

Linux x86-64 VPS, one pinned vCPU, GCC 15.2 `-O2`, libopus 1.6.1. Same ABI host, 0.3.0 release ELF vs 0.3.1, alternating order across seven pairs. One additional instrumented pair checks counters and is excluded. Test copy retains all 3,305,471 original MGVDub 2.01 keys; original base rows are assigned to absent pack 255, and one test ID is inserted for a real two-stem clip in a substitute base. No complete pack set required. Two getter calls per block. Median elapsed time per run and pooled inclusive p99 per tick, in ms, including host loop, assertions and slot copies, excluding init and file export:

| Players:translated × ticks | 0.3.0 → 0.3.1 | p99 tick | Less time |
|---|---:|---:|---:|
| 256:1 × 384, fresh 2048-byte misses | 204.673 → 153.725 | 0.728 → 0.631 | 24.9% |
| 256:1 × 384, fresh 4096-byte misses + fallback | 437.921 → 331.343 | 1.629 → 1.222 | 24.3% |
| 256:1 × 384, 4096-byte misses + PREV from tick 2 | 546.811 → 283.641 | 2.267 → 1.115 | 48.1% |
| 2049:1 × 32, cycling stable IDs beyond capacity | 258.292 → 209.067 | 10.274 → 8.017 | 19.1% |

All 28 pairs favored the new build on these **lookup-heavy stress tests**. Median initialization across those runs: 145.67 → 124.15 ms, warm file cache, not a cold-disk measurement. A separate 16-pair 256:1 × 16 short replay gave median process max RSS 147070 → 147344 KiB including host and output. This does not predict the distribution of sound IDs, RAM or performance on another machine. The 2049 case still evicts; enlarging the player cache would suppress a write on a fixed-cursor revisit.

**Controls:** this is not an Opus speedup. With stable IDs on a small index, nine pairs gave 23.60 → 23.69 ms for one voice × 1200 ticks, 35.37 → 33.84 ms for 256:1 × 192 and 108.38 → 106.77 ms for 256:65 × 96. Under synchronized 256:256 × 96 saturation the median went 415.85 → 444.40 ms, then 435.30 → 419.76 ms over another 16 pairs; pooled p99 was higher in both sets (33.43 → 34.98 and 43.28 → 45.96 ms). Each run includes one expensive simultaneous start in 96 ticks. A longer control with the 2.01 key set plus 256 test clips, 256:256 × 192, ten pairs, gave 791.30 → 810.89 ms (p99 18.17 → 18.35, first tick 65.18 → 62.99 ms). Ranges overlap; no reliable gain for dense translated audio, and small regressions there cannot be excluded.

Reproduce the lookup table and standard controls from `src/` after `make test` with the fixtures above:

```sh
old=/absolute/path/to/0.3.0/mgv-voice/mgv_voice.so
idx=/absolute/path/to/2.01/voices.idx  # SHA-256 32e62ffbe07b91bda946c20fff332cdf2e945103c0ce7bbbcb54615a6395009e
make test-index INDEX="$idx"
taskset -c 2 python3 lookup_bench.py --index "$idx" --base "$old" --repeat 7
taskset -c 2 python3 bench.py --base "$old" --repeat 5 --loads 1 256:1 256:65 128 129 256 257
```

`make test` includes a short replay without the additional 2.01 file, stationary cursor at 2048 and 2049 players, reversed traversal, simulated allocation failure, sparse and malformed indices, exact lookup pointers and missing keys, counts for absent, complete and truncated files, short packet reads, second-channel rollback and repeated late donor and third PREV tests with a large sparse index. The A/B replays compare all output bytes, including untouched slots. Release and ASan/UBSan tests matched all 13 PCM files from 0.3.0. No in-game, physical storage or frame-rate measurements.

## Performance (0.3.0)

Before optimization, `48bf10d` added opt-in instrumentation and an ABI replay to v0.2.7. Set `MGV_PROFILE=1` **before loading** to get cumulative counts, total and peak monotonic ns in the existing frame/shutdown report. `get` times processing after the original getter and lifetime guard; `hash` includes source reads; `prepare` includes packet reads and Opus; `mix` times arithmetic, not host writes. `pread` counts pack window refills, not physical disk I/O. `pack_bytes` and `host_reads` also include TV when active. The counters overlap, and live snapshots can straddle a block. No per-block log, timer calls off by default. Profile separately from benchmarking.

At 128 translated players the instrumented baseline spent 135 ms in prepare (102 ms in Opus) and 18 ms in mixing. At 129, LRU reclaimed the next player's decoder on every block: 6064 steals, 6192 starts, 35346 Opus calls, 202899456 pack bytes and 2930 ms in prepare. **0.3.0**: 0 steals, 129 starts, 1806 Opus calls and 528384 pack bytes on that same replay. A separate idle decoder list and free stack remove the owner scan. When even the oldest rendered owner is recent, recycle the most recently used idle owner rather than walking into the next request. At 257 players this gave 48 steals instead of 12208. Busy owners stay off both idle lists. All 256 decoder slots are reserved before playback; the larger pool costs memory. In a separate four-tick `/usr/bin/time -f %M` run at 256 voices, host peak RSS was 48464 vs 63020 KiB (whole test process, not a game footprint).

Read 4 KiB initially, keep split packet tails and grow up to 32 KiB. Reuse the guarded source prefix on fallback. In the 256:65 run host reads fell from 200175 to 175408 and source bytes from 1211520 to 820352. Packed PCM rings need at most two copies per packet. The unit-rate integer-phase mono output loop keeps the original gain, operation order and clipping; fractional rates and stereo output still use the general mixer.

### Paired results

Linux x86-64 VPS, GCC 15.2 `-O2`, libopus 1.6.1, same SDK, profiling **off**. `base` was rebuilt from `bcfc507` and its ELF compared byte-for-byte to the v0.2.7 GitHub ZIP. Both DSOs run through the same ABI host, alternating order across three pairs. Each run starts fresh: 48 ticks, round-robin players, 256 frames, two getter calls per block. `256:65` means 256 players of which 65 are translated; otherwise all translated. Distinct test IDs and pack offsets, same real two-stem speech clip. Times include host loop and slot capture, exclude initialization and writing results to disk. Median of total times and inclusive p95 across all ticks, ms. All raw float slot bytes (including misses) compared equal to the baseline on every run.

| Players | 0.2.7 median | 0.3.0 median | 0.2.7 p95 tick | 0.3.0 p95 tick | Bytes/run |
|---|---:|---:|---:|---:|---:|
| 1 | 1.117 | 1.279 | 0.078 | 0.076 | 49152 |
| 256:65 | 85.537 | 69.179 | 5.055 | 3.732 | 12582912 |
| 128 | 133.883 | 110.378 | 8.250 | 6.929 | 6291456 |
| 129 | 2884.585 | 118.834 | 78.559 | 7.269 | 6340608 |
| 192 | 4463.491 | 188.308 | 123.087 | 11.312 | 9437184 |
| 256 | 5874.781 | 248.911 | 164.719 | 14.930 | 12582912 |
| 257 | 5917.113 | 282.197 | 159.737 | 16.720 | 12632064 |

The very short single-player run was slower; over 1200 ticks (11 pairs) the medians were 27.550 vs 23.107 ms. A longer 129-player check (256 ticks) also matched all 33816576 float PCM bytes. `cmp` matched all 13 `.s16` files from both full suites (13697920 bytes, including decoded stems, mono, dialogue and TV). These are fixture results, not a guarantee for other clips, game FPS, real-time deadlines, cold storage or arbitrary player order. No game session or full voice set was tested.

From `src/` with the private fixture described above and an extracted baseline library:

```sh
make SDK="$sdk" test-perf
old=/absolute/path/to/0.2.7/mgv-voice/mgv_voice.so
python3 bench.py --base "$old" --repeat 3 --loads 1 256:65 128 129 192 256 257
python3 bench.py --base "$old" --ticks 256 --loads 129
python3 bench.py --base "$old" --repeat 11 --ticks 1200 --loads 1
python3 bench.py --profile --loads 256:65 128 129 192 256 257
```

`test-perf` is in `test` and `release`. It checks actual writes, misses, profile on/off, bounded restarts, read volume and byte equality against uninterrupted single-player playback, not wall-clock thresholds. To reproduce the instrumented **before** run, build `48bf10d` separately and run its `bench.py --profile`. Use trusted DSOs only.

## Mixer capacity (0.2.7)

`make SDK="$sdk" test-cache` needs no assets. It checks decoder ownership under saturation and keeps a player busy while the identity cache wraps twice. The full `test` and `release` targets also run `room_test.h` through `tv_test.c`: the actual shared library handles 256 interleaved WavePlayers (65 translated) while another thread opens, plays, reopens and closes TV. Verify every written PCM block, duplicates and the post-TV continuation. Expect 256 lookups, 65 matches and 65 decoder starts for 3120 translated blocks. The old 64-track cache instead performed 12288 lookups and 3120 matches on this sequence. These are deterministic operation counts, not measured game FPS. As in the separate ABI tests, the host and identifiers are simulated and TV uses real Opus speech in a synthetic MGVT container.

## MGV 2.01 and packaging (0.2.6)

The ABI test also covers a receiver called before the donor in the same tick. On 0.2.5 the block ending at 768 gets no write. The first miss and a duplicate after the donor publishes must leave the original intact; subsequent blocks must match uninterrupted PCM. Only a missing direct and PREV match on a queued mono source permits retries. Each new block rechecks donor eligibility without hashing the source again. Retries with two donors or after reaching the queued origin must leave audio untouched.

`make SDK="$sdk" test INDEX=/path/to/2.01/voices.idx` includes the shared-object handoff test (`update_test.py`, `handoff_test.h`). Against 0.2.4 the first transfer fails: the 129th block is not written. The test compares the resumed PCM to uninterrupted playback and verifies the previous player's duplicate getter, same-tick transfers, the third PREV link, no-write cases for unrelated, expired, ambiguous and near-end candidates, and counters. A new source with no direct ID can resolve through up to three prior links. Failing that, only a one-channel player reading ahead with one compatible recent two-stem track of equal nonzero total duration may inherit its decoder. The time windows follow the supplied 2.01 PC audio behavior; this is not a general duration-based voice search. The 2.01 index (`32e62ffbe07b91bda946c20fff332cdf2e945103c0ce7bbbcb54615a6395009e`) has 3305471 supported rows including 87750 in pack 003. Index validation does not imply the complete pack was tested.

For maintainers, after changing the version, both manifests, test expectations and the README download link, build a clean optimized `mgv_voice.so`, then run `python3 release.py --write-catalog` from `src/` to generate `../dist/` and `../catalog.json`. Run `make SDK="$sdk" release` to test and verify the release bytes with the same compiler, SDK and compression library. Ordinary `make test` validates catalog metadata without requiring byte-identical builds. Do not edit the README after packaging without repackaging. Publish the exact ZIP and checksum at the catalog's tag. Keep the ID `mgv-voice` stable. The catalog deliberately omits `path`/`source`: this is a C mod, not a Cargo package. The manager verifies the ZIP itself, not the inner ELF or the text checksum file.

The reference for source links, catalog, ownership, archive layout and updates is [PengVIn's Mod Browser](https://github.com/Arasaka109/PengVIn-zh-CN/blob/6f00430ccc2b634cf67f8b4c5b3b181002c84b40/apps/pengvin/src/mod_browser.rs) and its `mod_browser/sources.rs`. To smoke-test a release, add the README link in an isolated profile, check that Browse offers the prebuilt package, install and verify `.pengvin-browser.json` (origin, version, SHA-256), refresh and check no pending update. A previous managed build from that same origin should offer Update. A manual install must not be overwritten. Keep user data outside the managed package directory.

## Radio timing (0.2.4)

`make SDK="$sdk" test-radio` needs no voice packs, index or running game. It runs `mix()` on a prefilled linear decoder ring and checks every output position at 24, 32, 48 and 96 kHz, stale phase, repeated calls, partial blocks and uninterrupted playback. In particular it checks delayed 32 kHz blocks ending at positions 171 through 257, including the 85 → 256 regression, and a one-tick omission with an excessive source advance. `make test` includes this and an additional check of the compiled plugin: `host_test` simulates missed calls and compares the 256 resumed outputs against a 1:1 reference from the same decoded mono stream. The latter requires the private fixtures above. Neither test runs the actual game.

## MGVDub update (0.2.2)

`make test-index INDEX=/path/to/voices.idx` requires no SDK or game. It checks MGV1 metadata with the production `supported()` predicate and checks index size and key order, **not** payloads. For the supplied updated index (`8064b0247e5c443a719d2b7ef90dfa5a4f044e2c78bc28ba31d77501f30bdede`), expect 3300734 supported rows, 1241720 mono 0x80. With the old index expect 3292456 supported rows, no 0x80. `make SDK="$sdk" test INDEX=/path/to/new/voices.idx` additionally runs the full suite with the original fixture directory described above. Keep assertions enabled in C and Python.

`update_test.py` uses a synthetic layout with IDs 0, 2, 3 and 4 through 9. The 003 test entry reuses the known two-stem fixture under a different ID; this is **not** an instruction to rename an actual 001 pack. Six distinct mono clips are re-encoded from speech, with and without terminators, one at an offset over 4 GiB. Via the actual shared library the ABI host plays the clips and checks repeated calls and partial tails. PCM is compared sample by sample to a separate sequential libopus decode after 312 samples of pre-skip. The 0x80 flag does not set the block-index bit; no changes to the timeline, gain or mixing are needed. Real updated packs and live title audio were not provided for this test.

## TV regression (since 0.2.1)

The same `make SDK="$sdk" test` also runs `tv_test.py` + `tv_test.c`. The SDK header used for verification has SHA-256 `9be9b77241c192b2cdc000d1a1148cb75f6c11cb599849e76d465ef4db16b013`. Run with Python assertions enabled. For a sanitizer run in a separate build directory, add `-B CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"`.

`tv_pack.h` reads MGVT v1: 32-byte header, 44-byte little-endian records, relative byte offsets at one-second checkpoints, and length-prefixed Opus (two coupled streams, channels 0/1 bed, 2/3 dub). `tv.h` checks both title signatures then stages a SysV before/after pair at the sound open function. The movie ID covers frame count, width, height, track count and the low words of the first two frame offsets with the two flag bits cleared. Win64 callbacks on matched sound instances forward the original operations and are restored on close/shutdown. Only the first matching stereo track per movie mixes; secondary audio is attenuated only after the primary has produced a replacement. No executable files are modified. Layout and semantics were inferred for interoperability from the supplied PC mod, not from a real TV pack.

The test uses synthetic movie/pack metadata with two actual four-channel Opus streams from the supplied **speech** patch 002. It invokes the shared library via the host ABI, simulates the title's Win64 callbacks, checks all 359168 frames of the first clip against independently mixed stems, verifies a seek against fresh libopus output, and plays the second clip via a separate title_dir without a seek table. Negative cases include malformed packs, wrong layout, refused stage, unknown movie, bad buffer, callback registration rollback and damaged audio. Some test log counters are deliberately nonzero. Local PCM outputs `tv_mixed.s16` and `tv_second.s16` are interleaved stereo, signed 16-bit LE at 48 kHz. Neither test assets nor the SDK are distributed. The tests do not establish coverage, language, sync or sound quality of the actual TV patch in the running title.

The combined run stages Bink alongside vt[27] with a valid test MGVT in the game directory and three renamed voice packs. It repeats the voice replay and checks the output byte-for-byte against the earlier runs. The TV-specific host only stages the WavePlayer pointer; vt27=missing is expected there, not in the applied phase of host_test. Run the full test target in order.
