// NAMix processor implementation. See namprocessor.h for the threading and
// real-time contract.

#include "namprocessor.h"
#include "namids.h"
#include "resamplingnam.h"

#include "NAM/activations.h"
#include "NAM/get_dsp.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <limits>

// Flush-to-zero / denormals-are-zero, re-armed on every process() call: JACK
// does not set FTZ/DAZ on client process threads, and subnormals in the NAM
// feedback/filter paths would stall the CPU and blow the RT deadline.
//
// x86-64 needs two MXCSR bits: FTZ flushes subnormal results, DAZ subnormal
// inputs. AArch64 needs one: FPCR bit 24 (FZ) does both, and there is no
// separate DAZ control. The bit position is the FPCR layout table in glibc's
// aarch64 <fpu_control.h>, which also supplies the mrs/msr accessors used here;
// neither is a system call, so this stays RT-safe.
#if defined(__SSE__) || defined(__x86_64__)
#include <pmmintrin.h>
#include <xmmintrin.h>
#define NAMIX_HAVE_SSE_DENORMAL 1
#elif defined(__aarch64__)
#include <fpu_control.h>
#define NAMIX_HAVE_AARCH64_DENORMAL 1
#else
#error "no flush-to-zero implementation for this architecture"
#endif

static inline void nam_set_denormal_mode(void)
{
#if defined(NAMIX_HAVE_SSE_DENORMAL)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#elif defined(NAMIX_HAVE_AARCH64_DENORMAL)
    // Read-modify-write: every other FPCR bit (the rounding mode above all)
    // belongs to someone else, and a blind write would reset it.
    constexpr fpu_control_t kFpcrFz = 1u << 24;
    fpu_control_t fpcr;
    _FPU_GETCW(fpcr);
    if ((fpcr & kFpcrFz) == 0)
        _FPU_SETCW(fpcr | kFpcrFz);
#endif
}

using namespace Steinberg;

namespace NAMix
{

namespace
{

// The original's DC blocker: a high-pass after the cab (its issue 271).
constexpr double kDCBlockerFrequency = 5.0;

inline double denorm(double norm, double min, double max)
{
    return min + norm * (max - min);
}

inline double dbToLinear(double db)
{
    return std::pow(10.0, db / 20.0);
}

// Write one point to an output parameter queue. RT-safe under the SDK host
// implementation: ParameterChanges is pre-sized by the host and every queue
// pre-reserves points at construction — the point-count guard keeps us inside
// that reserve so addPoint never grows the vector on the RT thread.
inline void writeOutputPoint(Vst::IParameterChanges *outChanges, Vst::ParamID id,
                             Vst::ParamValue value, Steinberg::int32 sampleOffset)
{
    if (!outChanges)
        return;
    Steinberg::int32 queueIndex = 0;
    Vst::IParamValueQueue *queue = outChanges->addParameterData(id, queueIndex);
    if (!queue || queue->getPointCount() >= 4)
        return;
    Steinberg::int32 pointIndex = 0;
    queue->addPoint(sampleOffset, value, pointIndex);
}

bool hasWavExtension(const std::filesystem::path &path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".wav";
}

void setString(Vst::IAttributeList *attrs, const char *key, const std::string &value)
{
    attrs->setBinary(key, value.data(), static_cast<uint32>(value.size()));
}

} // namespace

//------------------------------------------------------------------------
// Slot
//------------------------------------------------------------------------
NamProcessor::Slot::~Slot() = default;

void NamProcessor::Slot::reset(double sampleRate, int maxBlockSize)
{
    if (model)
        model->Reset(sampleRate, maxBlockSize);
    if (right)
        right->Reset(sampleRate, maxBlockSize);
    measure();
}

void NamProcessor::Slot::measure()
{
    latency = model ? model->GetLatency() : 0;
    tail = model ? model->GetPrewarmSamples() : 0;
}

//------------------------------------------------------------------------
// SlotHandoff
//------------------------------------------------------------------------
NamProcessor::SlotHandoff::SlotHandoff()
{
    for (std::atomic<Slot *> &cell : mRetired)
        cell.store(nullptr, std::memory_order_relaxed);
}

NamProcessor::SlotHandoff::~SlotHandoff()
{
    // Processing has stopped for good: every slot is ours to free.
    collect();
    delete mStaged.exchange(nullptr, std::memory_order_acq_rel);
    delete mLive.exchange(nullptr, std::memory_order_acq_rel);
}

void NamProcessor::SlotHandoff::publish(Slot *slot)
{
    collect();
    // A slot staged earlier and not yet taken never went live: the exchange
    // is atomic, so if it comes back here the RT thread cannot also have it.
    delete mStaged.exchange(slot, std::memory_order_acq_rel);
}

void NamProcessor::SlotHandoff::collect()
{
    for (std::atomic<Slot *> &cell : mRetired)
        delete cell.exchange(nullptr, std::memory_order_acq_rel);
}

void NamProcessor::SlotHandoff::acquire()
{
    if (mStaged.load(std::memory_order_acquire) == nullptr)
        return;
    // Find somewhere for the outgoing slot BEFORE taking the new one, so the
    // RT thread never ends up holding a slot it would have to free.
    std::atomic<Slot *> *cell = nullptr;
    for (std::atomic<Slot *> &c : mRetired)
        if (c.load(std::memory_order_acquire) == nullptr) {
            cell = &c;
            break;
        }
    if (!cell)
        return;
    Slot *incoming = mStaged.exchange(nullptr, std::memory_order_acq_rel);
    if (!incoming)
        return;
    Slot *outgoing = mLive.exchange(incoming, std::memory_order_acq_rel);
    if (outgoing)
        cell->store(outgoing, std::memory_order_release);
}

NamProcessor::Slot *NamProcessor::SlotHandoff::upcoming() const
{
    Slot *staged = mStaged.load(std::memory_order_acquire);
    return staged ? staged : mLive.load(std::memory_order_acquire);
}

void NamProcessor::SlotHandoff::forEachResettable(double sampleRate, int maxBlockSize)
{
    collect();
    if (Slot *s = mLive.load(std::memory_order_acquire))
        s->reset(sampleRate, maxBlockSize);
    if (Slot *s = mStaged.load(std::memory_order_acquire))
        s->reset(sampleRate, maxBlockSize);
}

//------------------------------------------------------------------------
// NamProcessor
//------------------------------------------------------------------------
NamProcessor::NamProcessor()
{
    setControllerClass(FUID::fromTUID(NamControllerUID));
    // As the original does at construction. A process-wide switch in the NAM
    // core; every instance sets the same value, so the race is benign.
    nam::activations::Activation::enable_fast_tanh();
    // The trigger detects level on the model input and drives one Gain stage
    // per output side.
    mNoiseGateTrigger.AddListener(&mNoiseGateGain[0]);
    mNoiseGateTrigger.AddListener(&mNoiseGateGain[1]);
}

NamProcessor::~NamProcessor() = default;

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::initialize(FUnknown *context)
{
    tresult result = AudioEffect::initialize(context);
    if (result != kResultOk)
        return result;

    addAudioInput(STR16("Input"), Vst::SpeakerArr::kMono);
    addAudioOutput(STR16("Output"), Vst::SpeakerArr::kStereo);
    return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::setBusArrangements(Vst::SpeakerArrangement *inputs, int32 numIns,
                                                    Vst::SpeakerArrangement *outputs, int32 numOuts)
{
    // The original's channel I/O: 1-1, 1-2 and 2-2. A stereo input is mixed to
    // mono before the model; the result fills a mono or stereo output.
    if (numIns != 1 || numOuts != 1)
        return kResultFalse;
    if (inputs[0] != Vst::SpeakerArr::kMono && inputs[0] != Vst::SpeakerArr::kStereo)
        return kResultFalse;
    if (outputs[0] != Vst::SpeakerArr::kMono && outputs[0] != Vst::SpeakerArr::kStereo)
        return kResultFalse;
    if (inputs[0] == Vst::SpeakerArr::kStereo && outputs[0] == Vst::SpeakerArr::kMono)
        return kResultFalse;
    return AudioEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::canProcessSampleSize(int32 symbolicSampleSize)
{
    return symbolicSampleSize == Vst::kSample32 ? kResultTrue : kResultFalse;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::setupProcessing(Vst::ProcessSetup &setup)
{
    tresult result = AudioEffect::setupProcessing(setup);
    if (result != kResultOk)
        return result;

    mSampleRate = setup.sampleRate;
    mMaxBlockSize = std::max<int32>(1, setup.maxSamplesPerBlock);
    const size_t n = static_cast<size_t>(mMaxBlockSize);

    mInputBuf.assign(n, 0.0);
    mCabInputBuf.assign(n, 0.0);
    for (int c = 0; c < 2; ++c) {
        mModelBuf[c].assign(n, 0.0);
        mCabBuf[c].assign(n, 0.0);
        mModelPtrs[c] = mModelBuf[c].data();
        mCabPtrs[c] = mCabBuf[c].data();
    }
    mInputPtr = mInputBuf.data();
    mCabInputPtr = mCabInputBuf.data();

    for (auto &ts : mToneStack)
        ts.Reset(mSampleRate, mMaxBlockSize);
    mNoiseGateTrigger.SetSampleRate(mSampleRate);
    const recursive_linear_filter::HighPassParams hp(mSampleRate, kDCBlockerFrequency);
    for (auto &f : mHighPass)
        f.SetParams(hp);
    mInMeter.reset(mSampleRate);
    mOutMeter.reset(mSampleRate);
    for (auto &d : mBypassDelay)
        d.assign(static_cast<size_t>(kMaxBypassDelay), 0.0f);
    mBypassDelayLength = 0;
    mBypassWrite = 0;

    // Processing is inactive during setupProcessing, so both the live and the
    // staged slots may be touched here. The staged one matters as much as the
    // live one: the RT thread installs it without touching it, so leaving it
    // out runs a model prepared for the wrong rate and block size.
    mModel.forEachResettable(mSampleRate, mMaxBlockSize);
    mCab.forEachResettable(mSampleRate, mMaxBlockSize);
    if (Slot *s = mModel.upcoming()) {
        mModelLatency.store(s->latency, std::memory_order_relaxed);
        mModelTail.store(s->tail, std::memory_order_relaxed);
    }
    if (Slot *s = mCab.upcoming()) {
        mCabLatency.store(s->latency, std::memory_order_relaxed);
        mCabTail.store(s->tail, std::memory_order_relaxed);
    }
    // The host re-reads latency on activation, so no restart is requested.
    sendLatency(false);
    return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::setActive(TBool state)
{
    if (state) {
        // Pre-run every AudioDSPTools stage once at the full block size, so
        // their lazily sized buffers exist before the first RT block. Each
        // stage always sees one channel, so nothing resizes afterwards.
        const size_t n = static_cast<size_t>(mMaxBlockSize);
        std::fill(mInputBuf.begin(), mInputBuf.end(), 0.0);
        // With the real parameters, not the library's defaults: the warm-up
        // feeds silence, which closes the gate to the maximum reduction the
        // parameters allow. The defaults allow -5400 dB, which the real
        // opening rate then takes ~170 ms to climb out of, muting the start
        // of playback; the real ones allow -160 dB, gone in the 5 ms open time.
        mNoiseGateTrigger.SetParams(noiseGateParams());
        mNoiseGateTrigger.Process(&mInputPtr, 1, n);
        for (int c = 0; c < 2; ++c) {
            mNoiseGateGain[c].Process(&mInputPtr, 1, n);
            mToneStack[c].Process(&mInputPtr, 1, static_cast<int>(n));
            mHighPass[c].Process(&mInputPtr, 1, n);
        }
    }
    return AudioEffect::setActive(state);
}

//------------------------------------------------------------------------
// The original's gate: 10 ms level window, ratio 0.1, 5 ms open, 10 ms hold,
// 50 ms close, at the Noise Gate threshold.
dsp::noise_gate::TriggerParams NamProcessor::noiseGateParams() const
{
    const double threshold =
        denorm(mNgThresholdNorm.load(std::memory_order_relaxed), ranges::kNgMin, ranges::kNgMax);
    return dsp::noise_gate::TriggerParams(0.01, threshold, 0.1, 0.005, 0.01, 0.05);
}

//------------------------------------------------------------------------
uint32 PLUGIN_API NamProcessor::getLatencySamples()
{
    int latency = mModelLatency.load(std::memory_order_relaxed);
    if (mCabOn.load(std::memory_order_relaxed) > 0.5)
        latency += mCabLatency.load(std::memory_order_relaxed);
    return static_cast<uint32>(std::max(latency, 0));
}

//------------------------------------------------------------------------
// As the original reports it: both networks' history lengths, plus two
// seconds (ten cycles at 5 Hz) for the DC blocker to settle.
uint32 PLUGIN_API NamProcessor::getTailSamples()
{
    double tail = 2.0 * mSampleRate + mModelTail.load(std::memory_order_relaxed);
    if (mCabOn.load(std::memory_order_relaxed) > 0.5)
        tail += mCabTail.load(std::memory_order_relaxed);
    const double maxTail = static_cast<double>(Vst::kInfiniteTail - 1);
    return static_cast<uint32>(std::clamp(tail, 0.0, maxTail));
}

//------------------------------------------------------------------------
void NamProcessor::handleParameterChanges(Vst::IParameterChanges *changes)
{
    if (!changes)
        return;
    int32 numParams = changes->getParameterCount();
    for (int32 i = 0; i < numParams; ++i) {
        Vst::IParamValueQueue *queue = changes->getParameterData(i);
        if (!queue)
            continue;
        Vst::ParamValue value;
        int32 sampleOffset;
        int32 numPoints = queue->getPointCount();
        if (numPoints < 1 || queue->getPoint(numPoints - 1, sampleOffset, value) != kResultTrue)
            continue;
        switch (queue->getParameterId()) {
            case kBypassId:
                mBypass.store(value, std::memory_order_relaxed);
                break;
            case kInputGainId:
                mInputGainNorm.store(value, std::memory_order_relaxed);
                break;
            case kOutputGainId:
                mOutputGainNorm.store(value, std::memory_order_relaxed);
                break;
            case kNoiseGateThresholdId:
                mNgThresholdNorm.store(value, std::memory_order_relaxed);
                break;
            case kBassId:
                mBassNorm.store(value, std::memory_order_relaxed);
                break;
            case kMiddleId:
                mMiddleNorm.store(value, std::memory_order_relaxed);
                break;
            case kTrebleId:
                mTrebleNorm.store(value, std::memory_order_relaxed);
                break;
            case kToneStackOnId:
                mToneStackOn.store(value, std::memory_order_relaxed);
                break;
            case kNoiseGateOnId:
                mNoiseGateOn.store(value, std::memory_order_relaxed);
                break;
            case kOutputModeId:
                mOutputModeNorm.store(value, std::memory_order_relaxed);
                break;
            // Slim is only recorded here (for getState); the DSP application
            // is NOT RT-safe and arrives separately via kMsgSetSlim.
            case kSlimId:
                mSlimNorm.store(value, std::memory_order_relaxed);
                break;
            case kCalibrateInputId:
                mCalibrateInput.store(value, std::memory_order_relaxed);
                break;
            case kInputCalibrationLevelId:
                mCalLevelNorm.store(value, std::memory_order_relaxed);
                break;
            case kCabToggleId:
                mCabOn.store(value, std::memory_order_relaxed);
                break;
        }
    }
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::process(Vst::ProcessData &data)
{
    nam_set_denormal_mode();

    handleParameterChanges(data.inputParameterChanges);

    // Install any model/cab the message thread has published.
    mModel.acquire();
    mCab.acquire();

    if (data.numSamples <= 0 || data.numOutputs < 1 || !data.outputs[0].channelBuffers32 ||
        data.outputs[0].numChannels < 1)
        return kResultOk;

    const int32 numSamples = data.numSamples;
    const int numOuts = std::min<int32>(data.outputs[0].numChannels, 2);
    float *const *outs = data.outputs[0].channelBuffers32;
    int numIns = 0;
    float *const *ins = nullptr;
    if (data.numInputs >= 1 && data.inputs[0].channelBuffers32) {
        numIns = std::min<int32>(data.inputs[0].numChannels, 2);
        ins = data.inputs[0].channelBuffers32;
    }

    const bool bypassed = mBypass.load(std::memory_order_relaxed) > 0.5;
    if (bypassed) {
        bypass(ins, numIns, outs, numOuts, numSamples);
    } else {
        // The host may hand us more than it promised in setupProcessing. Loop
        // in whole sub-blocks rather than clamping to mMaxBlockSize: clamping
        // leaves the tail of the output buffer holding whatever was there
        // before, which is stale audio rather than a dropout, and it would
        // also hand the models blocks larger than the size they were Reset
        // with. Every chunk is <= mMaxBlockSize, so the buffers pre-warmed in
        // setActive are never grown and nothing allocates here.
        for (int32 done = 0; done < numSamples; done += mMaxBlockSize) {
            const int32 n = std::min(mMaxBlockSize, numSamples - done);
            const float *chunkIn[2] = {nullptr, nullptr};
            float *chunkOut[2] = {nullptr, nullptr};
            for (int c = 0; c < numIns; ++c)
                chunkIn[c] = ins[c] ? ins[c] + done : nullptr;
            for (int c = 0; c < numOuts; ++c)
                chunkOut[c] = outs[c] ? outs[c] + done : nullptr;
            applyDsp(chunkIn, numIns, chunkOut, numOuts, n);
        }
    }
    data.outputs[0].silenceFlags = 0;

    // Meters: the levels the original's meters show, pushed to the editor via
    // output parameter changes (RT-safe: no allocation; the host pre-sizes
    // outputParameterChanges, and the writes are skipped when it is null).
    // Nothing is sent while bypassed, so the bars hold, as the original's do
    // when its framework stops calling ProcessBlock.
    if (data.outputParameterChanges && !bypassed) {
        writeOutputPoint(data.outputParameterChanges, kInputMeterId, mInMeter.position(0), 0);
        writeOutputPoint(data.outputParameterChanges, kOutputMeterId, mOutMeter.position(0), 0);
        writeOutputPoint(data.outputParameterChanges, kOutputMeterRightId, mOutMeter.position(1),
                         0);
    }

    return kResultOk;
}

//------------------------------------------------------------------------
void NamProcessor::applyDsp(const float *const *ins, int numIns, float *const *outs, int numOuts,
                            int32 numSamples)
{
    const size_t frames = static_cast<size_t>(numSamples);
    Slot *model = mModel.live();
    ResamplingNAM *amp = model ? model->model.get() : nullptr;
    Slot *cabSlot = mCab.live();
    const bool cabOn = mCabOn.load(std::memory_order_relaxed) > 0.5;
    ResamplingNAM *cab = (cabSlot && cabOn) ? cabSlot->model.get() : nullptr;

    // --- gains ---------------------------------------------------------
    const double calLevelDbu =
        denorm(mCalLevelNorm.load(std::memory_order_relaxed), ranges::kCalMin, ranges::kCalMax);
    double inputGainDb = denorm(mInputGainNorm.load(std::memory_order_relaxed),
                                ranges::kInputGainMin, ranges::kInputGainMax);
    // Input calibration (models that state their expected input level only):
    // shift the interface's level to the level the capture was made at.
    if (amp && amp->HasInputLevel() && mCalibrateInput.load(std::memory_order_relaxed) > 0.5)
        inputGainDb += calLevelDbu - amp->GetInputLevel();

    double outputGainDb =
        denorm(mOutputGainNorm.load(std::memory_order_relaxed), ranges::kGainMin, ranges::kGainMax);
    const int outMode =
        static_cast<int>(mOutputModeNorm.load(std::memory_order_relaxed) * 2.0 + 0.5);
    if (outMode == 1 && amp && amp->HasLoudness()) {
        // Normalized: bring the model's measured loudness to -18 dB.
        outputGainDb += -18.0 - amp->GetLoudness();
    } else if (outMode == 2 && amp && amp->HasOutputLevel()) {
        // Calibrated: the model's stated output level relative to the
        // user's input calibration level.
        outputGainDb += amp->GetOutputLevel() - calLevelDbu;
    }
    if (cab)
        outputGainDb += cabSlot->wavGainDb;
    const double outputGain = dbToLinear(outputGainDb);

    const bool ngOn = mNoiseGateOn.load(std::memory_order_relaxed) > 0.5;
    const bool tsOn = mToneStackOn.load(std::memory_order_relaxed) > 0.5;

    // --- 1. host input -> mono, with input gain --------------------------
    // The original divides by the channel count so a stereo bus carrying the
    // same signal on both sides does not double the level.
    int liveIns = 0;
    for (int c = 0; c < numIns; ++c)
        liveIns += ins[c] ? 1 : 0;
    if (liveIns == 0) {
        std::fill_n(mInputBuf.begin(), frames, 0.0);
    } else {
        const double g = dbToLinear(inputGainDb) / static_cast<double>(liveIns);
        std::fill_n(mInputBuf.begin(), frames, 0.0);
        for (int c = 0; c < numIns; ++c)
            if (const float *src = ins[c])
                for (size_t i = 0; i < frames; ++i)
                    mInputBuf[i] += g * static_cast<DSP_SAMPLE>(src[i]);
    }
    mInMeter.process(&mInputPtr, numSamples);

    // --- 2. noise-gate trigger (level detection; passes the signal) ------
    DSP_SAMPLE **modelInput = &mInputPtr;
    if (ngOn) {
        mNoiseGateTrigger.SetParams(noiseGateParams());
        modelInput = mNoiseGateTrigger.Process(&mInputPtr, 1, frames);
    }

    // --- 3. amp model: mono in, mono or stereo out ------------------------
    // NAM_SAMPLE and DSP_SAMPLE are both double by default; the cast only
    // satisfies the type system.
    int ampOuts = 1;
    if (amp) {
        ampOuts = amp->NumOutputChannels();
        amp->process(reinterpret_cast<NAM_SAMPLE **>(modelInput),
                     reinterpret_cast<NAM_SAMPLE **>(mModelPtrs), numSamples);
    } else {
        std::copy_n(modelInput[0], frames, mModelPtrs[0]);
    }

    // --- 4/5. per side: noise-gate gain, then tone stack ------------------
    DSP_SAMPLE *side[2] = {mModelPtrs[0], mModelPtrs[1]};
    if (tsOn) {
        const double bass =
            denorm(mBassNorm.load(std::memory_order_relaxed), ranges::kToneMin, ranges::kToneMax);
        const double middle =
            denorm(mMiddleNorm.load(std::memory_order_relaxed), ranges::kToneMin, ranges::kToneMax);
        const double treble =
            denorm(mTrebleNorm.load(std::memory_order_relaxed), ranges::kToneMin, ranges::kToneMax);
        for (int c = 0; c < ampOuts; ++c) {
            mToneStack[c].SetParam("bass", bass);
            mToneStack[c].SetParam("middle", middle);
            mToneStack[c].SetParam("treble", treble);
        }
    }
    for (int c = 0; c < ampOuts; ++c) {
        DSP_SAMPLE *p = side[c];
        if (ngOn)
            p = mNoiseGateGain[c].Process(&p, 1, frames)[0];
        if (tsOn)
            p = mToneStack[c].Process(&p, 1, numSamples)[0];
        side[c] = p;
    }

    // --- 6. cab ----------------------------------------------------------
    int chans = ampOuts;
    DSP_SAMPLE *post[2] = {side[0], side[1]};
    if (cab) {
        if (cab->NumOutputChannels() == 2) {
            // A stereo cab takes one input: a stereo amp is folded to mono.
            DSP_SAMPLE *cabIn = side[0];
            if (ampOuts == 2) {
                for (size_t i = 0; i < frames; ++i)
                    mCabInputPtr[i] = 0.5 * (side[0][i] + side[1][i]);
                cabIn = mCabInputPtr;
            }
            cab->process(reinterpret_cast<NAM_SAMPLE **>(&cabIn),
                         reinterpret_cast<NAM_SAMPLE **>(mCabPtrs), numSamples);
            chans = 2;
        } else {
            // A mono cab processes each side of a stereo amp independently,
            // with a second instance for the right, preserving L/R.
            cab->process(reinterpret_cast<NAM_SAMPLE **>(&side[0]),
                         reinterpret_cast<NAM_SAMPLE **>(&mCabPtrs[0]), numSamples);
            if (ampOuts == 2 && cabSlot->right)
                cabSlot->right->process(reinterpret_cast<NAM_SAMPLE **>(&side[1]),
                                        reinterpret_cast<NAM_SAMPLE **>(&mCabPtrs[1]), numSamples);
            else if (ampOuts == 2)
                std::copy_n(mCabPtrs[0], frames, mCabPtrs[1]);
        }
        post[0] = mCabPtrs[0];
        post[1] = mCabPtrs[1];
    }

    // --- 7. DC blocker ----------------------------------------------------
    for (int c = 0; c < chans; ++c) {
        DSP_SAMPLE *p = post[c];
        post[c] = mHighPass[c].Process(&p, 1, frames)[0];
    }

    // --- 8. output gain, adapted to the host's mono or stereo bus ---------
    for (int c = 0; c < numOuts; ++c) {
        float *dst = outs[c];
        if (!dst)
            continue;
        if (numOuts == 1 && chans == 2) {
            for (size_t i = 0; i < frames; ++i)
                dst[i] = static_cast<float>(outputGain * 0.5 * (post[0][i] + post[1][i]));
        } else {
            const DSP_SAMPLE *src = post[c % chans];
            for (size_t i = 0; i < frames; ++i)
                dst[i] = static_cast<float>(outputGain * src[i]);
        }
    }

    // The output meter reads the host's buffers; a mono output drives both
    // bars, as the original's does.
    const float *meterOut[2] = {outs[0], outs[numOuts == 1 ? 0 : 1]};
    if (meterOut[0] && meterOut[1])
        mOutMeter.process(meterOut, numSamples);
}

//------------------------------------------------------------------------
void NamProcessor::bypass(const float *const *ins, int numIns, float *const *outs, int numOuts,
                          int32 numSamples)
{
    const int delay = std::min(static_cast<int>(getLatencySamples()), kMaxBypassDelay);
    if (delay != mBypassDelayLength) {
        // A new delay time starts from silence, as the original's delay line
        // does when its length is set.
        for (auto &d : mBypassDelay)
            std::fill(d.begin(), d.end(), 0.0f);
        mBypassDelayLength = delay;
        mBypassWrite = 0;
    }
    for (int c = 0; c < numOuts; ++c) {
        float *dst = outs[c];
        if (!dst)
            continue;
        const float *src = c < numIns ? ins[c] : nullptr;
        if (delay == 0 || mBypassDelay[c].empty()) {
            if (!src)
                std::fill_n(dst, numSamples, 0.0f);
            else if (dst != src)
                std::copy_n(src, numSamples, dst);
            continue;
        }
        float *line = mBypassDelay[c].data();
        int w = mBypassWrite;
        for (int32 i = 0; i < numSamples; ++i) {
            const float in = src ? src[i] : 0.0f;
            const float out = line[w];
            line[w] = in;
            dst[i] = out;
            if (++w == delay)
                w = 0;
        }
    }
    if (delay > 0)
        mBypassWrite = static_cast<int>((mBypassWrite + numSamples) % delay);
}

//------------------------------------------------------------------------
// Tell the controller which optional features the loaded capture supports,
// so it can retitle the unsupported parameters. Message thread only.
void NamProcessor::sendModelCaps(const ModelCaps &caps)
{
    Steinberg::IPtr<Vst::IMessage> message = owned(allocateMessage());
    if (!message)
        return;
    message->setMessageID(kMsgModelCaps);
    Vst::IAttributeList *attrs = message->getAttributes();
    attrs->setInt(kCapsLoadedAttr, caps.loaded ? 1 : 0);
    attrs->setInt(kCapsSlimmableAttr, caps.slimmable ? 1 : 0);
    attrs->setInt(kCapsLoudnessAttr, caps.hasLoudness ? 1 : 0);
    attrs->setInt(kCapsInLevelAttr, caps.hasInputLevel ? 1 : 0);
    attrs->setInt(kCapsOutLevelAttr, caps.hasOutputLevel ? 1 : 0);
    attrs->setFloat(kCapsSampleRateAttr, caps.sampleRate);
    sendMessage(message);
}

//------------------------------------------------------------------------
void NamProcessor::sendLatency(bool restart)
{
    Steinberg::IPtr<Vst::IMessage> message = owned(allocateMessage());
    if (!message)
        return;
    message->setMessageID(kMsgLatency);
    Vst::IAttributeList *attrs = message->getAttributes();
    attrs->setInt(kLatencyModelAttr, mModelLatency.load(std::memory_order_relaxed));
    attrs->setInt(kLatencyCabAttr, mCabLatency.load(std::memory_order_relaxed));
    attrs->setInt(kLatencyRestartAttr, restart ? 1 : 0);
    sendMessage(message);
}

//------------------------------------------------------------------------
void NamProcessor::sendLoadResult(int slot, bool ok, bool user, const std::string &path,
                                  const std::string &error)
{
    Steinberg::IPtr<Vst::IMessage> message = owned(allocateMessage());
    if (!message)
        return;
    message->setMessageID(kMsgLoadResult);
    Vst::IAttributeList *attrs = message->getAttributes();
    attrs->setInt(kLoadSlotAttr, slot);
    attrs->setInt(kLoadOkAttr, ok ? 1 : 0);
    attrs->setInt(kLoadUserAttr, user ? 1 : 0);
    setString(attrs, kLoadPathAttr, path);
    setString(attrs, kLoadCurrentAttr, slot == kLoadSlotModel ? mModelPath : mIrPath);
    setString(attrs, kLoadErrorAttr, error);
    sendMessage(message);
}

//------------------------------------------------------------------------
std::unique_ptr<ResamplingNAM> NamProcessor::wrap(std::unique_ptr<nam::DSP> raw) const
{
    return std::make_unique<ResamplingNAM>(std::move(raw), mSampleRate, mMaxBlockSize);
}

//------------------------------------------------------------------------
// Load (or, with an empty path, clear) the amp model. A load the user asked
// for that fails leaves the current model and its path in place, as the
// original's does; one from saved state keeps the saved path even though the
// file did not load, so saving the project again does not lose it.
bool NamProcessor::loadModel(const std::string &path, bool user)
{
    if (path.empty()) {
        mModel.publish(new Slot());
        mModelPath.clear();
        mModelLatency.store(0, std::memory_order_relaxed);
        mModelTail.store(0, std::memory_order_relaxed);
        sendModelCaps(ModelCaps{}); // nothing loaded: every flag false
        sendLatency(true);
        return true;
    }
    std::string error;
    try {
        auto raw = nam::get_dsp(std::filesystem::path(path));
        if (!raw)
            throw std::runtime_error("The model could not be read.");
        if (raw->NumInputChannels() != 1)
            throw std::runtime_error("Model must have 1 input channel, but has " +
                                     std::to_string(raw->NumInputChannels()));
        if (raw->NumOutputChannels() < 1 || raw->NumOutputChannels() > 2)
            throw std::runtime_error("Model must have 1 or 2 output channels, but has " +
                                     std::to_string(raw->NumOutputChannels()));
        auto slot = std::make_unique<Slot>();
        slot->model = wrap(std::move(raw));
        // Slimmable (A2) models: bake the current Slim setting into the new
        // model before it is staged for the RT swap.
        if (auto *s = slot->model->GetSlimmableModel())
            s->SetSlimmableSize(mSlimNorm.load(std::memory_order_relaxed));
        slot->measure();

        ModelCaps caps;
        caps.loaded = true;
        caps.slimmable = slot->model->GetSlimmableModel() != nullptr;
        caps.hasLoudness = slot->model->HasLoudness();
        caps.hasInputLevel = slot->model->HasInputLevel();
        caps.hasOutputLevel = slot->model->HasOutputLevel();
        caps.sampleRate = slot->model->GetEncapsulatedSampleRate();

        mModelLatency.store(slot->latency, std::memory_order_relaxed);
        mModelTail.store(slot->tail, std::memory_order_relaxed);
        mModel.publish(slot.release());
        mModelPath = path;
        sendModelCaps(caps);
        sendLatency(true);
        sendLoadResult(kLoadSlotModel, true, user, path, {});
        return true;
    } catch (const std::exception &e) {
        error = e.what();
    } catch (...) {
        error = "Unknown error.";
    }
    if (!user)
        mModelPath = path;
    sendLoadResult(kLoadSlotModel, false, user, path, error);
    return false;
}

//------------------------------------------------------------------------
// Load (or clear) the cab: a .wav impulse response or a .nam model, both
// through the NAM core, which turns a WAV into a bias-free Linear model with
// the file's samples as weights. Same failure rules as loadModel.
bool NamProcessor::loadCab(const std::string &path, bool user)
{
    if (path.empty()) {
        mCab.publish(new Slot());
        mIrPath.clear();
        mCabLatency.store(0, std::memory_order_relaxed);
        mCabTail.store(0, std::memory_order_relaxed);
        sendLatency(true);
        return true;
    }
    std::string error;
    try {
        const std::filesystem::path fsPath = std::filesystem::path(path);
        nam::dspData config;
        auto raw = nam::get_dsp(fsPath, config);
        if (!raw || raw->NumInputChannels() != 1 || raw->NumOutputChannels() < 1 ||
            raw->NumOutputChannels() > 2)
            throw std::runtime_error("Cab model must have 1 input and 1 or 2 output channels.");

        auto slot = std::make_unique<Slot>();
        slot->model = wrap(std::move(raw));
        if (slot->model->NumOutputChannels() == 1) {
            // Built here, from the same decoded data, so a stereo amp never
            // needs a model loaded in process() — and both sides match even
            // if the file changes on disk in between.
            slot->right = wrap(nam::get_dsp(config));
        }
        if (hasWavExtension(fsPath)) {
            // The old AudioDSPTools convolver played an IR at
            // -18 dB * 48000 / sessionRate. The core's Linear model already
            // scales by fileRate / sessionRate when it resamples the
            // coefficients, so this is the factor that remains.
            slot->wavGainDb =
                -18.0 + 20.0 * std::log10(48000.0 / slot->model->GetEncapsulatedSampleRate());
        }
        slot->measure();

        mCabLatency.store(slot->latency, std::memory_order_relaxed);
        mCabTail.store(slot->tail, std::memory_order_relaxed);
        mCab.publish(slot.release());
        mIrPath = path;
        sendLatency(true);
        sendLoadResult(kLoadSlotCab, true, user, path, {});
        return true;
    } catch (const std::exception &e) {
        error = e.what();
    } catch (...) {
        error = "Unknown error.";
    }
    if (!user)
        mIrPath = path;
    sendLoadResult(kLoadSlotCab, false, user, path, error);
    return false;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::notify(Vst::IMessage *message)
{
    if (!message)
        return kInvalidArgument;

    const char *id = message->getMessageID();

    // Slim: apply on this (message) thread — SetSlimmableSize stages a
    // partial network rebuild that the model's own process() installs
    // RT-safely, but the staging itself allocates and must stay off-RT.
    if (id && strcmp(id, kMsgSetSlim) == 0) {
        double v = 0.0;
        if (message->getAttributes()->getFloat(kSlimAttr, v) != kResultOk)
            return kResultFalse;
        mSlimNorm.store(v, std::memory_order_relaxed);
        applySlim(v);
        return kResultOk;
    }
    if (id && strcmp(id, kMsgSetCabOn) == 0) {
        double v = 1.0;
        if (message->getAttributes()->getFloat(kCabOnAttr, v) != kResultOk)
            return kResultFalse;
        mCabOn.store(v, std::memory_order_relaxed);
        return kResultOk;
    }

    const bool isModel = id && strcmp(id, kMsgLoadModel) == 0;
    const bool isCab = id && strcmp(id, kMsgLoadIr) == 0;
    if (!isModel && !isCab)
        return AudioEffect::notify(message);

    const void *data = nullptr;
    uint32 size = 0;
    std::string path;
    if (message->getAttributes()->getBinary(kMsgPathAttr, data, size) == kResultOk && data &&
        size > 0)
        path.assign(static_cast<const char *>(data), size);

    const bool ok = isModel ? loadModel(path, true) : loadCab(path, true);
    return ok ? kResultOk : kResultFalse;
}

//------------------------------------------------------------------------
void NamProcessor::applySlim(double v)
{
    // Message thread only. Both slots that can reach the RT thread get the new
    // size: the live one, and a staged one the RT thread has yet to take.
    // Neither can be freed meanwhile — only this thread frees slots — and the
    // core's SetSlimmableSize is safe against a concurrent process().
    for (Slot *s : {mModel.live(), mModel.upcoming()})
        if (s && s->model)
            if (auto *slim = s->model->GetSlimmableModel())
                slim->SetSlimmableSize(v);
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::setState(IBStream *state)
{
    if (!state)
        return kResultFalse;
    IBStreamer streamer(state, kLittleEndian);

    int32 version = 0;
    if (!streamer.readInt32(version) || version < 1 || version > 4)
        return kResultFalse;

    double values[10] = {0};
    for (double &v : values)
        if (!streamer.readDouble(v))
            return kResultFalse;

    // Version 2 appends Slim, version 3 the input-calibration pair, version
    // 4 Cab On. Older states take the defaults: Slim 0, calibration off at
    // 12 dBu, cab on.
    double slim = 0.0;
    if (version >= 2 && !streamer.readDouble(slim))
        return kResultFalse;
    double calOn = 0.0, calLevel = 0.6;
    if (version >= 3 && (!streamer.readDouble(calOn) || !streamer.readDouble(calLevel)))
        return kResultFalse;
    double cabOn = 1.0;
    if (version >= 4 && !streamer.readDouble(cabOn))
        return kResultFalse;

    mBypass.store(values[0], std::memory_order_relaxed);
    // Before version 4, input gain was stored over the -40 .. +40 dB range.
    mInputGainNorm.store(version >= 4 ? values[1] : ranges::legacyInputGainNorm(values[1]),
                         std::memory_order_relaxed);
    mOutputGainNorm.store(values[2], std::memory_order_relaxed);
    mNgThresholdNorm.store(values[3], std::memory_order_relaxed);
    mBassNorm.store(values[4], std::memory_order_relaxed);
    mMiddleNorm.store(values[5], std::memory_order_relaxed);
    mTrebleNorm.store(values[6], std::memory_order_relaxed);
    mToneStackOn.store(values[7], std::memory_order_relaxed);
    mNoiseGateOn.store(values[8], std::memory_order_relaxed);
    mOutputModeNorm.store(values[9], std::memory_order_relaxed);
    // Stored before the model loads below so a restored slimmable model is
    // built with it.
    mSlimNorm.store(slim, std::memory_order_relaxed);
    mCalibrateInput.store(calOn, std::memory_order_relaxed);
    mCalLevelNorm.store(calLevel, std::memory_order_relaxed);
    mCabOn.store(cabOn, std::memory_order_relaxed);

    // Paths (written with writeStr8: int32 length + bytes). Missing entries
    // (old/foreign state) are tolerated: paths simply stay empty. A path that
    // no longer loads is a clean failure, reported to the editor, never an
    // error from setState.
    if (char8 *modelPath = streamer.readStr8()) {
        loadModel(modelPath, false);
        delete[] modelPath;
    }
    if (char8 *irPath = streamer.readStr8()) {
        loadCab(irPath, false);
        delete[] irPath;
    }
    return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamProcessor::getState(IBStream *state)
{
    if (!state)
        return kResultFalse;
    IBStreamer streamer(state, kLittleEndian);

    // State version: 2 = +Slim, 3 = +input calibration, 4 = +Cab On and the
    // input gain over the original's -20 .. +20 dB range.
    streamer.writeInt32(4);

    streamer.writeDouble(mBypass.load(std::memory_order_relaxed));
    streamer.writeDouble(mInputGainNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mOutputGainNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mNgThresholdNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mBassNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mMiddleNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mTrebleNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mToneStackOn.load(std::memory_order_relaxed));
    streamer.writeDouble(mNoiseGateOn.load(std::memory_order_relaxed));
    streamer.writeDouble(mOutputModeNorm.load(std::memory_order_relaxed));
    streamer.writeDouble(mSlimNorm.load(std::memory_order_relaxed));       // v2
    streamer.writeDouble(mCalibrateInput.load(std::memory_order_relaxed)); // v3
    streamer.writeDouble(mCalLevelNorm.load(std::memory_order_relaxed));   // v3
    streamer.writeDouble(mCabOn.load(std::memory_order_relaxed));          // v4

    streamer.writeStr8(mModelPath.c_str());
    streamer.writeStr8(mIrPath.c_str());
    return kResultOk;
}

} // namespace NAMix
