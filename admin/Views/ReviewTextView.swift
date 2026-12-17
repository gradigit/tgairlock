import SwiftUI

struct ReviewTextView: View {
    let text: String

    var body: some View {
        let review = ReviewText(text)
        VStack(alignment: .leading, spacing: 4) {
            if review.escaped {
                HStack(alignment: .firstTextBaseline, spacing: 6) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundStyle(.orange)
                    Text("Hidden characters escaped. Backslashes doubled.")
                        .font(.callout.bold())
                        .foregroundStyle(.primary)
                        .lineLimit(nil)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            Text(verbatim: review.visible)
                .lineLimit(nil).fixedSize(horizontal: false, vertical: true)
                .textSelection(.enabled)
        }
    }
}
