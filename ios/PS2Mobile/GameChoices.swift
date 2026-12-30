import Foundation

/// What can be set for one game alone. Whatever is nil is as in the Settings tab.
struct GameSettings: Codable, Equatable {
    var eeCycleRate: Double?
    var autoSkip: Bool?
    var coolWhenHot: Bool?
    var smoothPicture: Bool?
    var retroLook: Int?
    var retroAmount: Double?
    var originalDiscSpeed: Bool?
    var ownPadDriver: Bool?
    var saver: Int?
    var vibration: Double?
    var screenShape: Int?
    var controls: ControlSettings?

    /// How many things are different (a filter and its strength count as one).
    var count: Int {
        let set: [Bool] = [eeCycleRate != nil, autoSkip != nil, coolWhenHot != nil, smoothPicture != nil,
                           retroLook != nil, originalDiscSpeed != nil, ownPadDriver != nil,
                           saver != nil, vibration != nil, screenShape != nil, controls != nil]
        return set.filter { $0 }.count
    }
}

/// The same with nothing left open: how a game is played.
struct PlaySettings: Equatable {
    var eeCycleRate = 2.0
    var autoSkip = true
    var coolWhenHot = true
    var usePowerCarefully = true
    var smoothPicture = true
    var retroLook = 0
    var retroAmount = 1.0
    var originalDiscSpeed = false
    var ownPadDriver = false
    var saver = BatterySaver.auto.rawValue
    var vibration = 1.0
    var screenShape = 0
    var controls = ControlSettings()

    /// The Settings tab's. (The names are those the switches there use.)
    static var general: PlaySettings {
        let store = UserDefaults.standard
        var s = PlaySettings()
        s.eeCycleRate = store.object(forKey: "eeCycleRate") as? Double ?? s.eeCycleRate
        s.autoSkip = store.object(forKey: "autoSkip") as? Bool ?? s.autoSkip
        s.coolWhenHot = store.object(forKey: "coolWhenHot") as? Bool ?? s.coolWhenHot
        s.usePowerCarefully = store.object(forKey: "usePowerCarefully") as? Bool ?? s.usePowerCarefully
        s.smoothPicture = store.object(forKey: "smoothPicture") as? Bool ?? s.smoothPicture
        s.retroLook = store.object(forKey: RetroLook.key) as? Int ?? s.retroLook
        s.retroAmount = store.object(forKey: RetroLook.amountKey) as? Double ?? s.retroAmount
        s.originalDiscSpeed = store.object(forKey: "originalDiscSpeed") as? Bool ?? s.originalDiscSpeed
        s.ownPadDriver = store.object(forKey: "ownPadDriver") as? Bool ?? s.ownPadDriver
        s.saver = store.object(forKey: BatterySaver.key) as? Int ?? s.saver
        s.vibration = store.object(forKey: "vibration") as? Double ?? s.vibration
        s.screenShape = store.object(forKey: ScreenShape.key) as? Int ?? s.screenShape
        s.controls = ControlSettings.general
        return s
    }

    func with(_ own: GameSettings?) -> PlaySettings {
        guard let own else { return self }
        var s = self
        s.eeCycleRate = own.eeCycleRate ?? s.eeCycleRate
        s.autoSkip = own.autoSkip ?? s.autoSkip
        s.coolWhenHot = own.coolWhenHot ?? s.coolWhenHot
        s.smoothPicture = own.smoothPicture ?? s.smoothPicture
        s.retroLook = own.retroLook ?? s.retroLook
        s.retroAmount = own.retroAmount ?? s.retroAmount
        s.originalDiscSpeed = own.originalDiscSpeed ?? s.originalDiscSpeed
        s.ownPadDriver = own.ownPadDriver ?? s.ownPadDriver
        s.saver = own.saver ?? s.saver
        s.vibration = own.vibration ?? s.vibration
        s.screenShape = own.screenShape ?? s.screenShape
        s.controls = own.controls ?? s.controls
        return s
    }
}

/// Fewer pictures and a lighter filter, so that the battery lasts longer.
enum BatterySaver: Int, CaseIterable, Identifiable {
    case off = 0, auto = 1, always = 2
    static let key = "batterySaver"
    var id: Int { rawValue }
    var name: String { self == .off ? "Off" : self == .auto ? "In Low Power Mode" : "Always" }
    static func isOn(_ choice: Int) -> Bool { choice == always.rawValue || choice == auto.rawValue && ProcessInfo.processInfo.isLowPowerModeEnabled }
}

/// How the picture is fitted to the screen.
enum ScreenShape: Int, CaseIterable, Identifiable {
    case tv = 0, wide = 1, whole = 2
    static let key = "screenShape"
    var id: Int { rawValue }
    var name: String {
        switch self {
        case .tv: return "As on a TV (4:3)"
        case .wide: return "Widescreen (16:9)"
        case .whole: return "Whole screen"
        }
    }
    /// nil: whatever there is room for.
    var ratio: CGFloat? { self == .tv ? 4.0 / 3 : self == .wide ? 16.0 / 9 : nil }
}

/// A shelf the player made and named.
struct Shelf: Codable, Identifiable, Equatable {
    var id = UUID()
    var name: String
}

/// The boards of the cabinet, from the top.
enum ShelfRow: Hashable {
    case all, favorites, status(GameStatus), own(UUID)
}

/// How far the player is with a game, if they say so.
enum GameStatus: Int, Codable, CaseIterable, Identifiable {
    case playing = 1, later = 2, finished = 3
    var id: Int { rawValue }
    var name: String {
        switch self {
        case .playing: return "Playing now"
        case .later: return "Play later"
        case .finished: return "Finished"
        }
    }
    var symbol: String {
        switch self {
        case .playing: return "gamecontroller"
        case .later: return "bookmark"
        case .finished: return "checkmark.seal"
        }
    }
}

/// The order of the boxes.
enum ShelfSort: String, CaseIterable, Identifiable {
    case recent, name, time, added, size
    var id: String { rawValue }
    var title: String {
        switch self {
        case .recent: return "Recent"
        case .name: return "Name"
        case .time: return "Most played"
        case .added: return "Newest on the shelf"
        case .size: return "Size"
        }
    }
    func sorted(_ games: [EmulatorModel.Game]) -> [EmulatorModel.Game] {
        switch self {
        case .recent: return games.sorted { ($0.lastPlayed ?? $0.added) > ($1.lastPlayed ?? $1.added) }
        case .name: return games                        // (as the library is)
        case .time: return games.sorted { ($0.secondsPlayed ?? 0) > ($1.secondsPlayed ?? 0) }
        case .added: return games.sorted { $0.added > $1.added }
        case .size: return games.sorted { $0.size > $1.size }
        }
    }
}

/// How a disc goes in when a game is started.
enum DiscMotion: Int, CaseIterable, Identifiable {
    case first = 0, full = 1, short = 2, none = 3
    static let key = "discMotion"
    static var chosen: DiscMotion { DiscMotion(rawValue: UserDefaults.standard.integer(forKey: key)) ?? .first }
    var id: Int { rawValue }
    var name: String {
        switch self {
        case .first: return "Full the first time"
        case .full: return "Always full"
        case .short: return "Always short"
        case .none: return "Off"
        }
    }
}
