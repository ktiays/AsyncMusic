//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

// Self-contained tests for the core; no framework needed so they build anywhere CMake does.

#include <asyncmusic/alac.hpp>
#include <asyncmusic/asyncmusic.hpp>
#include <asyncmusic/audio_stream.hpp>
#include <asyncmusic/clock_sync.hpp>
#include <asyncmusic/media.hpp>
#include <asyncmusic/net.hpp>
#include <asyncmusic/serial_queue.hpp>
#include <asyncmusic/session.hpp>
#include <asyncmusic/share_center.hpp>
#include <asyncmusic/share_discovery.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace asyncmusic;

namespace {

int failures = 0;

#define CHECK(condition, ...)                                                   \
    do {                                                                        \
        if (!(condition)) {                                                     \
            ++failures;                                                         \
            std::printf("  FAILED %s:%d: %s ", __FILE__, __LINE__, #condition); \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n");                                                  \
        }                                                                       \
    } while (0)

void run(const char* name, const std::function<void()>& test) {
    const int before = failures;
    test();
    std::printf("%s %s\n", failures == before ? "PASS" : "FAIL", name);
}

/// Same generator as the original Swift simulations.
struct SplitMix64 {
    uint64_t state;
    uint64_t next() {
        state += 0x9E3779B97F4A7C15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
    double exponential(double mean) { return -mean * std::log(std::max(uniform(), 1e-6)); }
};

std::string hex(const Bytes& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (uint8_t byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}

// MARK: - Clock

void clockMapInverse() {
    const ClockMap map{5'000'000'000'000, 123'456'789'012, 47e-6};
    for (int64_t local : {int64_t{0}, int64_t{5'000'000'000'000}, int64_t{9'999'999'999'999}}) {
        const int64_t leader = map.leaderTimeFromLocal(local);
        CHECK(std::llabs(map.localTimeFromLeader(leader) - local) <= 1, "local %lld", static_cast<long long>(local));
    }
}

struct EstimatorResult {
    double skewPPM, finalErrorMicroseconds, worstErrorMicroseconds;
    int resets;
};

/// Simulates `rounds` probe rounds over a network with exponential jitter and spikes.
EstimatorResult simulateEstimator(double skewPPM, double jitterMs, double spikeChance, int jumpAtRound) {
    SplitMix64 rng{42};
    const int64_t trueOffset = 987'654'321'000;
    int64_t jump = 0;
    auto leader = [&](int64_t local) { return local + trueOffset + jump + static_cast<int64_t>(static_cast<double>(local) * skewPPM * 1e-6); };
    ClockEstimator estimator;
    int64_t local = 5'000'000'000'000;
    double worst = 0;
    int resets = 0;
    for (int round = 0; round < 300; ++round) {
        if (round == jumpAtRound) jump = 3'000'000'000;
        std::vector<ClockProbe> probes;
        for (int i = 0; i < 8; ++i) {
            local += 15'000'000;
            auto leg = [&] {
                double ms = 1.0 + rng.exponential(jitterMs);
                if (rng.uniform() < spikeChance) ms += 20 + rng.uniform() * 100;
                return static_cast<int64_t>(ms * 1e6);
            };
            const int64_t t0 = local;
            const int64_t arrive = t0 + leg();
            const int64_t t1 = leader(arrive);
            const int64_t t2 = t1 + 40'000;
            const int64_t t3 = arrive + 40'000 + leg();
            probes.push_back(ClockProbe{t0, t1, t2, t3});
        }
        if (estimator.addRound(probes.data(), probes.size()) == ClockVerdict::reset) ++resets;
        local += round < 10 ? 300'000'000 : 1'000'000'000;
        // Ignore the rounds right after the jump, before the estimator has noticed it.
        const bool settling = jumpAtRound >= 0 && round >= jumpAtRound && round < jumpAtRound + 15;
        if (round >= 40 && estimator.hasMap() && !settling) {
            worst = std::max(worst, std::abs(static_cast<double>(estimator.map().leaderTimeFromLocal(local) - leader(local))) / 1e3);
        }
    }
    const double finalError = static_cast<double>(estimator.map().leaderTimeFromLocal(local) - leader(local)) / 1e3;
    return {estimator.map().skewPPM(), finalError, worst, resets};
}

void estimatorCleanLink() {
    const auto r = simulateEstimator(40, 0.3, 0, -1);
    CHECK(std::abs(r.skewPPM - 40) < 1, "skew %.3f", r.skewPPM);
    CHECK(r.worstErrorMicroseconds < 60, "worst %.1fus", r.worstErrorMicroseconds);
}

void estimatorNoisyWiFi() {
    const auto r = simulateEstimator(-75, 2, 0.05, -1);
    CHECK(std::abs(r.skewPPM + 75) < 3, "skew %.3f", r.skewPPM);
    CHECK(r.worstErrorMicroseconds < 300, "worst %.1fus", r.worstErrorMicroseconds);
}

void estimatorVeryNoisy() {
    const auto r = simulateEstimator(20, 5, 0.2, -1);
    CHECK(std::abs(r.skewPPM - 20) < 4, "skew %.3f", r.skewPPM);
    CHECK(r.worstErrorMicroseconds < 700, "worst %.1fus", r.worstErrorMicroseconds);
}

void estimatorRecoversFromLeaderJump() {
    const auto r = simulateEstimator(20, 1, 0.05, 150);
    CHECK(r.resets == 1, "resets %d", r.resets);
    CHECK(std::abs(r.finalErrorMicroseconds) < 150, "final %.1fus", r.finalErrorMicroseconds);
    CHECK(r.worstErrorMicroseconds < 300, "worst outside the jump %.1fus", r.worstErrorMicroseconds);
}

// MARK: - Renderer

void rendererStartsOnTime() {
    const double rate = 48000;
    const int frames = 512;
    // One impulse at frame 0 of the stream.
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, 48000, 0));
    std::vector<float> impulse(48000, 0.0f);
    impulse[0] = 1;
    buffer->append(impulse.data(), impulse.data(), 48000);

    const ClockMap map{0, 5'000'000'123'457, 0};
    const int64_t startLeader = 5'100'000'000'000;
    const int64_t delay = 11'650'000;
    Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
    renderer->setClockMap(map);
    renderer->setPresentationDelay(delay);
    renderer->setPlayback(PlaybackState{7, startLeader, 0}, 1, RenderSourceKind::stream, buffer.get());

    const int64_t expectedHost = map.localTimeFromLeader(startLeader) - delay;
    int64_t host = expectedHost - 300'000'000 + 7'777;
    std::vector<float> left(frames), right(frames);
    float peak = 0;
    double peakTime = 0;
    for (int k = 0; k < 60; ++k) {
        renderer->render(true, host, frames, rate, left.data(), right.data());
        for (int i = 0; i < frames; ++i) {
            if (left[static_cast<size_t>(i)] > peak) {
                peak = left[static_cast<size_t>(i)];
                peakTime = static_cast<double>(host) + i * 1e9 / rate;
            }
        }
        host += static_cast<int64_t>(frames * 1e9 / rate);
    }
    const double error = (peakTime - static_cast<double>(expectedHost)) / 1e3;
    CHECK(peak > 0.5, "peak %.3f", peak);
    CHECK(std::abs(error) < 10.5, "start error %.2fus (half a frame is 10.4us)", error);
}

void rendererTracksDrift() {
    const double rate = 48000;
    const int frames = 512;
    std::mt19937_64 random(7);
    std::uniform_int_distribution<int64_t> jitter(-50'000, 50'000);
    for (double dacPPM : {-150.0, 0.0, 250.0}) {
        Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
        ClockMap map{0, 42'000'000, 30e-6};
        renderer->setClockMap(map);
        renderer->setPlayback(PlaybackState{kPlaybackSourceMetronome, 1'000'000'000, 0}, 1, RenderSourceKind::metronome, nullptr);
        std::vector<float> left(frames), right(frames);
        double host = 0, worst = 0;
        const double hostPerBuffer = frames / (rate * (1 + dacPPM * 1e-6)) * 1e9;
        for (int k = 0; k < static_cast<int>(120 * rate) / frames; ++k) {
            if (k % 94 == 0) {
                // A new clock estimate about once a second, with +-50us of jitter.
                map.referenceOffset = 42'000'000 + jitter(random);
                renderer->setClockMap(map);
            }
            renderer->render(true, static_cast<int64_t>(host), frames, rate, left.data(), right.data());
            host += hostPerBuffer;
            if (host > 20e9) worst = std::max(worst, std::abs(renderer->latestStats().errorMicroseconds));
        }
        const RenderStats stats = renderer->latestStats();
        CHECK(stats.jumps == 0, "dac %+.0fppm jumps %d", dacPPM, stats.jumps);
        CHECK(worst < 150, "dac %+.0fppm worst error %.1fus", dacPPM, worst);
        CHECK(std::abs(stats.correctionPPM - (30 - dacPPM)) < 60, "dac %+.0fppm correction %.1fppm", dacPPM, stats.correctionPPM);
    }
}

/// A stereo pair's left device plays the left channel on both outputs, then switches to the
/// right channel exactly when the scheduled leader time is heard.
void rendererRoutesChannels() {
    const double rate = 48000;
    const int frames = 480;
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, 10 * 48000, 0));
    std::vector<float> left(10 * 48000, 0.5f), right(10 * 48000, -0.25f);
    buffer->append(left.data(), right.data(), 10 * 48000);

    Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
    renderer->setClockMap(ClockMap{0, 0, 0});
    renderer->setPlayback(PlaybackState{20, 0, 0}, 1, RenderSourceKind::stream, buffer.get());
    renderer->setChannelMix(ChannelMix::forChannel(SpeakerChannel::left), 0);
    const int64_t switchAt = 2'000'000'000;
    renderer->setChannelMix(ChannelMix::forChannel(SpeakerChannel::right), switchAt);

    std::vector<float> outLeft(frames), outRight(frames);
    const auto cycle = static_cast<int64_t>(frames * 1e9 / rate);
    bool beforeOK = true, afterOK = true;
    int rampCycles = 0;
    for (int64_t host = 100'000'000; host < 4'000'000'000; host += cycle) {
        renderer->render(true, host, frames, rate, outLeft.data(), outRight.data());
        const float l = outLeft[frames - 1], r = outRight[frames - 1];
        if (host + cycle <= switchAt) {
            beforeOK = beforeOK && std::abs(l - 0.5f) < 1e-4f && std::abs(r - 0.5f) < 1e-4f;
        } else if (host >= switchAt) {
            afterOK = afterOK && std::abs(l + 0.25f) < 1e-4f && std::abs(r + 0.25f) < 1e-4f;
        } else {
            ++rampCycles;
        }
    }
    CHECK(beforeOK, "left channel on both outputs before the switch");
    CHECK(afterOK, "right channel on both outputs after the switch");
    CHECK(rampCycles <= 1, "switch spans %d cycles", rampCycles);

    // Full mix leaves the source untouched.
    renderer->setChannelMix(ChannelMix::forChannel(SpeakerChannel::full), 0);
    renderer->render(true, 4'000'000'000, frames, rate, outLeft.data(), outRight.data());
    renderer->render(true, 4'000'000'000 + cycle, frames, rate, outLeft.data(), outRight.data());
    CHECK(std::abs(outLeft[0] - 0.5f) < 1e-4f && std::abs(outRight[0] + 0.25f) < 1e-4f, "full mix %.3f %.3f", outLeft[0], outRight[0]);
}

void channelTestAlternates() {
    float leftPeak = 0, rightPeak = 0, leaked = 0;
    for (int i = 0; i < 48000; ++i) {
        const double seconds = i / 48000.0;
        const StereoSample sample = channelTestSample(seconds);
        const bool rightBeat = std::fmod(seconds, 1.0) >= 0.5;
        (rightBeat ? rightPeak : leftPeak) = std::max(rightBeat ? rightPeak : leftPeak, std::abs(rightBeat ? sample.right : sample.left));
        leaked = std::max(leaked, std::abs(rightBeat ? sample.left : sample.right));
    }
    CHECK(leftPeak > 0.3f && rightPeak > 0.3f, "peaks %.3f %.3f", leftPeak, rightPeak);
    CHECK(leaked == 0, "other channel must be silent, got %.3f", leaked);
    CHECK(speakerLayoutChannelCount(SpeakerLayout::stereoPair) == 2, "stereo pair has two channels");
    CHECK(speakerLayoutChannel(SpeakerLayout::stereoPair, 0) == SpeakerChannel::left
        && speakerLayoutChannel(SpeakerLayout::stereoPair, 1) == SpeakerChannel::right, "stereo pair order");
}

/// Feeds noise into a ring in 4096-frame chunks, paced like the file feeder, and checks every
/// rendered sample against the source while the ring wraps around.
void streamPlaysBitExact(int64_t joinAtMedia) {
    const double rate = 48000;
    const int sourceFrames = static_cast<int>(40 * rate);
    std::mt19937 random(1);
    std::uniform_real_distribution<float> noise(-0.5f, 0.5f);
    std::vector<float> sourceLeft(static_cast<size_t>(sourceFrames)), sourceRight(static_cast<size_t>(sourceFrames));
    for (int i = 0; i < sourceFrames; ++i) {
        sourceLeft[static_cast<size_t>(i)] = noise(random);
        sourceRight[static_cast<size_t>(i)] = noise(random);
    }

    const PlaybackState playback{99, 5'000'000'000, 0};
    const int64_t startFrame = std::max<int64_t>(0, static_cast<int64_t>(static_cast<double>(joinAtMedia) * rate / 1e9));
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, static_cast<int>(12 * rate), startFrame));
    int64_t fed = startFrame;
    auto feed = [&](int64_t heardMedia) {
        const int64_t target = static_cast<int64_t>(static_cast<double>(heardMedia) * rate / 1e9) + static_cast<int64_t>(8 * rate);
        while (buffer->endFrame() < std::max(target, startFrame + static_cast<int64_t>(8 * rate)) && fed < sourceFrames) {
            const int count = static_cast<int>(std::min<int64_t>(4096, sourceFrames - fed));
            buffer->append(&sourceLeft[static_cast<size_t>(fed)], &sourceRight[static_cast<size_t>(fed)], count);
            fed += count;
        }
    };

    Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
    renderer->setClockMap(ClockMap::identity());
    renderer->setPlayback(playback, 1, RenderSourceKind::stream, buffer.get());
    const int frames = 480;  // exactly 10 ms, so every buffer starts on an integer frame
    std::vector<float> left(frames), right(frames);
    int64_t host = joinAtMedia >= 0 ? playback.startLeaderTime + joinAtMedia : playback.startLeaderTime - 300'000'000;
    long compared = 0, mismatches = 0;
    feed(playback.mediaTimeAtLeaderTime(host));
    for (int k = 0; k < 2000; ++k) {
        if (k % 10 == 0) feed(playback.mediaTimeAtLeaderTime(host));
        renderer->render(true, host, frames, rate, left.data(), right.data());
        for (int i = 0; i < frames; ++i) {
            const int64_t media = playback.mediaTimeAtLeaderTime(host) + static_cast<int64_t>(i) * 1'000'000'000 / 48000;
            const long frame = std::lround(static_cast<double>(media) * rate / 1e9);
            if (frame < 0) continue;
            ++compared;
            if (left[static_cast<size_t>(i)] != sourceLeft[static_cast<size_t>(frame)] || right[static_cast<size_t>(i)] != sourceRight[static_cast<size_t>(frame)]) ++mismatches;
        }
        host += 10'000'000;
    }
    CHECK(mismatches == 0, "%ld of %ld frames differ", mismatches, compared);
    CHECK(buffer->validRange().lowerBound > startFrame, "ring did not wrap");
    CHECK(renderer->latestStats().jumps == 0 && renderer->latestStats().gaps == 0, "jumps %d gaps %d", renderer->latestStats().jumps, renderer->latestStats().gaps);
}

void streamGapsFade() {
    const double rate = 48000;
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, 96000, 0));
    std::vector<float> half(10000, 0.5f);
    buffer->append(half.data(), half.data(), 10000);
    Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
    renderer->setClockMap(ClockMap::identity());
    renderer->setPlayback(PlaybackState{9, 0, 0}, 1, RenderSourceKind::stream, buffer.get());
    const int frames = 480;
    std::vector<float> left(frames), right(frames), out;
    int64_t host = 0;
    for (int k = 0; k < 60; ++k) {
        if (k == 35) buffer->append(half.data(), half.data(), 10000);
        renderer->render(true, host, frames, rate, left.data(), right.data());
        out.insert(out.end(), left.begin(), left.end());
        host += 10'000'000;
    }
    CHECK(out[9700] == 0.5f, "steady %.3f", out[9700]);
    CHECK(out[9900] > 0 && out[9900] < 0.5f, "fading out %.3f", out[9900]);
    CHECK(out[9997] < 0.01f && out[10005] == 0, "silent at the gap %.3f %.3f", out[9997], out[10005]);
    // Data resumes at callback 35 (frame 16800): it must fade back in, not jump to full level.
    CHECK(out[16800] < 0.01f && out[16810] > 0.0f && out[16810] < 0.1f && out[17200] == 0.5f, "fade in %.3f %.3f %.3f", out[16800], out[16810], out[17200]);
    CHECK(renderer->latestStats().gaps == 2, "gaps %d", renderer->latestStats().gaps);
}

void rendererPreservesHighFrequencies() {
    const double rate = 48000;
    const double frequency = 18000;
    const int totalFrames = 48000;
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, totalFrames, 0));
    std::vector<float> srcL(totalFrames), srcR(totalFrames);
    for (int i = 0; i < totalFrames; ++i) {
        const double phase = 2.0 * 3.14159265358979323846 * frequency * i / rate;
        srcL[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(phase));
        srcR[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::cos(phase));
    }
    buffer->append(srcL.data(), srcR.data(), totalFrames);

    Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
    renderer->setClockMap(ClockMap::identity());
    renderer->setPlayback(PlaybackState{15, 0, 0}, 1, RenderSourceKind::stream, buffer.get());

    // Half-frame offset (t = 0.5) is the worst case for interpolation roll-off.
    const int frames = 480;
    int64_t host = 100'000'000 + static_cast<int64_t>(0.5e9 / rate);
    std::vector<float> outL(frames), outR(frames);
    double sumSquares = 0;
    int count = 0;
    for (int k = 0; k < 40; ++k) {
        renderer->render(true, host, frames, rate, outL.data(), outR.data());
        if (k >= 5) {
            for (int i = 0; i < frames; ++i) {
                sumSquares += static_cast<double>(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                ++count;
            }
        }
        host += 10'000'000;
    }
    const double rms = std::sqrt(sumSquares / count);
    const double expectedRMS = 0.8 / std::sqrt(2.0);
    const double gainDB = 20.0 * std::log10(rms / expectedRMS);
    CHECK(std::abs(gainDB) < 0.05, "18 kHz gain %.4f dB at half-sample phase", gainDB);
}

void rendererSuppressesDownsampleAliasing() {
    auto measureRMS = [](double sourceRate, double outputRate, double toneHz) {
        const int totalFrames = static_cast<int>(sourceRate);
        Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(sourceRate, totalFrames, 0));
        std::vector<float> src(static_cast<size_t>(totalFrames));
        for (int i = 0; i < totalFrames; ++i) {
            src[static_cast<size_t>(i)] = static_cast<float>(0.8 * std::sin(2.0 * 3.14159265358979323846 * toneHz * i / sourceRate));
        }
        buffer->append(src.data(), src.data(), totalFrames);

        Ref<SyncedRenderer> renderer = Ref<SyncedRenderer>::adopt(SyncedRenderer::create());
        renderer->setClockMap(ClockMap::identity());
        renderer->setPlayback(PlaybackState{16, 0, 0}, 1, RenderSourceKind::stream, buffer.get());

        const int frames = static_cast<int>(outputRate / 100.0);  // 10 ms
        int64_t host = 100'000'000;
        std::vector<float> outL(static_cast<size_t>(frames)), outR(static_cast<size_t>(frames));
        double sumSquares = 0;
        int count = 0;
        for (int k = 0; k < 40; ++k) {
            renderer->render(true, host, frames, outputRate, outL.data(), outR.data());
            if (k >= 5) {
                for (int i = 0; i < frames; ++i) {
                    sumSquares += static_cast<double>(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    ++count;
                }
            }
            host += 10'000'000;
        }
        return std::sqrt(sumSquares / count);
    };

    const double expectedRMS = 0.8 / std::sqrt(2.0);
    // 48 kHz -> 44.1 kHz: 15 kHz in-band passes cleanly; 23.9 kHz (above 44.1 kHz Nyquist) is attenuated.
    const double pass48To44 = 20.0 * std::log10(measureRMS(48000, 44100, 15000) / expectedRMS);
    const double stop48To44 = 20.0 * std::log10(std::max(measureRMS(48000, 44100, 23900), 1e-9) / expectedRMS);
    CHECK(std::abs(pass48To44) < 0.05, "48k->44.1k 15kHz passband %.4f dB", pass48To44);
    CHECK(stop48To44 < -50.0, "48k->44.1k 23.9kHz stopband %.1f dB", stop48To44);

    // 96 kHz -> 44.1 kHz: 15 kHz passes cleanly; 29.1 kHz (which would alias to 15 kHz) is rejected.
    const double pass96To44 = 20.0 * std::log10(measureRMS(96000, 44100, 15000) / expectedRMS);
    const double alias96To44 = 20.0 * std::log10(std::max(measureRMS(96000, 44100, 29100), 1e-9) / expectedRMS);
    CHECK(std::abs(pass96To44) < 0.05, "96k->44.1k 15kHz passband %.4f dB", pass96To44);
    CHECK(alias96To44 < -80.0, "96k->44.1k 29.1kHz alias %.1f dB", alias96To44);

    // 96 kHz -> 48 kHz: 15 kHz passes cleanly; 33 kHz (which would alias to 15 kHz) is rejected.
    const double pass48 = 20.0 * std::log10(measureRMS(96000, 48000, 15000) / expectedRMS);
    const double alias48 = 20.0 * std::log10(std::max(measureRMS(96000, 48000, 33000), 1e-9) / expectedRMS);
    CHECK(std::abs(pass48) < 0.05, "96k->48k 15kHz passband %.4f dB", pass48);
    CHECK(alias48 < -80.0, "96k->48k 33kHz alias %.1f dB", alias48);
}

void ringBufferConcurrency() {
    Ref<StreamBuffer> ring = Ref<StreamBuffer>::adopt(StreamBuffer::create(48000, 4096, 0));
    const int64_t total = 30'000'000;
    std::atomic<bool> done{false};
    std::thread writer([&] {
        std::vector<float> chunk(256);
        for (int64_t f = 0; f < total; f += 256) {
            for (int i = 0; i < 256; ++i) chunk[static_cast<size_t>(i)] = static_cast<float>((f + i) % 1'000'000);
            ring->append(chunk.data(), chunk.data(), 256);
        }
        done = true;
    });
    long validated = 0, invalidated = 0, corrupt = 0;
    while (!done) {
        const FrameRange range = ring->validRange();
        if (range.count() <= 64) continue;
        // Read near the oldest frames to provoke laps.
        const int64_t from = range.lowerBound + range.count() / 4;
        bool bad = false;
        for (int64_t f = from; f < from + 32; ++f) {
            if (ring->sampleAt(f).left != static_cast<float>(f % 1'000'000)) bad = true;
        }
        if (ring->isStillValid(from)) {
            ++validated;
            if (bad) ++corrupt;
        } else {
            ++invalidated;
        }
    }
    writer.join();
    CHECK(corrupt == 0, "%ld corrupt reads passed validation (%ld validated, %ld invalidated)", corrupt, validated, invalidated);
    CHECK(validated > 1000, "only %ld validated reads", validated);
}

// MARK: - Protocol

/// Bytes produced by the original Swift encoders; the C++ encoders must match them exactly so
/// devices on either implementation interoperate.
void protocolMatchesGoldenBytes() {
    const PlaybackState state{0x1122334455667788ull, 1'234'567'890'123, -42};
    const std::pair<Bytes, const char*> cases[] = {
        {ClockSyncMessage::makePing(0x01020304, -5).encode(), "5341010104030201fbffffffffffffff"},
        {ClockSyncMessage::makePong(7, 0xDEADBEEF00000001ull, 1, 2, 3).encode(), "534101020700000001000000efbeadde010000000000000002000000000000000300000000000000"},
        {ClockSyncMessage::makePlayback(9, 0xABCD, state).encode(), "5341010309000000cdab0000000000008877665544332211cb04fb711f010000d6ffffffffffffff"},
        {ClockSyncMessage::makeAudioPort(0x55, 50829).encode(), "534101040000000055000000000000008dc6"},
        {ClockSyncMessage::makeHello(0x0102, Bytes{'a', 'b'}).encode(), "534101050000000002010000000000000261620000000000"},
        {ClockSyncMessage::makeHello(0x0102, Bytes{'a', 'b'}, SpeakerChannel::left, 7).encode(), "534101050000000002010000000000000261620107000000"},
        {ClockSyncMessage::makeSpeakers(3, 0xAB, SpeakerLayout::stereoPair, SpeakerChannel::right, -1).encode(), "5341010603000000ab000000000000000102ffffffffffffffff"},
        {AudioStreamMessage::makeStreamStart(0x0A0B, 0x0C0D, 44100, 12345, AudioStreamCodec::alac, Bytes{1, 2, 3}).framed(), "27000000010b0a0000000000000d0c000000000000000000008088e5403930000000000000010300010203"},
        {AudioStreamMessage::makeAudio(1, -3, 2, Bytes{9, 8, 7, 6, 5, 4, 3, 2}).framed(), "1d000000020100000000000000fdffffffffffffff020000000908070605040302"},
        {AudioStreamMessage::makeBufferReport(0xFFFFFFFFFFFFFFFFull, int64_t{1} << 40).framed(), "1100000003ffffffffffffffff0000000000010000"},
    };
    for (const auto& [bytes, expected] : cases) {
        CHECK(hex(bytes) == expected, "\n    got      %s\n    expected %s", hex(bytes).c_str(), expected);
    }
}

void protocolRoundTrips() {
    const PlaybackState state{5, -7, 9};
    ClockSyncMessage message;
    Bytes bytes = ClockSyncMessage::makePlayback(3, 4, state).encode();
    CHECK(ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "playback decode");
    CHECK(message.type == ClockSyncMessage::Type::playback && message.sequence == 3 && message.session == 4 && message.playback == state, "playback fields");
    bytes = ClockSyncMessage::makePong(1, 2, 3, 4, 5).encode();
    CHECK(ClockSyncMessage::decode(bytes.data(), bytes.size(), message) && message.t2 == 5, "pong");
    bytes.resize(bytes.size() - 1);
    CHECK(!ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "truncated pong rejected");
    bytes = ClockSyncMessage::makeAudioPort(8, 65535).encode();
    CHECK(ClockSyncMessage::decode(bytes.data(), bytes.size(), message) && message.port == 65535, "audio port");
    bytes[0] = 0;
    CHECK(!ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "bad magic rejected");

    bytes = ClockSyncMessage::makeHello(42, Bytes(300, 'x')).encode();
    CHECK(ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "hello decode");
    CHECK(message.type == ClockSyncMessage::Type::hello && message.device == 42 && message.name.size() == 255, "hello fields, name cut to 255");
    // Past the optional request (5 bytes) and into the name.
    bytes.resize(bytes.size() - 6);
    CHECK(!ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "truncated hello rejected");
    bytes = ClockSyncMessage::makeSpeakers(7, 8, SpeakerLayout::stereoPair, SpeakerChannel::left, 123).encode();
    CHECK(ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "speakers decode");
    CHECK(message.sequence == 7 && message.session == 8 && message.layout == SpeakerLayout::stereoPair && message.channel == SpeakerChannel::left
        && message.switchLeaderTime == 123, "speakers fields");
    bytes[16] = 9;  // a layout from the future
    CHECK(!ClockSyncMessage::decode(bytes.data(), bytes.size(), message), "unknown layout rejected");

    const Bytes framed = AudioStreamMessage::makeStreamStart(1, 2, 48000, -5, AudioStreamCodec::pcm16, Bytes{}).framed();
    const int64_t length = AudioStreamMessage::bodyLength(framed.data(), AudioStreamMessage::kHeaderLength);
    CHECK(length == static_cast<int64_t>(framed.size() - 4), "body length %lld", static_cast<long long>(length));
    AudioStreamMessage stream;
    CHECK(AudioStreamMessage::decodeBody(framed.data() + 4, framed.size() - 4, stream), "stream start decode");
    CHECK(stream.type == AudioStreamMessage::Type::streamStart && stream.sampleRate == 48000 && stream.frame == -5 && stream.cookie.empty(), "stream start fields");
    const uint8_t hugeHeader[4] = {0xff, 0xff, 0xff, 0x7f};
    CHECK(AudioStreamMessage::bodyLength(hugeHeader, 4) == -1, "oversized frame rejected");
}

void pcm16RoundTripsAllValues() {
    std::vector<float> left(65536), right(65536), backLeft(65536), backRight(65536);
    for (int i = 0; i < 65536; ++i) {
        left[static_cast<size_t>(i)] = static_cast<float>(i - 32768) / 32768.0f;
        right[static_cast<size_t>(65535 - i)] = left[static_cast<size_t>(i)];
    }
    Bytes bytes(65536 * 4);
    encodePCM16(left.data(), right.data(), 65536, bytes.data());
    CHECK(decodePCM16(bytes.data(), bytes.size(), 65536, backLeft.data(), backRight.data()), "decode");
    CHECK(backLeft == left && backRight == right, "16-bit values must round-trip exactly");
    CHECK(toPCM16(2.0f) == INT16_MAX && toPCM16(-2.0f) == INT16_MIN, "clamping");

    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(48000, 65536, 100));
    buffer->append(left.data(), right.data(), 65536);
    std::vector<int16_t> interleaved(2 * 1000);
    CHECK(buffer->readInterleavedPCM16(100 + 500, 1000, interleaved.data()), "read from buffer");
    CHECK(interleaved[0] == static_cast<int16_t>(500 - 32768) && interleaved[1] == static_cast<int16_t>(65535 - 500 - 32768), "interleaved order");
    CHECK(!buffer->readInterleavedPCM16(50, 10, interleaved.data()), "frames before the buffer are refused");
}

// MARK: - ALAC

#include "fixtures/apple_alac_packets.inc"

Bytes fromHex(const char* digits) {
    Bytes bytes;
    auto value = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (; digits[0] != 0 && digits[1] != 0; digits += 2) {
        bytes.push_back(static_cast<uint8_t>(value(digits[0]) << 4 | value(digits[1])));
    }
    return bytes;
}

/// The signal `fixtures/generate_apple_alac.swift` encoded: a sawtooth with a little noise,
/// interleaved stereo.
std::vector<int16_t> alacTestSignal(int frames) {
    std::vector<int16_t> samples(static_cast<size_t>(frames) * 2);
    uint32_t state = 12345;
    for (int i = 0; i < frames; ++i) {
        state = state * 1664525u + 1013904223u;
        const int left = (i % 100) * 600 - 30000 + static_cast<int>((state >> 24) & 0x3F) - 32;
        const int right = left / 2 + static_cast<int>((state >> 8) & 0x0F) - 8;
        samples[static_cast<size_t>(2 * i)] = static_cast<int16_t>(left);
        samples[static_cast<size_t>(2 * i + 1)] = static_cast<int16_t>(right);
    }
    return samples;
}

/// Decodes `packet` and compares it with `expected` (interleaved, from `frame` on).
bool alacDecodesExactly(ALACDecoder& decoder, const Bytes& packet, int frames, const int16_t* expected) {
    std::vector<float> left(kALACFramesPerPacket), right(kALACFramesPerPacket);
    if (!decoder.decode(packet.data(), packet.size(), frames, left.data(), right.data())) {
        return false;
    }
    for (int i = 0; i < frames; ++i) {
        if (toPCM16(left[static_cast<size_t>(i)]) != expected[2 * i] || toPCM16(right[static_cast<size_t>(i)]) != expected[2 * i + 1]) {
            std::printf("  first difference at frame %d\n", i);
            return false;
        }
    }
    return true;
}

/// Apple hosts stream packets from AudioConverter; the reference decoder must reproduce them
/// bit for bit.
void alacDecodesApplePackets() {
    const Bytes cookie = fromHex(kAppleALACCookie);
    const Bytes packets[] = {fromHex(kAppleALACPacket0), fromHex(kAppleALACPacket1)};
    const std::vector<int16_t> signal = alacTestSignal(kAppleALACPacketFrames[0] + kAppleALACPacketFrames[1]);
    ALACDecoder decoder;
    CHECK(decoder.configure(cookie.data(), cookie.size()), "Apple cookie accepted");
    CHECK(alacDecodesExactly(decoder, packets[0], kAppleALACPacketFrames[0], signal.data()), "full packet");
    CHECK(alacDecodesExactly(decoder, packets[1], kAppleALACPacketFrames[1], signal.data() + 2 * kAppleALACPacketFrames[0]), "partial packet");

    std::vector<float> left(kALACFramesPerPacket), right(kALACFramesPerPacket);
    CHECK(!decoder.decode(packets[1].data(), packets[1].size(), kAppleALACPacketFrames[1] + 1, left.data(), right.data()), "frame count mismatch rejected");
}

void alacRoundTrips() {
    ALACEncoder encoder(kAppleALACSampleRate);
    CHECK(encoder.magicCookie().size() == 24, "cookie size %zu", encoder.magicCookie().size());
    // Same stream parameters as Apple's encoder, so either side can decode the other's packets.
    // Only maxFrameBytes (bytes 12...15), which Apple fills in and decoders ignore, differs.
    Bytes cookie = encoder.magicCookie();
    std::copy_n(fromHex(kAppleALACCookie).begin() + 12, 4, cookie.begin() + 12);
    CHECK(hex(cookie) == kAppleALACCookie, "cookie %s", hex(encoder.magicCookie()).c_str());
    ALACDecoder decoder;
    CHECK(decoder.configure(encoder.magicCookie().data(), encoder.magicCookie().size()), "own cookie accepted");

    std::vector<int16_t> extremes(2 * kALACFramesPerPacket);
    for (size_t i = 0; i < extremes.size(); ++i) {
        extremes[i] = (i / 3) % 2 == 0 ? INT16_MIN : INT16_MAX;
    }
    const std::vector<int16_t> silence(2 * kALACFramesPerPacket, 0);
    const std::vector<int16_t> signal = alacTestSignal(kALACFramesPerPacket);
    SplitMix64 random{7};
    std::vector<int16_t> noise(2 * kALACFramesPerPacket);
    for (auto& sample : noise) {
        sample = static_cast<int16_t>(random.next());
    }
    const std::pair<const std::vector<int16_t>*, int> cases[] = {
        {&signal, kALACFramesPerPacket}, {&signal, 1000}, {&silence, kALACFramesPerPacket}, {&extremes, kALACFramesPerPacket},
        {&noise, kALACFramesPerPacket}, {&noise, 1}, {&signal, kALACFramesPerPacket},
    };
    Bytes packet;
    for (const auto& [samples, frames] : cases) {
        CHECK(encoder.encode(samples->data(), frames, packet), "encode %d frames", frames);
        CHECK(alacDecodesExactly(decoder, packet, frames, samples->data()), "round trip of %d frames", frames);
    }
    CHECK(!encoder.encode(signal.data(), kALACFramesPerPacket + 1, packet), "oversized chunk rejected");
}

void alacRejectsGarbage() {
    ALACDecoder decoder;
    const Bytes cookie = fromHex(kAppleALACCookie);
    CHECK(!decoder.configure(cookie.data(), 8), "short cookie rejected");
    Bytes mono = cookie;
    mono[9] = 1;  // numChannels
    CHECK(!decoder.configure(mono.data(), mono.size()), "mono cookie rejected");
    std::vector<float> left(kALACFramesPerPacket), right(kALACFramesPerPacket);
    CHECK(!decoder.decode(cookie.data(), cookie.size(), 10, left.data(), right.data()), "unconfigured decoder refuses");

    CHECK(decoder.configure(cookie.data(), cookie.size()), "configure");
    const Bytes packet = fromHex(kAppleALACPacket1);
    // Truncated and corrupted packets must fail (or decode to something) without crashing.
    for (size_t length = 1; length < packet.size(); length += 7) {
        decoder.decode(packet.data(), length, kAppleALACPacketFrames[1], left.data(), right.data());
    }
    SplitMix64 random{99};
    for (int round = 0; round < 2000; ++round) {
        Bytes corrupted = packet;
        for (int flips = 0; flips < 4; ++flips) {
            corrupted[random.next() % corrupted.size()] ^= static_cast<uint8_t>(1u << (random.next() % 8));
        }
        decoder.decode(corrupted.data(), corrupted.size(), kAppleALACPacketFrames[1], left.data(), right.data());
    }
}

// MARK: - Networking

/// Polls `condition` for up to `seconds`.
bool waitUntil(const std::function<bool()>& condition, double seconds) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return condition();
}

void serialQueueOrdersTasks() {
    SerialQueue queue("test");
    std::vector<int> order;
    std::mutex mutex;
    const auto push = [&](int value) {
        std::lock_guard<std::mutex> lock(mutex);
        order.push_back(value);
    };
    queue.asyncAfter(30'000'000, [&] { push(3); });
    queue.asyncAfter(10'000'000, [&] { push(2); });
    queue.async([&] { push(1); });
    queue.sync([&] { push(0); });
    CHECK(waitUntil([&] { std::lock_guard<std::mutex> lock(mutex); return order.size() == 4; }, 2), "all tasks ran");
    std::lock_guard<std::mutex> lock(mutex);
    CHECK((order == std::vector<int>{1, 0, 2, 3}), "order %d %d %d %d", order[0], order[1], order[2], order[3]);
}

/// A minimal leader on loopback: answers pings on a clock `offset` ahead of ours and answers
/// every hello with playback, the audio port and a speaker channel, like the Apple leader.
class FakeLeader {
public:
    explicit FakeLeader(int64_t offset, PlaybackState playback = PlaybackState{kPlaybackSourceMetronome, 123'456, 0}, uint16_t audioPort = 5555)
        : playback(playback), offset_(offset), audioPort_(audioPort) {
        socket_.open(net::Address::fromString("127.0.0.1", 0)->family());
        socket_.bind(0);
        port = socket_.localAddress().port();
        thread_ = std::thread([this] { run(); });
    }
    ~FakeLeader() {
        stop_ = true;
        thread_.join();
    }

    uint16_t port = 0;
    std::atomic<bool> answering{true};
    std::atomic<int> hellos{0};
    std::atomic<uint64_t> helloDevice{0};
    const PlaybackState playback;

private:
    void run() {
        uint8_t buffer[512];
        while (!stop_) {
            net::Address from;
            const int size = socket_.receive(buffer, sizeof(buffer), 20, &from);
            const int64_t t1 = hostClockNanoseconds() + offset_;
            ClockSyncMessage message;
            if (size <= 0 || !answering || !ClockSyncMessage::decode(buffer, static_cast<size_t>(size), message)) continue;
            if (message.type == ClockSyncMessage::Type::ping) {
                send(ClockSyncMessage::makePong(message.sequence, 42, message.t0, t1, hostClockNanoseconds() + offset_), from);
            } else if (message.type == ClockSyncMessage::Type::hello) {
                ++hellos;
                helloDevice = message.device;
                send(ClockSyncMessage::makePlayback(1, 42, playback), from);
                send(ClockSyncMessage::makeAudioPort(42, audioPort_), from);
                send(ClockSyncMessage::makeSpeakers(1, 42, SpeakerLayout::stereoPair, SpeakerChannel::right, 777), from);
            }
        }
    }
    void send(const ClockSyncMessage& message, const net::Address& to) {
        const Bytes bytes = message.encode();
        socket_.sendTo(bytes.data(), bytes.size(), to);
    }

    const int64_t offset_;
    const uint16_t audioPort_;
    net::UDPSocket socket_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

ClockSyncFollower::Configuration fastFollower() {
    ClockSyncFollower::Configuration configuration;
    configuration.probeSpacing = 2'000'000;
    configuration.replyGrace = 30'000'000;
    configuration.warmupRounds = 1000;
    configuration.warmupInterval = 20'000'000;
    configuration.silentRoundsBeforeReconnect = 3;
    configuration.reconnectDelay = 50'000'000;
    return configuration;
}

void followerSyncsWithLeader() {
    const int64_t offset = 5'000'000'000;
    FakeLeader leader(offset);
    std::atomic<int> resolves{0};
    const auto resolver = [&]() -> std::optional<net::Address> {
        ++resolves;
        return net::Address::fromString("127.0.0.1", leader.port);
    };
    ClockSyncFollower follower(resolver, DeviceIdentity{0xD00D, "Test"}, fastFollower());

    std::mutex mutex;
    std::optional<ClockMap> map;
    std::vector<PlaybackState> playbacks;
    std::vector<net::Address> endpoints;
    std::vector<std::pair<SpeakerChannel, int64_t>> channels;
    std::vector<ClockSyncFollower::State> states;
    follower.onRound = [&](const ClockSyncRound& round) {
        std::lock_guard<std::mutex> lock(mutex);
        map = round.map;
    };
    follower.onPlayback = [&](const PlaybackState& state) {
        std::lock_guard<std::mutex> lock(mutex);
        playbacks.push_back(state);
    };
    follower.onAudioEndpoint = [&](const net::Address& endpoint) {
        std::lock_guard<std::mutex> lock(mutex);
        endpoints.push_back(endpoint);
    };
    follower.onSpeakers = [&](SpeakerLayout, SpeakerChannel channel, int64_t time) {
        std::lock_guard<std::mutex> lock(mutex);
        channels.emplace_back(channel, time);
    };
    follower.onStateChange = [&](ClockSyncFollower::State state, const std::string&) {
        std::lock_guard<std::mutex> lock(mutex);
        states.push_back(state);
    };
    follower.start();

    CHECK(waitUntil([&] { return leader.hellos >= 5; }, 5), "hellos %d", leader.hellos.load());
    CHECK(waitUntil([&] { std::lock_guard<std::mutex> lock(mutex); return map.has_value(); }, 5), "a clock map");
    {
        std::lock_guard<std::mutex> lock(mutex);
        const int64_t error = map ? map->offsetAtLocal(hostClockNanoseconds()) - offset : -1;
        CHECK(map && std::llabs(error) < 1'000'000, "offset error %lldns", static_cast<long long>(error));
        CHECK(leader.helloDevice == 0xD00D, "hello device");
        CHECK(playbacks.size() == 1 && playbacks[0] == leader.playback, "playback once, repeats ignored (%zu)", playbacks.size());
        CHECK(endpoints.size() == 1 && endpoints[0].toString() == "127.0.0.1:5555", "audio endpoint %s", endpoints.empty() ? "-" : endpoints[0].toString().c_str());
        CHECK(channels.size() == 1 && channels[0].first == SpeakerChannel::right && channels[0].second == 777, "speakers once");
        CHECK(!states.empty() && states.back() == ClockSyncFollower::State::syncing, "syncing");
    }

    // A leader that stops answering is looked up again.
    const int resolvesBefore = resolves;
    leader.answering = false;
    CHECK(waitUntil([&] { return resolves > resolvesBefore; }, 5), "reconnects after silence");
    leader.answering = true;
    CHECK(waitUntil([&] { std::lock_guard<std::mutex> lock(mutex); return !states.empty() && states.back() == ClockSyncFollower::State::syncing; }, 5), "syncing again");
    follower.stop();
    std::lock_guard<std::mutex> lock(mutex);
    CHECK(!states.empty() && states.back() == ClockSyncFollower::State::stopped, "stopped");
}

void audioStreamClientReceives() {
    net::TCPListener listener;
    CHECK(listener.listen(net::Address::fromString("127.0.0.1", 0)->family(), 0), "listen");
    const uint16_t port = listener.localAddress().port();
    const int frames[] = {4096, 4096, 100};
    const int total = 4096 + 4096 + 100;
    const std::vector<int16_t> signal = alacTestSignal(total);
    std::atomic<int64_t> reported{0};

    std::thread server([&] {
        net::TCPSocket connection = listener.accept(5000);
        if (!connection.isOpen()) return;
        const auto send = [&](const AudioStreamMessage& message) {
            const Bytes bytes = message.framed();
            connection.sendAll(bytes.data(), bytes.size());
        };
        ALACEncoder encoder(48000);
        send(AudioStreamMessage::makeStreamStart(9, 77, 48000, 1000, AudioStreamCodec::alac, encoder.magicCookie()));
        // A chunk of another stream, still in flight after a switch, is ignored.
        send(AudioStreamMessage::makeAudio(8, 0, 1, Bytes{0, 0, 0, 0}));
        int64_t frame = 1000;
        int offset = 0;
        for (int count : frames) {
            Bytes packet;
            encoder.encode(signal.data() + 2 * offset, count, packet);
            send(AudioStreamMessage::makeAudio(9, frame, count, packet));
            frame += count;
            offset += count;
        }
        // Then a PCM stream.
        send(AudioStreamMessage::makeStreamStart(10, 78, 44100, -50, AudioStreamCodec::pcm16, Bytes{}));
        Bytes pcm(4 * 10);
        for (int i = 0; i < 10; ++i) {
            pcm[static_cast<size_t>(4 * i)] = static_cast<uint8_t>(i);
        }
        send(AudioStreamMessage::makeAudio(10, -50, 10, pcm));
        // Read the client's buffer reports until it hangs up.
        std::atomic<bool> stop{false};
        uint8_t header[4];
        while (connection.readExactly(header, 4, stop) == net::TCPSocket::ReadResult::ok) {
            Bytes body(static_cast<size_t>(AudioStreamMessage::bodyLength(header, 4)));
            if (connection.readExactly(body.data(), body.size(), stop) != net::TCPSocket::ReadResult::ok) break;
            AudioStreamMessage message;
            if (AudioStreamMessage::decodeBody(body.data(), body.size(), message) && message.type == AudioStreamMessage::Type::bufferReport && message.streamID == 9) {
                reported = message.frame;
            }
        }
    });

    AudioStreamClient client(*net::Address::fromString("127.0.0.1", port));
    std::mutex mutex;
    std::vector<std::pair<uint64_t, Ref<StreamBuffer>>> streams;
    client.onStream = [&](uint64_t source, const Ref<StreamBuffer>& buffer) {
        std::lock_guard<std::mutex> lock(mutex);
        streams.emplace_back(source, buffer);
    };
    client.start();
    CHECK(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return streams.size() == 2 && streams[1].second->endFrame() == -40;
    }, 5), "both streams received");
    CHECK(waitUntil([&] { return reported == 1000 + total; }, 5), "buffer reported through %lld", static_cast<long long>(reported.load()));
    client.stop();
    server.join();

    std::lock_guard<std::mutex> lock(mutex);
    if (streams.size() != 2) return;
    const Ref<StreamBuffer>& first = streams[0].second;
    CHECK(streams[0].first == 77 && first->sampleRate() == 48000, "first stream");
    CHECK(first->validRange().lowerBound == 1000 && first->endFrame() == 1000 + total, "first stream range");
    bool exact = true;
    for (int i = 0; i < total && exact; ++i) {
        const StereoSample sample = first->sampleAt(1000 + i);
        exact = toPCM16(sample.left) == signal[static_cast<size_t>(2 * i)] && toPCM16(sample.right) == signal[static_cast<size_t>(2 * i + 1)];
    }
    CHECK(exact, "ALAC stream bit-exact");
    CHECK(streams[1].first == 78 && toPCM16(streams[1].second->sampleAt(-45).left) == 5, "PCM stream");
}

/// A follower session end to end: clock sync, the leader's playback, its speaker channel and its
/// audio stream.
void sessionFollowsLeader() {
    net::TCPListener listener;
    listener.listen(net::Address::fromString("127.0.0.1", 0)->family(), 0);
    const uint64_t file = 0xF11E;
    FakeLeader leader(1'000'000'000, PlaybackState{file, hostClockNanoseconds() + 1'000'000'000, 0}, listener.localAddress().port());
    std::thread server([&] {
        net::TCPSocket connection = listener.accept(5000);
        const Bytes start = AudioStreamMessage::makeStreamStart(1, file, 48000, 0, AudioStreamCodec::pcm16, Bytes{}).framed();
        const Bytes audio = AudioStreamMessage::makeAudio(1, 0, 4, Bytes(16, 0)).framed();
        connection.sendAll(start.data(), start.size());
        connection.sendAll(audio.data(), audio.size());
        // Hold the connection until the client hangs up.
        std::atomic<bool> stop{false};
        uint8_t byte;
        while (connection.readExactly(&byte, 1, stop) == net::TCPSocket::ReadResult::ok) {
        }
    });

    {
        GroupSession session(DeviceIdentity{7, "Session Test"});
        std::atomic<int> changes{0};
        session.onChange = [&] { ++changes; };
        session.setRole(GroupSession::Role::follower);
        session.follow("Fake", [&] { return net::Address::fromString("127.0.0.1", leader.port); });
        const bool ready = waitUntil([&] {
            const auto state = session.snapshot();
            return state.clockMap && state.isAudioConnected && state.playback == leader.playback && !state.isWaitingForAudio
                && state.channel == SpeakerChannel::right;
        }, 10);
        const auto state = session.snapshot();
        CHECK(ready, "map %d audio %d playback %d waiting %d channel %d", state.clockMap.has_value(), state.isAudioConnected,
            state.playback == leader.playback, state.isWaitingForAudio, static_cast<int>(state.channel));
        CHECK(state.connectedLeader == std::string("Fake") && state.followerState == ClockSyncFollower::State::syncing, "following");
        CHECK(state.remoteLayout == SpeakerLayout::stereoPair && !state.rounds.empty() && !state.log.empty() && changes > 0, "state published");

        session.setRole(GroupSession::Role::off);
        CHECK(waitUntil([&] {
            const auto state = session.snapshot();
            return state.role == GroupSession::Role::off && !state.connectedLeader && !state.playback.isPlaying() && state.channel == SpeakerChannel::full;
        }, 5), "left the group");
    }
    server.join();
}

// MARK: - Leading

void leaderServesFollower() {
    // Declared first, so they outlive the leader and follower, whose callbacks use them.
    std::mutex mutex;
    std::vector<ClockSyncLeader::Member> members;
    std::optional<ClockMap> map;
    std::optional<PlaybackState> received;
    std::optional<net::Address> endpoint;
    std::optional<SpeakerChannel> channel;
    ClockSyncLeader leader;
    leader.onMembersChange = [&](const std::vector<ClockSyncLeader::Member>& current) {
        std::lock_guard<std::mutex> lock(mutex);
        members = current;
    };
    leader.start();
    CHECK(waitUntil([&] { return leader.port() != 0; }, 5), "leader listening");
    const PlaybackState playback{kPlaybackSourceMetronome, hostClockNanoseconds(), 0};
    leader.setPlayback(playback);
    leader.setAudioPort(4321);
    leader.setSpeakers(SpeakerLayout::stereoPair, {{0xBEEF, SpeakerChannel::left}}, 99);

    // Over IPv4, to the dual-stack socket.
    ClockSyncFollower follower([&] { return net::Address::fromString("127.0.0.1", leader.port()); }, DeviceIdentity{0xBEEF, "Follower"}, fastFollower());
    follower.onRound = [&](const ClockSyncRound& round) {
        std::lock_guard<std::mutex> lock(mutex);
        if (round.map) map = round.map;
    };
    follower.onPlayback = [&](const PlaybackState& state) {
        std::lock_guard<std::mutex> lock(mutex);
        received = state;
    };
    follower.onAudioEndpoint = [&](const net::Address& address) {
        std::lock_guard<std::mutex> lock(mutex);
        endpoint = address;
    };
    follower.onSpeakers = [&](SpeakerLayout, SpeakerChannel assigned, int64_t) {
        std::lock_guard<std::mutex> lock(mutex);
        channel = assigned;
    };
    follower.start();
    CHECK(waitUntil([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return map && received && endpoint && channel && !members.empty();
    }, 5), "follower got everything");
    std::lock_guard<std::mutex> lock(mutex);
    // Same clock on both ends.
    CHECK(map && std::llabs(map->offsetAtLocal(hostClockNanoseconds())) < 1'000'000, "offset %lld", map ? static_cast<long long>(map->offsetAtLocal(hostClockNanoseconds())) : 0LL);
    CHECK(received && *received == playback, "playback");
    CHECK(endpoint && endpoint->port() == 4321, "audio port");
    CHECK(channel == SpeakerChannel::left, "channel");
    CHECK(members.size() == 1 && members[0].id == 0xBEEF && members[0].name == "Follower" && members[0].isActive, "member");
}

/// A stereo buffer holding `frames` frames of `alacTestSignal` from `startFrame` on.
Ref<StreamBuffer> testSignalBuffer(double rate, int64_t startFrame, int frames) {
    const std::vector<int16_t> signal = alacTestSignal(frames);
    std::vector<float> left(static_cast<size_t>(frames)), right(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        left[static_cast<size_t>(i)] = signal[static_cast<size_t>(2 * i)] / 32768.0f;
        right[static_cast<size_t>(i)] = signal[static_cast<size_t>(2 * i + 1)] / 32768.0f;
    }
    Ref<StreamBuffer> buffer = Ref<StreamBuffer>::adopt(StreamBuffer::create(rate, frames + 1000, startFrame));
    buffer->append(left.data(), right.data(), frames);
    return buffer;
}

void streamServerFeedsClient() {
    // Declared first, so they outlive the server and client, whose callbacks use them.
    std::mutex mutex;
    Ref<StreamBuffer> received;
    std::atomic<uint16_t> port{0};
    std::atomic<bool> ready{false};
    AudioStreamServer::Readiness readiness;
    AudioStreamServer server;
    server.onPortChange = [&](uint16_t value) { port = value; };
    server.start();
    CHECK(port != 0, "server listening");

    // Playback has not reached the stream yet, so it is sent from its first frame.
    const double rate = 48000;
    const int frames = 3 * kALACFramesPerPacket + 123;
    OutgoingStream stream{77, 0xF11E, testSignalBuffer(rate, 500, frames), Ref<PlaybackPosition>::adopt(PlaybackPosition::create())};
    stream.position->setClockMap(ClockMap::identity());
    stream.position->setPlayback(PlaybackState{0xF11E, hostClockNanoseconds() + 10'000'000'000, 0});
    server.setStream(stream);

    AudioStreamClient client(*net::Address::fromString("127.0.0.1", port));
    client.onStream = [&](uint64_t source, const Ref<StreamBuffer>& buffer) {
        std::lock_guard<std::mutex> lock(mutex);
        if (source == 0xF11E) received = buffer;
    };
    client.start();
    // Until the follower connects there is nobody to wait for, so wait for the connection first.
    CHECK(waitUntil([&] { std::lock_guard<std::mutex> lock(mutex); return received.get() != nullptr; }, 5), "stream started");
    server.waitUntilBuffered(77, 500 + frames, 5, [&](AudioStreamServer::Readiness result) {
        readiness = result;
        ready = true;
    });
    CHECK(waitUntil([&] { return ready.load(); }, 6), "adaptive start completed");
    CHECK(readiness.ready == 1 && readiness.total == 1 && !readiness.timedOut, "ready %d/%d timed out %d", readiness.ready, readiness.total, readiness.timedOut);

    std::lock_guard<std::mutex> lock(mutex);
    CHECK(received->validRange().lowerBound == 500 && received->endFrame() == 500 + frames, "range [%lld, %lld)",
        static_cast<long long>(received->validRange().lowerBound), static_cast<long long>(received->endFrame()));
    const std::vector<int16_t> signal = alacTestSignal(frames);
    bool exact = true;
    for (int i = 0; i < frames && exact; ++i) {
        const StereoSample sample = received->sampleAt(500 + i);
        exact = toPCM16(sample.left) == signal[static_cast<size_t>(2 * i)] && toPCM16(sample.right) == signal[static_cast<size_t>(2 * i + 1)];
    }
    CHECK(exact, "streamed through ALAC bit-exact");
}

/// Decodes `alacTestSignal` as if it were a file.
class TestSignalDecoder final : public AudioDecoder {
public:
    explicit TestSignalDecoder(int frames) : signal_(alacTestSignal(frames)), frames_(frames) {}
    bool seek(int64_t frame) override {
        position_ = std::clamp<int64_t>(frame, 0, frames_);
        return true;
    }
    int read(float* left, float* right, int capacity) override {
        const int count = static_cast<int>(std::min<int64_t>(capacity, frames_ - position_));
        for (int i = 0; i < count; ++i) {
            left[i] = signal_[static_cast<size_t>(2 * (position_ + i))] / 32768.0f;
            right[i] = signal_[static_cast<size_t>(2 * (position_ + i) + 1)] / 32768.0f;
        }
        position_ += count;
        return count;
    }

private:
    std::vector<int16_t> signal_;
    int64_t frames_;
    int64_t position_ = 0;
};

/// A leader and a follower session end to end: adaptive start of a streamed file and a stereo
/// pair.
void sessionLeadsFollower() {
    const int frames = 44100 * 6;
    auto file = std::make_shared<MediaFile>();
    file->id = 0xABCDEF;
    file->name = "Test Signal";
    file->sampleRate = 44100;
    file->frameCount = frames;
    file->openDecoder = [frames] { return std::make_unique<TestSignalDecoder>(frames); };

    std::mutex mutex;
    std::optional<GroupSession::SpeakerSettings> stored;
    GroupSession leader(DeviceIdentity{1, "Leader"});
    leader.onSpeakerSettingsChange = [&](const GroupSession::SpeakerSettings& settings) {
        std::lock_guard<std::mutex> lock(mutex);
        stored = settings;
    };
    leader.setRole(GroupSession::Role::leader);
    CHECK(waitUntil([&] { return leader.snapshot().leaderPort != 0; }, 5), "leader advertising");
    const uint16_t port = leader.snapshot().leaderPort;

    GroupSession follower(DeviceIdentity{2, "Follower"});
    follower.setRole(GroupSession::Role::follower);
    follower.follow("Leader", [port] { return net::Address::fromString("127.0.0.1", port); });
    CHECK(waitUntil([&] {
        const auto state = leader.snapshot();
        return state.members.size() == 1 && state.members[0].isActive && follower.snapshot().isAudioConnected && follower.snapshot().clockMap;
    }, 10), "follower joined");

    leader.addTrack(file);
    CHECK(waitUntil([&] { return leader.snapshot().selectedTrack.has_value(); }, 2), "track selected");
    leader.play(file->id);
    CHECK(waitUntil([&] {
        const auto state = follower.snapshot();
        return state.playback.source == file->id && !state.isWaitingForAudio && !leader.snapshot().isPreparingPlayback;
    }, 8), "follower plays the streamed file");
    const auto log = leader.snapshot().log;
    const bool everyoneReady = std::any_of(log.begin(), log.end(), [](const GroupSession::LogLine& line) { return line.text.find("1/1 followers ready") != std::string::npos; });
    CHECK(everyoneReady, "adaptive start waited for the follower");
    CHECK(leader.describe(file->id) == "“Test Signal”", "describe %s", leader.describe(file->id).c_str());

    leader.setSpeakerLayout(SpeakerLayout::stereoPair);
    CHECK(waitUntil([&] {
        return leader.snapshot().channel == SpeakerChannel::left && follower.snapshot().channel == SpeakerChannel::right && leader.snapshot().isLayoutComplete;
    }, 5), "paired as left and right");
    leader.swapChannels();
    CHECK(waitUntil([&] { return leader.snapshot().channel == SpeakerChannel::right && follower.snapshot().channel == SpeakerChannel::left; }, 5), "swapped");
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(stored && stored->layout == SpeakerLayout::stereoPair && stored->assignments.at(SpeakerChannel::left) == 2
            && stored->assignments.at(SpeakerChannel::right) == 1, "settings stored");
    }

    // The follower (left after the swap) picks Right: it gets it, and the leader takes Left.
    follower.requestChannel(SpeakerChannel::right);
    CHECK(waitUntil([&] { return follower.snapshot().channel == SpeakerChannel::right && leader.snapshot().channel == SpeakerChannel::left; }, 5), "follower chose Right");
    // Its request rides on every hello; repeats must not undo a later change by the leader.
    leader.swapChannels();
    CHECK(waitUntil([&] { return follower.snapshot().channel == SpeakerChannel::left; }, 5), "leader swapped again");
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    CHECK(follower.snapshot().channel == SpeakerChannel::left, "a repeated request is applied once");

    leader.stopPlayback();
    CHECK(waitUntil([&] { return !follower.snapshot().playback.isPlaying(); }, 5), "stopped everywhere");
}

void playbackPosition() {
    Ref<PlaybackPosition> position = Ref<PlaybackPosition>::adopt(PlaybackPosition::create());
    int64_t media = 0;
    CHECK(!position->heardMediaTime(0, media), "unknown without a clock map");
    position->setClockMap(ClockMap{0, 1000, 0});
    position->setPlayback(PlaybackState{3, 5000, 100});
    CHECK(position->heardMediaTime(10'000, media) && media == 100 + (11'000 - 5000), "media %lld", static_cast<long long>(media));
}

void sleepClock() {
    const int64_t first = hostClockNanoseconds();
    const int64_t slept = sleptNanoseconds();
    int64_t worst = 0;
    for (int i = 0; i < 200'000; ++i) worst = std::max(worst, std::llabs(sleptNanoseconds() - slept));
    CHECK(hostClockNanoseconds() >= first, "monotonic");
    CHECK(worst < kSleepDetectionThreshold, "sleep reading jitter %lldns", static_cast<long long>(worst));
}


// MARK: - Share discovery

void shareMessagesRoundTrip() {
    ShareInfo info;
    info.name = "Living Room iMac";
    info.source = "Music";
    info.sourceKind = ShareSourceKind::application;
    info.clockPort = 50123;
    info.listenerCount = 3;
    info.deviceKind = ShareDeviceKind::desktop;
    info.model = "Mac16,2";
    const auto announce = ShareMessage::makeAnnounce(0x0102030405060708ull, 0x1112131415161718ull, 7, 2, 7000, info);
    const Bytes bytes = announce.encode();
    // header, then device, share, sequence, revision, lifetime, port, listeners, kind, name, source,
    // device kind, model
    constexpr size_t olderLength = 4 + 8 + 8 + 4 + 4 + 2 + 2 + 2 + 1 + 1 + 16 + 1 + 5;
    CHECK(bytes.size() == olderLength + 1 + 1 + 7, "announce length %zu", bytes.size());
    CHECK(bytes[0] == 'A' && bytes[1] == 'D' && bytes[2] == 1 && bytes[3] == 1, "header");
    CHECK(bytes[4] == 0x08 && bytes[11] == 0x01, "little-endian device");
    ShareMessage decoded;
    CHECK(ShareMessage::decode(bytes.data(), bytes.size(), decoded), "announce decodes");
    CHECK(decoded.type == ShareMessage::Type::announce && decoded.device == announce.device && decoded.share == announce.share && decoded.sequence == 7
              && decoded.revision == 2 && decoded.lifetimeMilliseconds == 7000 && decoded.info == info,
        "announce fields");

    // Later versions may append fields; this version reads what it knows.
    Bytes extended = bytes;
    extended.insert(extended.end(), {9, 9, 9});
    CHECK(ShareMessage::decode(extended.data(), extended.size(), decoded) && decoded.info == info, "trailing bytes ignored");

    // Older sharers send no device fields: an unknown device.
    CHECK(ShareMessage::decode(bytes.data(), olderLength, decoded) && decoded.info.deviceKind == ShareDeviceKind::unknown && decoded.info.model.empty()
              && decoded.info.name == info.name && decoded.info.source == info.source,
        "announce without device fields");
    Bytes futureKind = bytes;
    futureKind[olderLength] = 200;
    CHECK(ShareMessage::decode(futureKind.data(), futureKind.size(), decoded) && decoded.info.deviceKind == ShareDeviceKind::unknown && decoded.info.model == "Mac16,2",
        "unknown device kind");

    const auto goodbye = ShareMessage::makeGoodbye(5, 6).encode();
    CHECK(goodbye.size() == 20 && ShareMessage::decode(goodbye.data(), goodbye.size(), decoded) && decoded.type == ShareMessage::Type::goodbye && decoded.share == 6,
        "goodbye");
    const auto query = ShareMessage::makeQuery(5).encode();
    CHECK(query.size() == 12 && ShareMessage::decode(query.data(), query.size(), decoded) && decoded.type == ShareMessage::Type::query && decoded.device == 5, "query");

    // Rejected: truncations, other magic or version, unknown types, zero IDs and ports.
    for (size_t length = 0; length < bytes.size(); ++length) {
        if (length == olderLength) continue;
        CHECK(!ShareMessage::decode(bytes.data(), length, decoded), "truncated to %zu accepted", length);
    }
    Bytes bad = bytes;
    bad[1] = 'S';
    CHECK(!ShareMessage::decode(bad.data(), bad.size(), decoded), "other magic");
    bad = bytes;
    bad[2] = 2;
    CHECK(!ShareMessage::decode(bad.data(), bad.size(), decoded), "other version");
    bad = bytes;
    bad[3] = 9;
    CHECK(!ShareMessage::decode(bad.data(), bad.size(), decoded), "unknown type");
    CHECK(!ShareMessage::decode(nullptr, 0, decoded), "null");
    auto noPort = info;
    noPort.clockPort = 0;
    const auto portless = ShareMessage::makeAnnounce(1, 2, 1, 1, 7000, noPort).encode();
    CHECK(!ShareMessage::decode(portless.data(), portless.size(), decoded), "no clock port");
    const auto zeroShare = ShareMessage::makeAnnounce(1, 0, 1, 1, 7000, info).encode();
    CHECK(!ShareMessage::decode(zeroShare.data(), zeroShare.size(), decoded), "zero share");

    // Unknown source kinds still describe a share; long names are cut between characters.
    bad = bytes;
    bad[4 + 8 + 8 + 4 + 4 + 2 + 2 + 2] = 77;
    CHECK(ShareMessage::decode(bad.data(), bad.size(), decoded) && decoded.info.sourceKind == ShareSourceKind::unknown, "unknown kind");
    auto longName = info;
    longName.name.clear();
    for (int i = 0; i < 100; ++i) longName.name += "\xE9\x9F\xB3";  // 音, 3 bytes each
    const auto cut = ShareMessage::makeAnnounce(1, 2, 1, 1, 7000, longName).encode();
    CHECK(ShareMessage::decode(cut.data(), cut.size(), decoded), "long name decodes");
    CHECK(decoded.info.name.size() == 120 && decoded.info.name == longName.name.substr(0, 120), "name cut to %zu bytes", decoded.info.name.size());
}

/// Collects a discovery's events for a test to wait on.
class ShareEventLog {
public:
    std::function<void(const ShareEvent&)> handler() {
        return [this](const ShareEvent& event) {
            std::lock_guard<std::mutex> lock(mutex_);
            events_.push_back(event);
            changed_.notify_all();
        };
    }
    /// Waits for an event matching `kind` (and `reason`, unless none) after the first `from`.
    std::optional<ShareEvent> waitFor(ShareEvent::Kind kind, ShareEvent::Reason reason, size_t from, int milliseconds) {
        std::unique_lock<std::mutex> lock(mutex_);
        std::optional<ShareEvent> found;
        changed_.wait_for(lock, std::chrono::milliseconds(milliseconds), [&] {
            for (size_t i = from; i < events_.size(); ++i) {
                if (events_[i].kind == kind && (reason == ShareEvent::Reason::none || events_[i].reason == reason)) {
                    found = events_[i];
                    return true;
                }
            }
            return false;
        });
        return found;
    }
    size_t count() {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_.size();
    }
    size_t count(ShareEvent::Kind kind, size_t from = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t result = 0;
        for (size_t i = from; i < events_.size(); ++i) result += events_[i].kind == kind;
        return result;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<ShareEvent> events_;
};

/// Two devices on loopback: each sends to the other's port instead of broadcasting.
struct SharePair {
    uint16_t sharerPort;
    uint16_t listenerPort;

    SharePair() {
        std::random_device random;
        sharerPort = static_cast<uint16_t>(43000 + random() % 10000);
        listenerPort = static_cast<uint16_t>(sharerPort + 1);
    }
    ShareDiscovery::Configuration configuration(bool sharer) const {
        ShareDiscovery::Configuration result;
        result.port = sharer ? sharerPort : listenerPort;
        result.targets = {*net::Address::fromString("127.0.0.1", sharer ? listenerPort : sharerPort)};
        result.fastInterval = 40'000'000;
        result.fastCount = 3;
        result.steadyInterval = 150'000'000;
        result.lifetime = 1'000'000'000;
        result.repeatSpacing = 20'000'000;
        result.minimumQueryAnswerSpacing = 50'000'000;
        result.endedMemory = 2'000'000'000;
        return result;
    }
};

ShareInfo testShareInfo(const char* name) {
    ShareInfo info;
    info.name = name;
    info.source = "Music";
    info.sourceKind = ShareSourceKind::application;
    info.clockPort = 50555;
    return info;
}

void shareDiscoveryLifecycle() {
    const SharePair pair;
    ShareEventLog log;
    ShareDiscovery listener(1, log.handler(), pair.configuration(false));
    ShareDiscovery sharer(2, pair.configuration(true));
    listener.listen();
    ShareInfo info = testShareInfo("Kitchen PC");
    sharer.share(info);

    const auto appeared = log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, 0, 1000);
    CHECK(appeared.has_value(), "share appears");
    if (!appeared) return;
    CHECK(appeared->share.device == 2 && appeared->share.info == info && appeared->share.revision == 1, "announced details");
    CHECK(appeared->share.address.host() == "127.0.0.1" && appeared->share.address.port() == 50555, "joins at %s", appeared->share.address.toString().c_str());
    CHECK(listener.shares().size() == 1 && listener.generation() > 0, "listed");

    // Details change: an update, not a new share.
    size_t mark = log.count();
    info.listenerCount = 4;
    sharer.update(info);
    const auto updated = log.waitFor(ShareEvent::Kind::updated, ShareEvent::Reason::none, mark, 1000);
    CHECK(updated && updated->share.info.listenerCount == 4 && updated->share.revision == 2 && updated->share.share == appeared->share.share, "update arrives");
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(log.count(ShareEvent::Kind::appeared, mark) == 0, "no second alert for the same share");

    // Sharing again is a new share: worth a new alert.
    mark = log.count();
    sharer.share(info);
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, mark, 1000).has_value(), "new share appears");
    const auto shares = listener.shares();
    CHECK(shares.size() == 1 && shares.front().share != appeared->share.share, "the new share replaces the old");

    // Goodbye removes it at once, and late announcements of it do not bring it back.
    mark = log.count();
    const auto stopped = std::chrono::steady_clock::now();
    sharer.stop();
    const auto gone = log.waitFor(ShareEvent::Kind::disappeared, ShareEvent::Reason::ended, mark, 1000);
    CHECK(gone.has_value(), "goodbye ends the share");
    CHECK(std::chrono::steady_clock::now() - stopped < std::chrono::milliseconds(500), "promptly");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(listener.shares().empty() && log.count(ShareEvent::Kind::appeared, mark) == 0, "stays gone");
}

void shareDiscoveryTimesOut() {
    const SharePair pair;
    ShareEventLog log;
    ShareDiscovery listener(1, log.handler(), pair.configuration(false));
    auto configuration = pair.configuration(true);
    // A sharer that vanishes without its goodbyes getting through.
    configuration.dropOutgoing = [](const ShareMessage& message) { return message.type == ShareMessage::Type::goodbye; };
    auto sharer = std::make_unique<ShareDiscovery>(2, configuration);
    listener.listen();
    sharer->share(testShareInfo("Laptop"));
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, 0, 1000).has_value(), "appears");
    const auto vanished = std::chrono::steady_clock::now();
    sharer.reset();
    const auto gone = log.waitFor(ShareEvent::Kind::disappeared, ShareEvent::Reason::timedOut, 0, 3000);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - vanished).count();
    CHECK(gone.has_value(), "forgotten after its lifetime");
    CHECK(waited >= 700 && waited < 1600, "after %lld ms (lifetime 1000 ms)", static_cast<long long>(waited));
}

void shareDiscoveryAnswersQueries() {
    const SharePair pair;
    auto configuration = pair.configuration(true);
    configuration.fastCount = 1;
    configuration.steadyInterval = 30'000'000'000;
    configuration.lifetime = 60'000'000'000;
    ShareDiscovery sharer(2, configuration);
    sharer.share(testShareInfo("Quiet Mac"));
    // Its one announcement goes out before anyone listens.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    ShareEventLog log;
    ShareDiscovery listener(1, log.handler(), pair.configuration(false));
    const auto started = std::chrono::steady_clock::now();
    listener.listen();
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, 0, 1000).has_value(), "a query finds a quiet sharer");
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(500), "right away");
    CHECK(sharer.status().queriesAnswered >= 1, "answered");
}

void shareDiscoverySurvivesLoss() {
    const SharePair pair;
    auto configuration = pair.configuration(true);
    // Every other announcement lost, as on a bad Wi-Fi link.
    auto counter = std::make_shared<std::atomic<int>>(0);
    configuration.dropOutgoing = [counter](const ShareMessage& message) { return message.type == ShareMessage::Type::announce && (++*counter % 2) == 0; };
    ShareEventLog log;
    ShareDiscovery listener(1, log.handler(), pair.configuration(false));
    ShareDiscovery sharer(2, configuration);
    listener.listen();
    sharer.share(testShareInfo("Flaky"));
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, 0, 1000).has_value(), "appears");
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    CHECK(log.count(ShareEvent::Kind::disappeared) == 0 && log.count(ShareEvent::Kind::appeared) == 1, "no flapping");
    const auto shares = listener.shares();
    CHECK(shares.size() == 1 && shares.front().missed >= 3 && shares.front().received >= 3, "loss measured: received %u, missed %u",
        shares.empty() ? 0 : shares.front().received, shares.empty() ? 0 : shares.front().missed);
}

void shareDiscoveryModesExclude() {
    const SharePair pair;
    ShareEventLog log;
    // This device listens, then starts sharing itself.
    ShareDiscovery device(1, log.handler(), pair.configuration(false));
    ShareDiscovery other(2, pair.configuration(true));
    device.listen();
    other.share(testShareInfo("Other"));
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, 0, 1000).has_value(), "hears the other share");
    size_t mark = log.count();
    device.share(testShareInfo("Me"));
    CHECK(log.waitFor(ShareEvent::Kind::disappeared, ShareEvent::Reason::none, mark, 1000).has_value(), "forgets what it heard");
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(device.shares().empty() && log.count(ShareEvent::Kind::appeared, mark) == 0, "a sharer does not listen");
    CHECK(device.status().mode == ShareDiscovery::Mode::sharing && device.status().share != 0, "sharing");
    // And back: listening again hears the other share right away (its query is answered).
    mark = log.count();
    device.listen();
    CHECK(log.waitFor(ShareEvent::Kind::appeared, ShareEvent::Reason::none, mark, 1000).has_value(), "listens again");
    CHECK(device.status().mode == ShareDiscovery::Mode::listening, "listening");
}

}  // namespace

/// A sharer and a listener on loopback, through the whole Listen/Share flow: announce, alert,
/// join, listener count, and leaving by itself when the share ends.
void shareCenterFlow() {
    const SharePair pair;
    GroupSession sharerSession(DeviceIdentity{11, "Sharer"});
    GroupSession listenerSession(DeviceIdentity{12, "Listener"});
    ShareCenter::Device phone{ShareDeviceKind::phone, "Pixel 10 Pro"};
    ShareCenter sharer(sharerSession, phone, {}, pair.configuration(true));
    ShareCenter listener(listenerSession, ShareCenter::Device{}, {}, pair.configuration(false));
    std::atomic<int> alerts{0};
    listener.onAlert = [&](const ShareCenter::Share&) { ++alerts; };
    sharer.start();
    listener.start();

    CHECK(waitUntil([&] { return sharer.state().revision > 0 && listener.state().revision > 0; }, 2), "published");
    CHECK(sharer.state().mode == ShareCenter::Mode::listen && listener.state().nearby.empty(), "starts listening");

    sharer.selectSource({"Song", ShareSourceKind::file});
    sharer.startSharing();
    CHECK(waitUntil([&] { return listener.state().alerts.size() == 1; }, 5), "alert raised");
    auto state = listener.state();
    CHECK(alerts == 1 && state.nearby.size() == 1, "alerts %d nearby %zu", alerts.load(), state.nearby.size());
    if (state.nearby.empty()) return;
    const ShareCenter::Share share = state.nearby.front();
    CHECK(share.info.name == "Sharer" && share.info.source == "Song" && share.info.sourceKind == ShareSourceKind::file, "details");
    CHECK(share.info.deviceKind == ShareDeviceKind::phone && share.info.model == "Pixel 10 Pro", "device");
    CHECK(share.summary() == "Song", "summary %s", share.summary().c_str());
    const auto sharing = sharer.state();
    CHECK(sharing.mode == ShareCenter::Mode::share && sharing.isSharing && sharing.shareProblem == "Loading\xE2\x80\xA6", "sharing");

    listener.join(share.id);
    CHECK(waitUntil([&] {
        const auto state = listener.state();
        return state.joined && state.syncStatus == ShareCenter::SyncStatus::syncing && state.alerts.empty();
    }, 10), "joined and syncing");
    CHECK(waitUntil([&] { return sharer.state().listeners.size() == 1; }, 10), "sharer sees its listener");
    CHECK(waitUntil([&] {
        const auto state = listener.state();
        return state.joined && state.joined->info.listenerCount == 1 && state.joined->summary() == "Song \xC2\xB7 1 listening";
    }, 10), "listener count announced");
    CHECK(listener.state().switchInterrupts(ShareCenter::Mode::share), "switching would interrupt");

    sharer.stopSharing();
    CHECK(waitUntil([&] {
        const auto state = listener.state();
        return !state.joined && state.nearby.empty() && listenerSession.snapshot().role == GroupSession::Role::off;
    }, 20), "left when the share ended");
    CHECK(!sharer.state().isSharing && sharerSession.snapshot().role == GroupSession::Role::off, "sharer stopped");
}

/// Hellos from followers that predate channel requests still decode (with no request), and a
/// request survives the round trip.
void helloChannelRequests() {
    const uint8_t old[] = {0x53, 0x41, 0x01, 0x05, 0, 0, 0, 0, 0x02, 0x01, 0, 0, 0, 0, 0, 0, 0x02, 'a', 'b'};
    ClockSyncMessage message;
    CHECK(ClockSyncMessage::decode(old, sizeof old, message), "old hello decodes");
    CHECK(message.device == 0x0102 && message.name == (Bytes{'a', 'b'}) && message.channelRequest == 0, "old hello has no request");
    const Bytes encoded = ClockSyncMessage::makeHello(9, Bytes{'x'}, SpeakerChannel::right, 3).encode();
    CHECK(ClockSyncMessage::decode(encoded.data(), encoded.size(), message), "new hello decodes");
    CHECK(message.name == (Bytes{'x'}) && message.requestedChannel == SpeakerChannel::right && message.channelRequest == 3, "request kept");
    Bytes bad = encoded;
    bad[bad.size() - 5] = 9;  // A channel from a newer version: no request, hello still valid.
    CHECK(ClockSyncMessage::decode(bad.data(), bad.size(), message) && message.channelRequest == 0, "unknown channel ignored");
}

int main() {
    run("clock map inverse", clockMapInverse);
    run("estimator: clean link", estimatorCleanLink);
    run("estimator: noisy Wi-Fi", estimatorNoisyWiFi);
    run("estimator: very noisy", estimatorVeryNoisy);
    run("estimator: recovers from leader jump", estimatorRecoversFromLeaderJump);
    run("renderer: starts on time", rendererStartsOnTime);
    run("renderer: tracks DAC drift", rendererTracksDrift);
    run("renderer: routes channels", rendererRoutesChannels);
    run("renderer: channel test", channelTestAlternates);
    run("stream: bit-exact from start", [] { streamPlaysBitExact(-1); });
    run("stream: bit-exact late join", [] { streamPlaysBitExact(7'300'000'000); });
    run("stream: gaps fade", streamGapsFade);
    run("renderer: preserves high frequencies", rendererPreservesHighFrequencies);
    run("renderer: suppresses downsample aliasing", rendererSuppressesDownsampleAliasing);
    run("ring buffer: concurrent writer", ringBufferConcurrency);
    run("protocol: golden bytes", protocolMatchesGoldenBytes);
    run("protocol: round trips", protocolRoundTrips);
    run("pcm16: round trips", pcm16RoundTripsAllValues);
    run("alac: decodes Apple's packets", alacDecodesApplePackets);
    run("alac: round trips", alacRoundTrips);
    run("alac: rejects garbage", alacRejectsGarbage);
    run("serial queue", serialQueueOrdersTasks);
    run("follower: syncs with a leader", followerSyncsWithLeader);
    run("stream client: receives ALAC and PCM", audioStreamClientReceives);
    run("session: follows a leader", sessionFollowsLeader);
    run("leader: serves a follower", leaderServesFollower);
    run("stream server: feeds a client", streamServerFeedsClient);
    run("session: leads a follower", sessionLeadsFollower);
    run("playback position", playbackPosition);
    run("host clock", sleepClock);
    run("share: messages round trip", shareMessagesRoundTrip);
    run("share: lifecycle", shareDiscoveryLifecycle);
    run("share: times out", shareDiscoveryTimesOut);
    run("share: answers queries", shareDiscoveryAnswersQueries);
    run("share: survives loss", shareDiscoverySurvivesLoss);
    run("share: listen or share", shareDiscoveryModesExclude);
    run("share center: listen, join, leave", shareCenterFlow);
    run("protocol: hello channel requests", helloChannelRequests);
    std::printf("%s\n", failures == 0 ? "All tests passed." : "Some tests FAILED.");
    return failures == 0 ? 0 : 1;
}
