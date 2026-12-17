import Foundation
@main struct Enroll {
    static func main() {
        umask(0o077)
        guard CommandLine.arguments.count == 2 else { exit(2) }
        do { print(try PersistentOwner.enroll(CommandLine.arguments[1])) }
        catch { FileHandle.standardError.write(Data("Unable to enroll a new owner key.\n".utf8)); exit(1) }
    }
}
