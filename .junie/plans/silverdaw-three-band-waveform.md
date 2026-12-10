# Silverdaw — Three-band waveform display

## Objective

Add an optional frequency-coloured waveform display, similar to Mashup 2, showing overlapping low-, mid- and high-frequency amplitude envelopes. Extend the existing waveform display preference with `threeBand` (label: **Three-band (frequency)**).

This is a visual feature only. Minimise the diff and reuse the existing DSP, peak cache, background processing and PixiJS rendering infrastructure. Keep the current default display mode and existing summary/stereo behaviour unchanged.

## 1. Frequency separation

Reuse `zeroPhaseLowPass()` from `backend/src/dsp/PercussiveEmphasis.h/.cpp`. It is already exposed and implements two centred moving-average passes with reflected boundaries. Do not introduce a new filter, FFT or dependency.

Use the existing nominal band thresholds (180 Hz and 4,000 Hz). For the existing mono summary signal, at the source sample rate:

```cpp
low       = zeroPhaseLowPass(mono, sampleRate, kPercussiveLowBandHz);
belowHigh = zeroPhaseLowPass(mono, sampleRate, kPercussiveHighBandHz);
// For each sample i:
mid[i]  = belowHigh[i] - low[i];
high[i] = mono[i] - belowHigh[i];
```

These are complementary, approximate frequency bands, not sharp crossover filters. Accumulate the unweighted band samples into min/max peaks. Do not use the percussive emphasis weights, peak restoration or its short-input bypass. Do not change `emphasisePercussiveContent()` or beat detection behaviour. A tiny shared helper is acceptable if needed for the filter's effective window radius; avoid a broader DSP refactor.

## 2. Waveform generation

Extend `computePeaks()` in `backend/src/dsp/Waveform.cpp` and its result contract in `Waveform.h`.

- Generate the frequency peaks during the existing background waveform scan, irrespective of the selected display mode. Do not add a separate analysis job or decode the whole file twice.
- Reuse the existing mono downmix and peak bucket boundaries. Preserve the existing summary and channel peak values exactly, including the final partial bucket. Do not resample or change the current samples-per-peak calculation as part of this feature.
- The centred filter needs samples on both sides of each output sample. Process bounded, overlapping chunks with sufficient left/right context (the combined radius of the two filter passes; for an odd kernel of length N, this is N − 1 samples). Use the larger radius of the two low-pass filters. Only accumulate peaks for the core of each chunk, retaining the existing bucket state across chunks. Apply reflected boundary handling at actual file endpoints, not at internal chunk boundaries.
- Reuse adjacent decoded samples for context where practical. Do not allocate full-track filtered buffers. Keep working memory proportional to chunk size, apart from the peak output arrays.
- Handle mono, stereo, multichannel, short files, silence and failed reads without crashes or invalid peak data.

Both the standard timeline density and higher-resolution Clip Editor requests must use the same band definitions. The waveform must cover the entire source, independently of beat analysis.

## 3. Peak cache and data transport

Extend the existing lane-major min/max representation, retaining all existing lane indices:

| Source | Lane order |
| --- | --- |
| Stereo | Summary, Left, Right, Low, Mid, High |
| Mono / other non-stereo | Summary, Low, Mid, High |

Keep the binary header and payload structure in `backend/src/project/PeaksCache.cpp`. Increment the cache version from 2 to 3 (or the next version if the checkout has changed). Old caches should regenerate through the existing cache-miss path; do not add migration code. Preserve cache keys, atomic write behaviour and source invalidation rules.

Trace the complete peak data path before modifying it: backend responses, shared protocol, Electron/main/preload as applicable, renderer parser, library store, any alternate peak producers and LOD construction. Update lane-count assumptions and split out frequency bands explicitly; do not expose the extra lanes as stereo channels. Existing consumers of summary and left/right peaks must continue to receive the same data. Support summary-only data where already used as a fallback; do not interpret old three-lane stereo data as frequency data. No changes to persisted project/clip schemas unless demonstrably unavoidable.

Reuse the source item's peak data for trimmed, split and saved clips. Follow existing ownership, eviction and LOD conventions rather than duplicating arrays per clip.

## 4. Rendering and preference

- In `frontend/src/renderer/src/lib/timeline/clipRenderer.ts`, add a branch alongside the existing summary and stereo modes. Reuse `drawLane()`, `flushWaveMesh()`, LOD selection and existing source-time mapping. Draw low, mid and high in that order at the same vertical centre and scale, not in stacked rows.
- Use a fixed, distinguishable palette (initial suggestion: low `#2269A9`, mid `#84AFC6`, high `#D5D8DC`). Keep clip colours, borders, selection and overlays unchanged. No new colour settings. Start with the existing amplitude scaling; do not independently normalise each band.
- Apply the same display mode to the Clip Editor using its existing waveform rendering path and `clipEditorWaveMesh.ts` mesh builder. Retain its current zoom, pan and timing behaviour.
- Extend the shared `WaveformDisplayMode` type, existing preferences UI, sanitisation and persistence (including main process and `uiStore.ts`). Keep the existing default. A preference change should redraw immediately without recomputing peaks or restarting the application.
- Fall back to the existing summary display whenever band data is unavailable, including while loading or for live recordings. Redraw when valid data arrives. Preserve the existing stereo mode and its fallback behaviour.

## 5. Performance and scope boundaries

Do not change the audio engine, playback, beat detection scheduling, beat grids, import workflow or live recording peak generation. No new worker, IPC mechanism, cache format family, project migration, dependencies or unrelated refactoring.

Use existing waveform timing logs to compare cold peak generation and warm cache loads before/after on representative tracks. Include a long track and a project with multiple tracks. Report elapsed time and cache size; check memory and rendering responsiveness. Additional cost is expected (stereo base peak payload approximately doubles; mono grows fourfold). Do not assume filtering cost is negligible or introduce further optimisation without evidence.

## 6. Tests and acceptance criteria

Use the repository's existing test infrastructure. Implement focused regression coverage:

- Existing summary/stereo peak values unchanged; correct lane ordering, bucket counts and cache round-trip. Old cache version regenerates safely.
- Synthetic low/mid/high tones predominantly appear in the appropriate band, allowing for the existing filters' broad response. Silence stays silent. Verify sample-level reconstruction within floating-point tolerance and compare chunked filtering against the existing full-buffer filter on impulses near chunk boundaries and file endpoints. No artificial seams or added filter delay.
- Existing beat detection tests pass without changed expected outputs.
- Three-band mode works in timeline and Clip Editor at different zoom levels, including trims, splits, reversed and tempo-warped clips and existing volume-envelope rendering. Missing data uses the summary fallback.
- Existing modes retain their appearance and default; preference persists across restart. No playback or project-loading regressions.

Before coding, inspect local repository instructions and actual implementations; the referenced files reflect public `main` at the time of writing. Adapt identifiers to the checkout without expanding scope. Run relevant backend/frontend tests and builds. Report files changed, test results, measured performance and any outstanding limitations.
