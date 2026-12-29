import AppIntents
import SwiftUI
import UIKit

@main
struct PS2MobileApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    init() { CrashLogInstall() }   // crash and session logs go to Documents/CrashLogs
    var body: some Scene {
        WindowGroup { ContentView() }
    }
}

/// A game asked for from outside the app, until the menu is there to start it.
final class Wishes: ObservableObject {
    static let shared = Wishes()
    @Published var next: EmulatorModel.Wish?

    fileprivate func take(_ item: UIApplicationShortcutItem) {
        if let text = item.userInfo?["game"] as? String, let id = UUID(uuidString: text) { next = .game(id) } else { next = .last }
    }
}

/// The app's icon was held down and a game chosen: iOS tells the scene.
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication, didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        if let item = options?[.shortcutItem] as? UIApplicationShortcutItem { Wishes.shared.take(item) }
        return true
    }
    func application(_ application: UIApplication, performActionFor item: UIApplicationShortcutItem, completionHandler: @escaping (Bool) -> Void) {
        Wishes.shared.take(item)
        completionHandler(true)
    }
    func application(_ application: UIApplication, configurationForConnecting session: UISceneSession, options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        if let item = options.shortcutItem { Wishes.shared.take(item) }
        let made = UISceneConfiguration(name: nil, sessionRole: session.role)
        made.delegateClass = SceneDelegate.self
        return made
    }
}
final class SceneDelegate: NSObject, UIWindowSceneDelegate {
    func windowScene(_ windowScene: UIWindowScene, performActionFor item: UIApplicationShortcutItem, completionHandler: @escaping (Bool) -> Void) {
        Wishes.shared.take(item)
        completionHandler(true)
    }
}

/// For the Action button, Siri and the Shortcuts app.
struct ContinueLastGame: AppIntent {
    static var title: LocalizedStringResource = "Continue last game"
    static var description = IntentDescription("Opens IS2 and goes on with the game you played last.")
    static var openAppWhenRun = true
    @MainActor func perform() async throws -> some IntentResult {
        Wishes.shared.next = .last
        return .result()
    }
}
struct GameShortcuts: AppShortcutsProvider {
    static var appShortcuts: [AppShortcut] {
        AppShortcut(intent: ContinueLastGame(), phrases: ["Continue my game in \(.applicationName)", "Continue \(.applicationName)"],
                    shortTitle: "Continue last game", systemImageName: "gamecontroller.fill")
    }
}
