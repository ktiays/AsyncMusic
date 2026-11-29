import XCTest
@testable import MacAudioCapture

final class LiveAudioTimelineTests: XCTestCase {
    private func block(_ time: Int64, frames: Int = 480, value: Float = 0.25) -> CapturedAudioBlock {
        CapturedAudioBlock(hostTime: time, samples: [Float](repeating: value, count: frames*2))
    }

    func testEpochAndContiguousBlocks() {
        var timeline = LiveAudioTimeline(sampleRate: 48000)
        XCTAssertTrue(timeline.push(block(1_000_000_000)).isEmpty)
        let result = timeline.push(block(1_010_000_000))
        XCTAssertEqual(timeline.epoch, 1_000_000_000)
        XCTAssertEqual(timeline.endFrame, 480)
        guard case let .samples(samples) = result.first else { return XCTFail("Missing PCM") }
        XCTAssertEqual(samples.count, 960)
        XCTAssertTrue(samples.allSatisfy { $0 == 0.25 })
    }

    func testDeviceClockDriftMapsToHostTime() {
        var timeline = LiveAudioTimeline(sampleRate: 48000)
        for i in 0...1000 { _ = timeline.push(block(Int64(i) * 10_001_000)) }
        XCTAssertEqual(timeline.endFrame, 480048)
    }

    func testMissingCallbacksPreserveGapDuration() {
        var timeline = LiveAudioTimeline(sampleRate: 48000)
        _ = timeline.push(block(0))
        let result = timeline.push(block(1_000_000_000))
        XCTAssertEqual(timeline.endFrame, 48000)
        XCTAssertEqual(result.count, 2)
        guard case let .silence(count) = result.last else { return XCTFail("Missing gap") }
        XCTAssertEqual(count, 47520)
    }

    func testPauseAndResumeKeepOneTimeline() {
        var timeline = LiveAudioTimeline(sampleRate: 48000)
        _ = timeline.push(block(0))
        _ = timeline.advanceSilence(to: 1_100_000_000)
        XCTAssertEqual(timeline.endFrame, 48000)
        _ = timeline.push(block(2_000_000_000))
        _ = timeline.push(block(2_010_000_000))
        XCTAssertEqual(timeline.epoch, 0)
        XCTAssertEqual(timeline.endFrame, 96480)
    }

    func testStaleTimestampCannotRewindStream() {
        var timeline = LiveAudioTimeline(sampleRate: 48000)
        _ = timeline.push(block(0))
        _ = timeline.push(block(10_000_000))
        XCTAssertTrue(timeline.push(block(5_000_000)).isEmpty)
        XCTAssertEqual(timeline.endFrame, 480)
        _ = timeline.push(block(20_000_000))
        XCTAssertEqual(timeline.endFrame, 960)
    }

    func testHighFrequencySinePreservesAmplitudeAndContinuityUnderDrift() {
        let rate = 48000.0
        let frequency = 18000.0
        let framesPerBlock = 512
        var timeline = LiveAudioTimeline(sampleRate: rate)
        var rendered: [Float] = []
        var sampleIndex = 0
        // +75 ppm drift sweeps fractional sample phases continuously across block boundaries.
        let stepNanos = Double(framesPerBlock) / rate * 1e9 * 1.000075
        for blockIndex in 0..<250 {
            var pcm = [Float](repeating: 0, count: framesPerBlock * 2)
            for i in 0..<framesPerBlock {
                let phase = 2.0 * .pi * frequency * Double(sampleIndex) / rate
                pcm[i * 2] = Float(sin(phase)) * 0.8
                pcm[i * 2 + 1] = Float(cos(phase)) * 0.8
                sampleIndex += 1
            }
            let hostTime = Int64((Double(blockIndex) * stepNanos).rounded())
            for segment in timeline.push(CapturedAudioBlock(hostTime: hostTime, samples: pcm)) {
                if case let .samples(s) = segment { rendered.append(contentsOf: s) }
            }
        }
        // Measure steady-state RMS after warmup (skip first 20 blocks).
        let skipFloats = 20 * framesPerBlock * 2
        let tailFloats = 10 * framesPerBlock * 2
        let slice = rendered[skipFloats..<(rendered.count - tailFloats)]
        var sumSquares = 0.0
        var count = 0
        var index = slice.startIndex
        while index < slice.endIndex {
            let l = Double(rendered[index])
            sumSquares += l * l
            count += 1
            index += 2
        }
        let rms = (sumSquares / Double(count)).squareRoot()
        let expectedRMS = 0.8 / 2.0.squareRoot()
        let gainDB = 20.0 * log10(rms / expectedRMS)
        // 2-point linear interpolation lost > 5 dB average (~8.3 dB worst-case) at 18 kHz;
        // windowed sinc stays flat within 0.05 dB.
        XCTAssertLessThan(abs(gainDB), 0.05, "18 kHz gain error \(gainDB) dB")
    }

    func testCallbackTimestampJitterIsFilteredSmoothly() {
        let rate = 48000.0
        let frequency = 4000.0
        let framesPerBlock = 512
        var timeline = LiveAudioTimeline(sampleRate: rate)
        var rendered: [Float] = []
        var sampleIndex = 0
        var rng: UInt64 = 0x1234_5678_9ABC_DEF0
        for blockIndex in 0..<400 {
            var pcm = [Float](repeating: 0, count: framesPerBlock * 2)
            for i in 0..<framesPerBlock {
                let v = Float(sin(2.0 * .pi * frequency * Double(sampleIndex) / rate)) * 0.5
                pcm[i * 2] = v
                pcm[i * 2 + 1] = v
                sampleIndex += 1
            }
            rng = rng &* 6364136223846793005 &+ 1442695040888963407
            let jitterNanos = blockIndex == 0 ? 0 : Int64(Int32(truncatingIfNeeded: rng >> 32) % 150_000)
            let nominal = Int64((Double(blockIndex * framesPerBlock) / rate * 1e9).rounded())
            for segment in timeline.push(CapturedAudioBlock(hostTime: max(0, nominal + jitterNanos), samples: pcm)) {
                if case let .samples(s) = segment { rendered.append(contentsOf: s) }
            }
        }
        // Check short-window instant frequency stability on steady state: adjacent zero-crossing
        // periods of 4 kHz (12 samples/period) should have negligible modulation.
        let startFloat = 100 * framesPerBlock * 2
        let endFloat = rendered.count - 20 * framesPerBlock * 2
        var crossings: [Double] = []
        var prev = Double(rendered[startFloat])
        var frameIdx = 0
        var idx = startFloat + 2
        while idx < endFloat {
            frameIdx += 1
            let cur = Double(rendered[idx])
            if prev <= 0 && cur > 0 {
                let frac = -prev / (cur - prev)
                crossings.append(Double(frameIdx - 1) + frac)
            }
            prev = cur
            idx += 2
        }
        let nominalPeriod = rate / frequency
        var maxDeviationPPM = 0.0
        for i in 10..<(crossings.count - 10) {
            // Measure over 10 cycles (~2.5 ms) to exceed floating-point zero-crossing noise.
            let period10 = (crossings[i + 10] - crossings[i]) / 10.0
            let ppm = abs(period10 - nominalPeriod) / nominalPeriod * 1e6
            maxDeviationPPM = max(maxDeviationPPM, ppm)
        }
        XCTAssertLessThan(maxDeviationPPM, 600, "Max frequency deviation under +-150us jitter: \(maxDeviationPPM) ppm")
    }
}
