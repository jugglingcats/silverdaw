import type { WaveformReadyPayload } from '@shared/bridge-protocol'
import type { LibraryState } from './libraryTypes'
import type { Clip } from './projectTypes'
import { filePathKey } from './projectHelpers'

// Shared completeness contract for reusing waveform state on live clip creation.

function peakRatesMatch(left: number | undefined, right: number): boolean {
  return typeof left === 'number' && Math.abs(left - right) < 1e-6
}

export function clipHasCompleteWaveformData(
  clip: Clip,
  library: LibraryState,
  expected?: Pick<WaveformReadyPayload, 'peakCount' | 'laneCount' | 'peaksPerSecond' | 'sampleRate'>
): boolean {
  const clipPeaksPerSecond = clip.peaksPerSecond
  if (
    clip.peaks.length < 2 ||
    !(clip.sampleRate > 0) ||
    !(typeof clipPeaksPerSecond === 'number' && clipPeaksPerSecond > 0)
  ) {
    return false
  }
  if (
    expected &&
    (clip.peaks.length !== expected.peakCount * 2 ||
      !peakRatesMatch(clip.peaksPerSecond, expected.peaksPerSecond) ||
      clip.sampleRate !== expected.sampleRate)
  ) {
    return false
  }

  // Lane layout: 1 = summary only, 3 = + L/R, 4 = + low/mid/high bands,
  // 6 = + both. Old lane counts are never reinterpreted as frequency data.
  const laneCount = expected?.laneCount
  if (
    expected &&
    laneCount !== 1 &&
    laneCount !== 3 &&
    laneCount !== 4 &&
    laneCount !== 6
  ) {
    return false
  }
  const needsStereo = laneCount === 3 || laneCount === 6 || (expected === undefined && clip.channelCount === 2)
  // Bands are required for reuse: without them three-band display would fall
  // back to the summary indefinitely, so let a (cache-hit) peaks request fill
  // the entry instead of declaring the state complete early.
  const needsBands = laneCount === 4 || laneCount === 6 || expected === undefined
  if (!needsStereo && !needsBands) return true

  const sourcePath = filePathKey(clip.filePath)
  return library.items.some((item) => {
    if (filePathKey(item.filePath) !== sourcePath) return false
    if (needsStereo) {
      const channelEntry = library.channelPeaksByItemId[item.id]
      if (
        !(
          channelEntry !== undefined &&
          peakRatesMatch(channelEntry.peaksPerSecond, clipPeaksPerSecond) &&
          channelEntry.channels.length === 2 &&
          channelEntry.channels.every((channel) => channel.length === clip.peaks.length)
        )
      ) {
        return false
      }
    }
    if (needsBands) {
      const bandEntry = library.bandPeaksByItemId[item.id]
      if (
        !(
          bandEntry !== undefined &&
          peakRatesMatch(bandEntry.peaksPerSecond, clipPeaksPerSecond) &&
          bandEntry.bands.length === 3 &&
          bandEntry.bands.every((band) => band.length === clip.peaks.length)
        )
      ) {
        return false
      }
    }
    return true
  })
}

export function waveformReusePayload(
  clip: Clip,
  library: LibraryState
): { requestWaveform?: false } {
  return clipHasCompleteWaveformData(clip, library) ? { requestWaveform: false } : {}
}
