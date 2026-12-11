# Three-band waveform: Stage 2 — stylised amplitude envelopes

## Objective

Match the visual intent of Mashup 2 more closely: clean, immediate beat attacks, smooth decays, continuous bass contours, and symmetric layered bands. The existing Stage 1 implementation fixes dragging, coordinate bugs, colour and linear scaling; retain these changes. The current display still exposes the oscillation and fine detail of raw band peaks. This is a display-only change, not a change to playback or beat detection.

Mashup 2's exact algorithm is unknown. The supplied screenshots are the visual target, not evidence of a particular proprietary DSP algorithm. Where possible use the same audio, time interval, zoom and clip height for visual comparison.

## Implementation

1. In `backend/src/dsp/Waveform.cpp`, retain the current chunked, zero-phase frequency separation and its endpoint fixes. Do not change crossover frequencies, the existing summary/stereo peak values, or the percussive-emphasis/beat-detection code.
2. Add a small peak envelope follower for each of the three frequency bands. Process only the core samples in source order, exactly once per sample, after frequency separation. Maintain the three follower states across chunks and peak buckets; initialize to zero once per file. Do not process the overlapping context through the follower.

   ```cpp
   // Compute once per file (or per band if using separate release constants).
   constexpr double releaseSeconds = 0.100;
   const float releaseCoeff = static_cast<float>(
       std::exp(-1.0 / (sampleRate * releaseSeconds)));

   // For each band, each core sample:
   envelope[band] = std::max(std::abs(bandSample),
                             envelope[band] * releaseCoeff);
   bucketPeak[band] = std::max(bucketPeak[band], envelope[band]);
   ```

   At the existing peak bucket flush, write `-bucketPeak[band]` and `+bucketPeak[band]` into the existing min/max lane slots. Reset the bucket maximum, not the envelope state. Handle the final partial bucket and silence. Keep amplitudes in the original sample units (do not normalize per bucket, clip, viewport or band). No full-track audio buffers, extra decode pass or additional dependencies.
3. Start with a common 100 ms exponential release time constant. This is the time to reach 36.8% of peak, not the time to zero. Try 40, 80, 120 and 180 ms on the same audio before selecting a final value. Prefer one shared constant if it looks good; consider separate band constants only if comparison justifies them. Keep instantaneous attack initially. If repeated low-frequency carrier ripples remain obvious, experiment with a short peak hold (approximately 10–20 ms) or a short-time energy envelope as a separately measured refinement; do not blindly add smoothing that shifts attacks.
4. Increment the peak cache version consistently across readers/writers and frontend validation as required. The binary lane layout can remain unchanged, but the meaning of the three band lanes has changed, and stale raw-band peaks must not be displayed. Use the existing invalidation/regeneration mechanism. No project schema change.

## Rendering

Retain the Stage 1 one-pixel rendering path, source mapping, linear amplitude scaling, zero baseline for silent bands, colour/opacity settings and mode-specific fill. Retain current summary and stereo rendering, clip gain/automation behaviour, trimming, reversal, tempo warp, culling and LOD behaviour.

Do not reintroduce viewport-relative aggregation, smoothing, or normalisation. At wide zoom the existing max LOD aggregation is appropriate for transient preservation. If the envelope still looks blocky at detailed zoom, only then consider linear interpolation between adjacent source-time envelope points at the existing resolution, applied to three-band mode only. Ensure mapping/interpolation is anchored to source time, and do not interpolate in a way that advances attacks materially. Do not start with spline fitting or a new rendering pipeline.

## Validation and visual tuning

- Test an impulse, a short sine burst in each band, a sustained low-frequency sine, silence, and a short kick-like exponentially decaying burst. Check symmetry, non-negative envelope, immediate response, expected release decay and continuity across chunk and bucket boundaries. Test the follower independently of the zero-phase filters, which can have existing pre-response; verify end-to-end transient timing against the existing band analysis.
- Check a sustained bass note no longer displays the prominent individual carrier oscillations seen in Stage 1. Compare all three bands on real music at normal mashup editing zoom, not just synthetic band-isolation fixtures.
- Compare screenshots from Stage 1 and Stage 2 with identical audio, source region, zoom, clip height and gain, and against Mashup 2 on that same audio if available. Compare candidate release values side by side. Aim for near-vertical leading edges and visibly smooth, tapering decays, not a continuous thick blob. Do not claim visual parity from tests alone or from different music. Record which parameter was selected and why.
- Confirm drag invariance at fully visible and edge-culled positions, and after panning; check Clip Editor and timeline. Preserve existing regression tests, update band-specific expectations where the representation intentionally changes, and verify summary/stereo peaks are unchanged.
- Confirm old cache invalidation and no stale raw band peaks. Run existing backend/frontend tests and app build; measure before/after waveform generation on the same representative track (cold cache). Report measured overhead, rather than estimating it. No unrelated refactoring.

## Optional later work (not part of this change)

If the white/grey layer still fails to emphasise kicks like the reference after envelope tuning, compare individual band contributions. The reference may use different frequency cutoffs, gains, or a full-band/percussive transient layer rather than three strict bands. Do not assume colour indicates frequency or redesign the bands in this stage. Try fixed band display gains only if the same-audio comparison demonstrates a clear need. Avoid adding UI preferences for tuning until a good default is established.
