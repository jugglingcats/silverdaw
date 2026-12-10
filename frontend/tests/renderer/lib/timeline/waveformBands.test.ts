import { describe, expect, it } from 'vitest'
import { BAND_LANE_ALPHAS, BAND_LANE_COLORS, threeBandClipFill } from '@/lib/waveformBands'

describe('band lane palette', () => {
  it('draws three lanes in low/mid/high order', () => {
    expect(BAND_LANE_COLORS).toHaveLength(3)
    expect(BAND_LANE_ALPHAS).toHaveLength(BAND_LANE_COLORS.length)
  })

  it('starts fully opaque: translucent bands blend into the clip fill', () => {
    expect(BAND_LANE_ALPHAS[0]).toBe(1)
    expect(BAND_LANE_ALPHAS[1]).toBe(1)
    expect(BAND_LANE_ALPHAS[2]).toBe(1)
  })
})

describe('threeBandClipFill', () => {
  it('darkens and desaturates a saturated palette fill toward a neutral', () => {
    // A vivid blue: the result must be darker, less saturated, and still blue-ish
    // so track identity survives in the fill's hue.
    const fill = threeBandClipFill(0x2563eb)
    const r = (fill >> 16) & 0xff
    const g = (fill >> 8) & 0xff
    const b = fill & 0xff
    expect(b).toBeGreaterThan(r)
    expect(b).toBeLessThan(0xeb)
    expect(r).toBeGreaterThan(0x25 - 1)
    // No channel brighter than the original blue channel.
    expect(Math.max(r, g, b)).toBeLessThan(0xeb)
  })

  it('maps a mid-grey fill to near the dark target regardless of hue', () => {
    const fill = threeBandClipFill(0x808080)
    // Grey is already desaturated; the mix darkens it toward zinc-900.
    expect(fill).toBeLessThan(0x808080)
    const r = (fill >> 16) & 0xff
    const g = (fill >> 8) & 0xff
    const b = fill & 0xff
    // Stays neutral (channels within a couple of steps of each other).
    expect(Math.abs(r - g)).toBeLessThanOrEqual(2)
    expect(Math.abs(g - b)).toBeLessThanOrEqual(3)
  })
})
