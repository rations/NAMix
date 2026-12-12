// ResamplingNAM — wraps a nam::DSP model with transparent sample-rate
// conversion via AudioDSPTools' ResamplingContainer (Lanczos, A=12). NAM
// models typically run at 48 kHz; the session may run at any rate.
//
// Ported from NeuralAmpModelerPlugin v0.8.2's ResamplingNAM.h (MIT, Steven
// Atkinson). Differences from upstream, all deliberate:
//   * It lives in namespace NAMix and supplies the two iPlug2 constants the
//     resampler needs instead of including iPlug2.
//   * The constructor takes the real maximum block size and does the single
//     Reset (which prewarms) itself. Upstream resets with a guessed 2048 and the
//     owner resets again, running a whole receptive field of inference on the
//     message thread twice per load.
//   * process() does not throw on an oversized block: it runs on the RT thread,
//     and the processor already splits host blocks to the size given here.
//
// Channels: one or two in, one or two out. The NAM core's Linear models (WAV
// cabs) support arbitrary sample rates themselves and bypass the resampler.

#pragma once

// Compatibility shims required by the iPlug2-derived LanczosResampler that
// AudioDSPTools' ResamplingContainer bundles. These symbols are normally
// provided by iPlug2's IPlugConstants.h, which we don't include.
#ifndef DEFAULT_BLOCK_SIZE
#define DEFAULT_BLOCK_SIZE 128
#endif
namespace iplug
{
static constexpr double PI = 3.14159265358979323846;
}

#include "NAM/dsp.h"
#include "NAM/slimmable.h"
#include "ResamplingContainer/ResamplingContainer.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <variant>

namespace NAMix
{

// Some models predate the sample-rate field; those are assumed to be 48 kHz,
// which is how almost all of them were trained.
inline double GetNamEncapsulatedSampleRate(const std::unique_ptr<nam::DSP> &m)
{
    const double reported = m->GetExpectedSampleRate();
    return reported > 0.0 ? reported : 48000.0;
}

//------------------------------------------------------------------------
class ResamplingNAM : public nam::DSP
{
public:
    // Throws std::runtime_error for a model with more than two channels on
    // either side. Message thread only.
    ResamplingNAM(std::unique_ptr<nam::DSP> enc, double externalSampleRate, int maxBlockSize)
        : nam::DSP(enc->NumInputChannels(), enc->NumOutputChannels(), externalSampleRate),
          mEncapsulated(std::move(enc)),
          mSupportsArbitrarySampleRate(mEncapsulated->SupportsArbitrarySampleRate()),
          mResampler(MakeResampler(NumInputChannels(), NumOutputChannels(),
                                   GetNamEncapsulatedSampleRate(mEncapsulated))),
          mBlockProcessFunc([this](NAM_SAMPLE **in, NAM_SAMPLE **out, int n) {
              mEncapsulated->process(in, out, n);
          })
    {
        if (mEncapsulated->HasLoudness())
            SetLoudness(mEncapsulated->GetLoudness());
        if (mEncapsulated->HasInputLevel())
            SetInputLevel(mEncapsulated->GetInputLevel());
        if (mEncapsulated->HasOutputLevel())
            SetOutputLevel(mEncapsulated->GetOutputLevel());
        Reset(externalSampleRate, maxBlockSize);
    }

    void prewarm() override
    {
        mEncapsulated->prewarm();
    }

    // The encapsulated model's history length in session-rate samples. Feeds
    // the tail the processor reports to the host.
    int GetPrewarmSamples() override
    {
        double samples = mEncapsulated->GetPrewarmSamples();
        if (resamplerInPath())
            samples *= GetExpectedSampleRate() / GetEncapsulatedSampleRate();
        return static_cast<int>(std::clamp(std::ceil(samples), 0.0,
                                           static_cast<double>(std::numeric_limits<int>::max())));
    }

    void process(NAM_SAMPLE **input, NAM_SAMPLE **output, const int num_frames) override
    {
        if (!resamplerInPath()) {
            mEncapsulated->process(input, output, num_frames);
            return;
        }
        std::visit([&](auto &r) { r.ProcessBlock(input, output, num_frames, mBlockProcessFunc); },
                   mResampler);
    }

    // Latency this wrapper adds, in samples at the session rate. Zero when the
    // resampler is bypassed — reporting its latency anyway tells the host to
    // compensate for a delay that is not there, which pulls the track early.
    int GetLatency() const
    {
        if (!resamplerInPath())
            return 0;
        return std::visit([](const auto &r) { return r.GetLatency(); }, mResampler);
    }

    // Message thread only, with processing stopped or the object not yet live.
    void Reset(const double sampleRate, const int maxBlockSize) override
    {
        mExpectedSampleRate = sampleRate;
        // Adaptive models (Linear) convert their own coefficients to the
        // session rate. Fixed-rate models are reset at the rate of the audio
        // they actually receive, i.e. their own rate behind the resampler.
        const double modelRate =
            mSupportsArbitrarySampleRate ? sampleRate : GetEncapsulatedSampleRate();
        int encBlock = maxBlockSize;
        if (resamplerInPath()) {
            std::visit([&](auto &r) { r.Reset(sampleRate, maxBlockSize); }, mResampler);
            encBlock = static_cast<int>(
                std::ceil(static_cast<double>(maxBlockSize) * modelRate / sampleRate));
        }
        mEncapsulated->Reset(modelRate, encBlock);
    }

    double GetEncapsulatedSampleRate() const
    {
        return GetNamEncapsulatedSampleRate(mEncapsulated);
    }

    // Non-null when the wrapped model supports dynamic size reduction (the
    // "slimmable" A2 WaveNet variant); the Slim parameter targets this.
    nam::SlimmableModel *GetSlimmableModel()
    {
        return dynamic_cast<nam::SlimmableModel *>(mEncapsulated.get());
    }

private:
    template <int Inputs, int Outputs>
    using ChannelResampler = dsp::ResamplingContainer<NAM_SAMPLE, Inputs, 12, Outputs>;
    using Resampler = std::variant<ChannelResampler<1, 1>, ChannelResampler<1, 2>,
                                   ChannelResampler<2, 1>, ChannelResampler<2, 2>>;

    static Resampler MakeResampler(int inputs, int outputs, double sampleRate)
    {
        if (inputs < 1 || inputs > 2 || outputs < 1 || outputs > 2)
            throw std::runtime_error("ResamplingNAM supports one or two channels in and out.");
        if (inputs == 1) {
            if (outputs == 1)
                return Resampler(std::in_place_type<ChannelResampler<1, 1>>, sampleRate);
            return Resampler(std::in_place_type<ChannelResampler<1, 2>>, sampleRate);
        }
        if (outputs == 1)
            return Resampler(std::in_place_type<ChannelResampler<2, 1>>, sampleRate);
        return Resampler(std::in_place_type<ChannelResampler<2, 2>>, sampleRate);
    }

    // The one place that decides whether the resampler is in the path at all.
    // process(), GetLatency() and GetPrewarmSamples() must agree on this.
    bool resamplerInPath() const
    {
        return !mSupportsArbitrarySampleRate &&
               GetExpectedSampleRate() != GetEncapsulatedSampleRate();
    }

    std::unique_ptr<nam::DSP> mEncapsulated;
    const bool mSupportsArbitrarySampleRate;
    Resampler mResampler;
    std::function<void(NAM_SAMPLE **, NAM_SAMPLE **, int)> mBlockProcessFunc;
};

} // namespace NAMix
