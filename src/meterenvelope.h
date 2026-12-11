// MeterEnvelope — the level the original plug-in's meters display, computed
// on the audio thread.
//
// A port of the averaging half of iPlug2's IPeakAvgSender as the original
// configures it (NAMSender: -90 dB threshold, RMS, 5 ms window, 1 ms attack,
// 300 ms decay). Every window of samples yields one RMS value, smoothed by a
// one-pole follower whose times are counted in windows; the meter shows that
// value on a -70 .. -0.01 dB scale (NAMMeterControl). The sender's held peaks
// are not computed: the original's meter control never draws them.
//
// Two of the sender's habits are kept on purpose, because they decide what
// the bars show:
//   * the window position restarts at every block (it is the sample index
//     within the block, modulo the window), while the window countdown runs
//     on across blocks;
//   * a window's value is only sent while the previous window's summed level
//     was above the threshold, so the display holds the last value sent.
//
// Real-time safe: reset() sizes the buffers off the audio thread; process()
// only reads and writes them.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace NAMix
{

template <int Channels> class MeterEnvelope
{
public:
    // Message thread, processing stopped.
    void reset(double sampleRate)
    {
        mWindowSize = std::max(1, static_cast<int>(kWindowMs * 0.001 * sampleRate));
        const double windowsPerSecond = sampleRate / static_cast<double>(mWindowSize);
        mAttackWindows = static_cast<float>(kAttackMs * 0.001 * windowsPerSecond);
        mDecayWindows = static_cast<float>(kDecayMs * 0.001 * windowsPerSecond);
        for (auto &b : mBuffers)
            b.assign(static_cast<size_t>(mWindowSize), 0.0f);
        mFollowers.fill(0.0f);
        mSent.fill(0.0f);
        mCount = 0;
        mPreviousSum = 0.0f;
    }

    // RT thread. `in[c]` holds nFrames samples for each channel.
    template <typename Sample> void process(const Sample *const *in, int nFrames)
    {
        if (mWindowSize <= 0 || mBuffers[0].empty())
            return;
        for (int s = 0; s < nFrames; ++s) {
            const int windowPos = s % mWindowSize;
            for (int c = 0; c < Channels; ++c)
                mBuffers[c][static_cast<size_t>(windowPos)] = static_cast<float>(in[c][s]);

            if (mCount == 0) {
                std::array<float, Channels> values{};
                float avgSum = 0.0f;
                for (int c = 0; c < Channels; ++c) {
                    float avg = 0.0f;
                    for (float v : mBuffers[c])
                        avg += v * v;
                    avg = std::sqrt(avg / static_cast<float>(mWindowSize));
                    values[c] = follow(mFollowers[c], avg);
                    avgSum += values[c];
                }
                if (mPreviousSum > kThreshold)
                    mSent = values;
                mPreviousSum = avgSum;
            }
            mCount = (mCount + 1) % mWindowSize;
        }
    }

    // The meter position for channel c, 0 .. 1, as the original's control
    // derives it from the last value sent.
    double position(int c) const
    {
        const double amp = static_cast<double>(mSent[static_cast<size_t>(c)]);
        if (!(amp > 0.0))
            return 0.0;
        const double db = 20.0 * std::log10(amp);
        const double pos = (db - kLowDb) / (kHighDb - kLowDb);
        return std::clamp(pos, 0.0, 1.0);
    }

private:
    // IPeakAvgSender::EnvelopeFollower::Process.
    float follow(float &state, float input) const
    {
        if (input > state)
            state = mAttackWindows > 1.0f ? state + (input - state) / mAttackWindows : input;
        else if (input < state)
            state = mDecayWindows > 1.0f ? state + (input - state) / mDecayWindows : input;
        // denormal_fix: a value with a zero exponent field is flushed.
        if (std::fabs(state) < std::numeric_limits<float>::min())
            state = 0.0f;
        return state;
    }

    static constexpr double kWindowMs = 5.0, kAttackMs = 1.0, kDecayMs = 300.0;
    // DBToAmp(-90) and NAMMeterControl's KMeterMin / KMeterMax.
    static constexpr float kThreshold = 3.16227766e-5f;
    static constexpr double kLowDb = -70.0, kHighDb = -0.01;

    int mWindowSize = 0;
    int mCount = 0;
    float mAttackWindows = 0.0f, mDecayWindows = 0.0f;
    float mPreviousSum = 0.0f;
    std::array<std::vector<float>, Channels> mBuffers;
    std::array<float, Channels> mFollowers{};
    std::array<float, Channels> mSent{};
};

} // namespace NAMix
