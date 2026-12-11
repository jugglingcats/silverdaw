#include "Waveform.h"
#include "Log.h"
#include "PercussiveEmphasis.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <juce_audio_basics/juce_audio_basics.h>
#include <limits>

namespace silverdaw::waveform
{

namespace
{
constexpr int kChunkSamples = 1 << 15; // 32 768 core samples per disk read
// `zeroPhaseLowPass` cascades two centred boxcar passes (its default), so each
// band filter reaches two kernel radii around any output sample.
constexpr int kBandFilterPasses = 2;
constexpr int kMaxLanes = kStereoLaneCount;

// Reflect a file index about [0, n) exactly as `centredBoxcarPass`'s sampleAt
// does — a single mirror, then clamp — resolved in 64 bits because long files
// can exceed the 32-bit sample-index range.
juce::int64 reflectedFileIndex(juce::int64 index, juce::int64 n)
{
    if (index < 0) index = -index;
    if (index >= n) index = 2 * (n - 1) - index;
    return std::clamp<juce::int64>(index, 0, n - 1);
}

// One centred boxcar pass: out[i] = mean(in[base + i - half .. base + i + half])
// for i in [0, outLen). The caller guarantees those input indices are valid —
// boundary reflection belongs to the padding, not to this loop.
void boxcarPassOffset(const float* in, float* out, int outLen, int base, int half)
{
    if (half <= 0)
    {
        for (int i = 0; i < outLen; ++i)
            out[i] = in[base + i];
        return;
    }

    double sum = 0.0;
    for (int k = base - half; k <= base + half; ++k)
        sum += in[k];

    const double norm = 1.0 / static_cast<double>(2 * half + 1);
    for (int i = 0; i < outLen; ++i)
    {
        out[i] = static_cast<float>(sum * norm);
        // Slide the window only while a following output exists: the update for
        // the LAST output would read one sample beyond the window the caller
        // guarantees (and past the allocation). Same values in the same order
        // for every valid output either way.
        if (i + 1 < outLen)
        {
            sum -= in[base + i - half];
            sum += in[base + i + half + 1];
        }
    }
}

// Two-pass centred low-pass reproducing the full-buffer `zeroPhaseLowPass`
// exactly, writing the core's filtered values compactly into `out`.
//
// Pass one reads the chunk's mirrored sample padding: with the padding holding
// x[reflected(file index)], its values equal the full-buffer pass one at the
// corresponding file index. Pass two must then index ITS input (the pass-one
// values) with the same reflected extension — the full-buffer filter reflects
// the pass-one index, which on files shorter than the kernel is NOT the same
// as filtering one pre-padded extension twice. So the pass-two input window is
// assembled explicitly from reflected file positions before the final pass.
void filterBand(const float* padded, float* passScratch, float* pass2Scratch, float* out,
                juce::int64 readPos, juce::int64 totalSamples, int coreLen, int half, int context)
{
    const int aLen = coreLen + 2 * half;
    boxcarPassOffset(padded, passScratch, aLen, context - half, half);
    for (int j = 0; j < aLen; ++j)
    {
        const auto source = reflectedFileIndex(readPos - half + j, totalSamples);
        // passScratch holds pass one at file index (readPos - half + j), and a
        // file index s maps to scratch position s - readPos + half.
        pass2Scratch[j] = passScratch[static_cast<int>(source - readPos) + half];
    }
    boxcarPassOffset(pass2Scratch, out, coreLen, half, half);
}
} // namespace

PeaksResult computePeaks(const juce::File& file, juce::AudioFormatManager& formatManager, int peaksPerSecond)
{
    const auto startMs = juce::Time::getMillisecondCounterHiRes();
    silverdaw::log::info("waveform", "compute start " + file.getFileName() + " ppS=" + juce::String(peaksPerSecond));
    PeaksResult result;
    result.peaksPerSecond = peaksPerSecond;

    if (!file.existsAsFile() || peaksPerSecond <= 0)
    {
        silverdaw::log::warn("waveform", "compute abort: file missing or bad ppS for " + file.getFileName());
        return result;
    }

    // Use an independent reader so waveform scans don't share engine read state.
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader == nullptr)
    {
        // Probe bytes because some JUCE readers decode more formats than their extensions advertise.
        if (auto stream = file.createInputStream())
        {
            reader.reset(formatManager.createReaderFor(std::move(stream)));
        }
    }
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
    {
        silverdaw::log::warn("waveform", "could not open reader for " + file.getFullPathName());
        return result;
    }

    result.sampleRate = reader->sampleRate;
    const auto totalSamples = reader->lengthInSamples;
    const int numChannels = static_cast<int>(reader->numChannels);
    const int samplesPerPeak = juce::jmax(1, static_cast<int>(reader->sampleRate / peaksPerSecond));
    const auto peakCount = static_cast<int>((totalSamples + samplesPerPeak - 1) / samplesPerPeak);

    // Keep lane policy in lockstep with the renderer's peaks parser.
    const bool stereo = numChannels == 2;
    const int laneCount = stereo ? kStereoLaneCount : kNonStereoLaneCount;
    result.laneCount = laneCount;

    // Band-filter overlap: each low-pass cascade needs this many neighbouring
    // samples around a core output sample, so chunks are read and filtered with
    // that much context and only the core accumulates peaks. Mirrored fill at
    // the real file endpoints keeps the edges identical to a full-buffer pass.
    const int halfLow = zeroPhaseLowPassKernelLength(reader->sampleRate, silverdaw::kPercussiveLowBandHz) / 2;
    const int halfHigh = zeroPhaseLowPassKernelLength(reader->sampleRate, silverdaw::kPercussiveHighBandHz) / 2;
    const int maxHalf = std::max(halfLow, halfHigh);
    const int context = kBandFilterPasses * maxHalf;

    result.peaks.assign(static_cast<std::size_t>(peakCount) * 2U * static_cast<std::size_t>(laneCount), 0.0F);

    // Band lanes hold a stylised peak envelope, not raw band extrema: each band
    // is full-attack (the max() form reacts to a rise within one sample) with a
    // shared exponential release. This hides the band's carrier oscillation and
    // filter ripple so hits read as attack/decay shapes; sample units are kept
    // (no normalisation). Decay to 36.8% of a peak takes this many seconds.
    constexpr double kBandEnvelopeReleaseSeconds = 0.100;
    const float bandReleaseCoeff =
        static_cast<float>(std::exp(-1.0 / (reader->sampleRate * kBandEnvelopeReleaseSeconds)));

    juce::AudioBuffer<float> buffer(numChannels, kChunkSamples + 2 * context);

    // Chunk scratch, sized once: the mono downmix of the overlapping read, its
    // mirrored extension fed to the filters, one cascade pass per band filter
    // plus that pass's reflected pass-two input, and the two filtered core
    // outputs.
    const int windowCapacity = kChunkSamples + 2 * context;
    const int scratchCapacity = kChunkSamples + 2 * maxHalf;
    std::vector<float> mono(windowCapacity);
    std::vector<float> padded(windowCapacity);
    std::vector<float> passScratch(scratchCapacity);
    std::vector<float> pass2Scratch(scratchCapacity);
    std::vector<float> lowOut(kChunkSamples);
    std::vector<float> belowHighOut(kChunkSamples);

    juce::int64 readPos = 0;
    int peakIndex = 0;
    int bucketCount = 0;
    // Sentinels avoid a first-sample branch for every bucket. Band lanes do not
    // use these: they accumulate a per-bucket envelope maximum instead.
    const float inf = std::numeric_limits<float>::infinity();
    std::array<float, kMaxLanes> laneMin;
    std::array<float, kMaxLanes> laneMax;
    laneMin.fill(inf);
    laneMax.fill(-inf);
    const float invChannels = numChannels > 0 ? 1.0F / static_cast<float>(numChannels) : 1.0F;
    // Band lanes sit after summary (+ L/R for stereo).
    const int bandLaneBase = stereo ? 3 : 1;
    // Follower state persists across chunks and buckets (initialised to zero
    // once per file); the bucket maximum resets at every flush.
    std::array<float, 3> bandEnvelope {};
    std::array<float, 3> bucketPeak {};

    const auto flushBucket = [&]()
    {
        if (peakIndex < peakCount)
        {
            for (int lane = 0; lane < laneCount; ++lane)
            {
                const auto base = (static_cast<std::size_t>(lane) * static_cast<std::size_t>(peakCount) +
                                   static_cast<std::size_t>(peakIndex)) *
                                  2U;
                if (lane >= bandLaneBase)
                {
                    // Symmetric ±amplitude envelope pairs.
                    const float peak = bucketPeak[static_cast<std::size_t>(lane - bandLaneBase)];
                    result.peaks[base] = -peak;
                    result.peaks[base + 1U] = peak;
                }
                else
                {
                    result.peaks[base] = laneMin[static_cast<std::size_t>(lane)];
                    result.peaks[base + 1U] = laneMax[static_cast<std::size_t>(lane)];
                }
            }
        }
    };

    while (readPos < totalSamples)
    {
        const int coreLen = static_cast<int>(juce::jmin(static_cast<juce::int64>(kChunkSamples), totalSamples - readPos));
        // Overlapping read: `context` samples beyond the core feed the band
        // filters; reads clamp to the file, and the fill below re-mirrors the
        // clamped sides so the padding is always context-wide.
        const juce::int64 readStart = juce::jmax(static_cast<juce::int64>(0), readPos - context);
        const juce::int64 readEnd = juce::jmin(totalSamples, readPos + coreLen + context);
        const int readLen = static_cast<int>(readEnd - readStart);
        if (!reader->read(&buffer, 0, readLen, readStart, true, true))
        {
            silverdaw::log::warn("waveform", "read failure at sample " + juce::String(readPos));
            break;
        }

        const int coreOffset = static_cast<int>(readPos - readStart);
        for (int i = 0; i < readLen; ++i)
        {
            float sum = 0.0F;
            for (int c = 0; c < numChannels; ++c)
            {
                sum += buffer.getReadPointer(c)[i];
            }
            mono[static_cast<std::size_t>(i)] = sum * invChannels;
        }

        // Mirror the read window out to the filters' full context so the
        // padding matches the reflected extension the full-buffer filter uses.
        // Reflected indices are resolved in FILE coordinates (about the real
        // endpoints) in 64 bits — long files can exceed the 32-bit range —
        // then mapped back into the read window, where every valid source
        // index lands inside [0, readLen) and the array access stays bounded.
        const juce::int64 padStartFile = readPos - context;
        const int paddedLen = coreLen + 2 * context;
        for (int j = 0; j < paddedLen; ++j)
        {
            const auto source = reflectedFileIndex(padStartFile + j, totalSamples);
            padded[static_cast<std::size_t>(j)] = mono[static_cast<std::size_t>(source - readStart)];
        }

        filterBand(padded.data(), passScratch.data(), pass2Scratch.data(), lowOut.data(), readPos,
                   totalSamples, coreLen, halfLow, context);
        filterBand(padded.data(), passScratch.data(), pass2Scratch.data(), belowHighOut.data(), readPos,
                   totalSamples, coreLen, halfHigh, context);

        for (int i = 0; i < coreLen; ++i)
        {
            const float summary = mono[static_cast<std::size_t>(coreOffset + i)];
            const float lowV = lowOut[static_cast<std::size_t>(i)];
            const float belowHighV = belowHighOut[static_cast<std::size_t>(i)];
            const float midV = belowHighV - lowV;
            const float highV = summary - belowHighV;

            laneMin[0] = std::min(summary, laneMin[0]);
            laneMax[0] = std::max(summary, laneMax[0]);

            if (stereo)
            {
                for (int c = 0; c < 2; ++c)
                {
                    const float v = buffer.getReadPointer(c)[coreOffset + i];
                    const auto lane = static_cast<std::size_t>(c) + 1U;
                    laneMin[lane] = std::min(v, laneMin[lane]);
                    laneMax[lane] = std::max(v, laneMax[lane]);
                }
            }

            // Envelope follower per band, core samples only, in source order —
            // the overlapping filter context never passes through it. Instant
            // attack via max(); the release rides the previous state, which is
            // carried across chunk and bucket boundaries untouched.
            const float bandValues[3] = {lowV, midV, highV};
            for (int b = 0; b < 3; ++b)
            {
                auto& env = bandEnvelope[static_cast<std::size_t>(b)];
                env = std::max(std::abs(bandValues[b]), env * bandReleaseCoeff);
                bucketPeak[static_cast<std::size_t>(b)] = std::max(bucketPeak[static_cast<std::size_t>(b)], env);
            }

            ++bucketCount;
            if (bucketCount >= samplesPerPeak)
            {
                flushBucket();
                ++peakIndex;
                bucketCount = 0;
                laneMin.fill(inf);
                laneMax.fill(-inf);
                bucketPeak.fill(0.0F);
            }
        }

        readPos += coreLen;
    }

    if (bucketCount > 0 && peakIndex < peakCount)
    {
        flushBucket();
    }

    const auto elapsedMs = juce::Time::getMillisecondCounterHiRes() - startMs;
    silverdaw::log::info("waveform", "compute done " + file.getFileName() + " peaks=" + juce::String(peakCount) +
                                          " lanes=" + juce::String(laneCount) + " ms=" + juce::String(elapsedMs, 1));
    return result;
}

} // namespace silverdaw::waveform
