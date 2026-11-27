import SwiftBebop
import Testing

@Test func generatedLiteralsPreserveValues() {
    #expect(literalTimestamp.seconds == 12_599)
    #expect(literalTimestamp.nanoseconds == 123_456_789)
    #expect(literalTimestamp.offsetMs == -12_600_000)
    #expect(literalDuration.components.seconds == -1)
    #expect(literalDuration.components.attoseconds == -25_000_000_000)
    #expect(literalBytes == [0, 1, 128, 255])
    #expect(literalUuid == BebopUUID(uuid: (0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255)))
    #expect(literalString == "left\0\r\t\nright\\\"")
    #expect(literalF16Nan.isNaN)
    #expect(literalF16Infinity == Float16.infinity)
    #expect(literalF32Infinity == -Float.infinity)
    #expect(literalBf16Nan.isNaN)
    #expect(literalBf16Infinity == BFloat16.infinity)
    #expect(literalBf16Value == BFloat16(1.5))
    #expect(literalF64NegativeZero.bitPattern == (-0.0 as Double).bitPattern)
}
