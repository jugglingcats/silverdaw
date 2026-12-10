# Silverdaw — three-band waveform corrective implementation

## Context and scope

Repository: `jugglingcats/silverdaw`; work on `feature/three-band-waveform`. Compare against the fork's `main` using `git diff main...HEAD` (also check `git diff main HEAD` if needed). The feature already generates three frequency lanes and renders them. Keep the existing preference, lane layout, bridge, cache and beat detection unchanged in the first stage. Do not reimplement the feature or change other waveform modes. Do not commit/push unless separately requested.

Reference: Mashup 2 screenshot shows sharp beat attacks, smooth, comparatively uncluttered decay, overlapping blue/grey/light grey bands and a dark neutral background. The current Silverdaw screenshot shows large polygonal segments, reduced transient contrast and a dark blue band muddied by the coloured clip background. Reported bug: moving a clip horizontally changes its internal waveform. The screenshots are not established as identical audio/zoom, so use the same source audio and time scale for controlled comparisons. The exact Mashup 2 algorithm is unknown.

## Stage 1 — correctness and minimal renderer changes

### 1. Remove the new coarse aggregation

`frontend/src/renderer/src/lib/waveformBands.ts` defines `BAND_COLUMN_MS = 40`, `BAND_COLUMN_MAX_PX = 24` and `bandColumnStep()`. `lib/timeline/clipRenderer.ts` uses these to aggregate many pixels of extrema and join the resulting values by diagonal strips (around lines 395–524 and 532–556 in reviewed branch).

- Remove the 40 ms/24 px decimation from the three-band path on all surfaces. Use the existing one-pixel draw path and LOD selection first. If the new strip helper is now unused, remove it and the obsolete coarse-grain constants/tests. Do not modify the summary/stereo algorithm.
- The old approach locates a window's maximum at its left edge and interpolates from the preceding window, smearing attacks backwards. Avoid that. At high zoom, if stair-stepping remains visible, interpolate adjacent fine source-envelope samples at their actual time coordinates (existing `sampleInterpolatedPeak()` may help; verify its index convention). Do not interpolate between wide maximum windows or use a spline that overshoots. Do not add smoothing merely to match a screenshot.
- Continue to use the same source-time LOD for all three bands. At zoom scales where LOD aggregation masks transients, compare against the base peaks before changing policy. Do not change global LOD behaviour.

### 2. Fix position invariance and strip bug

The branch begins its coarse loop at `pxFrom` from `visibleColumnRange(absX,w,worldLeft,worldRight)`. `pxFrom` changes as a clip moves through the culling region, so the coarse windows change phase. E.g. with step 24, visible starts 0 and 1 produce distinct windows. This is a concrete bug for partially culled clips; it does NOT by itself explain a fully visible clip changing shape. Removing the coarse step fixes this cause. If any coarse sampling remains, anchor the grid in source time (or fixed clip-local coordinates for pure translations), and use culling solely to decide which already-defined columns to emit. Include preceding/following vertices where interpolation requires them; clip geometry at actual boundaries. Never re-anchor to the visible range. Handle fractional clip widths, partial final columns, reverse and warp correctly.

`closeStrip()` currently calls `pushWaveQuad(stripPx, stripTop, endPx, stripBot)` using local x, but other mesh vertices are world coordinates. If this path survives, use `absX + stripPx` and `absX + endPx`; close a gap at the end of the previous valid column, not beyond the audio. Otherwise delete the obsolete path. Check equivalent Clip Editor code for coordinate and culling errors.

Reproduce the user's drag in the actual UI, both fully visible and clipped by the viewport; compare `main` summary/stereo and feature mode. At constant zoom/tempo/source range/gain, a drag should alter only x (and y if changing tracks). Trace drag-preview `Clip` fields (`startMs`, `inMs`, `durationMs`, warp ratio, reversed, library source id), chosen LOD, source peak arrays and generated vertices if symptoms persist. Check that the drag preview uses the same mode/source data as the settled clip. Do not assume the viewport-phase issue explains every case. Fractional pixel rasterisation can change edge antialiasing, not the underlying geometry.

### 3. Use linear amplitude scaling for bands

`lib/timeline/waveformColumn.ts` uses a shared `WAVEFORM_GAMMA = 0.5`; the branch reuses this for each band. It boosts weak material (0.01 -> 0.1) and reduces contrast between transients and background. Preserve the existing gamma for conventional modes. In three-band mode only, initially use `clamp(amplitude * gain, 0, 1) * laneHalf` for each excursion, with the current envelope gain and safe zero/NaN behaviour. Compare on representative audio. No independent per-band, clip, zoom or viewport normalisation. If necessary use fixed, documented band gains calibrated on several sources, not one song. Keep band styling shared by timeline and Clip Editor. Prefer no baseline contribution for a silent individual band if the foreground baseline hides others; preserve any existing summary/stereo baseline.

### 4. Colour and composition

`waveformBands.ts` sets low band alpha 0.6, other lanes opaque; the clip still has a saturated track fill. This blends the bass into red/brown. Start with opaque bands over the existing background and compare. Reference looks like blue bass and overlapping neutral greys, possibly with translucent compositing; do not claim exact colour assignments. If required, propose a mode-specific dark/desaturated clip fill retaining track identity in borders/headers; do not change global palettes or other modes. Keep low -> mid -> high draw order initially. Inspect isolated band views/debug plots to see whether a lane is obscured by another before changing ordering or gains. No new settings.

### 5. Fix backend memory-safety defect independently

`backend/src/dsp/Waveform.cpp`, `boxcarPassOffset()` (around lines 30–49): after writing the last output, the rolling sum still accesses `in[base+i+half+1]`. The input is guaranteed only through the final valid window. With the maximum low-pass radius and full-size chunks this reads one float beyond both the padded allocation (pass 1) and scratch allocation (pass 2). The value is unused, but this is undefined behaviour. Guard the two updates with `if (i + 1 < outLen)` or initialise the first output and update before subsequent outputs. Do not change filter arithmetic for valid samples. Add ASan coverage if supported. This fix alone does not require a cache version bump if valid output values remain unchanged.

Also check the new absolute sample-index casts to `int` in reflected padding; retain `juce::int64` for file positions and use checked chunk-local indexes (long audio may exceed INT_MAX samples). Compare chunked filtering to the full-buffer reference on very short files, since the existing per-pass reflect/clamp extension need not equal filtering one pre-padded extension twice on extremely short inputs. Fix only if tests demonstrate mismatch or out-of-range access. No changes to `emphasisePercussiveContent()` or beat detection.

## Stage 2 — only if the renderer fixes do not meet the visual target

The current backend stores signed extrema of raw filtered waveforms. A visual amplitude envelope may be better suited to the reference than raw min/max peaks. Validate using plots of individual bands first. Prototype attack/release envelope processing in the waveform generator only, independent from the beat detector:

```
mag = abs(filteredSample)
coeff = mag > env ? attackCoeff : releaseCoeff
env = coeff * env + (1 - coeff) * mag
// coeff = exp(-1 / (sampleRate * timeConstantSeconds))
```

Start with a fast ~1 ms attack (or instant peak attack if needed) and ~30 ms release, adjustable as internal constants for evaluation. Maintain separate state per band across chunk cores and peak buckets; never feed overlapping context twice. Accumulate the largest envelope in each existing peak bucket and store symmetric [-amplitude,+amplitude] pairs in band lanes only. No look-ahead smoothing or synthetic beat-triggered shapes. Keep source audio alignment and measure actual onset rise/decay; do not invent percussion where none exists. Reversed clips should show the source envelope reversed (no need to recompute per clip). If modifying stored band values, increment the existing peak cache version to invalidate stale data. Keep summary and channel values identical to `main`, no new lane format, no new dependencies.

If frequency isolation remains poor even with linear scaling, evaluate the existing two-boxcar low-pass response on synthetic tones: the nominal 180/4000 Hz values are not brick-wall crossovers, and cascading shifts the effective -3 dB point. Do not change the shared beat detection filters; any replacement must be waveform-only and supported by evidence. Do not combine filter changes, envelope changes and rendering changes in one untestable step.

## Tests and validation

1. Compare exact summary/stereo output with `main` and run existing backend/frontend tests; verify cache round-trip and fallback, preference, beat grid, trim/split/reverse/warp and volume envelopes.
2. Add deterministic renderer tests using synthetic peaks with a narrow transient. At fixed zoom, compare interior vertices/excursions in clip-local coordinates for translations including fractional x, viewport clipping and scrolling; match visible intersection after excluding boundary-only geometry. Check a fully visible clip as well. Ensure no vertices appear at unshifted local x. Assert that an impulse does not move or smear by tens of milliseconds when translating.
3. Add synthetic audio fixtures: silence, low/mid/high tones, exponential-decay kick with fast attack, short high-frequency percussion and sustained background. Test events near chunk boundaries, at file endpoints and very short input. ASan for full-sized chunk reads if supported. If implementing Stage 2, verify envelope time constants, chunk independence, exact legacy lanes and cache invalidation. Use no copyrighted test tracks in the repository.
4. Build the frontend and native backend using the repository's documented commands. Run app if the environment supports Windows/JUCE/Electron; otherwise clearly distinguish successful unit tests from unavailable native/manual tests. Take before/after screenshots at equal zoom and same audio, ideally with band-isolated traces as well as overlays. Drag clips slowly across viewport and release; the same source peaks must translate rigidly. Record cold/warm peak generation timings and redraw performance; removing decimation can increase mesh work, so measure before adding optimisation.
5. Report changed files, confirmed causes, tests/build output, screenshots where possible and residual limitations. Prefer two small commits or patches (renderer/correctness, optional envelope refinement) rather than unrelated refactoring. Do not claim Mashup 2 parity without controlled visual comparison.

## Review provenance and limits

Raw files inspected from both branches: `backend/src/dsp/Waveform.cpp`, `frontend/src/renderer/src/lib/timeline/clipRenderer.ts`; also feature `waveformBands.ts`, `waveformColumn.ts`, `peaksLod.ts`, `clipEditorWaveMesh.ts`, `PercussiveEmphasis.cpp`. GitHub compare endpoint and full clone were unavailable in review environment. Verify entire actual diff and test/build locally; no build or UI reproduction was performed by reviewer. Line numbers are approximate 1-based positions in the fetched branch, and may drift. The renderer and memory-safety issues are directly supported by source; the proposed envelope model is a hypothesis to evaluate, not a verified reconstruction of Mashup 2.
