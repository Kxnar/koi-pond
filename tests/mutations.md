# Mutation Test Results

`tests/mutate.py` applies 31 deliberate source faults to isolated copies under
`build/mutate/`, compiles and runs the fast tests, and records which assertion
or signal catches each fault. It is run on demand (`python3 tests/mutate.py -j 3`)
and is not part of `make test`.

## Initial survivors addressed

The first run killed 28/31 mutants and exposed three real test gaps:

- `compose_fish_order`: sampled default routes did not overlap fish 1 and fish 2.
  Added `fx_overlap` in `tests/golden.cpp` so steered fish cross each other.
- `lily_snow_cache_stale`: `setPalette()` normally perturbs `Water` and `Wave`
  in snow mode, masking a missing `snow == snowy_lilies` check. Added
  `snow_cache_clear` / `snow_cache_snow` with a fixed-point palette
  (`Water = 0x487bb6`, `Wave = Weather::frost(pal)`).
- `weather_code_snow_broken`: `tests/fuzz_replay.cpp` checked only for crashes
  on valid weather replies. Added semantic assertions on all six `weather_reply`
  corpus seeds.

## Integrated renderer (`python3 tests/mutate.py -j 4 --markdown`)

All 31 faults were caught. No build errors or timeouts. Where an operation has separate scalar and vector implementations, the script changes both.

| # | Area | Mutation | Fault | Status | Caught by |
|---|------|----------|-------|--------|-----------|
| 1 | compose | `compose_fish_order` | swap fish(2) and fish(1) draw order | **KILLED** | `test-golden: FAIL [fx_overlap] t=3 size=960x540: first differing cell (115,34)...` |
| 2 | compose | `compose_skip_clear` | leave previous frame's cells in grid | **KILLED** | `test-weather (SIGABRT)` |
| 3 | compose | `compose_skip_lilies` | omit lily pads from composed grid | **KILLED** | `test-weather (SIGABRT)` |
| 4 | fish | `fish_body_shade_sign` | invert dorsal/ventral body shading | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (68,16)` |
| 5 | fish | `fish_pattern_thresh` | shift koi scarlet pattern threshold | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (186,47)` |
| 6 | fish | `fish_drop_second_eye` | skip drawing the second eye | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (91,19)` |
| 7 | fish | `fish_tail_root_mark` | shrink tail-base '+' mark threshold | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (49,17)` |
| 8 | fish | `fish_zero_spine_guard` | remove zero-length spine direction guard (218c719) | **KILLED** | `test-golden: FAIL [zero_dir_spine] non-finite spine direction` |
| 9 | lilies | `lily_slit_width` | widen lily pad notch | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (123,4)` |
| 10 | lilies | `lily_flower_pollen` | enlarge lotus flower pollen centre | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (129,15)` |
| 11 | lilies | `lily_snow_cache_stale` | ignore snow flag in lily palette cache | **KILLED** | `test-golden: FAIL [snow_cache_snow] first differing cell (92,3)` |
| 12 | weather | `weather_rain_arc_char` | change rain ripple left-arc glyph | **KILLED** | `test-weather (SIGABRT)` |
| 13 | weather | `weather_snow_water_tint` | drop winter tint on water colour | **KILLED** | `test-weather (SIGABRT)` |
| 14 | weather | `weather_breeze_wake` | flip breeze wake characters | **KILLED** | `test-golden: FAIL [weather_1080p_breeze_d25_reference] first differing cell (142,9)` |
| 15 | weather | `weather_snow_cap_flower` | let snow cap overwrite lotus pollen | **KILLED** | `test-golden: FAIL [size_1080p_snow_alt] first differing cell (129,16)` |
| 16 | rings/waves | `water_wave_thresh` | raise wave crest '~' threshold | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (85,0)` |
| 17 | rings/waves | `ring_drop_second_crest` | remove inner trailing ripple crest | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing cell (188,11)` |
| 18 | rings/waves | `ring_drop_flash_tint` | ignore music flash tint on rings | **KILLED** | `test-golden: FAIL [fx_rich_1080p] first differing cell (55,0)` |
| 19 | cell diff | `diff_char_only_skip` | skip redraw when only cell colour changes | **KILLED** | `test-damage (SIGABRT)` |
| 20 | cell diff | `diff_two_buffer_bug` | report damage against buffer instead of shown frame | **KILLED** | `test-damage (SIGABRT)` |
| 21 | cell diff | `diff_ignore_water_change` | forget full-screen damage when water colour changes | **KILLED** | `test-damage (SIGABRT)` |
| 22 | blit | `blit_alpha_255` | drop 255->256 alpha scaling in glyph blend | **KILLED** | `test-golden: FAIL [size_1080p_t0] first differing pixel (603,4)` |
| 23 | blit | `blit_skip_top_clear` | leave stale rows when replacing a glyph | **KILLED** | `test-damage (SIGABRT)` |
| 24 | blit | `blit_oob_right_edge` | write past right edge on non-multiple widths | **KILLED** | `test-damage (SIGABRT)` |
| 25 | damage cover | `cover_miss_tail_col` | skip rightmost column in scalar tail loop | **KILLED** | `test-damage (SIGABRT)` |
| 26 | damage cover | `cover_span_short_by_1` | truncate every damage span by 1 cell | **KILLED** | `test-damage (SIGABRT)` |
| 27 | damage cover | `cover_always_merge_bands` | over-merge every non-empty row into one band | **KILLED** | `test-damage (SIGABRT)` |
| 28 | parsers | `json_no_depth_limit` | disable JSON recursion depth cap (89e52e8) | **KILLED** | `test-fuzz_replay (SIGSEGV)` |
| 29 | parsers | `json_no_int_range` | disable Json::integer range check (1a26dce) | **KILLED** | `test-fuzz_replay (SIGABRT)` |
| 30 | parsers | `weather_code_snow_broken` | break WMO snow weather-code classification | **KILLED** | `test-fuzz_replay: FAIL: forecast_snow.bin parsed mode=clear` |
| 31 | parsers | `config_allow_zero_fps` | accept fps = 0 in pond.toml parser | **KILLED** | `tests/config.py: AssertionError: Accepted fps = 0` |
