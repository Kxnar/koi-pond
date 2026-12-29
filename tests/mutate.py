#!/usr/bin/env python3
"""Mutation testing for the Koi Pond renderer, damage cover and parsers.

Applies small deliberate source faults to isolated copies under build/mutate/,
compiles and runs the fast tests, and reports which assertion killed each
mutant (or whether it survived). Standard library only; not part of make test.
"""

import argparse
import concurrent.futures
import dataclasses
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


@dataclasses.dataclass(frozen=True)
class Mutation:
    name: str
    area: str
    relpath: str
    old: str
    new: str
    note: str
    # Which fast tests to build & run (fastest likely killers first).
    suite: str  # "render", "damage", "parser", "config"
    # Some faults have to touch both the scalar and vector implementations.
    matches: int = 1
    extra: tuple[str, str] | None = None


MUTATIONS: list[Mutation] = [
    # --- compose ---
    Mutation(
        "compose_fish_order",
        "compose",
        "include/pond.hpp",
        "        fish(2, t);\n        fish(1, t);",
        "        fish(1, t);\n        fish(2, t);",
        "swap fish(2) and fish(1) draw order",
        "render",
    ),
    Mutation(
        "compose_skip_clear",
        "compose",
        "include/pond.hpp",
        "        std::memset(grid.data(), 0, grid.size() * sizeof(Cell));",
        "        // mutated: omit grid clear",
        "leave previous frame's cells in grid",
        "render",
    ),
    Mutation(
        "compose_skip_lilies",
        "compose",
        "include/pond.hpp",
        "        if (include_lilies && !lily_specs.empty()) {",
        "        if (false && include_lilies && !lily_specs.empty()) {",
        "omit lily pads from composed grid",
        "render",
    ),
    # --- fish ---
    Mutation(
        "fish_body_shade_sign",
        "fish",
        "include/pond.hpp",
        "clamp(.94 - .43 * dd * dd + .07 * fleck - 1.1 * v - .24 * u5)",
        "clamp(.94 - .43 * dd * dd + .07 * fleck + 1.1 * v - .24 * u5)",
        "invert dorsal/ventral body shading",
        "render",
        matches=2,
    ),
    Mutation(
        "fish_pattern_thresh",
        "fish",
        "include/pond.hpp",
        "if (pattern > .18 || ex * ex + ey * ey < .0025)",
        "if (pattern > .25 || ex * ex + ey * ey < .0025)",
        "shift koi scarlet pattern threshold",
        "render",
        matches=2,
    ),
    Mutation(
        "fish_drop_second_eye",
        "fish",
        "include/pond.hpp",
        "        for (int side : {-1, 1}) {\n            Vec eye = spine[4]",
        "        for (int side : {-1}) {\n            Vec eye = spine[4]",
        "skip drawing the second eye",
        "render",
    ),
    Mutation(
        "fish_tail_root_mark",
        "fish",
        "include/pond.hpp",
        "if (u < .13)",
        "if (u < .05)",
        "shrink tail-base '+' mark threshold",
        "render",
    ),
    Mutation(
        "fish_zero_spine_guard",
        "fish",
        "include/pond.hpp",
        "                double len = rot.length();\n                directions[i] = len > 0 ? rot * (1.0 / len) : Vec{1, 0};",
        "                directions[i] = rot * (1.0 / rot.length());",
        "remove zero-length spine direction guard (218c719)",
        "render",
    ),
    # --- lilies ---
    Mutation(
        "lily_slit_width",
        "lilies",
        "include/pond.hpp",
        "if (d > 1 || (abs(slit) < .178 && d > .1))",
        "if (d > 1 || (abs(slit) < .24 && d > .1))",
        "widen lily pad notch",
        "render",
    ),
    Mutation(
        "lily_flower_pollen",
        "lilies",
        "include/pond.hpp",
        "                if (d < .24)\n                    tmp_grid[idx] = {uint32_t(idx), 255, Water, Pollen, '@'};",
        "                if (d < .32)\n                    tmp_grid[idx] = {uint32_t(idx), 255, Water, Pollen, '@'};",
        "enlarge lotus flower pollen centre",
        "render",
    ),
    Mutation(
        "lily_snow_cache_stale",
        "lilies",
        "include/pond.hpp",
        "if (lily_pal_valid && snow == snowy_lilies && std::memcmp(lily_pal.data(), pal, sizeof(lily_pal)) == 0)",
        "if (lily_pal_valid && std::memcmp(lily_pal.data(), pal, sizeof(lily_pal)) == 0)",
        "ignore snow flag in lily palette cache",
        "render",
    ),
    # --- weather ---
    Mutation(
        "weather_rain_arc_char",
        "weather",
        "include/weather.hpp",
        "                put(x - k, y, '(', silver, brightness);",
        "                put(x - k, y, '[', silver, brightness);",
        "change rain ripple left-arc glyph",
        "render",
    ),
    Mutation(
        "weather_snow_water_tint",
        "weather",
        "include/pond.hpp",
        "            winter_pal[Water] = mix(colors[Water], 0x487bb6, .105);",
        "            winter_pal[Water] = colors[Water];",
        "drop winter tint on water colour",
        "render",
    ),
    Mutation(
        "weather_breeze_wake",
        "weather",
        "include/weather.hpp",
        "put(x - j, y + int(v), j % 5 ? '~' : '-', pal[Glint], .85 * (1 - j / 23.));",
        "put(x - j, y + int(v), j % 5 ? '-' : '~', pal[Glint], .85 * (1 - j / 23.));",
        "flip breeze wake characters",
        "render",
    ),
    Mutation(
        "weather_snow_cap_flower",
        "weather",
        "include/weather.hpp",
        "        if (role != Pad && role != Vein && role != Rim)",
        "        if (role != Pad && role != Vein && role != Rim && role != Pollen)",
        "let snow cap overwrite lotus pollen",
        "render",
    ),
    # --- rings & waves ---
    Mutation(
        "water_wave_thresh",
        "rings/waves",
        "include/pond.hpp",
        "f > .48 ? '~' : '-'",
        "f > .55 ? '~' : '-'",
        "raise wave crest '~' threshold",
        "render",
        extra=("_mm256_set1_pd(.48)", "_mm256_set1_pd(.55)"),
    ),
    Mutation(
        "ring_drop_second_crest",
        "rings/waves",
        "include/pond.hpp",
        "double weight = std::max(1.0 - abs(d - r) * inv_cw, .5 - abs(d - r2) * inv_cw);",
        "double weight = std::max(1.0 - abs(d - r) * inv_cw, 0.0);",
        "remove inner trailing ripple crest",
        "render",
    ),
    Mutation(
        "ring_drop_flash_tint",
        "rings/waves",
        "include/pond.hpp",
        "return effects && effects->flash > 0 ? mix(colors[Glint], colors[Pearl], effects->flash)",
        "return effects && false ? mix(colors[Glint], colors[Pearl], effects->flash)",
        "ignore music flash tint on rings",
        "render",
    ),
    # --- cell diff ---
    Mutation(
        "diff_char_only_skip",
        "cell diff",
        "include/pond.hpp",
        "if (!n)\n                continue;",
        "if (!full) n = std::remove_if(diff_cols.begin(), diff_cols.begin() + n,\n"
        "                [&](int x) { return grow[x].ch == prow[x].ch; }) - diff_cols.begin();\n"
        "            if (!n) continue;",
        "skip redraw when only cell colour changes",
        "damage",
    ),
    Mutation(
        "diff_two_buffer_bug",
        "cell diff",
        "include/pond.hpp",
        "        if (damage)\n            findDamage(*damage);",
        "        if (damage) {\n            shown = prev_grid;\n            shown_water = prev_water;\n            findDamage(*damage);\n        }",
        "report damage against buffer instead of shown frame",
        "damage",
    ),
    Mutation(
        "diff_ignore_water_change",
        "cell diff",
        "include/pond.hpp",
        "        if (shown.size() != grid.size() || shown_water != pal[Water]) {",
        "        if (shown.size() != grid.size()) {",
        "forget full-screen damage when water colour changes",
        "damage",
    ),
    # --- blit ---
    Mutation(
        "blit_alpha_255",
        "blit",
        "include/pond.hpp",
        "trow[x] = uint16_t(a + (a >> 7));",
        "trow[x] = uint16_t(a);",
        "drop 255->256 alpha scaling in glyph blend",
        "render",
    ),
    Mutation(
        "blit_skip_top_clear",
        "blit",
        "include/pond.hpp",
        "while (clear_mask) {",
        "while (clear_mask && !cell.ch) {",
        "leave stale rows when replacing a glyph",
        "damage",
        matches=2,
        extra=("if (!full)\n                    ink |=", "if (!full && !cell.ch)\n                    ink |="),
    ),
    Mutation(
        "blit_oob_right_edge",
        "blit",
        "include/pond.hpp",
        "int end = std::min(cw, w - px);",
        "int end = cw;",
        "write past right edge on non-multiple widths",
        "render",
        matches=2,
        extra=("if (n && changed[n - 1] * cw + cw > w)", "if (false)"),
    ),
    # --- damage cover ---
    Mutation(
        "cover_miss_tail_col",
        "damage cover",
        "include/damage.hpp",
        "            for (; x < cols; x++)\n                out[x >> 6] |= uint64_t(a[x] != b[x]) << (x & 63);",
        "            for (; x + 1 < cols; x++)\n                out[x >> 6] |= uint64_t(a[x] != b[x]) << (x & 63);",
        "skip rightmost column in scalar tail loop",
        "damage",
    ),
    Mutation(
        "cover_span_short_by_1",
        "damage cover",
        "include/damage.hpp",
        "                int a = i * 64 + start, b = a + len;",
        "                int a = i * 64 + start, b = a + len - 1;",
        "truncate every damage span by 1 cell",
        "damage",
    ),
    Mutation(
        "cover_always_merge_bands",
        "damage cover",
        "include/damage.hpp",
        "                if (joined <= cost + alone) {",
        "                if (true) {",
        "over-merge every non-empty row into one band",
        "damage",
    ),
    # --- parsers ---
    Mutation(
        "json_no_depth_limit",
        "parsers",
        "include/json.hpp",
        "        if (depth >= kMaxDepth)\n            return false;",
        "        if (false && depth >= kMaxDepth)\n            return false;",
        "disable JSON recursion depth cap (89e52e8)",
        "parser",
    ),
    Mutation(
        "json_no_int_range",
        "parsers",
        "include/json.hpp",
        "        if (r < double(INT_MIN) || r > double(INT_MAX))\n            return def;",
        "        if (false && (r < double(INT_MIN) || r > double(INT_MAX)))\n            return def;",
        "disable Json::integer range check (1a26dce)",
        "parser",
    ),
    Mutation(
        "weather_code_snow_broken",
        "parsers",
        "include/local_weather.hpp",
        "        if ((code >= 71 && code <= 77) || code == 85 || code == 86)",
        "        if ((code >= 71 && code <= 77) && code == 85)",
        "break WMO snow weather-code classification",
        "parser",
    ),
    Mutation(
        "config_allow_zero_fps",
        "parsers",
        "src/config.cpp",
        "    if (!(c.fps >= 1.0 && c.fps <= 60.0) || !(c.speed >= 0.05 && c.speed <= 5.0)) {",
        "    if (!(c.fps >= 0.0 && c.fps <= 60.0) || !(c.speed >= 0.05 && c.speed <= 5.0)) {",
        "accept fps = 0 in pond.toml parser",
        "config",
    ),
]


def summarize_failure(test_name: str, rc: int, stdout: str, stderr: str) -> str:
    if rc < 0:
        sig = -rc
        try:
            sname = signal.Signals(sig).name
        except ValueError:
            sname = f"SIG{sig}"
        return f"{test_name} ({sname})"
    combined = (stderr + "\n" + stdout).splitlines()
    for line in combined:
        line = line.strip()
        if any(
            k in line
            for k in (
                "FAIL",
                "Assertion",
                "AssertionError",
                "runtime error:",
                "ERROR:",
                "Aborted",
                "Segmentation",
            )
        ):
            if len(line) > 100:
                line = line[:97] + "..."
            return f"{test_name}: {line}"
    for line in combined:
        line = line.strip()
        if line:
            if len(line) > 100:
                line = line[:97] + "..."
            return f"{test_name}: {line}"
    return f"{test_name} (exit {rc})"


def run_cmd(cmd: list[str], cwd: Path, timeout: int = 45, env=None) -> tuple[int, str, str]:
    p = subprocess.run(
        cmd,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
        env=env,
    )
    return p.returncode, p.stdout, p.stderr


def setup_sandbox(dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    dst.mkdir(parents=True)
    for sub in ("include", "src", "tests", "python"):
        shutil.copytree(ROOT / sub, dst / sub)
    shutil.copy2(ROOT / "pond.toml", dst / "pond.toml")
    (dst / "build").mkdir()


def run_one(mut: Mutation, work_root: Path) -> tuple[Mutation, str, str, float]:
    t0 = time.monotonic()
    sandbox = work_root / mut.name
    try:
        setup_sandbox(sandbox)
        target = sandbox / mut.relpath
        text = target.read_text()
        edits = [(mut.old, mut.new, mut.matches)]
        if mut.extra:
            edits.append((*mut.extra, 1))
        for old, new, expected in edits:
            count = text.count(old)
            if count != expected:
                return mut, "ERROR", f"expected {expected} matches for {old!r}, found {count}", time.monotonic() - t0
            text = text.replace(old, new)
        target.write_text(text)

        cxx = [
            "g++",
            "-std=c++17",
            "-O2",
            "-fno-math-errno",
            "-fno-trapping-math",
            "-fno-exceptions",
            "-fno-rtti",
            "-Iinclude",
            "-Ibuild",
        ]

        # Order fastest likely killers first for each mutation category.
        if mut.suite == "render":
            steps = [
                ("test-weather", cxx + ["tests/weather.cpp", "-o", "build/test-weather", "-ldl"], ["./build/test-weather"]),
                ("test-effects", cxx + ["tests/effects.cpp", "-o", "build/test-effects", "-ldl"], ["./build/test-effects"]),
                ("test-damage", cxx + ["tests/damage.cpp", "-o", "build/test-damage", "-ldl"], ["./build/test-damage"]),
                ("test-golden", cxx + ["tests/golden.cpp", "-o", "build/test-golden", "-ldl"], ["./build/test-golden"]),
            ]
        elif mut.suite == "damage":
            steps = [
                ("test-damage", cxx + ["tests/damage.cpp", "-o", "build/test-damage", "-ldl"], ["./build/test-damage"]),
                ("test-golden", cxx + ["tests/golden.cpp", "-o", "build/test-golden", "-ldl"], ["./build/test-golden"]),
            ]
        elif mut.suite == "parser":
            steps = [
                (
                    "test-fuzz_replay",
                    cxx + ["tests/fuzz_replay.cpp", "src/config.cpp", "-o", "build/test-fuzz_replay", "-ldl"],
                    ["bash", "-c", "ulimit -s 8192; exec ./build/test-fuzz_replay"],
                ),
            ]
        elif mut.suite == "config":
            steps = [
                (
                    "test-fuzz_replay",
                    cxx + ["tests/fuzz_replay.cpp", "src/config.cpp", "-o", "build/test-fuzz_replay", "-ldl"],
                    ["./build/test-fuzz_replay"],
                ),
                (
                    "tests/config.py",
                    cxx + ["-shared", "-fPIC", "src/pond.cpp", "src/config.cpp", "src/power.cpp", "-o", "libpond.so", "-ldl"],
                    ["python3", "-B", "tests/config.py"],
                ),
            ]
        else:
            return mut, "ERROR", f"unknown suite {mut.suite}", time.monotonic() - t0

        for tname, build_cmd, exec_cmd in steps:
            rc, out, err = run_cmd(build_cmd, sandbox, timeout=45)
            if rc != 0:
                return mut, "COMPILE_ERR", summarize_failure(tname, rc, out, err), time.monotonic() - t0
            env = dict(os.environ)
            if tname == "tests/config.py":
                env["PYTHONPATH"] = str(sandbox / "python")
            rc, out, err = run_cmd(exec_cmd, sandbox, timeout=45, env=env)
            if rc != 0:
                return mut, "KILLED", summarize_failure(tname, rc, out, err), time.monotonic() - t0

        return mut, "SURVIVED", "passed all fast tests", time.monotonic() - t0
    except subprocess.TimeoutExpired as exc:
        return mut, "ERROR", f"{exc.cmd[0]} timed out", time.monotonic() - t0
    finally:
        shutil.rmtree(sandbox, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Run mutation tests against Koi Pond's fast test suite.")
    ap.add_argument("-j", "--jobs", type=int, default=3, help="parallel workers (1..6, default 3)")
    ap.add_argument("--filter", default="", help="only run mutations whose name or area contains substring")
    ap.add_argument("--markdown", action="store_true", help="print results as a Markdown table")
    args = ap.parse_args()

    jobs = max(1, min(6, args.jobs))
    selected = [m for m in MUTATIONS if not args.filter or args.filter in m.name or args.filter in m.area]
    if not selected:
        print("No mutations matched filter.", file=sys.stderr)
        return 2

    work_root = ROOT / "build" / "mutate"
    if work_root.exists():
        shutil.rmtree(work_root)
    work_root.mkdir(parents=True)

    t_start = time.monotonic()
    results = []
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            futs = [pool.submit(run_one, m, work_root) for m in selected]
            for f in futs:
                results.append(f.result())
    finally:
        shutil.rmtree(work_root, ignore_errors=True)

    elapsed = time.monotonic() - t_start
    killed = sum(1 for _, st, _, _ in results if st == "KILLED")
    survived = sum(1 for _, st, _, _ in results if st == "SURVIVED")
    errors = sum(1 for _, st, _, _ in results if st not in ("KILLED", "SURVIVED"))

    if args.markdown:
        print("| # | Area | Mutation | Fault | Status | Caught by |")
        print("|---|------|----------|-------|--------|-----------|")
        for idx, (m, st, detail, _) in enumerate(results, 1):
            print(f"| {idx} | {m.area} | `{m.name}` | {m.note} | **{st}** | `{detail}` |")
    else:
        for idx, (m, st, detail, dt) in enumerate(results, 1):
            print(f"{idx:2d}. [{st:8s}] {m.area:12s} {m.name:25s} ({dt:4.1f}s)  {detail}")

    print(f"\nSummary: {killed}/{len(results)} killed, {survived} survived, {errors} errors in {elapsed:.1f}s (jobs={jobs})")
    return 0 if survived == 0 and errors == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
