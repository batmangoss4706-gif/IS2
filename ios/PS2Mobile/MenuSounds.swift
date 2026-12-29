import AVFoundation

/// The menu's soft sounds (Menu*.wav, made by tools/sounds/make.py). They mix with whatever else plays
/// and keep quiet when the phone is switched to silent.
final class MenuSounds {
    enum Sound: String, CaseIterable {
        case move = "MenuMove", end = "MenuEnd", tab = "MenuTab", down = "MenuDown", up = "MenuUp", pull = "MenuPull"
        case channel = "MenuChannel", sad = "MenuSad"
        case put = "MenuPut", page = "MenuPage", turn = "MenuTurn", start = "MenuStart", disc = "MenuDisc", plug = "MenuPlug", unplug = "MenuUnplug"
    }
    static let key = "menuSounds", volumeKey = "menuVolume"
    private static var volume: Float { Float(UserDefaults.standard.object(forKey: volumeKey) as? Double ?? 1) }
    static var on: Bool { UserDefaults.standard.object(forKey: key) as? Bool ?? true }

    private static let shared = MenuSounds()
    private let queue = DispatchQueue(label: "ps2.menusounds", qos: .userInteractive)
    /// Several of each, so that a quick row of them can overlap.
    private var players: [Sound: [AVAudioPlayer]] = [:]
    private var turn = 0
    private var lastMove = Date.distantPast

    static func play(_ sound: Sound) {
        guard on else { return }
        shared.queue.async { shared.start(sound) }
    }
    /// Loads them ahead of the first one that is needed.
    static func getReady() {
        guard on else { return }
        shared.queue.async { shared.load() }
    }

    private func load() {
        guard players.isEmpty else { return }
        // (Once a game has run the session is the game's, and stays that way.)
        let session = AVAudioSession.sharedInstance()
        if session.category != .playback { try? session.setCategory(.ambient) }
        for sound in Sound.allCases {
            guard let url = Bundle.main.url(forResource: sound.rawValue, withExtension: "wav") else { continue }
            let made = (0..<(sound == .move ? 4 : 2)).compactMap { _ in try? AVAudioPlayer(contentsOf: url) }
            made.forEach { $0.prepareToPlay() }
            players[sound] = made
        }
    }

    private func start(_ sound: Sound) {
        load()
        if sound == .move {
            // Held down, the row goes by faster than ticks can be told apart.
            guard Date().timeIntervalSince(lastMove) > 0.045 else { return }
            lastMove = Date()
        }
        guard let all = players[sound], !all.isEmpty else { return }
        let player = all.first { !$0.isPlaying } ?? all[turn % all.count]
        turn += 1
        player.currentTime = 0
        player.volume = Self.volume
        player.play()
    }
}
