import SwiftUI

@main
struct PS2MobileApp: App {
    init() { CrashLogInstall() }   // crash and session logs go to Documents/CrashLogs
    var body: some Scene {
        WindowGroup { ContentView() }
    }
}
