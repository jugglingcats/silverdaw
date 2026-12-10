// Frequency-band waveform lanes, shared by the timeline and Clip Editor
// renderers.
//
// Three-band mode draws the low / mid / high amplitude envelopes produced by
// the backend's zero-phase crossover (180 Hz / 4 kHz nominals) overlaid at one
// vertical centre and scale, low first so each lighter band sits on top —
// not in stacked rows. Renderers fall back to the summary lane whenever band
// data is unavailable (while loading, or for live recordings).

/** Draw order low → mid → high. */
export const BAND_LANE_COLORS = [0x2269a9, 0x84afc6, 0xd5d8dc] as const

/**
 * Per-lane draw alpha. The low band is semi-transparent so it blends with the
 * clip fill behind it instead of reading as a solid cutout, while the lighter
 * mid/high bands stay opaque on top.
 */
export const BAND_LANE_ALPHAS = [0.6, 1, 1] as const

/**
 * Temporal grain of the drawn band envelopes: one drawn column aggregates this
 * many milliseconds of audio. The band envelopes are loudness shapes, not
 * sample detail — decimating them to a fixed grain gives the coarse, smoothed
 * look three-band mode targets instead of the summary's per-pixel bars. The
 * summary and stereo modes keep their untouched one-pixel columns.
 */
export const BAND_COLUMN_MS = 40

/**
 * Upper bound on the decimated column width in pixels. At high zoom a fixed
 * millisecond grain would grow into very wide bars, so past this width the
 * grain refines again and detail returns for close-up editing.
 */
export const BAND_COLUMN_MAX_PX = 24

/**
 * Pixel width of one drawn band column at `pxPerSecond` viewport scale:
 * `BAND_COLUMN_MS` worth of audio, clamped to a whole column and to
 * {@link BAND_COLUMN_MAX_PX}. The Clip Editor passes its world px-per-source-
 * second, which is the same quantity, so both surfaces share one grain.
 */
export function bandColumnStep(pxPerSecond: number): number {
  if (!(pxPerSecond > 0)) return 1
  return Math.max(1, Math.min(BAND_COLUMN_MAX_PX, Math.round((pxPerSecond * BAND_COLUMN_MS) / 1000)))
}

/** Band lanes a peaks payload carries when it has frequency data. */
export const BAND_LANE_COUNT = BAND_LANE_COLORS.length
