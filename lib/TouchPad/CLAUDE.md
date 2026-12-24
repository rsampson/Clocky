# TouchPad library and tuning

The touch pad is read via an RC-delay trick by the project-local, reusable library **`lib/TouchPad/`** (no dependencies on the rest of Clocky; see the header comment in `TouchPad.h` for the full rationale). `DriverPin` (D3) charges the pad through a 300k resistor; `SensorPin` (D7) reads it. Key points, each learned the hard way:

- **Measurement:** one rise-time reading every 3 ms (CPU cycle counter + direct GPIO registers, interrupts off, 100 us discharge, 1 ms timeout). `measureNs()` is `IRAM_ATTR` — from flash, an instruction-cache miss mid-measurement added a fixed ~4 us (+45 %) to ~12 % of readings in the full firmware and caused phantom presses (the standalone tuner never showed it because its loop stayed cached). Keep the discharge wait a short `delayMicroseconds()`, not `delay()`: `delay()` yields to Wi-Fi right before timing, and a 10 ms one was the noisiest setting measured.
- **Filter:** decision on the median of the last 7 readings (21 ms ≥ one 50/60 Hz cycle). Press: median >+35 % over a self-tracking baseline for 15 readings in a row (~45 ms). Release: <+8 %. Baseline tracks untouched readings in fixed point (x256 — in plain ns, slow tracking rounded to zero movement upward), rising with tau ~3 s and falling 64x faster (tau ~50 ms). Held above release for 30 s → becomes the new baseline (an object left by the pad can't latch it "held"). Rises past half the press level that fall back are `nearMisses()` (Clocky logs them, at most once a minute).
- **Timeouts:** an isolated timeout counts as a very *long* reading (strong touch); only 12 in a row (~36 ms; `stuckChecks`, kept below `confirmChecks` so a dead pad is flagged before its timeouts could confirm a press) means `stuck()` → untouched, logged by Clocky.
- **Power supply matters most.** On USB (earthed via the PC) everything is clean: hover +3..9 %, taps +60..230 %. On an ungrounded 2-prong wall adapter, the adapter's Y-cap leakage puts 50/60 Hz on the clock's ground, and behaviour depends on **plug orientation**: in one, hovering 0.5–2 cm reads up to +26 % (grazes +51 %, taps +184..228 %); in the other, a touching finger makes readings swing with the mains cycle including timeouts (hence the timeout rule) and Wi-Fi activity right after connecting gives 15–30 ms bursts of 50–1000 us readings with nobody touching (hence the ~45 ms confirm). The +35 % / 45 ms / timeout rules were chosen by replaying recordings from both orientations (`tools/captures/`).
- `begin()` learns the baseline, so keep hands off at boot (a wrong baseline self-corrects).

How Clocky uses the pad is described under `touch_input` in `src/CLAUDE.md`.

## Tuning

`platformio.ini` also has a `touch_tuner` env (not built by a plain `pio run`; `default_envs = esp12e`) for re-tuning the touch pad:

```bash
pio run -e touch_tuner -t upload                                   # replaces the clock firmware until you re-flash esp12e
~/.platformio/penv/bin/python tools/touch_capture.py capture        # sends 's', records until "# done", prints stats
~/.platformio/penv/bin/python tools/touch_capture.py analyse a.csv b.csv   # pooled stats over several runs
~/.platformio/penv/bin/python tools/touch_watch.py --host clocky.local --secs 75 --out x.csv   # over Wi-Fi (needs -D TOUCH_DIAG)
~/.platformio/penv/bin/python tools/touch_watch.py replay x.csv --press 35   # offline what-if on a recording
```

Tuning tools: `tools/touch_tuner` + `tools/touch_capture.py` (guided OLED test, serial, USB only — first-pass tuning; sweeps `settleUs` and measures rise time with the library's own `TouchPad::measureNs()`, pins from `src/config.h`); `tools/touch_watch.py` (records over Wi-Fi from `GET /api/touchraw`, the only way to measure on wall power; `replay FILE` re-runs an offline port of `TouchPad::decide()` with `--press/--release/--window/--confirm/--shift/--stuck/--relearn` — keep it in sync with the library). `/api/touchraw` and a per-press raw-reading log line exist only when built with `-D TOUCH_DIAG` (in `build_flags`; ~2.8 KB RAM).
