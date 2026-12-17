import Foundation

/// Display only. Signatures always bind the original proposal.
struct ReviewText {
    let visible: String
    let escaped: Bool

    init(_ text: String) {
        var output = ""
        var changed = false
        for scalar in text.unicodeScalars {
            let properties = scalar.properties
            if scalar == "\n" {
                output.append("\n")
            } else if properties.isDefaultIgnorableCodePoint ||
                        properties.generalCategory == .format ||
                        properties.generalCategory == .control ||
                        (properties.isWhitespace && scalar != " ") {
                output += String(format: "\\u{%04X}", scalar.value)
                changed = true
            } else if scalar == "\\" {
                output += "\\\\"
            } else {
                output.unicodeScalars.append(scalar)
            }
        }
        visible = changed ? output : text
        escaped = changed
    }
}
