import Combine
import Foundation
import Security
import UIKit

/// One achievement, as the emulator's side hands it over (TrophyClient.mm).
struct Trophy: Codable, Identifiable, Equatable {
    var id: Int
    var points: Int
    var title: String
    var details: String
    var picture: String
    var lockedPicture: String
    var unlocked: Bool
    /// Seconds since 1970; 0 if the date isn't known.
    var when: Double
    /// 1: can be missed, 2: part of the story, 3: finishes the game
    var kind: Int
    var rarity: Double
    var progress: String
    var percent: Double

    var date: Date? { when > 0 ? Date(timeIntervalSince1970: when) : nil }
}

struct TrophyGame: Codable, Identifiable, Equatable {
    var id: Int
    var title: String
    var picture: String
    var trophies: [Trophy]
    var unlocked: Int { trophies.filter(\.unlocked).count }
    var points: Int { trophies.reduce(0) { $0 + $1.points } }
    var pointsUnlocked: Int { trophies.reduce(0) { $0 + ($1.unlocked ? $1.points : 0) } }
}

struct TrophyCount: Codable, Identifiable, Equatable {
    var id: Int
    var total: Int
    var unlocked: Int
    var title: String
    var picture: String
}

struct TrophyPlayer: Codable, Equatable {
    var name: String
    var shownName: String
    var picture: String
    var points: Int
    var casualPoints: Int
}

/// The player's achievements: the account, the list of each game, and what pops up while playing. What was
/// fetched is kept, so that it can be looked at without a connection.
final class TrophyStore: ObservableObject {
    let client = TrophyClient()

    @Published private(set) var player: TrophyPlayer?
    @Published private(set) var signingIn = false
    @Published var signInTrouble: String?
    /// Every PS2 game the player has something in, also those that aren't on this phone.
    @Published private(set) var games: [TrophyCount] = []
    /// Each disc's list, by the disc's number.
    @Published private(set) var sets: [String: TrophyGame] = [:]
    /// Discs RetroAchievements has nothing for.
    @Published private(set) var without: Set<String> = []
    /// The number of each game on the shelf.
    @Published private(set) var numbers: [UUID: String] = [:]
    @Published private(set) var busy = false
    @Published private(set) var trouble: String?

    /// What pops up over the game.
    struct Banner: Identifiable, Equatable {
        let id = UUID()
        var heading: String
        var title: String
        var text = ""
        var picture = ""
        var points = 0
        var isUnlock = false
    }
    @Published private(set) var banner: Banner?
    /// Something that counts has just got further.
    @Published private(set) var counting: Trophy?
    private var queue: [Banner] = []
    private var toldTrouble = false

    /// The disc in the console now.
    private(set) var running: String?

    private struct Kept: Codable {
        var games: [TrophyCount] = []
        var sets: [String: TrophyGame] = [:]
        var without: [String] = []
        var numbers: [String: String] = [:]
    }
    private let file: URL = {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("trophies.json")
    }()
    private static let playerKey = "trophyPlayer"

    init() {
        if let data = try? Data(contentsOf: file), let kept = try? JSONDecoder().decode(Kept.self, from: data) {
            games = kept.games; sets = kept.sets; without = Set(kept.without)
            for (id, number) in kept.numbers { if let id = UUID(uuidString: id) { numbers[id] = number } }
        }
        client.eventHandler = { [weak self] kind, json, text in self?.happened(kind, json, text) }
        if let data = UserDefaults.standard.data(forKey: Self.playerKey), let known = try? JSONDecoder().decode(TrophyPlayer.self, from: data),
           let token = Token.read(known.name) {
            player = known
            client.resume(withName: known.name, token: token) { [weak self] json, _ in
                if let json { self?.signedIn(json) }                // (without a connection: as it was; tried again when a game starts)
            }
        }
    }

    private func keep() {
        let kept = Kept(games: games, sets: sets, without: Array(without), numbers: Dictionary(uniqueKeysWithValues: numbers.map { ($0.key.uuidString, $0.value) }))
        let file = self.file
        DispatchQueue.global(qos: .utility).async { if let data = try? JSONEncoder().encode(kept) { try? data.write(to: file, options: .atomic) } }
    }

    // MARK: The account

    private struct SignIn: Codable { var token: String }

    private func signedIn(_ json: Data) {
        guard let found = try? JSONDecoder().decode(TrophyPlayer.self, from: json), let secret = try? JSONDecoder().decode(SignIn.self, from: json) else { return }
        player = found
        UserDefaults.standard.set(try? JSONEncoder().encode(found), forKey: Self.playerKey)
        Token.write(secret.token, for: found.name)
    }

    func signIn(name: String, password: String) {
        guard !signingIn else { return }
        signingIn = true
        signInTrouble = nil
        client.signIn(withName: name.trimmingCharacters(in: .whitespaces), password: password) { [weak self] json, why in
            guard let self else { return }
            signingIn = false
            if let json {
                signedIn(json)
                refresh()
                if let running { client.startDisc(running) }
            } else {
                signInTrouble = why == "no connection" ? "No connection to RetroAchievements. Try again in a moment." : why.isEmpty ? "That didn't work." : why
            }
        }
    }

    func signOut() {
        if let player { Token.write(nil, for: player.name) }
        client.signOut()
        forget()
    }

    private func forget() {
        UserDefaults.standard.removeObject(forKey: Self.playerKey)
        player = nil
        games = []; sets = [:]; without = []
        counting = nil
        keep()
    }

    // MARK: The running game

    /// A game has started; `disc` is where its file is.
    func begin(_ game: EmulatorModel.Game, disc: String) {
        toldTrouble = false
        running = nil
        starting = game.id
        number(of: game, disc: disc) { [weak self] number in
            guard let self, self.starting == game.id, !number.isEmpty else { return }
            running = number
            if player != nil { client.startDisc(number) }
        }
    }
    private var starting: UUID?

    /// It is out of the console.
    func end() {
        if running != nil, let now = current { sets[running ?? ""] = now; keep() }
        starting = nil
        running = nil
        counting = nil
        queue = []
        client.stopDisc()
    }

    /// The running game's list with everything up to now.
    private var current: TrophyGame? {
        guard let json = client.runningGame() else { return nil }
        return try? JSONDecoder().decode(TrophyGame.self, from: json)
    }

    private func happened(_ kind: String, _ json: Data?, _ text: String) {
        let trophy = json.flatMap { try? JSONDecoder().decode(Trophy.self, from: $0) }
        switch kind {
        case "ready":
            guard let running, let game = json.flatMap({ try? JSONDecoder().decode(TrophyGame.self, from: $0) }) else { return }
            sets[running] = game
            without.remove(running)
            keep()
            if !game.trophies.isEmpty { show(Banner(heading: "Achievements", title: "\(game.unlocked) of \(game.trophies.count) unlocked", picture: game.picture)) }
        case "noSet":
            if let running { without.insert(running); sets[running] = nil; keep() }
        case "unlocked":
            guard let trophy else { return }
            show(Banner(heading: "Achievement unlocked", title: trophy.title, text: trophy.details, picture: trophy.picture, points: trophy.points, isUnlock: true))
            if let running, let now = current { sets[running] = now; keep() }
        case "progress": counting = trophy
        case "progressGone": counting = nil
        case "finished": show(Banner(heading: "Every achievement unlocked", title: running.flatMap { sets[$0]?.title } ?? "", isUnlock: true))
        case "offline": show(Banner(heading: "Achievements", title: "No connection", text: "What you unlock is kept and sent later."))
        case "online": show(Banner(heading: "Achievements", title: "Everything is sent"))
        case "trouble":
            guard !toldTrouble else { return }
            toldTrouble = true
            show(Banner(heading: "Achievements", title: "They aren't counting right now", text: text == "no connection" ? "No connection to RetroAchievements. IS2 keeps trying." : text))
        case "signedOut":
            if let player { Token.write(nil, for: player.name) }
            forget()
            signInTrouble = "RetroAchievements wants you to sign in again."
            show(Banner(heading: "Achievements", title: "Sign in again", text: "In the Trophies tab."))
        default: break
        }
    }

    private func show(_ next: Banner) {
        queue.append(next)
        if banner == nil { showNext() }
    }
    private func showNext() {
        guard !queue.isEmpty else { banner = nil; return }
        let next = queue.removeFirst()
        banner = next
        DispatchQueue.main.asyncAfter(deadline: .now() + (next.isUnlock ? 5 : 3.5)) { [weak self] in
            guard let self, self.banner?.id == next.id else { return }
            banner = nil
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) { [weak self] in if self?.banner == nil { self?.showNext() } }
        }
    }

    // MARK: Lists

    /// What RetroAchievements knows a game's disc by. Worked out once: it takes reading the game's program.
    private func number(of game: EmulatorModel.Game, disc: String, then: @escaping (String) -> Void) {
        if let known = numbers[game.id] { then(known); return }
        DispatchQueue.global(qos: .userInitiated).async {
            let number = TrophyClient.numberOfDisc(atPath: disc)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                if !number.isEmpty { numbers[game.id] = number; keep() }
                then(number)
            }
        }
    }

    func list(for game: EmulatorModel.Game) -> TrophyGame? { numbers[game.id].flatMap { sets[$0] } }
    func hasNone(_ game: EmulatorModel.Game) -> Bool { numbers[game.id].map { without.contains($0) } ?? false }

    /// "12 of 40": from the game's own list, or from the player's overview.
    func count(for game: EmulatorModel.Game) -> (unlocked: Int, total: Int)? {
        guard let set = list(for: game), !set.trophies.isEmpty else { return nil }
        return (set.unlocked, set.trophies.count)
    }

    /// Fetches one game's list. `then` gets what went wrong, or nil.
    func look(at game: EmulatorModel.Game, then: @escaping (String?) -> Void) {
        guard player != nil else { then(nil); return }
        let url = numbers[game.id] == nil ? EmulatorModel.file(of: game) : nil
        if url == nil && numbers[game.id] == nil { then("Couldn't find \(game.fileName). It may have been moved or deleted."); return }
        let scoped = url?.startAccessingSecurityScopedResource() ?? false
        number(of: game, disc: url?.path(percentEncoded: false) ?? "") { [weak self] number in
            if scoped { url?.stopAccessingSecurityScopedResource() }
            guard let self else { return }
            guard !number.isEmpty else { then("This disc couldn't be read."); return }
            // The game that is running has its own, with how far everything is.
            if number == running, let now = current { sets[number] = now; keep(); then(nil); return }
            client.fetchDisc(number) { [weak self] json, why in
                guard let self else { return }
                if let json, let found = try? JSONDecoder().decode(TrophyGame.self, from: json) {
                    sets[number] = datesKept(found, from: sets[number])
                    without.remove(number)
                } else if why.isEmpty { without.insert(number); sets[number] = nil }
                keep()
                then(why.isEmpty ? nil : why)
            }
        }
    }

    /// A game that isn't on this phone.
    func look(at id: Int, then: @escaping (TrophyGame?, String?) -> Void) {
        client.fetchGame(UInt32(id)) { json, why in
            then(json.flatMap { try? JSONDecoder().decode(TrophyGame.self, from: $0) }, why.isEmpty ? nil : why)
        }
    }

    /// The site tells when something was unlocked only while playing.
    private func datesKept(_ new: TrophyGame, from old: TrophyGame?) -> TrophyGame {
        guard let old else { return new }
        var game = new
        let dates = Dictionary(old.trophies.map { ($0.id, $0.when) }, uniquingKeysWith: { a, _ in a })
        for i in game.trophies.indices where game.trophies[i].unlocked && game.trophies[i].when == 0 { game.trophies[i].when = dates[game.trophies[i].id] ?? 0 }
        return game
    }

    /// The overview, and the lists of the games on the shelf that aren't known yet, one after the other.
    func refresh(shelf: [EmulatorModel.Game] = [], everything: Bool = false) {
        guard player != nil, !busy else { return }
        busy = true
        trouble = nil
        client.fetchAll { [weak self] json, why in
            guard let self else { return }
            if let json, let found = try? JSONDecoder().decode([TrophyCount].self, from: json) {
                games = found.sorted { $0.title.localizedCaseInsensitiveCompare($1.title) == .orderedAscending }
                keep()
            }
            guard why.isEmpty else {
                busy = false
                trouble = why == "no connection" ? "No connection. This is how it was the last time." : why
                return
            }
            // One is out of date if the overview counts something else than its own list.
            let counts = Dictionary(games.map { ($0.id, $0.unlocked) }, uniquingKeysWith: { a, _ in a })
            next(shelf.filter { game in
                if everything { return true }
                guard let set = self.list(for: game) else { return !self.hasNone(game) }
                return counts[set.id, default: 0] != set.unlocked
            })
        }
    }
    private func next(_ left: [EmulatorModel.Game]) {
        guard let game = left.first, player != nil else { busy = false; return }
        look(at: game) { [weak self] _ in self?.next(Array(left.dropFirst())) }
    }
}

/// The key RetroAchievements gives the app instead of the password, in the iPhone's keychain.
private enum Token {
    private static func query(_ name: String) -> [CFString: Any] {
        [kSecClass: kSecClassGenericPassword, kSecAttrService: "RetroAchievements", kSecAttrAccount: name]
    }
    static func read(_ name: String) -> String? {
        var ask = query(name)
        ask[kSecReturnData] = true
        var found: CFTypeRef?
        guard SecItemCopyMatching(ask as CFDictionary, &found) == errSecSuccess, let data = found as? Data else { return nil }
        return String(data: data, encoding: .utf8)
    }
    static func write(_ token: String?, for name: String) {
        SecItemDelete(query(name) as CFDictionary)
        guard let token, !token.isEmpty else { return }
        var item = query(name)
        item[kSecValueData] = Data(token.utf8)
        item[kSecAttrAccessible] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        SecItemAdd(item as CFDictionary, nil)
    }
}

/// The small pictures of games and achievements. Kept in the caches folder, where iOS may clear them.
enum TrophyPictures {
    private static let memory = NSCache<NSString, UIImage>()
    private static let folder: URL = {
        let dir = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0].appendingPathComponent("trophies", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }()

    static func known(_ address: String) -> UIImage? { memory.object(forKey: address as NSString) }

    static func load(_ address: String) async -> UIImage? {
        if let hit = known(address) { return hit }
        // (Only from the site itself.)
        guard let url = URL(string: address), url.scheme == "https", let host = url.host,
              host == "retroachievements.org" || host.hasSuffix(".retroachievements.org") else { return nil }
        let name = url.path.replacingOccurrences(of: "/", with: "_")
        let file = folder.appendingPathComponent(name)
        var data = try? Data(contentsOf: file)
        if data == nil, let (got, response) = try? await URLSession.shared.data(from: url), (response as? HTTPURLResponse)?.statusCode == 200, got.count < 2_000_000 {
            data = got
            try? got.write(to: file, options: .atomic)
        }
        guard let found = data, let image = UIImage(data: found) else { return nil }
        memory.setObject(image, forKey: address as NSString)
        return image
    }
}
