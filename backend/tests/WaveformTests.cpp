// Waveform peak generation tests: the summary/stereo lane contract, the
// frequency-band lanes (chunked filtering vs the full-buffer reference), the
// lane layout per channel count, and the peaks-cache round trip / version bump.

#include "TestRegistry.h"
#include "TestSupport.h"

#include "../src/dsp/PercussiveEmphasis.h"
#include "../src/dsp/Waveform.h"
#include "../src/project/PeaksCache.h"

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>

namespace silverdaw::tests
{
namespace
{
juce::AudioFormatManager& formats()
{
    static juce::AudioFormatManager manager;
    if (manager.getNumKnownFormats() == 0) manager.registerBasicFormats();
    return manager;
}

// 32-bit WAV keeps samples exact, so the in-test reference (built from the same
// values) can be compared against computePeaks' file-backed output tightly.
void writeWav(const juce::File& file, const std::vector<std::vector<float>>& channels, double sampleRate)
{
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(sampleRate)
                             .withNumChannels(static_cast<int>(channels.size()))
                             .withBitsPerSample(32);
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream, options));
    require(writer != nullptr, "test wav writer should be created");

    const int numSamples = static_cast<int>(channels.empty() ? 0 : channels[0].size());
    juce::AudioBuffer<float> buffer(static_cast<int>(channels.size()), numSamples);
    for (int c = 0; c < static_cast<int>(channels.size()); ++c)
        for (int i = 0; i < numSamples; ++i)
            buffer.setSample(c, i, channels[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)]);
    require(writer->writeFromAudioSampleBuffer(buffer, 0, numSamples), "test wav should be written");
}

// The lane policy under test (mirrors Waveform.cpp).
int expectedLaneCount(int numChannels)
{
    return numChannels == 2 ? waveform::kStereoLaneCount : waveform::kNonStereoLaneCount;
}

/** Min/max bucket aggregation of one lane of samples — the pre-existing peak
 *  rule the restructured chunked scan must reproduce exactly. */
std::vector<float> aggregateBuckets(const std::vector<float>& samples, int samplesPerPeak)
{
    const int total = static_cast<int>(samples.size());
    const std::size_t bucketTotal = static_cast<std::size_t>((total + samplesPerPeak - 1) / samplesPerPeak);
    std::vector<float> peaks(bucketTotal * 2U, 0.0F);
    float minimum = std::numeric_limits<float>::infinity();
    float maximum = -std::numeric_limits<float>::infinity();
    int held = 0;
    std::size_t peakIndex = 0;
    const auto flush = [&]
    {
        if (peakIndex >= bucketTotal) return;
        peaks[peakIndex * 2U] = minimum;
        peaks[peakIndex * 2U + 1U] = maximum;
    };
    for (int i = 0; i < total; ++i)
    {
        const float v = samples[static_cast<std::size_t>(i)];
        minimum = std::min(v, minimum);
        maximum = std::max(v, maximum);
        if (++held >= samplesPerPeak)
        {
            flush();
            ++peakIndex;
            held = 0;
            minimum = std::numeric_limits<float>::infinity();
            maximum = -std::numeric_limits<float>::infinity();
        }
    }
    if (held > 0) flush();
    return peaks;
}

/** Reference summary + L/R lanes (lane-major), from the pre-band accumulation. */
std::vector<float> referenceSummaryLanes(const std::vector<std::vector<float>>& channels, int samplesPerPeak)
{
    const int numChannels = static_cast<int>(channels.size());
    const int total = channels.empty() ? 0 : static_cast<int>(channels[0].size());
    const float invChannels = numChannels > 0 ? 1.0F / static_cast<float>(numChannels) : 1.0F;
    std::vector<float> summary(static_cast<std::size_t>(total));
    for (int i = 0; i < total; ++i)
    {
        float sum = 0.0F;
        for (int c = 0; c < numChannels; ++c) sum += channels[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
        summary[static_cast<std::size_t>(i)] = sum * invChannels;
    }

    std::vector<float> peaks = aggregateBuckets(summary, samplesPerPeak);
    if (numChannels == 2)
    {
        const auto left = aggregateBuckets(channels[0], samplesPerPeak);
        const auto right = aggregateBuckets(channels[1], samplesPerPeak);
        peaks.insert(peaks.end(), left.begin(), left.end());
        peaks.insert(peaks.end(), right.begin(), right.end());
    }
    return peaks;
}

// Release constant of the band envelope — keep in lockstep with the backend's
// `kBandEnvelopeReleaseSeconds` (Waveform.cpp).
constexpr double kBandEnvelopeReleaseSeconds = 0.100;

/** Reference band lanes [low, mid, high] (lane-major): the shared zero-phase
 *  low-passes applied to the WHOLE mono signal, then the peak envelope follower
 *  (instant attack, shared exponential release) run once over all samples in
 *  source order, writing symmetric ±amplitude pairs per bucket. This is what
 *  the chunked scan inside computePeaks must reproduce bucket-for-bucket —
 *  computed here independently of the generator's chunked code path. */
std::vector<float> referenceBandLanes(const std::vector<float>& mono, double sampleRate, int samplesPerPeak)
{
    const auto low = zeroPhaseLowPass(mono, sampleRate, kPercussiveLowBandHz);
    const auto belowHigh = zeroPhaseLowPass(mono, sampleRate, kPercussiveHighBandHz);
    const float releaseCoeff =
        static_cast<float>(std::exp(-1.0 / (sampleRate * kBandEnvelopeReleaseSeconds)));
    const auto bucketTotal = static_cast<std::size_t>((mono.size() + static_cast<std::size_t>(samplesPerPeak) - 1) /
                                                     static_cast<std::size_t>(samplesPerPeak));
    // Lane-major output, mirroring the payload layout: band b's bucket i pair
    // lives at (b * bucketTotal + i) * 2.
    std::vector<float> peaks(bucketTotal * 6U, 0.0F);
    std::array<float, 3> envelope {};
    std::array<float, 3> bucketPeak {};
    int held = 0;
    std::size_t bucketIndex = 0;
    const auto flush = [&]
    {
        if (bucketIndex >= bucketTotal) return;
        for (int b = 0; b < 3; ++b)
        {
            const auto base = (static_cast<std::size_t>(b) * bucketTotal + bucketIndex) * 2U;
            const float peak = bucketPeak[static_cast<std::size_t>(b)];
            peaks[base] = -peak;
            peaks[base + 1U] = peak;
        }
        bucketPeak.fill(0.0F);
        ++bucketIndex;
    };
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        const float bands[3] = {low[i], belowHigh[i] - low[i], mono[i] - belowHigh[i]};
        for (int b = 0; b < 3; ++b)
        {
            envelope[static_cast<std::size_t>(b)] =
                std::max(std::abs(bands[b]), envelope[static_cast<std::size_t>(b)] * releaseCoeff);
            bucketPeak[static_cast<std::size_t>(b)] =
                std::max(bucketPeak[static_cast<std::size_t>(b)], envelope[static_cast<std::size_t>(b)]);
        }
        if (++held >= samplesPerPeak)
        {
            flush();
            held = 0;
        }
    }
    if (held > 0) flush();
    return peaks;
}

/** Band lanes at `bandBase`..`bandBase+2` compared bucket-for-bucket against the
 *  full-buffer reference — the seam/endpoints equivalence check. */
void requireBandLanesMatchReference(const waveform::PeaksResult& result, const std::vector<float>& mono,
                                    double sampleRate, int bandBase, const char* message)
{
    const int samplesPerPeak =
        juce::jmax(1, static_cast<int>(sampleRate / static_cast<double>(result.peaksPerSecond)));
    const auto reference = referenceBandLanes(mono, sampleRate, samplesPerPeak);
    const auto buckets = static_cast<std::size_t>(result.bucketsPerLane());
    require(reference.size() == buckets * 6U, "reference band bucket count mismatch");
    for (int b = 0; b < 3; ++b)
    {
        const auto lane = static_cast<std::size_t>(bandBase + b);
        const auto refBase = static_cast<std::size_t>(b) * buckets;
        for (std::size_t i = 0; i < buckets; ++i)
        {
            const std::string where =
                std::string(message) + " [band " + std::to_string(b) + " bucket " + std::to_string(i) + "]";
            requireNear(result.peaks[(lane * buckets + i) * 2U], reference[(refBase + i) * 2U], 1.0e-5,
                        where.c_str());
            requireNear(result.peaks[(lane * buckets + i) * 2U + 1U], reference[(refBase + i) * 2U + 1U], 1.0e-5,
                        where.c_str());
        }
    }
}

/** Peak magnitude of a lane across [fromBucket, toBucket). */
float lanePeakAcross(const waveform::PeaksResult& result, int lane, int fromBucket, int toBucket)
{
    const auto buckets = static_cast<std::size_t>(result.bucketsPerLane());
    const auto laneBase = static_cast<std::size_t>(lane) * buckets;
    float peak = 0.0F;
    for (int i = fromBucket; i < toBucket; ++i)
    {
        peak = std::max(peak, std::abs(result.peaks[(laneBase + static_cast<std::size_t>(i)) * 2U]));
        peak = std::max(peak, std::abs(result.peaks[(laneBase + static_cast<std::size_t>(i)) * 2U + 1U]));
    }
    return peak;
}

void testStereoLaneLayoutAndSummaryUnchanged()
{
    const auto dir = makeTempDir("waveform-stereo");
    const auto file = dir.getChildFile("stereo.wav");
    const double sampleRate = 22050.0;
    const int numSamples = 70000; // spans several 32 768-sample chunks
    std::vector<float> left(static_cast<std::size_t>(numSamples));
    std::vector<float> right(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = std::sin(static_cast<float>(i) * 0.013F) * 0.6F +
                        std::sin(static_cast<float>(i) * 0.00071F) * 0.3F;
        left[static_cast<std::size_t>(i)] = v;
        right[static_cast<std::size_t>(i)] = v * 0.5F - 0.1F;
    }
    writeWav(file, {left, right}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    require(result.laneCount == expectedLaneCount(2), "stereo files must carry 6 lanes");
    require(result.sampleRate == sampleRate, "sample rate must round-trip");
    const int samplesPerPeak = static_cast<int>(sampleRate / static_cast<double>(result.peaksPerSecond));
    require(result.bucketsPerLane() == (numSamples + samplesPerPeak - 1) / samplesPerPeak,
            "bucket count must cover the whole file");
    require(result.peaks.size() == static_cast<std::size_t>(result.bucketsPerLane()) * 2U * 6U,
            "peaks payload must be lane-major with 6 lanes");

    // Summary + L/R must be identical to the pre-band accumulation: the three
    // reference lanes occupy the payload's prefix (lane-major layout).
    const auto reference = referenceSummaryLanes({left, right}, samplesPerPeak);
    require(reference.size() * 2U == result.peaks.size(), "reference lane count mismatch");
    for (std::size_t i = 0; i < reference.size(); ++i)
        requireNear(result.peaks[i], reference[i], 1.0e-6, "summary/L/R lanes changed");

    // Bands live in lanes 3-5 and must match a full-buffer filter of the mono mix.
    std::vector<float> mono(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i)
        mono[static_cast<std::size_t>(i)] = (left[static_cast<std::size_t>(i)] + right[static_cast<std::size_t>(i)]) * 0.5F;
    requireBandLanesMatchReference(result, mono, sampleRate, 3, "stereo band lanes must match the full-buffer filter");
}

void testMonoLaneLayoutAndShortFiles()
{
    const auto dir = makeTempDir("waveform-mono");
    const auto file = dir.getChildFile("mono.wav");
    const double sampleRate = 44100.0;
    const int numSamples = 40000;
    std::vector<float> samples(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i)
        samples[static_cast<std::size_t>(i)] = std::cos(static_cast<float>(i) * 0.0041F) * 0.8F;
    writeWav(file, {samples}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    require(result.laneCount == expectedLaneCount(1), "mono files must carry 4 lanes");

    const int samplesPerPeak = static_cast<int>(sampleRate / static_cast<double>(result.peaksPerSecond));
    const auto reference = referenceSummaryLanes({samples}, samplesPerPeak);
    require(reference.size() == static_cast<std::size_t>(result.bucketsPerLane()) * 2U, "reference size mismatch");
    for (std::size_t i = 0; i < reference.size(); ++i)
        requireNear(result.peaks[i], reference[i], 1.0e-6, "mono summary lane changed");
    requireBandLanesMatchReference(result, samples, sampleRate, 1, "mono band lanes must match the full-buffer filter");

    // A file shorter than one bucket still yields one finite, valid bucket —
    // and its band lanes must still equal the full-buffer filter: the chunked
    // padding reflects sample indices once, while the full-buffer filter
    // reflects per pass, and the two need not agree on extremely short inputs.
    const auto tiny = dir.getChildFile("tiny.wav");
    const std::vector<float> tinySamples(10, 0.25F);
    writeWav(tiny, {tinySamples}, sampleRate);
    const auto tinyResult = waveform::computePeaks(tiny, formats(), waveform::kDefaultPeaksPerSecond);
    require(tinyResult.laneCount == expectedLaneCount(1), "tiny mono file must carry 4 lanes");
    require(tinyResult.bucketsPerLane() == 1, "tiny file must produce a single bucket");
    require(tinyResult.peaks.size() == 2U * expectedLaneCount(1), "tiny file payload must be one bucket per lane");
    for (const float v : tinyResult.peaks)
        require(std::isfinite(v), "tiny file peaks must be finite");
    requireNear(tinyResult.peaks[1], 0.25F, 1.0e-6, "tiny file max must survive");
    requireBandLanesMatchReference(tinyResult, tinySamples, sampleRate, 1,
                                   "tiny file band lanes must match the full-buffer filter");

    // A file shorter than the low-pass kernel but longer than one bucket: the
    // reflected-extension equivalence is most fragile exactly here.
    const auto shortFile = dir.getChildFile("short.wav");
    std::vector<float> shortSamples(static_cast<std::size_t>(80));
    for (int i = 0; i < 80; ++i)
        shortSamples[static_cast<std::size_t>(i)] = 0.4F * std::sin(static_cast<float>(i) * 0.11F);
    writeWav(shortFile, {shortSamples}, sampleRate);
    const auto shortResult = waveform::computePeaks(shortFile, formats(), waveform::kDefaultPeaksPerSecond);
    requireBandLanesMatchReference(shortResult, shortSamples, sampleRate, 1,
                                   "sub-kernel-length file band lanes must match the full-buffer filter");
}

void testChunkedFilteringMatchesAtBoundariesAndEndpoints()
{
    // Impulses at the file endpoints and either side of every 32 768-sample
    // chunk boundary: each spreads reflected filter tails across the seams, so
    // any chunking artifact shows up as a band-lane mismatch.
    const auto dir = makeTempDir("waveform-impulse");
    const auto file = dir.getChildFile("impulse.wav");
    const double sampleRate = 44100.0;
    const int numSamples = 2 * 32768 + 5000;
    std::vector<float> samples(static_cast<std::size_t>(numSamples), 0.0F);
    const int impulses[] = {0, 1, 32766, 32767, 32768, 32769, 65535, 65536, numSamples - 2, numSamples - 1};
    for (const int pos : impulses)
        samples[static_cast<std::size_t>(pos)] = 0.8F;
    // Fill the gaps with a quiet signal so reflection windows carry real data.
    for (int i = 0; i < numSamples; ++i)
    {
        auto& v = samples[static_cast<std::size_t>(i)];
        if (v == 0.0F) v = 0.05F * std::sin(static_cast<float>(i) * 0.0021F);
    }
    writeWav(file, {samples}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    requireBandLanesMatchReference(result, samples, sampleRate, 1,
                                   "chunked band filtering must match the full-buffer filter at seams and endpoints");
}

void testSyntheticTonesLandInTheirBands()
{
    const auto dir = makeTempDir("waveform-tones");
    const auto file = dir.getChildFile("tones.wav");
    const double sampleRate = 44100.0;
    const int segmentSamples = 44100; // 1 s per band segment
    const int numSamples = segmentSamples * 3;
    std::vector<float> samples(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i)
    {
        const int inSegment = i % segmentSamples;
        const double phase = 2.0 * juce::MathConstants<double>::pi * static_cast<double>(inSegment) / sampleRate;
        const double freq = i < segmentSamples ? 60.0 : (i < 2 * segmentSamples ? 1000.0 : 8000.0);
        samples[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(phase * freq));
    }
    writeWav(file, {samples}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    const int samplesPerPeak = static_cast<int>(sampleRate / static_cast<double>(result.peaksPerSecond));
    const int perSegment = segmentSamples / samplesPerPeak;
    // Each tone starts and stops mid-cycle, and both the long low-pass and the
    // envelope's ~100 ms release carry the previous segment's energy a few
    // hundred samples past the boundary — dominance is asserted over the
    // middle third of each segment only.
    const int guard = perSegment / 3;
    const int s1 = guard, e1 = perSegment - guard;
    const int s2 = perSegment + guard, e2 = 2 * perSegment - guard;
    const int s3 = 2 * perSegment + guard, e3 = 3 * perSegment - guard;
    const int lowLane = 1;
    // Dominance with margin: the nominal crossovers are broad moving averages,
    // so each tone must clearly win its band rather than appear exclusively.
    require(lanePeakAcross(result, lowLane, s1, e1) > 4.0F * lanePeakAcross(result, lowLane + 1, s1, e1),
            "60 Hz tone must dominate the low band over mid");
    require(lanePeakAcross(result, lowLane, s1, e1) > 4.0F * lanePeakAcross(result, lowLane + 2, s1, e1),
            "60 Hz tone must dominate the low band over high");
    require(lanePeakAcross(result, lowLane + 1, s2, e2) > 4.0F * lanePeakAcross(result, lowLane, s2, e2),
            "1 kHz tone must dominate the mid band over low");
    require(lanePeakAcross(result, lowLane + 1, s2, e2) > 4.0F * lanePeakAcross(result, lowLane + 2, s2, e2),
            "1 kHz tone must dominate the mid band over high");
    require(lanePeakAcross(result, lowLane + 2, s3, e3) > 4.0F * lanePeakAcross(result, lowLane + 1, s3, e3),
            "8 kHz tone must dominate the high band over mid");
    require(lanePeakAcross(result, lowLane + 2, s3, e3) > 4.0F * lanePeakAcross(result, lowLane, s3, e3),
            "8 kHz tone must dominate the high band over low");
}

void testBandEnvelopeFollowerBehaviour()
{
    // The follower is tested against an impulse so its own maths — instant
    // attack, symmetric ±amplitude pairs, geometric release — is checked
    // independently of the chunked zero-phase filtering (whose reference the
    // other tests already cover).
    const auto dir = makeTempDir("waveform-envelope");
    const auto file = dir.getChildFile("impulse.wav");
    const double sampleRate = 44100.0;
    const int numSamples = 2000;
    std::vector<float> samples(static_cast<std::size_t>(numSamples), 0.0F);
    samples[static_cast<std::size_t>(40)] = 0.8F;
    writeWav(file, {samples}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    const int samplesPerPeak = static_cast<int>(sampleRate / static_cast<double>(result.peaksPerSecond));
    const auto buckets = static_cast<std::size_t>(result.bucketsPerLane());

    // Symmetric ±amplitude pairs in every band lane, every bucket.
    for (int lane = 1; lane <= 3; ++lane)
    {
        for (std::size_t i = 0; i < buckets; ++i)
        {
            const float lo = result.peaks[(static_cast<std::size_t>(lane) * buckets + i) * 2U];
            const float hi = result.peaks[(static_cast<std::size_t>(lane) * buckets + i) * 2U + 1U];
            require(lo <= 0.0F && hi >= 0.0F, "band envelope must be non-negative");
            requireNear(hi, -lo, 1.0e-6, "band envelope pairs must be symmetric");
        }
    }

    // Immediate response: every band's envelope has risen in the impulse's own
    // bucket (the first), never smeared backwards or delayed past it.
    for (int lane = 1; lane <= 3; ++lane)
    {
        const float peak = result.peaks[(static_cast<std::size_t>(lane) * buckets) * 2U + 1U];
        require(peak > 0.0F, "band envelope must respond within the impulse bucket");
    }

    // Release: once the filter tail has passed (~2 kernel radii), consecutive
    // bucket peaks decay geometrically at releaseCoeff^samplesPerPeak.
    const float releaseCoeff =
        static_cast<float>(std::exp(-1.0 / (sampleRate * kBandEnvelopeReleaseSeconds)));
    const float expectedRatio = std::pow(releaseCoeff, static_cast<float>(samplesPerPeak));
    for (int lane = 1; lane <= 3; ++lane)
    {
        for (std::size_t i = 5; i + 1 < buckets && i < 12; ++i)
        {
            const float current = result.peaks[(static_cast<std::size_t>(lane) * buckets + i) * 2U + 1U];
            const float next = result.peaks[(static_cast<std::size_t>(lane) * buckets + i + 1) * 2U + 1U];
            require(current > 0.0F, "impulse decay must still be present mid-file");
            requireNear(next / current, expectedRatio, expectedRatio * 0.01,
                        "band envelope must decay at the release rate");
        }
    }
}

void testBandEnvelopeHidesCarrierRipple()
{
    // A sustained bass tone's raw low-band extrema swing from ~0 to its peak
    // with the carrier; the envelope must hold near the peak instead, so the
    // displayed bass contour no longer shows the individual oscillations.
    const auto dir = makeTempDir("waveform-envelope-ripple");
    const auto file = dir.getChildFile("sustained.wav");
    const double sampleRate = 44100.0;
    const int numSamples = 44100;
    std::vector<float> samples(static_cast<std::size_t>(numSamples));
    for (int i = 0; i < numSamples; ++i)
        samples[static_cast<std::size_t>(i)] =
            static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 55.0 * i / sampleRate));
    writeWav(file, {samples}, sampleRate);

    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    const auto buckets = static_cast<std::size_t>(result.bucketsPerLane());
    float highest = 0.0F;
    float lowest = std::numeric_limits<float>::infinity();
    for (std::size_t i = 4; i + 1 < buckets; ++i)
    {
        // Skip the first buckets: the sine's fade-in from zero and the zero-phase
        // filters' short pre-response live there.
        const float peak = result.peaks[(1U * buckets + i) * 2U + 1U];
        highest = std::max(highest, peak);
        lowest = std::min(lowest, peak);
    }
    require(highest > 0.0F, "sustained bass envelope must be present");
    require((highest - lowest) / highest < 0.25,
            "sustained bass envelope must not show carrier ripple bucket to bucket");
}

void testSilenceStaysSilent()
{
    const auto dir = makeTempDir("waveform-silence");
    const auto file = dir.getChildFile("silence.wav");
    writeWav(file, {std::vector<float>(44100, 0.0F), std::vector<float>(44100, 0.0F)}, 44100.0);
    const auto result = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    for (const float v : result.peaks)
        require(v == 0.0F, "silence must produce zero peaks in every lane");
}

void testPeaksCacheRoundTripAndVersionBump()
{
    const auto dir = makeTempDir("waveform-cache");
    const auto file = dir.getChildFile("cached.wav");
    std::vector<float> samples(static_cast<std::size_t>(5000));
    for (int i = 0; i < 5000; ++i)
        samples[static_cast<std::size_t>(i)] = 0.3F * std::sin(static_cast<float>(i) * 0.01F);
    writeWav(file, {samples}, 44100.0);

    const PeaksCache cache(dir.getChildFile("cache"));
    const auto computed = waveform::computePeaks(file, formats(), waveform::kDefaultPeaksPerSecond);
    require(!computed.peaks.empty(), "computed peaks must not be empty");
    cache.store(file, computed);

    const auto loaded = cache.tryLoad(file, waveform::kDefaultPeaksPerSecond);
    require(loaded.laneCount == computed.laneCount, "cache round trip must keep laneCount");
    require(loaded.peaks == computed.peaks, "cache round trip must keep every lane value");
    require(loaded.sampleRate == computed.sampleRate, "cache round trip must keep sampleRate");

    // A cache entry rewritten with any older version (here: the pre-envelope
    // version 3, whose band lanes hold raw extrema) must be treated as stale
    // so the existing cache-miss path regenerates it.
    const auto staleSource = dir.getChildFile("stale-source.wav");
    writeWav(staleSource, {std::vector<float>(100, 0.5F)}, 44100.0);
    const PeaksCache oldCache(dir.getChildFile("old"));
    const auto entry = oldCache.getCacheFilePath(staleSource, waveform::kDefaultPeaksPerSecond);
    oldCache.store(staleSource, waveform::computePeaks(staleSource, formats(), waveform::kDefaultPeaksPerSecond));
    require(entry.existsAsFile(), "cache entry should exist after store");
    {
        juce::FileOutputStream rewrite(entry);
        require(rewrite.openedOk(), "cache rewrite should open");
        require(rewrite.setPosition(4), "cache rewrite should reach the version field");
        const std::uint8_t three = 3;
        rewrite.write(&three, 1);
        rewrite.flush();
    }
    const auto after = oldCache.tryLoad(staleSource, waveform::kDefaultPeaksPerSecond);
    require(after.peaks.empty(), "older-version cache entries must be treated as stale");
}
} // namespace

void addWaveformTests(std::vector<TestCase>& tests)
{
    tests.push_back({"Waveform stereo lanes keep summary/L/R and add ordered band lanes",
                     testStereoLaneLayoutAndSummaryUnchanged});
    tests.push_back({"Waveform mono lanes match reference and short files stay valid",
                     testMonoLaneLayoutAndShortFiles});
    tests.push_back({"Waveform chunked band filtering matches full buffer at seams and endpoints",
                     testChunkedFilteringMatchesAtBoundariesAndEndpoints});
    tests.push_back({"Waveform synthetic tones land in low/mid/high lanes", testSyntheticTonesLandInTheirBands});
    tests.push_back({"Waveform band envelope attacks instantly, stays symmetric, decays at the release rate",
                     testBandEnvelopeFollowerBehaviour});
    tests.push_back({"Waveform band envelope holds a sustained tone without carrier ripple",
                     testBandEnvelopeHidesCarrierRipple});
    tests.push_back({"Waveform silence produces zero peaks in every lane", testSilenceStaysSilent});
    tests.push_back({"PeaksCache round trip keeps band lanes and older versions regenerate",
                     testPeaksCacheRoundTripAndVersionBump});
}

} // namespace silverdaw::tests
