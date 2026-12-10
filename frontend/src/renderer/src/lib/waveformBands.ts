// Frequency-band waveform lanes, shared by the timeline and Clip Editor
// renderers.
//
// Three-band mode draws the low / mid / high amplitude envelopes produced by
// the backend's zero-phase crossover (180 Hz / 4 kHz nominals) overlaid at one
// vertical centre and scale, low first so each lighter band sits on top —
// not in stacked rows. Bands draw through the same one-pixel columns and LOD
// selection as the other modes; only the excursion curve and colours differ.
// Renderers fall back to the summary lane whenever band data is unavailable
// (while loading, or for live recordings).

/** Draw order low → mid → high. */
export const BAND_LANE_COLORS = [0x2269a9, 0x84afc6, 0xd5d8dc] as const

/**
 * Per-lane draw alpha. Bands start fully opaque: a translucent low band blends
 * into the saturated clip fill and muddies the bass (review finding). The dial
 * stays here so the compositing can be retuned against the reference look
 * without touching the renderers.
 */
export const BAND_LANE_ALPHAS = [1, 1, 1] as const

/** Band lanes a peaks payload carries when it has frequency data. */
export const BAND_LANE_COUNT = BAND_LANE_COLORS.length

// Dark neutral the three-band clip fill mixes toward (zinc-900), matching the
// reference look's dark background.
const FILL_MIX_TARGET = { r: 24, g: 24, b: 27 }
/** How much of the target replaces the palette fill. */
const FILL_MIX = 0.6
/** How far each channel is pulled toward the channel mean (desaturation). */
const FILL_DESATURATE = 0.5

/**
 * Clip fill for three-band clips: the track's palette fill darkened and
 * desaturated toward a neutral. The band lanes are opaque and drawn over this
 * fill, so a saturated fill swallows the bass lane (blue-on-blue and friends);
 * the desaturated dark fill restores transient contrast while the clip's
 * border, header and selection still carry the track's identity. No other
 * mode and no global palette changes.
 */
export function threeBandClipFill(paletteFill: number): number {
  const r = (paletteFill >> 16) & 0xff
  const g = (paletteFill >> 8) & 0xff
  const b = paletteFill & 0xff
  const mean = (r + g + b) / 3
  const desaturate = (c: number): number => c + (mean - c) * FILL_DESATURATE
  const mix = (c: number, target: number): number => desaturate(c) * (1 - FILL_MIX) + target * FILL_MIX
  return (Math.round(mix(r, FILL_MIX_TARGET.r)) << 16) |
    (Math.round(mix(g, FILL_MIX_TARGET.g)) << 8) |
    Math.round(mix(b, FILL_MIX_TARGET.b))
}
