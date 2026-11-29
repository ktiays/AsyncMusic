#if os(macOS)
import Foundation

public enum LiveAudioSegment: Sendable {
    case samples([Float])
    case silence(Int)
}

/// Polyphase Kaiser-windowed sinc interpolator (48 taps, 512 phases, unit cutoff).
/// Gives < 0.04 dB passband droop to 20 kHz, ~95 dB stopband rejection, and exact pass-through
/// on integer sample positions.
private enum LiveSincInterpolator {
    static let halfTaps = 24
    static let taps = halfTaps * 2
    static let phases = 512
    private static let beta = 8.6

    static let table: [Float] = {
        var result = [Float](repeating: 0, count: (phases + 1) * taps)
        let denom = besselI0(beta)
        var weights = [Double](repeating: 0, count: taps)
        for phase in 0...phases {
            let fraction = Double(phase) / Double(phases)
            if phase == 0 {
                result[halfTaps - 1] = 1
                continue
            }
            if phase == phases {
                result[phases * taps + halfTaps] = 1
                continue
            }
            var sum = 0.0
            for tap in 0..<taps {
                let k = tap - (halfTaps - 1)
                let x = Double(k) - fraction
                let u = x / Double(halfTaps)
                let window = u * u >= 1 ? 0 : besselI0(beta * (1 - u * u).squareRoot()) / denom
                let sinc = abs(x) < 1e-12 ? 1 : sin(.pi * x) / (.pi * x)
                let w = sinc * window
                weights[tap] = w
                sum += w
            }
            let invSum = sum != 0 ? 1 / sum : 0
            let rowOffset = phase * taps
            for tap in 0..<taps {
                result[rowOffset + tap] = Float(weights[tap] * invSum)
            }
        }
        return result
    }()

    private static func besselI0(_ x: Double) -> Double {
        var sum = 1.0
        var term = 1.0
        let quarterX2 = 0.25 * x * x
        for k in 1...30 {
            let kf = Double(k)
            term *= quarterX2 / (kf * kf)
            sum += term
            if term < sum * 1e-15 { break }
        }
        return sum
    }
}

/// Maps a capture device's sample clock onto a fixed host-clock frame grid. A critically-damped
/// PI loop tracks steady clock skew while filtering out per-callback timestamp jitter, and a
/// windowed-sinc resampler with cross-block sample history + one-block lookahead preserves full
/// high-frequency response and phase continuity across block boundaries.
public struct LiveAudioTimeline {
    public let sampleRate: Double
    public private(set) var epoch: Int64?
    public private(set) var endFrame: Int64 = 0
    private var pending: CapturedAudioBlock?
    private let silenceMargin: Int64 = 100_000_000

    private var filteredStart: Double = 0
    private var hasFilteredStart = false
    private var hostFramesPerSourceFrame: Double = 1.0
    /// Interleaved stereo tail of the preceding contiguous block(s), up to `historyCapacity` frames.
    private var history: [Float] = []

    private let historyCapacity = 32
    private let clockTimeConstant = 1.0
    private let maxRateAdjustment = 0.002

    public init(sampleRate: Double) {
        self.sampleRate = sampleRate
        _ = LiveSincInterpolator.table
    }

    public mutating func push(_ block: CapturedAudioBlock) -> [LiveAudioSegment] {
        guard block.frameCount > 0, block.samples.count.isMultiple(of: 2) else { return [] }
        if epoch == nil { epoch = block.hostTime }
        guard let previous = pending else {
            pending = block
            if !hasFilteredStart, let epoch {
                filteredStart = Double(block.hostTime - epoch) * sampleRate / 1e9
                hasFilteredStart = true
            }
            return []
        }
        guard block.hostTime > previous.hostTime else { return [] }
        pending = block
        return render(previous, until: block.hostTime, nextSamples: block.samples, flushingToSilence: false)
    }

    /// Called during a source pause as well as normal capture. Retains a short margin so a
    /// delayed callback can arrive before silence is committed to the append-only stream.
    public mutating func advanceSilence(to hostTime: Int64) -> [LiveAudioSegment] {
        guard let epoch else { return [] }
        var result: [LiveAudioSegment] = []
        if let block = pending {
            let end = block.hostTime + Int64(Double(block.frameCount) / sampleRate * 1e9)
            guard hostTime > end + silenceMargin else { return [] }
            pending = nil
            result += render(block, until: end, nextSamples: [], flushingToSilence: true)
        }
        let target = Int64((Double(hostTime - silenceMargin - epoch) * sampleRate / 1e9).rounded(.down))
        if target > endFrame {
            result.append(.silence(Int(target - endFrame)))
            endFrame = target
        }
        return result
    }

    private mutating func render(
        _ block: CapturedAudioBlock,
        until nextHost: Int64,
        nextSamples: [Float],
        flushingToSilence: Bool
    ) -> [LiveAudioSegment] {
        guard let epoch else { return [] }
        let count = block.frameCount
        let rawStart = Double(block.hostTime - epoch) * sampleRate / 1e9
        let measuredNext = Double(nextHost - epoch) * sampleRate / 1e9
        let rawInterval = measuredNext - rawStart
        let start = hasFilteredStart ? filteredStart : rawStart

        // A missing callback is a gap, not a reason to stretch the preceding audio.
        let gap = flushingToSilence || rawInterval > Double(count) + sampleRate * 0.05
        let audioEnd: Double
        if gap {
            audioEnd = start + Double(count) * hostFramesPerSourceFrame
        } else {
            let predictedNext = start + Double(count) * hostFramesPerSourceFrame
            let error = measuredNext - predictedNext
            if abs(error) > sampleRate * 0.05 {
                audioEnd = max(start + 1, measuredNext)
            } else {
                let dt = Double(count) / sampleRate
                let eta = min(dt / clockTimeConstant, 0.5)
                let expNegEta = exp(-eta)
                let alpha = 1 - expNegEta * expNegEta
                let beta = (1 - expNegEta) * (1 - expNegEta)
                let maxDelta = maxRateAdjustment * Double(count)
                let correction = min(max(alpha * error, -maxDelta), maxDelta)
                audioEnd = predictedNext + correction
                let nextInvRate = hostFramesPerSourceFrame + (beta * error) / Double(count)
                hostFramesPerSourceFrame = min(max(nextInvRate, 1 - maxRateAdjustment), 1 + maxRateAdjustment)
            }
        }

        var result: [LiveAudioSegment] = []
        let first = Int64(start.rounded())
        if first > endFrame {
            result.append(.silence(Int(first - endFrame)))
            endFrame = first
        }
        let last = Int64(audioEnd.rounded())
        if last > endFrame {
            let outputCount = Int(last - endFrame)
            let interval = audioEnd - start
            let scale = Double(count) / max(interval, 1)
            let output = resampleBlock(
                current: block.samples,
                count: count,
                nextSamples: gap ? [] : nextSamples,
                startFrameOffset: Double(endFrame) - start,
                scale: scale,
                outputCount: outputCount
            )
            result.append(.samples(output))
            endFrame = last
        }

        if flushingToSilence {
            history.removeAll(keepingCapacity: true)
            hasFilteredStart = false
        } else if gap {
            let nextFrame = Int64(measuredNext.rounded())
            if nextFrame > endFrame {
                result.append(.silence(Int(nextFrame - endFrame)))
                endFrame = nextFrame
            }
            history.removeAll(keepingCapacity: true)
            filteredStart = measuredNext
            hasFilteredStart = true
        } else {
            appendHistory(block.samples)
            filteredStart = audioEnd
            hasFilteredStart = true
        }
        return result
    }

    private mutating func appendHistory(_ samples: [Float]) {
        let maxFloats = historyCapacity * 2
        if samples.count >= maxFloats {
            history.replaceSubrange(0..<history.count, with: samples.suffix(maxFloats))
        } else {
            let overflow = history.count + samples.count - maxFloats
            if overflow > 0 {
                history.removeFirst(overflow)
            }
            history.append(contentsOf: samples)
        }
    }

    private func resampleBlock(
        current: [Float],
        count: Int,
        nextSamples: [Float],
        startFrameOffset: Double,
        scale: Double,
        outputCount: Int
    ) -> [Float] {
        var output = [Float](repeating: 0, count: outputCount * 2)
        let halfTaps = LiveSincInterpolator.halfTaps
        let taps = LiveSincInterpolator.taps
        let phases = LiveSincInterpolator.phases
        let historyFrames = history.count / 2
        let nextFrames = nextSamples.count / 2

        current.withUnsafeBufferPointer { curBuf in
            history.withUnsafeBufferPointer { histBuf in
                nextSamples.withUnsafeBufferPointer { nextBuf in
                    LiveSincInterpolator.table.withUnsafeBufferPointer { tableBuf in
                        output.withUnsafeMutableBufferPointer { outBuf in
                            let cur = curBuf.baseAddress!
                            let tbl = tableBuf.baseAddress!
                            let out = outBuf.baseAddress!

                            @inline(__always)
                            func readSample(_ index: Int, _ left: inout Float, _ right: inout Float) {
                                if index >= 0 && index < count {
                                    left = cur[index * 2]
                                    right = cur[index * 2 + 1]
                                } else if index < 0 {
                                    let h = historyFrames + index
                                    if h >= 0, let hb = histBuf.baseAddress {
                                        left = hb[h * 2]
                                        right = hb[h * 2 + 1]
                                    } else {
                                        left = 0
                                        right = 0
                                    }
                                } else {
                                    let n = index - count
                                    if n < nextFrames, let nb = nextBuf.baseAddress {
                                        left = nb[n * 2]
                                        right = nb[n * 2 + 1]
                                    } else {
                                        left = 0
                                        right = 0
                                    }
                                }
                            }

                            for frame in 0..<outputCount {
                                let position = (startFrameOffset + Double(frame)) * scale
                                let baseFloor = floor(position)
                                let base = Int(baseFloor)
                                let fraction = position - baseFloor

                                if fraction == 0 {
                                    var l: Float = 0
                                    var r: Float = 0
                                    readSample(base, &l, &r)
                                    out[frame * 2] = l
                                    out[frame * 2 + 1] = r
                                    continue
                                }

                                let phaseScaled = fraction * Double(phases)
                                let phase = min(Int(phaseScaled), phases - 1)
                                let alpha = Float(phaseScaled - Double(phase))
                                let oneMinusAlpha = 1 - alpha
                                let row0 = tbl + phase * taps
                                let row1 = row0 + taps
                                let firstIndex = base - (halfTaps - 1)

                                var accL: Float = 0
                                var accR: Float = 0
                                if firstIndex >= 0 && firstIndex + taps <= count {
                                    var samplePtr = cur + firstIndex * 2
                                    for tap in 0..<taps {
                                        let w = row0[tap] * oneMinusAlpha + row1[tap] * alpha
                                        accL += samplePtr[0] * w
                                        accR += samplePtr[1] * w
                                        samplePtr += 2
                                    }
                                } else {
                                    for tap in 0..<taps {
                                        let w = row0[tap] * oneMinusAlpha + row1[tap] * alpha
                                        var l: Float = 0
                                        var r: Float = 0
                                        readSample(firstIndex + tap, &l, &r)
                                        accL += l * w
                                        accR += r * w
                                    }
                                }
                                out[frame * 2] = accL
                                out[frame * 2 + 1] = accR
                            }
                        }
                    }
                }
            }
        }
        return output
    }
}
#endif
