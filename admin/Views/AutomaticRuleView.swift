import SwiftUI

struct AutomaticRuleView: View {
    let state: Snapshot
    let scope: ReadScope
    let enable: (String) -> Void
    @State private var sender = ""
    @State private var selected = "like"
    @State private var reviewing = false

    private func label(_ command: String) -> String {
        switch command {
        case "like": return "/like → React with 👍"
        case "ack": return "/ack → Reply “Received.”"
        case "status": return "/status → Send “Available.”"
        default: return "Unknown rule"
        }
    }

    private var valid: Bool {
        guard let id = Int64(sender), id > 0, String(id) == sender,
              sender != state.account, id != 777000 else { return false }
        return scope.peer.hasPrefix("-") || sender == scope.peer
    }

    var body: some View {
        if state.pilotMode == "automatic" {
            if let command = state.automaticRule, let user = state.automaticSender {
                VStack(alignment: .leading, spacing: 6) {
                    Text("Automatic · Sender \(user) · \(state.automaticRemaining ?? 0)s remaining").bold()
                    Text(label(command))
                    if let source = state.automaticSource, let status = state.automaticState {
                        Text("Last trigger #\(source) · \(status)").monospacedDigit()
                    }
                    Text("Select Read only above to disable. Closing this window leaves the rule active.")
                        .font(.caption)
                }
            }
        } else {
            DisclosureGroup("Automatic response for one sender") {
                VStack(alignment: .leading) {
                    HStack {
                        TextField("Numeric sender ID", text: $sender).frame(width: 175)
                        Picker("Trigger", selection: $selected) {
                            ForEach(["like", "ack", "status"], id: \.self) { command in
                                Text(label(command)).tag(command)
                            }
                        }
                        Button("Review rule…") { reviewing = true }.disabled(!valid)
                    }
                    Text("Exact incoming text only. Up to one attempt per minute and ten per day. The worker returns to read-only after 15 minutes or a disconnect.")
                        .font(.caption).foregroundStyle(.secondary)
                }.padding(.top, 6)
            }
            .confirmationDialog("Allow automatic responses for 15 minutes?", isPresented: $reviewing, titleVisibility: .visible) {
                Button(state.pilot == "prod" ? "Enable on Telegram main network" : state.pilot == "testdc" ? "Enable on Telegram test network" : "Enable offline replay", role: .destructive) {
                    if valid { enable(selected + " " + sender) }
                }
                Button("Cancel", role: .cancel) {}
            } message: {
                Text("Account \(state.account ?? "") · Chat \(scope.peer) · Topic \(scope.topic) · Sender \(sender)\n\(label(selected))\nThe worker can act without further confirmation even after this window closes.")
            }
        }
    }
}
