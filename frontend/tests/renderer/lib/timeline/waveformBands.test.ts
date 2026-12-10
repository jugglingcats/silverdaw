import { describe, expect, it } from 'vitest'
import {
  BAND_COLUMN_MAX_PX,
  BAND_LANE_ALPHAS,
  BAND_LANE_COLORS,
  bandColumnStep
} from '@/lib/waveformBands'

describe('bandColumnStep', () => {
  it('keeps one-pixel columns when the viewport already aggregates past the grain', () => {
    // At ≤ 25 px/sec each pixel already spans ≥ 40 ms of audio, so no decimation.
    expect(bandColumnStep(0)).toBe(1)
    expect(bandColumnStep(-10)).toBe(1)
    expect(bandColumnStep(20)).toBe(1)
    expect(bandColumnStep(25)).toBe(1)
  })

  it('scales with the viewport to hold the millisecond grain', () => {
    expect(bandColumnStep(100)).toBe(4) // 100 px/s × 40 ms
    expect(bandColumnStep(250)).toBe(10)
    expect(bandColumnStep(500)).toBe(20)
  })

  it('caps the column width so detail returns at close zoom', () => {
    expect(bandColumnStep(2000)).toBe(BAND_COLUMN_MAX_PX)
    expect(bandColumnStep(50_000)).toBe(BAND_COLUMN_MAX_PX)
  })
})

describe('band lane palette', () => {
  it('draws three opaque-topped lanes with a translucent low band', () => {
    expect(BAND_LANE_COLORS).toHaveLength(3)
    expect(BAND_LANE_ALPHAS).toHaveLength(BAND_LANE_COLORS.length)
    // The low band blends behind the lighter bands; mid/high stay opaque.
    expect(BAND_LANE_ALPHAS[0]).toBeLessThan(1)
    expect(BAND_LANE_ALPHAS[1]).toBe(1)
    expect(BAND_LANE_ALPHAS[2]).toBe(1)
  })
})
