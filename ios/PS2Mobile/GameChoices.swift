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

    /// How many things are different (a filter and its strength count as one).
    var count: Int {
        let set: [Bool] = [eeCycleRate != nil, autoSkip != nil, coolWhenHot != nil, smoothPicture != nil,
                           retroLook != nil, originalDiscSpeed != nil, ownPadDriver != nil]
        return set.filter { $0 }.count
    }
}

/// The same with nothing left open: how a game is played.
struct PlaySettings: Equatable {
    var eeCycleRate = 2.0
    var autoSkip = true
    var coolWhenHot = true
    var smoothPicture = true
    var retroLook = 0
    var retroAmount = 1.0
    var originalDiscSpeed = false
    var ownPadDriver = false

    /// The Settings tab's. (The names are those the switches there use.)
    static var general: PlaySettings {
        let store = UserDefaults.standard
        var s = PlaySettings()
        s.eeCycleRate = store.object(forKey: "eeCycleRate") as? Double ?? s.eeCycleRate
        s.autoSkip = store.object(forKey: "autoSkip") as? Bool ?? s.autoSkip
        s.coolWhenHot = store.object(forKey: "coolWhenHot") as? Bool ?? s.coolWhenHot
        s.smoothPicture = store.object(forKey: "smoothPicture") as? Bool ?? s.smoothPicture
        s.retroLook = store.object(forKey: RetroLook.key) as? Int ?? s.retroLook
        s.retroAmount = store.object(forKey: RetroLook.amountKey) as? Double ?? s.retroAmount
        s.originalDiscSpeed = store.object(forKey: "originalDiscSpeed") as? Bool ?? s.originalDiscSpeed
        s.ownPadDriver = store.object(forKey: "ownPadDriver") as? Bool ?? s.ownPadDriver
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
        return s
    }
}

/// A shelf the player made and named.
struct Shelf: Codable, Identifiable, Equatable {
    var id = UUID()
    var name: String
}

/// The boards of the cabinet, from the top.
enum ShelfRow: Hashable {
    case all, favorites, own(UUID)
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
