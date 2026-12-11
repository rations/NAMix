// NAMix processor — audio component (mono in, mono or stereo out).
//
// DSP chain (derived from NeuralAmpModelerPlugin v0.8.2 by Steven Atkinson):
// input gain -> noise-gate trigger -> amp model (mono in, mono or stereo out)
// -> noise-gate gain -> tone stack -> cab (a .wav IR or a .nam model, through
// the NAM core) -> output gain/mode -> the host's mono or stereo bus.
//
// Real-time contract: process() never allocates, locks, frees or does file
// I/O. Models and cabs are built on the message thread (IConnectionPoint::
// notify or setState) and handed to the RT thread through SlotHandoff, a
// lock-free exchange; the object a swap retires goes back to the message
// thread to be freed. Every per-channel DSP stage is a separate mono instance
// per side, so a mono/stereo model change never resizes an AudioDSPTools
// buffer (which it would do, on the RT thread, if one instance saw both
// channel counts).

#pragma once

#include "meterenvelope.h"
#include "namids.h"

#include "public.sdk/source/vst/vstaudioeffect.h"

#include "NAM/dsp.h"
#include "NoiseGate.h"
#include "RecursiveLinearFilter.h"
#include "ToneStack.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace NAMix
{

class ResamplingNAM;

//------------------------------------------------------------------------
class NamProcessor : public Steinberg::Vst::AudioEffect
{
public:
    NamProcessor();
    ~NamProcessor() override;

    static Steinberg::FUnknown *createInstance(void *)
    {
        return (Steinberg::Vst::IAudioProcessor *)new NamProcessor();
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement *inputs,
                                                     Steinberg::int32 numIns,
                                                     Steinberg::Vst::SpeakerArrangement *outputs,
                                                     Steinberg::int32 numOuts) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 symbolicSampleSize)
        SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup &setup)
        SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData &data) SMTG_OVERRIDE;

    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream *state) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream *state) SMTG_OVERRIDE;

    Steinberg::uint32 PLUGIN_API getLatencySamples() SMTG_OVERRIDE;
    Steinberg::uint32 PLUGIN_API getTailSamples() SMTG_OVERRIDE;

    // Controller -> processor file-load messages (message thread).
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage *message) SMTG_OVERRIDE;

private:
    // One loaded network: the amp model, or a cab. An empty Slot (no model)
    // is how a clear travels. Built and freed on the message thread only.
    struct Slot {
        std::unique_ptr<ResamplingNAM> model;
        // Cab only: a second instance of a MONO cab, with its own history, for
        // the right side of a stereo amp. Built from the same decoded data.
        std::unique_ptr<ResamplingNAM> right;
        // Cab only: the extra output gain that keeps a WAV IR at the level the
        // old AudioDSPTools convolver played it at (see loadCab).
        double wavGainDb = 0.0;
        int latency = 0; // session-rate samples
        int tail = 0;    // session-rate samples of history (GetPrewarmSamples)

        ~Slot();
        void reset(double sampleRate, int maxBlockSize); // processing stopped only
        void measure(); // refresh latency/tail after construction or reset
    };

    // Lock-free message-thread -> RT hand-off of one Slot. Ownership: the
    // message thread owns `staged` until the RT thread exchanges it out; the
    // RT thread owns `live`; a slot the RT thread replaces goes into a free
    // `retired` cell, which only the message thread empties. Only the RT
    // thread fills a cell and only the message thread empties one, so a cell
    // needs no compare-exchange. publish() empties every cell before staging,
    // so a swap can find no free cell only in the instant a publish races it,
    // and then it simply waits for the next block.
    class SlotHandoff
    {
    public:
        SlotHandoff();
        ~SlotHandoff();
        void publish(Slot *slot); // message thread; takes ownership
        void collect();           // message thread; frees retired slots
        void acquire();           // RT thread; installs a staged slot, if any
        // RT thread, or any thread while processing is stopped.
        Slot *live() const
        {
            return mLive.load(std::memory_order_acquire);
        }
        // Message thread: the slot that will be live after the next swap.
        Slot *upcoming() const;
        // Processing stopped only: both slots that can reach the RT thread.
        void forEachResettable(double sampleRate, int maxBlockSize);

    private:
        std::atomic<Slot *> mStaged{nullptr};
        std::atomic<Slot *> mLive{nullptr};
        std::array<std::atomic<Slot *>, 4> mRetired{};
    };

    void handleParameterChanges(Steinberg::Vst::IParameterChanges *changes);
    // Renders up to mMaxBlockSize frames from `numIns` (0..2) input channels
    // to `numOuts` (1 or 2) output channels; a null channel pointer is
    // skipped (input) or left alone (output).
    void applyDsp(const float *const *ins, int numIns, float *const *outs, int numOuts,
                  Steinberg::int32 numSamples);
    // Message thread only. `user` is true for a load the editor or
    // INamFileLoader asked for, false for one from setState.
    bool loadModel(const std::string &path, bool user);
    bool loadCab(const std::string &path, bool user);
    void sendLoadResult(int slot, bool ok, bool user, const std::string &path,
                        const std::string &error); // message thread only
    void applySlim(double v);                      // message thread only
    void sendModelCaps(const ModelCaps &caps);     // message thread only
    void sendLatency(bool restart);                // message thread only
    std::unique_ptr<ResamplingNAM> wrap(std::unique_ptr<nam::DSP> raw) const;
    dsp::noise_gate::TriggerParams noiseGateParams() const;

    // Normalized parameter values (written by RT param handling AND by
    // setState on the message thread; atomics keep the accesses tear-free).
    std::atomic<double> mBypass{0.0};
    std::atomic<double> mInputGainNorm{0.5};   // plain 0 dB
    std::atomic<double> mOutputGainNorm{0.5};  // plain 0 dB
    std::atomic<double> mNgThresholdNorm{0.2}; // plain -80 dB
    std::atomic<double> mBassNorm{0.5};        // plain 5
    std::atomic<double> mMiddleNorm{0.5};      // plain 5
    std::atomic<double> mTrebleNorm{0.5};      // plain 5
    std::atomic<double> mToneStackOn{1.0};
    std::atomic<double> mNoiseGateOn{1.0};
    std::atomic<double> mOutputModeNorm{0.5}; // index 1 = Normalized
    std::atomic<double> mSlimNorm{0.0};       // applied off-RT via kMsgSetSlim
    std::atomic<double> mCalibrateInput{0.0}; // toggle, default off
    std::atomic<double> mCalLevelNorm{0.6};   // plain 12 dBu in -60 .. 60
    std::atomic<double> mCabOn{1.0};          // toggle, default on

    // Amp model and cab, hot-swapped from the message thread.
    SlotHandoff mModel;
    SlotHandoff mCab;

    // Latency and tail of the slots most recently published (session-rate
    // samples), written on the message thread, read by the host's latency and
    // tail queries. The cab's figures count only while Cab On is set.
    std::atomic<int> mModelLatency{0}, mCabLatency{0};
    std::atomic<int> mModelTail{0}, mCabTail{0};

    // One mono instance per side; see the header comment.
    dsp::noise_gate::Trigger mNoiseGateTrigger;
    std::array<dsp::noise_gate::Gain, 2> mNoiseGateGain;
    std::array<dsp::tone_stack::BasicNamToneStack, 2> mToneStack;
    std::array<recursive_linear_filter::HighPass, 2> mHighPass; // DC blocker

    // The meters' levels, RT thread only: the model input and the two output
    // bars, computed as the original's sender does.
    MeterEnvelope<1> mInMeter;
    MeterEnvelope<2> mOutMeter;

    // Bypass, as the original's framework does it: input channel c to output
    // channel c (an output with no input channel is silent), delayed by the
    // latency the plug-in reports so bypassing does not shift the audio in
    // time. RT thread only; sized in setupProcessing for kMaxBypassDelay.
    static constexpr int kMaxBypassDelay = 16384;
    std::array<std::vector<float>, 2> mBypassDelay;
    int mBypassDelayLength = 0;
    int mBypassWrite = 0;
    void bypass(const float *const *ins, int numIns, float *const *outs, int numOuts,
                Steinberg::int32 numSamples);

    // Pre-allocated double-precision work buffers (sized in setupProcessing).
    // Pointer members, rather than temporaries, because the DSP stages take
    // DSP_SAMPLE** and keep nothing.
    std::vector<DSP_SAMPLE> mInputBuf;
    std::array<std::vector<DSP_SAMPLE>, 2> mModelBuf;
    std::vector<DSP_SAMPLE> mCabInputBuf;
    std::array<std::vector<DSP_SAMPLE>, 2> mCabBuf;
    DSP_SAMPLE *mInputPtr = nullptr;
    DSP_SAMPLE *mModelPtrs[2] = {nullptr, nullptr};
    DSP_SAMPLE *mCabInputPtr = nullptr;
    DSP_SAMPLE *mCabPtrs[2] = {nullptr, nullptr};

    // Persisted file paths (message thread only).
    std::string mModelPath;
    std::string mIrPath;

    double mSampleRate = 48000.0;
    Steinberg::int32 mMaxBlockSize = 2048;
};

} // namespace NAMix
