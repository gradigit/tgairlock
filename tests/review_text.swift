import Foundation

@main struct ReviewTextChecks {
    static func main() {
        let plain = "거래소 보고서\nBTC 👍 \\u{202E}"
        let unchanged = ReviewText(plain)
        precondition(!unchanged.escaped && unchanged.visible.utf8.elementsEqual(plain.utf8))
        let mixed = ReviewText("A\u{202E}txt.exe\u{200B}\\u{202E}")
        precondition(mixed.escaped && mixed.visible == #"A\u{202E}txt.exe\u{200B}\\u{202E}"#)
        for point: UInt32 in [0, 9, 13, 0x85, 0xA0, 0x34F, 0x61C, 0x200D, 0x2028, 0x2029,
                              0x2066, 0xFE0F, 0xFEFF, 0xE0061] {
            let review = ReviewText(String(Unicode.Scalar(point)!))
            precondition(review.escaped && review.visible == String(format: "\\u{%04X}", point))
        }
        let long = String(repeating: "a", count: 4095) + "\t"
        precondition(ReviewText(long).visible.hasSuffix(#"\u{0009}"#))
        print("Owner display verified Unicode escapes, literal backslashes, Korean text and long input")
    }
}
