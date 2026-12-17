import SwiftUI

@MainActor final class Delegate: NSObject, NSApplicationDelegate {
    let store = ReviewStore()
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
    func applicationWillTerminate(_ notification: Notification) {
        let done = DispatchSemaphore(value: 0)
        let channel = store.channel
        Task.detached {
            await channel.close()
            done.signal()
        }
        _ = done.wait(timeout: .now() + 4)
    }
}
@main struct ReviewApp: App {
    @NSApplicationDelegateAdaptor(Delegate.self) var delegate
    var body: some Scene {
        Window("tgairlock Control Panel", id: "review") {
            ContentView(store: delegate.store)
        }
    }
}
