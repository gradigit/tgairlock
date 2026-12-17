import SwiftUI

@main struct RenderReview {
    @MainActor static func main() throws {
        let output = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
        for (mode, scheme) in [("light", ColorScheme.light), ("dark", .dark)] {
            // A compact parent must not force either the warning or the value
            // onto a single line. Compare with the same view without that limit.
            let sample = ReviewTextView(text: "Ref\u{200B}" + String(repeating: "1", count: 90))
                .environment(\.colorScheme, scheme)
            let full = ImageRenderer(content: sample.frame(width: 180))
            let compact = ImageRenderer(content: sample.lineLimit(1).frame(width: 180))
            let wide = ImageRenderer(content: sample.frame(width: 900))
            guard let normal = full.cgImage, let limited = compact.cgImage,
                  let single = wide.cgImage, normal.height == limited.height,
                  normal.height > single.height else {
                print("Review warning or text failed the wrapping check in", mode)
                exit(1)
            }
            let panel = VStack(alignment: .leading, spacing: 12) {
                Text("Original message").font(.caption)
                ReviewTextView(text: "거래소 보고서 · BTC 👍\nConfirm the balance before 17:00.")
                    .foregroundStyle(.secondary)
                Divider()
                Text("Your reply").font(.headline)
                ReviewTextView(text: "Review QA\u{202E}txt.exe · \\u{202E}\nReference 12\u{200B}34")
                Divider()
                Label { ReviewTextView(text: "December\u{00A0}summary.pdf") }
                    icon: { Image(systemName: "paperclip") }
                    .font(.headline)
                Divider()
                ReviewTextView(text: String(repeating: "0123456789", count: 9) + "END")
            }
            .padding(16)
            .frame(width: 340, alignment: .leading)
            .background(scheme == .dark ? Color.black : .white)
            .environment(\.colorScheme, scheme)
            let renderer = ImageRenderer(content: panel)
            guard let image = renderer.cgImage,
                  let png = NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])
            else { throw CocoaError(.fileWriteUnknown) }
            try png.write(to: output.appendingPathComponent("review-\(mode).png"))
            print("Review", mode, image.width, image.height)
        }
    }
}
