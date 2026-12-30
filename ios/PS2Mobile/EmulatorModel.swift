import CoreGraphics
import Foundation
import GameController
import SwiftUI
import UIKit

final class EmulatorModel: ObservableObject {
    /// The game has drawn something since it was started.
    @Published var hasPicture = false
    /// The view the game's pictures go to.
    var display: GameDisplay { emulator.display }
    @Published var logLines: [String] = []
    @Published var status = ""
    @Published var controllerName: String?
    /// A controller has just come or gone: shown at the top for a moment.
    struct ControllerNotice: Identifiable, Equatable { let id = UUID(); let name: String; let on: Bool; let player: Int? }
    @Published private(set) var controllerNotice: ControllerNotice?
    private var attached: Set<ObjectIdentifier> = []
    private var fromMenu: PadButtons = []
    /// On-screen performance readout: game frames per second, speed vs a real PS2, MIPS.
    @Published var fps: Double = 0
    @Published var speedPercent: Double = 0
    @Published var mips: Double = 0
    @Published var breakdown: String = ""
    /// Memory cards: folder names inside Documents/memcards, and which is in each slot.
    @Published var memoryCards: [String] = []
    @Published var slotCards: [String] = ["", ""]
    /// Shown as a pop-up when a file won't open or the CPU stops.
    @Published var alertMessage: String?

    private let emulator = PS2Emulator()
    /// Achievements: the account, the lists, and what pops up.
    let trophies = TrophyStore()
    func setVuThread(_ on: Bool) { emulator.multithreadedVU = on }
    func setEeBlocks(_ on: Bool) { emulator.eeBlocks = on }
    func setVuLag(_ on: Bool) { emulator.vuLag = on }
    func setGpuRenderer(_ on: Bool) { emulator.gpuRenderer = on }
    func setGpuRaster(_ on: Bool) { emulator.gpuRaster = on }

    /// How the game in the console is played: as in the Settings tab, except for what it has of its own.
    var playSettings: PlaySettings { PlaySettings.general.with(library.first { $0.id == playing }?.settings) }
    /// Hands them on, after anything has changed. `game`: one that is about to start.
    func applySettings(for game: Game? = nil) {
        let s = game.map { PlaySettings.general.with($0.settings) } ?? playSettings
        emulator.eeCycleRate = s.eeCycleRate
        emulator.autoSkip = s.autoSkip
        emulator.coolWhenHot = s.coolWhenHot
        emulator.smallCores = s.usePowerCarefully
        emulator.saver = BatterySaver.isOn(s.saver)
        emulator.originalDiscSpeed = s.originalDiscSpeed
        emulator.ownPadDriver = s.ownPadDriver
        emulator.display.smooth = s.smoothPicture
        emulator.display.filterAmount = Float(s.retroAmount)
        emulator.display.filter = Int32(s.retroLook)
        Rumble.shared.set(strength: s.vibration)
        if controls != s.controls { controls = s.controls; pushAnalog() }
    }
    /// How a real controller's buttons and sticks count in the game that is on.
    private var controls = ControlSettings()
    /// (`game` nil: for every game.)
    func ownControls(_ game: Game?) -> ControlSettings? { game.flatMap { ownSettings($0).controls } }
    func setControls(_ new: ControlSettings?, for game: Game?) {
        if let game {
            var own = ownSettings(game)
            own.controls = new
            setOwn(own, for: game)
        } else {
            objectWillChange.send()
            ControlSettings.general = new ?? ControlSettings()
            applySettings()
        }
    }
    /// A game's own settings are being looked at.
    @Published var showingSettings: Game?
    func ownSettings(_ game: Game) -> GameSettings { library.first { $0.id == game.id }?.settings ?? GameSettings() }
    func setOwn(_ settings: GameSettings, for game: Game) {
        guard let i = library.firstIndex(where: { $0.id == game.id }) else { return }
        library[i].settings = settings.count == 0 ? nil : settings
        saveLibrary()
        applySettings()
    }
    /// From the bar over a game: for this game alone if it has its own there, otherwise for all.
    func change<T>(_ own: WritableKeyPath<GameSettings, T?>, _ key: String, to value: T) {
        if let i = library.firstIndex(where: { $0.id == playing }), var settings = library[i].settings, settings[keyPath: own] != nil {
            settings[keyPath: own] = value
            library[i].settings = settings
            saveLibrary()
        } else {
            objectWillChange.send()
            UserDefaults.standard.set(value, forKey: key)
        }
        applySettings()
    }

    private var statsTimer: Timer?
    private var pendingLog = ""

    var touchButtons: PadButtons = [] { didSet { pushButtons() } }
    private var controllerButtons: PadButtons = [] { didSet { pushButtons() } }
    /// The controllers there are, in the order they came: the first one is player 1's and works the menu.
    private var pads: [GCController] = []
    /// Two can play: with a second controller, or with one and the touch controls (then `touchFirst` says who is who).
    @Published private(set) var twoPlayers = false
    @Published private(set) var padCount = 0
    @Published private(set) var touchFirst = false
    /// On-screen sticks, -1...1 (y up). nil while not touched.
    var touchStick: CGPoint? { didSet { if touchStick != oldValue { pushAnalog() } } }
    var touchRightStick: CGPoint? { didSet { if touchRightStick != oldValue { pushAnalog() } } }
    private var controllerAnalog: UInt32 = 0x80808080 { didSet { pushAnalog() } }

    init() {
        emulator.trophies = trophies.client
        emulator.motorHandler = { port, big, small in Rumble.shared.set(port: Int(port), big: Int(big), small: small) }
        emulator.firstPictureHandler = { [weak self] in self?.hasPicture = true }
        emulator.logHandler = { [weak self] text in self?.appendLog(text) }
        emulator.stoppedHandler = { [weak self] reason in
            guard let self else { return }
            self.status = "Stopped: \(reason)"
            self.marksRunning(false)
            CrashLogAppend("[app] the game stopped: \(reason)\n")
            if reason != "Program exited." { self.alertMessage = "The game stopped:\n\(reason)"; self.alertOffersReport = true }
            else if self.playing != nil { self.alertMessage = "The game closed itself, as if going back to the console's own menu. A report shows what it was doing."; self.alertOffersReport = true }
        }

        NotificationCenter.default.addObserver(forName: .GCControllerDidConnect, object: nil, queue: .main) { [weak self] note in
            if let c = note.object as? GCController { self?.attach(c) }
        }
        NotificationCenter.default.addObserver(forName: .GCControllerDidDisconnect, object: nil, queue: .main) { [weak self] note in
            if let c = note.object as? GCController { self?.detach(c) }
        }
        // (One that is there already is told about once the menu is.)
        GCController.controllers().forEach { attach($0, tellAfter: 1.1) }

        statsTimer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
            guard let self else { return }
            guard self.emulator.isRunning else { self.trophies.client.idle(); return }
            self.fps = self.emulator.fps
            self.speedPercent = self.emulator.speedPercent
            self.mips = self.emulator.mips
            self.breakdown = self.emulator.breakdown
            self.watchPhone()
        }
        setUpMemoryCards()
        loadLibrary()
        loadShelves()
        loadLog()
        refreshKept()
        // The battery saver follows iOS' own.
        NotificationCenter.default.addObserver(forName: .NSProcessInfoPowerStateDidChange, object: nil, queue: .main) { [weak self] _ in self?.applySettings() }
        // While this is being told, iOS still lets the app use the graphics chip: the last chance to keep the game.
        NotificationCenter.default.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: nil) { [weak self] _ in
            self?.leavingApp()
        }
        // Still marked as running: the last time, the app went away in the middle of a game.
        if let game = UserDefaults.standard.string(forKey: Self.runningKey) {
            UserDefaults.standard.removeObject(forKey: Self.runningKey)
            CrashLogAppend("[app] the last run ended by itself, during \(game)\n")
            // (Once the menu is there to show it over.)
            DispatchQueue.main.asyncAfter(deadline: .now() + 1) {
                self.alertOffersReport = true
                self.alertMessage = "IS2 closed by itself while you were playing \(game). A report shows why."
            }
        }
    }

    // MARK: Problem reports

    private static let runningKey = "gameRunning"
    /// Remembers that a game is on, so that the next start can tell whether the app closed by itself.
    private func marksRunning(_ on: Bool) {
        let name = library.first { $0.id == playing }?.name ?? "a game"
        if on { UserDefaults.standard.set(name, forKey: Self.runningKey) } else { UserDefaults.standard.removeObject(forKey: Self.runningKey) }
    }
    /// The pop-up gets a button that makes a report.
    @Published var alertOffersReport = false

    struct Report: Identifiable { let id = UUID(); let file: URL }
    /// Made and ready to send: the share sheet opens.
    @Published var report: Report?
    @Published private(set) var makingReport = false

    /// One ZIP file with everything needed to find out what went wrong: the last logs, crash files, and
    /// the console's memory as it is now.
    func makeReport() {
        guard !makingReport else { return }
        makingReport = true
        // (A moment later, so that the screen can say so first: a running game is stopped for the copy.)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [self] in
            waitForStates()
            let memory = emulator.memoryImage()
            let game = library.first { $0.id == playing }?.name ?? emulator.gameID ?? "IS2"
            DispatchQueue.global(qos: .userInitiated).async {
                let file = Self.packReport(game: game, memory: memory)
                DispatchQueue.main.async {
                    self.makingReport = false
                    if let file { self.report = Report(file: file) } else { self.alertMessage = "Couldn't make the report. Is the iPhone's storage full?" }
                }
            }
        }
    }

    private static func packReport(game: String, memory: Data?) -> URL? {
        let fm = FileManager.default
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let letters = game.unicodeScalars.filter { $0.isASCII && CharacterSet.alphanumerics.contains($0) }
        let name = "Report-" + (letters.isEmpty ? "IS2" : String(String.UnicodeScalarView(letters.prefix(24))))
        let folder = fm.temporaryDirectory.appendingPathComponent(name), zip = fm.temporaryDirectory.appendingPathComponent(name + ".zip")
        try? fm.removeItem(at: folder)
        try? fm.removeItem(at: zip)
        guard (try? fm.createDirectory(at: folder, withIntermediateDirectories: true)) != nil else { return nil }
        defer { try? fm.removeItem(at: folder) }
        func newest(_ dir: String, _ prefix: String, _ count: Int) -> [URL] {
            let all = (try? fm.contentsOfDirectory(at: docs.appendingPathComponent(dir), includingPropertiesForKeys: nil)) ?? []
            return Array(all.filter { $0.lastPathComponent.hasPrefix(prefix) }.sorted { $0.lastPathComponent > $1.lastPathComponent }.prefix(count))
        }
        // (The names hold the time. This run's log and the one before it, which is the one that matters after a crash.)
        for file in newest("Logs", "session-", 2) + newest("CrashLogs", "crash-", 3) + newest("CrashLogs", "last-session", 1) {
            try? fm.copyItem(at: file, to: folder.appendingPathComponent(file.lastPathComponent))
        }
        if let memory, let packed = try? (memory as NSData).compressed(using: .zlib) {
            try? packed.write(to: folder.appendingPathComponent("memory.z"))
        }
        // What was kept when games stopped or hung by themselves in the last days (the three newest).
        func when(_ file: URL) -> Date { (try? file.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? .distantPast }
        let kept = ((try? fm.contentsOfDirectory(at: docs.appendingPathComponent("CrashLogs"), includingPropertiesForKeys: [.contentModificationDateKey])) ?? [])
            .filter { $0.lastPathComponent.hasPrefix("memory-") && when($0) > Date().addingTimeInterval(-3 * 86400) }
            .sorted { when($0) > when($1) }.prefix(3)
        for file in kept { try? fm.copyItem(at: file, to: folder.appendingPathComponent(file.lastPathComponent)) }
        var made: URL?, trouble: NSError?
        NSFileCoordinator().coordinate(readingItemAt: folder, options: .forUploading, error: &trouble) { ready in
            if (try? fm.copyItem(at: ready, to: zip)) != nil { made = zip }
        }
        return made
    }

    // MARK: Memory cards

    /// Where the cards live; shown in the Files app under On My iPhone › IS2 › memcards.
    var memoryCardFolder: URL { URL(fileURLWithPath: emulator.memoryCardFolder) }

    private func setUpMemoryCards() {
        let fm = FileManager.default
        // Cards from earlier versions lived in "slot1"/"slot2": keep them under friendly names.
        for (old, new) in [("slot1", "Memory Card 1"), ("slot2", "Memory Card 2")] {
            let from = memoryCardFolder.appendingPathComponent(old), to = memoryCardFolder.appendingPathComponent(new)
            if fm.fileExists(atPath: from.path), !fm.fileExists(atPath: to.path) { try? fm.moveItem(at: from, to: to) }
        }
        refreshMemoryCards()
        if memoryCards.isEmpty { createMemoryCard(named: "Memory Card 1") }
        let saved = UserDefaults.standard.stringArray(forKey: "slotCards") ?? ["Memory Card 1", ""]
        for slot in 0..<2 {
            let name = slot < saved.count ? saved[slot] : ""
            insert(memoryCards.contains(name) ? name : (slot == 0 ? (memoryCards.first ?? "") : ""), slot: slot)
        }
    }

    func refreshMemoryCards() {
        let items = (try? FileManager.default.contentsOfDirectory(at: memoryCardFolder, includingPropertiesForKeys: [.isDirectoryKey])) ?? []
        memoryCards = items.filter { (try? $0.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true }
            .map { $0.lastPathComponent }.sorted()
    }

    /// Puts a card into slot 0 (slot 1 on the console) or 1; "" empties the slot.
    func insert(_ card: String, slot: Int) {
        waitForStates()
        var cards = slotCards
        if !card.isEmpty, let other = cards.firstIndex(of: card), other != slot { cards[other] = ""; emulator.insertMemoryCard(nil, intoSlot: Int32(other)) }
        cards[slot] = card
        slotCards = cards
        emulator.insertMemoryCard(card.isEmpty ? nil : card, intoSlot: Int32(slot))
        UserDefaults.standard.set(cards, forKey: "slotCards")
    }

    @discardableResult func createMemoryCard(named wanted: String? = nil) -> String {
        var name = wanted ?? "Memory Card \(memoryCards.count + 1)"
        var n = memoryCards.count + 1
        while memoryCards.contains(name) { n += 1; name = "Memory Card \(n)" }
        try? FileManager.default.createDirectory(at: memoryCardFolder.appendingPathComponent(name), withIntermediateDirectories: true)
        refreshMemoryCards()
        return name
    }

    func deleteMemoryCard(_ name: String) {
        CardBackups.make(of: name, in: memoryCardFolder)          // (it can be brought back for a while)
        for slot in 0..<2 where slotCards[slot] == name { insert("", slot: slot) }
        try? FileManager.default.removeItem(at: memoryCardFolder.appendingPathComponent(name))
        refreshMemoryCards()
    }

    func renameMemoryCard(_ name: String, to newName: String) {
        let clean = newName.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: "/", with: "-")
        guard !clean.isEmpty, clean != name, !memoryCards.contains(clean) else { return }
        try? FileManager.default.moveItem(at: memoryCardFolder.appendingPathComponent(name),
                                          to: memoryCardFolder.appendingPathComponent(clean))
        CardBackups.rename(name, to: clean)
        refreshMemoryCards()
        for slot in 0..<2 where slotCards[slot] == name { insert(clean, slot: slot) }
    }

    /// What is on a card was changed from here: a game that is on sees it as taken out and put in again.
    func cardChanged(_ name: String) {
        refreshMemoryCards()
        for slot in 0..<2 where slotCards[slot] == name { insert(name, slot: slot) }
    }
    /// Puts a copy of a card back; what is on it now is kept as a copy too. Returns why it didn't work.
    func restore(_ backup: CardBackups.Backup) -> String? {
        let trouble = CardBackups.restore(backup, in: memoryCardFolder)
        cardChanged(backup.card)
        return trouble
    }

    // MARK: Game library

    /// A game disc the user imported. The ISO stays where it is in Files; the app keeps
    /// a bookmark so it can open it again later.
    struct Game: Codable, Identifiable, Equatable {
        var id = UUID()
        var title: String
        var gameID: String
        var platform: String
        var fileName: String
        var size: Int64
        var bookmark: Data
        var added = Date()
        var lastPlayed: Date?
        var secondsPlayed: Double?
        /// The app made this file itself, from a compressed one or with a patch.
        var unpacked: Bool?
        /// Files of codes (.pnach) added to this game, and the groups in each that are switched on.
        var codes: [String: [String]]?
        /// Pinned, and the player's own shelves it stands on.
        var favorite: Bool?
        var shelves: [UUID]?
        /// What is different for this game alone.
        var settings: GameSettings?
        var status: GameStatus?
        var finished: Date?
        /// Where the player was when they left ("Racing in San Diego"), if its achievements come with that.
        var place: String?

        /// The file's name without the usual tags: "Game (USA) [v1]" -> "Game".
        var name: String {
            var s = title.replacingOccurrences(of: "\\s*[\\(\\[][^\\)\\]]*[\\)\\]]", with: "", options: .regularExpression)
            s = s.replacingOccurrences(of: "_", with: " ").trimmingCharacters(in: .whitespaces)
            return s.isEmpty ? title : s
        }

        /// "2 hours ago, 3 h 20 min in total"
        var playedText: String {
            guard let lastPlayed else { return "Not played yet" }
            let when = lastPlayed.formatted(.relative(presentation: .named))
            let first = when.prefix(1).uppercased() + when.dropFirst()
            guard let seconds = secondsPlayed, seconds >= 60 else { return first }
            return "\(first), \(EmulatorModel.timeText(seconds)) in total"
        }
    }

    static func timeText(_ seconds: Double) -> String {
        let minutes = Int(seconds / 60)
        return minutes < 60 ? "\(minutes) min" : "\(minutes / 60) h \(minutes % 60) min"
    }

    /// The game the menu puts first: the last one played, or else the newest one.
    var featured: Game? {
        library.filter { $0.lastPlayed != nil }.max { ($0.lastPlayed ?? $0.added) < ($1.lastPlayed ?? $1.added) }
            ?? library.max { $0.added < $1.added }
    }
    /// What the TV can be switched through: the games played last, the latest first.
    var recent: [Game] {
        let played = library.filter { $0.lastPlayed != nil }.sorted { ($0.lastPlayed ?? $0.added) > ($1.lastPlayed ?? $1.added) }
        return played.isEmpty ? featured.map { [$0] } ?? [] : Array(played.prefix(12))
    }

    // MARK: Shelves

    @Published private(set) var shelves: [Shelf] = []
    private func loadShelves() {
        if let data = UserDefaults.standard.data(forKey: "shelves"), let list = try? JSONDecoder().decode([Shelf].self, from: data) { shelves = list }
    }
    private func saveShelves() {
        if let data = try? JSONEncoder().encode(shelves) { UserDefaults.standard.set(data, forKey: "shelves") }
    }
    /// The rows there are to walk along: those that have nothing on them are left out.
    var rows: [ShelfRow] {
        var list: [ShelfRow] = [.all]
        if library.contains(where: { $0.favorite == true }) { list.append(.favorites) }
        for status in GameStatus.allCases where library.contains(where: { $0.status == status }) { list.append(.status(status)) }
        for shelf in shelves where library.contains(where: { $0.shelves?.contains(shelf.id) == true }) { list.append(.own(shelf.id)) }
        return list
    }
    func name(of row: ShelfRow) -> String {
        switch row {
        case .all: return "Games"
        case .favorites: return "Favorites"
        case .status(let status): return status.name
        case .own(let id): return shelves.first { $0.id == id }?.name ?? "Shelf"
        }
    }
    func games(on row: ShelfRow) -> [Game] {
        switch row {
        case .all: return library
        case .favorites: return library.filter { $0.favorite == true }
        case .status(let status): return library.filter { $0.status == status }
        case .own(let id): return library.filter { $0.shelves?.contains(id) == true }
        }
    }
    func isFavorite(_ game: Game) -> Bool { library.first { $0.id == game.id }?.favorite == true }
    func setFavorite(_ game: Game, _ on: Bool) {
        guard let i = library.firstIndex(where: { $0.id == game.id }) else { return }
        library[i].favorite = on ? true : nil
        saveLibrary()
    }
    func gameStatus(of game: Game) -> GameStatus? { library.first { $0.id == game.id }?.status }
    func setStatus(_ status: GameStatus?, for game: Game) {
        guard let i = library.firstIndex(where: { $0.id == game.id }) else { return }
        library[i].status = status
        library[i].finished = status == .finished ? library[i].finished ?? Date() : nil
        saveLibrary()
    }
    func isOn(_ shelf: Shelf, _ game: Game) -> Bool { library.first { $0.id == game.id }?.shelves?.contains(shelf.id) == true }
    func put(_ game: Game, on shelf: Shelf, _ on: Bool) {
        guard let i = library.firstIndex(where: { $0.id == game.id }) else { return }
        var list = (library[i].shelves ?? []).filter { $0 != shelf.id }
        if on { list.append(shelf.id) }
        library[i].shelves = list.isEmpty ? nil : list
        saveLibrary()
    }
    /// The player is asked for a new shelf's name; the game that made them think of one goes on it.
    struct NewShelf { let game: Game? }
    @Published var namingShelf: NewShelf?
    func addShelf(_ name: String, with game: Game?) {
        let clean = String(name.trimmingCharacters(in: .whitespacesAndNewlines).prefix(24))
        guard !clean.isEmpty else { return }
        let shelf = Shelf(name: clean)
        shelves.append(shelf)
        saveShelves()
        if let game { put(game, on: shelf, true) }
    }
    @Published var editingShelves = false
    func renameShelf(_ shelf: Shelf, to name: String) {
        guard let i = shelves.firstIndex(where: { $0.id == shelf.id }) else { return }
        shelves[i].name = String(name.prefix(24))
        saveShelves()
    }
    func moveShelves(from: IndexSet, to: Int) { shelves.move(fromOffsets: from, toOffset: to); saveShelves() }
    func deleteShelves(at which: IndexSet) {
        let gone = Set(which.map { shelves[$0].id })
        shelves.removeAll { gone.contains($0.id) }
        saveShelves()
        for i in library.indices {
            guard let list = library[i].shelves else { continue }
            let left = list.filter { !gone.contains($0) }
            library[i].shelves = left.isEmpty ? nil : left
        }
        saveLibrary()
    }

    /// Goes up when a cover or a game's last picture changes, so that the menu redraws.
    @Published private(set) var artVersion = 0
    func artChanged() { artVersion += 1 }

    /// A game's case that is looked at up close: where it was on the screen (empty: nowhere) and how it was turned there.
    struct Looking: Equatable { let game: Game, from: CGRect, yaw: CGFloat }
    @Published var looking: Looking?
    func look(at game: Game, from: CGRect = .zero, yaw: CGFloat = 0) {
        guard looking == nil else { return }
        looking = Looking(game: game, from: from, yaw: yaw)
    }

    /// A picture for a cover or a disc that is being chosen, and the one that is being lined up.
    struct PictureWish: Equatable { let game: Game, disc: Bool, files: Bool }
    @Published var pictureWish: PictureWish?
    struct Fitting { let id = UUID(), game: Game, draft: ArtDraft }
    @Published var fitting: Fitting?
    @Published private(set) var readingPicture = false

    func choosePicture(for game: Game, disc: Bool, files: Bool) { pictureWish = PictureWish(game: game, disc: disc, files: files) }

    /// Finds the disc or the paper in a picture and shows how it would lie.
    func fit(_ data: Data?, for game: Game, disc: Bool) {
        readingPicture = true
        Task { @MainActor [weak self] in
            let draft = await Task.detached(priority: .userInitiated) { data.flatMap { ArtDraft(data: $0, disc: disc) } }.value
            guard let self else { return }
            self.readingPicture = false
            guard let draft else { self.alertMessage = "Couldn't read that picture."; return }
            guard !self.inGame, self.library.contains(where: { $0.id == game.id }) else { return }
            self.fitting = Fitting(game: game, draft: draft)
        }
    }

    /// Lines up again what is on the box or the disc already.
    func adjustPicture(of game: Game, disc: Bool) {
        let id = game.id
        readingPicture = true
        Task { @MainActor [weak self] in
            let draft = await Task.detached(priority: .userInitiated) { GameArt.draft(id, disc: disc) }.value
            guard let self else { return }
            self.readingPicture = false
            if let draft { self.fitting = Fitting(game: game, draft: draft) } else { self.alertMessage = "Couldn't read that picture. Choose it again." }
        }
    }

    private var playing: UUID?          // the library game that is running
    private var playingSince: Date?

    /// When what was played.
    @Published private(set) var log = PlayLog()
    /// The game whose history is being looked at.
    @Published var showingHistory: Game?
    private var sessionSeconds = 0.0
    /// What the game cost since that was last written down.
    private var cost = PlayLog.Cost()
    private var batteryBefore: Float?
    /// Once a second while a game runs. (iOS tells the battery in steps of a few percent: only what lies between two
    /// steps on battery power is counted.)
    private func watchPhone() {
        let heat = ProcessInfo.processInfo.thermalState
        cost.seconds += 1
        if speedPercent >= 97 { cost.full += 1 }
        if heat == .fair { cost.warm += 1 } else if heat == .serious || heat == .critical { cost.hot += 1 }
        let device = UIDevice.current
        if !device.isBatteryMonitoringEnabled { device.isBatteryMonitoringEnabled = true }
        guard device.batteryState == .unplugged, device.batteryLevel >= 0 else { batteryBefore = nil; return }
        cost.unplugged += 1
        if let before = batteryBefore, device.batteryLevel < before { cost.battery += Double(before - device.batteryLevel) }
        batteryBefore = device.batteryLevel
    }
    private static var logFile: URL { FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("playlog.json") }
    private func loadLog() {
        if let data = try? Data(contentsOf: Self.logFile), let kept = try? JSONDecoder().decode(PlayLog.self, from: data) { log = kept }
    }
    private func saveLog() { if let data = try? JSONEncoder().encode(log) { try? data.write(to: Self.logFile, options: .atomic) } }

    /// The pictures of a game's save states, the newest first, for the TV to go through.
    func tvPictures(of game: Game) async -> [UIImage] {
        let folder = statesFolder(game)
        return await Task.detached(priority: .utility) { () -> [UIImage] in
            let all = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
            func when(_ file: URL) -> Date { (try? file.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast }
            let newest = all.filter { $0.pathExtension == "jpg" }.map { ($0, when($0)) }.sorted { $0.1 > $1.1 }.prefix(5)
            return newest.compactMap { UIImage(contentsOfFile: $0.0.path(percentEncoded: false))?.preparingThumbnail(of: CGSize(width: 640, height: 480)) }
        }.value
    }

    /// Adds the time played and keeps the picture on screen for the menu.
    private func noteSession() {
        guard let id = playing, let i = library.firstIndex(where: { $0.id == id }) else { return }
        if let since = playingSince {
            let now = Date(), seconds = max(0, now.timeIntervalSince(since))
            library[i].secondsPlayed = (library[i].secondsPlayed ?? 0) + seconds
            library[i].lastPlayed = now
            sessionSeconds += seconds
            log.add(seconds, to: id, at: now, session: sessionSeconds)
            log.note(cost, for: id)
            cost = PlayLog.Cost()
            batteryBefore = nil
            saveLog()
            let place = trophies.client.whereInGame()
            if !place.isEmpty { library[i].place = place }
        }
        playingSince = Date()
        if let picture = emulator.snapshotJPEG() { GameArt.saveShot(picture, for: id); artChanged() }
        saveLibrary()
    }

    /// iOS may close the app while it is in the background: keep what there is.
    func wentToBackground() {
        marksRunning(false)
        noteSession()
        playingSince = nil
        offerShortcuts()
    }
    func cameBack() {
        if haltedForBackground {
            haltedForBackground = false
            if inGame, !haltedForSheet, !emulator.halted { emulator.start() }
        }
        if inGame && playing != nil && emulator.isRunning { marksRunning(true) }
        if inGame && playing != nil && playingSince == nil { playingSince = Date() }
    }

    @Published var library: [Game] = []
    /// Games added just now, until the menu has put them on the shelf.
    @Published var arrived: Set<UUID> = []
    /// True while a game is on screen; false shows the game menu.
    @Published var inGame = false { didSet { MenuPad.shared.awake = !inGame || pausing } }

    private var libraryFile: URL {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("library.json")
    }

    private func loadLibrary() {
        if let data = try? Data(contentsOf: libraryFile), let games = try? JSONDecoder().decode([Game].self, from: data) {
            library = games
        }
    }

    private func saveLibrary() {
        if let data = try? JSONEncoder().encode(library) { try? data.write(to: libraryFile, options: .atomic) }
    }

    /// A compressed game being unpacked: what the menu shows meanwhile.
    struct Unpacking: Equatable {
        var name: String
        var title = "Unpacking"
        var done: Int64 = 0
        var total: Int64 = 0
    }
    @Published var unpacking: Unpacking?
    private final class Stopper { var stopped = false }
    private var stopper: Stopper?
    func stopUnpacking() { stopper?.stopped = true }

    /// Games the app unpacked itself; in the Files app under On My iPhone › IS2 › Games.
    private var gamesFolder: URL {
        let dir = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0].appendingPathComponent("Games")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    /// Adds discs to the menu without starting them. ELF files are run straight away.
    /// ISO, BIN, CHD, CSO and ZSO files are played from where they are; ZIP, 7-Zip and GZIP
    /// files are unpacked first.
    func importFiles(_ urls: [URL]) {
        var failed: [String] = [], packed: [URL] = []
        for url in urls {
            // PS2 programs (homebrew) start right away; anything else is judged by what's in it.
            if url.pathExtension.lowercased() == "elf" {
                if urls.count == 1 { load(url: url) } else { failed.append("\(url.lastPathComponent): not a disc image") }
                continue
            }
            let scoped = url.startAccessingSecurityScopedResource()
            if !PS2Emulator.modKind(atPath: url.path(percentEncoded: false)).isEmpty {
                failed.append("\(url.lastPathComponent): this is a mod, not a game. Hold the game it's for on the shelf, choose Mods and add it there.")
                if scoped { url.stopAccessingSecurityScopedResource() }
                continue
            }
            if PS2Emulator.needsUnpacking(atPath: url.path(percentEncoded: false)) {
                packed.append(url)                      // (still accessible: unpack() ends that)
                continue
            }
            if let why = addDisc(url, unpacked: false) { failed.append(why) }
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
        finishAdding(failed)
        if !packed.isEmpty { unpack(packed) }
    }

    /// Puts one disc on the list; returns what's wrong if it can't.
    private func addDisc(_ url: URL, unpacked: Bool) -> String? {
        do {
            let info = try PS2Emulator.inspectDisc(atPath: url.path(percentEncoded: false))
            if info["platform"] == "PS1" {
                CrashLogAppend("[library] \(url.lastPathComponent) is a PS1 disc\n")
                return "\(url.lastPathComponent): this is a PlayStation 1 game. The app plays PlayStation 2 games."
            }
            let bookmark = try url.bookmarkData()
            let size = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize).map(Int64.init) ?? 0
            let gameID = info["gameID"] ?? ""
            var game = Game(title: url.deletingPathExtension().lastPathComponent, gameID: gameID,
                            platform: info["platform"] ?? "PS2", fileName: url.lastPathComponent, size: size, bookmark: bookmark)
            game.unpacked = unpacked ? true : nil
            // The same disc imported again replaces its old entry.
            if let old = library.first(where: { $0.fileName == game.fileName && $0.gameID == game.gameID }) {
                game.id = old.id; game.codes = old.codes; game.added = old.added; game.lastPlayed = old.lastPlayed; game.secondsPlayed = old.secondsPlayed
                library.removeAll { $0.id == old.id }
            }
            library.append(game)
            arrived.insert(game.id)
            CrashLogAppend("[library] imported \(game.fileName) (\(gameID))\n")
            return nil
        } catch {
            let size = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? -1
            CrashLogAppend("[library] couldn't add \(url.lastPathComponent) (\(size) bytes): \(error.localizedDescription)\n")
            return "\(url.lastPathComponent): \(error.localizedDescription)"
        }
    }

    private func finishAdding(_ failed: [String]) {
        library.sort { $0.title.localizedCaseInsensitiveCompare($1.title) == .orderedAscending }
        saveLibrary()
        findPictures(for: library.filter { arrived.contains($0.id) }, tell: false)
        guard !failed.isEmpty else { return }
        // The file picker is still closing: iOS drops an alert that comes up under it.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.7) {
            self.alertMessage = "Couldn't add:\n" + failed.joined(separator: "\n")
        }
    }

    /// Unpacks compressed games one after the other, away from the main thread.
    private func unpack(_ urls: [URL]) {
        guard unpacking == nil else {
            for url in urls { url.stopAccessingSecurityScopedResource() }
            finishAdding(["Another game is still being unpacked. Add these again when it's done."])
            return
        }
        let folder = gamesFolder.path(percentEncoded: false)
        let stop = Stopper()
        stopper = stop
        unpacking = Unpacking(name: urls[0].lastPathComponent)
        UIApplication.shared.isIdleTimerDisabled = true
        DispatchQueue.global(qos: .userInitiated).async {
            var failed: [String] = []
            for url in urls {
                let name = url.lastPathComponent
                var made: String?
                if !stop.stopped {
                    DispatchQueue.main.async { self.unpacking = Unpacking(name: name) }
                    do {
                        made = try PS2Emulator.unpackGame(atPath: url.path(percentEncoded: false), toFolder: folder) { done, total in
                            DispatchQueue.main.async { self.unpacking = Unpacking(name: name, done: Int64(done), total: Int64(total)) }
                            return !stop.stopped
                        }
                    } catch {
                        CrashLogAppend("[library] couldn't unpack \(name): \(error.localizedDescription)\n")
                        if !stop.stopped { failed.append("\(name): \(error.localizedDescription)") }
                    }
                }
                url.stopAccessingSecurityScopedResource()
                if let made {
                    let file = URL(fileURLWithPath: made)
                    DispatchQueue.main.sync {
                        if let why = self.addDisc(file, unpacked: true) {
                            failed.append(why)
                            try? FileManager.default.removeItem(at: file)       // not a game: don't leave it lying around
                        }
                    }
                }
            }
            DispatchQueue.main.async {
                self.unpacking = nil
                self.stopper = nil
                UIApplication.shared.isIdleTimerDisabled = false
                self.finishAdding(failed)
            }
        }
    }

    // MARK: Save states

    /// The whole console at one moment, kept in a file with a picture of it.
    struct SavedState: Identifiable, Equatable {
        let file: URL
        let date: Date
        let size: Int64
        var id: String { file.lastPathComponent }
        var picture: URL { file.deletingPathExtension().appendingPathExtension("jpg") }
        private var stem: String { file.deletingPathExtension().lastPathComponent }
        /// The app's own have names instead of dates.
        var note: String? { [EmulatorModel.lastMoment, EmulatorModel.beforeStartingOver, EmulatorModel.beforeLoading].contains(stem) ? stem : nil }
        /// What the player called it. (The others are named after the time they were made.)
        var called: String? { note != nil || EmulatorModel.stamp.date(from: stem) != nil ? nil : stem }
        var name: String? { note ?? called }
        /// The same whichever way the file is reached: its folder's name and its own.
        var key: String { file.deletingLastPathComponent().lastPathComponent + "/" + file.lastPathComponent }
    }

    /// The game whose save states are being looked at.
    @Published var showingStates: Game?
    @Published private(set) var states: [SavedState] = []
    /// One is being written or read.
    @Published private(set) var stateBusy = false
    @Published var stateNote: String?
    private var haltedForSheet = false
    /// The game whose achievements are being looked at.
    @Published var showingTrophies: Game?

    /// In the Files app under On My iPhone › IS2 › States, a folder for each game. (A mod often has the number
    /// of the game it was made from, so the file's name is part of it.)
    private func statesFolder(_ game: Game) -> URL {
        let stem = game.title.replacingOccurrences(of: "[/:]", with: "-", options: .regularExpression)
        return FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("States").appendingPathComponent(game.gameID.isEmpty ? stem : "\(game.gameID) \(stem)")
    }

    func refreshStates(_ game: Game) {
        let keys: [URLResourceKey] = [.contentModificationDateKey, .fileSizeKey]
        let files = (try? FileManager.default.contentsOfDirectory(at: statesFolder(game), includingPropertiesForKeys: keys)) ?? []
        states = files.filter { $0.pathExtension == "is2state" }.map { file in
            let values = try? file.resourceValues(forKeys: Set(keys))
            return SavedState(file: file, date: values?.contentModificationDate ?? .distantPast, size: Int64(values?.fileSize ?? 0))
        }.sorted { $0.date > $1.date }
    }

    // MARK: Going on another day

    fileprivate static let lastMoment = "Where I left off", beforeStartingOver = "Before starting over", beforeLoading = "Before loading"
    fileprivate static let stamp: DateFormatter = {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd HH.mm.ss"
        return f
    }()
    static let autoSaveKey = "autoSave"
    private var autoSaves: Bool { UserDefaults.standard.object(forKey: Self.autoSaveKey) as? Bool ?? true }
    /// States are written and read one after the other, away from the main thread.
    private let stateQueue = DispatchQueue(label: "ps2.states", qos: .userInitiated)
    /// Before anything else is done with the console: the last game may still be being written down.
    private func waitForStates() { stateQueue.sync {} }
    /// Games that were kept when they were left, and when that was.
    @Published private(set) var kept: [UUID: Date] = [:]
    private var haltedForBackground = false

    private func ownState(_ game: Game, _ name: String) -> URL { statesFolder(game).appendingPathComponent(name).appendingPathExtension("is2state") }

    func refreshKept() {
        var found: [UUID: Date] = [:]
        if autoSaves {
            for game in library {
                let values = try? ownState(game, Self.lastMoment).resourceValues(forKeys: [.contentModificationDateKey])
                if let date = values?.contentModificationDate { found[game.id] = date }
            }
        }
        kept = found
    }

    /// Writes down the game as it is now, over the last time. Only while it is halted. `wait`: the app is about to
    /// lose the graphics chip.
    private func keepMoment(wait: Bool) {
        guard let game = library.first(where: { $0.id == playing }), !emulator.isRunning, !emulator.halted else { return }
        guard autoSaves else { setAside(game); return }
        let file = ownState(game, Self.lastMoment), picture = emulator.snapshotJPEG(), console = emulator
        let work: () -> Void = { [weak self] in
            try? FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
            var trouble: String?
            do { try console.saveState(toPath: file.path(percentEncoded: false)) } catch { trouble = error.localizedDescription }
            if trouble == nil {
                let shot = file.deletingPathExtension().appendingPathExtension("jpg")
                if let picture { try? picture.write(to: shot, options: .atomic) } else { try? FileManager.default.removeItem(at: shot) }
            } else { CrashLogAppend("[library] not kept: \(trouble ?? "")\n") }
            DispatchQueue.main.async {
                guard let self else { return }
                // (What was kept before is older than what was played since: not to be gone back to unawares.)
                if trouble != nil { self.setAside(game) }
                // (And by now the game may have been started over already.)
                else if FileManager.default.fileExists(atPath: file.path(percentEncoded: false)) { self.kept[game.id] = Date() }
            }
        }
        if wait { stateQueue.sync(execute: work) } else { stateQueue.async(execute: work) }
    }

    /// The game was started over, or went on without being kept: the old moment only stays among the save states.
    private func setAside(_ game: Game) {
        kept[game.id] = nil
        let from = ownState(game, Self.lastMoment), to = ownState(game, Self.beforeStartingOver), files = FileManager.default
        guard files.fileExists(atPath: from.path(percentEncoded: false)) else { return }
        for ending in ["is2state", "jpg"] {
            let old = from.deletingPathExtension().appendingPathExtension(ending), new = to.deletingPathExtension().appendingPathExtension(ending)
            try? files.removeItem(at: new)
            try? files.moveItem(at: old, to: new)
        }
    }

    /// Home, another app, the lock button: the game halts and is kept, in case iOS closes the app.
    private func leavingApp() {
        guard inGame, playing != nil else { return }
        if emulator.isRunning { emulator.stop(); haltedForBackground = true }
        if let disc = waitingToNote { waitingToNote = nil; noteDisc(disc) }
        keepMoment(wait: true)
    }

    func canContinue(_ game: Game) -> Bool { paused == game.id || kept[game.id] != nil }
    /// Games that go on where they were left.
    var waiting: Set<UUID> { Set(kept.keys).union(paused.map { [$0] } ?? []) }

    /// Goes on where the game was left; from the beginning if it wasn't.
    func resume(_ game: Game) {
        if paused == game.id { continuePaused(); return }
        guard let date = kept[game.id] else { play(game); return }
        play(game, from: SavedState(file: ownState(game, Self.lastMoment), date: date, size: 0))
    }

    /// Asked for from outside: the app's icon, the Action button, Siri.
    enum Wish: Equatable { case last, game(UUID) }
    func grant(_ wish: Wish) {
        guard unpacking == nil, !makingReport else { return }
        var found: Game?
        switch wish {
        case .last: found = library.first { $0.id == playing } ?? featured
        case .game(let id): found = library.first { $0.id == id }
        }
        guard let game = found else { return }
        if inGame {
            if playing == game.id { return }
            goHome()
        }
        showingStates = nil; showingMods = nil; showingTrophies = nil; showingSettings = nil; showingHistory = nil; askingToContinue = nil
        looking = nil; fitting = nil; pictureWish = nil
        CrashLogAppend("[library] asked for from outside: \(game.name)\n")
        resume(game)
    }

    /// What holding the app's icon offers.
    private func offerShortcuts() {
        UIApplication.shared.shortcutItems = recent.prefix(4).map { game in
            let goesOn = canContinue(game)
            return UIApplicationShortcutItem(type: "game", localizedTitle: game.name, localizedSubtitle: goesOn ? "Continue" : "Play",
                                             icon: UIApplicationShortcutIcon(systemImageName: goesOn ? "play.circle" : "opticaldisc"),
                                             userInfo: ["game": game.id.uuidString as NSString])
        }
    }

    /// Is this the game in the console now, on screen or paused?
    func isCurrent(_ game: Game) -> Bool { playing == game.id && (inGame || paused == game.id) }
    var canSaveStates: Bool { inGame && playing != nil }

    /// Where a game's file is now.
    static func file(of game: Game) -> URL? {
        var stale = false
        return try? URL(resolvingBookmarkData: game.bookmark, bookmarkDataIsStale: &stale)
    }

    /// The pause screen lies over the game.
    @Published private(set) var pausing = false { didSet { MenuPad.shared.awake = !inGame || pausing } }
    var playingGame: Game? { library.first { $0.id == playing } }
    func pause() {
        guard inGame, !pausing, showingStates == nil, showingTrophies == nil, let game = haltForSheet() else { return }
        refreshStates(game)
        MenuSounds.play(.down)
        pausing = true
    }
    func unpause() {
        guard pausing else { return }
        MenuSounds.play(.up)
        pausing = false
        goOnAfterSheet()
    }

    /// From the game: it waits while the list is open.
    func openStates() { if let game = haltForSheet() { showingStates = game } }
    func openTrophies() { if let game = haltForSheet() { showingTrophies = game } }

    private func haltForSheet() -> Game? {
        guard inGame, let game = library.first(where: { $0.id == playing }) else { return nil }
        if emulator.isRunning {
            emulator.stop()
            haltedForSheet = true
        }
        if let disc = waitingToNote { waitingToNote = nil; noteDisc(disc) }
        return game
    }

    /// The list was closed.
    func closeStates() {
        if !pausing { states = [] }
        goOnAfterSheet()
    }
    func goOnAfterSheet() {
        guard haltedForSheet, !pausing else { return }
        haltedForSheet = false
        guard inGame, !emulator.halted else { return }
        emulator.start()
        marksRunning(true)
    }

    /// Saves the game as it is now, as a new state or in place of an old one.
    func saveState(_ game: Game, over old: SavedState? = nil) {
        guard !stateBusy, isCurrent(game), !emulator.isRunning else { return }
        let folder = statesFolder(game)
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let file = old?.file ?? folder.appendingPathComponent(Self.stamp.string(from: Date())).appendingPathExtension("is2state")
        let picture = emulator.snapshotJPEG()
        stateBusy = true
        stateQueue.async { [self] in
            var trouble: String?
            do { try emulator.saveState(toPath: file.path(percentEncoded: false)) } catch { trouble = error.localizedDescription }
            if trouble == nil {
                let shot = file.deletingPathExtension().appendingPathExtension("jpg")
                if let picture { try? picture.write(to: shot, options: .atomic) } else { try? FileManager.default.removeItem(at: shot) }
            }
            DispatchQueue.main.async { [self] in
                stateBusy = false
                refreshStates(game)
                if let trouble { stateNote = "Couldn't save: \(trouble)." }
            }
        }
    }

    /// Goes back to a state; the game is started first if it isn't the one in the console.
    func loadState(_ state: SavedState, of game: Game) {
        guard !stateBusy else { return }
        guard isCurrent(game), !emulator.halted else {
            showingStates = nil
            play(game, from: state)
            return
        }
        guard !emulator.isRunning else { return }
        stateBusy = true
        // What is left behind is kept too, should it have been the wrong one. (Not in place of the one that is asked for.)
        let behind = ownState(game, Self.beforeLoading), picture = state.note == Self.beforeLoading ? nil : emulator.snapshotJPEG()
        let keeps = state.note != Self.beforeLoading
        stateQueue.async { [self] in
            var trouble: String?
            if keeps {
                try? FileManager.default.createDirectory(at: behind.deletingLastPathComponent(), withIntermediateDirectories: true)
                if (try? emulator.saveState(toPath: behind.path(percentEncoded: false))) != nil {
                    let shot = behind.deletingPathExtension().appendingPathExtension("jpg")
                    if let picture { try? picture.write(to: shot, options: .atomic) } else { try? FileManager.default.removeItem(at: shot) }
                }
            }
            do { try emulator.loadState(fromPath: state.file.path(percentEncoded: false)) } catch { trouble = error.localizedDescription }
            DispatchQueue.main.async { [self] in
                stateBusy = false
                if let trouble { stateNote = "Couldn't load it: \(trouble)."; return }
                putWantedDisc()
                let fromList = showingStates != nil
                pausing = false
                showingStates = nil                             // closeStates() lets the game go on
                if paused == game.id { continuePaused() } else if !fromList { goOnAfterSheet() }
            }
        }
    }

    // Kept safe: can't be deleted or saved over until it is unlocked.
    private static let lockedKey = "lockedStates"
    func isLocked(_ state: SavedState) -> Bool { (UserDefaults.standard.stringArray(forKey: Self.lockedKey) ?? []).contains(state.key) }
    func setLocked(_ state: SavedState, _ on: Bool) {
        objectWillChange.send()
        var all = (UserDefaults.standard.stringArray(forKey: Self.lockedKey) ?? []).filter { $0 != state.key }
        if on { all.append(state.key) }
        UserDefaults.standard.set(all, forKey: Self.lockedKey)
    }

    /// Gives a state a name; an empty one gives it back the time it was made. Returns it as it is then.
    @discardableResult func rename(_ state: SavedState, to name: String, of game: Game) -> SavedState? {
        guard state.note == nil else { return nil }
        let clean = String(name.trimmingCharacters(in: .whitespacesAndNewlines).replacingOccurrences(of: "[/:\\\\]", with: "-", options: .regularExpression).prefix(48))
        var stem = clean.isEmpty || clean.hasPrefix(".") ? Self.stamp.string(from: state.date) : clean
        let folder = state.file.deletingLastPathComponent(), files = FileManager.default
        guard stem != state.file.deletingPathExtension().lastPathComponent else { return state }
        let taken = [Self.lastMoment, Self.beforeStartingOver, Self.beforeLoading]
        var n = 1
        while taken.contains(stem) || files.fileExists(atPath: folder.appendingPathComponent(stem).appendingPathExtension("is2state").path(percentEncoded: false)) {
            n += 1
            stem = (clean.isEmpty ? Self.stamp.string(from: state.date) : clean) + " \(n)"
        }
        let to = folder.appendingPathComponent(stem).appendingPathExtension("is2state")
        guard (try? files.moveItem(at: state.file, to: to)) != nil else { return nil }
        let new = SavedState(file: to, date: state.date, size: state.size)
        try? files.moveItem(at: state.picture, to: new.picture)
        // Its keepsake and its lock go with it.
        Keepsake.choose(Keepsake.of(state), for: new); Keepsake.choose(nil, for: state)
        if isLocked(state) { setLocked(new, true); setLocked(state, false) }
        refreshStates(game)
        return new
    }

    func deleteState(_ state: SavedState, of game: Game) {
        guard !isLocked(state) else { return }
        try? FileManager.default.removeItem(at: state.file)
        try? FileManager.default.removeItem(at: state.picture)
        if state.note == Self.lastMoment { kept[game.id] = nil }
        refreshStates(game)
    }

    // MARK: Mods

    /// The game whose mods are being looked at.
    @Published var showingMods: Game?

    struct CodeFile: Identifiable {
        struct Group: Identifiable { let name, about: String; var id: String { name } }
        let name: String
        let groups: [Group]
        var id: String { name }
    }

    /// In the Files app under On My iPhone › IS2 › Mods, a folder for each game.
    private func modsFolder(_ game: Game) -> URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Mods").appendingPathComponent(game.gameID.isEmpty ? game.id.uuidString : game.gameID)
    }

    func codeFiles(for game: Game) -> [CodeFile] {
        let folder = modsFolder(game)
        let names = (try? FileManager.default.contentsOfDirectory(atPath: folder.path(percentEncoded: false))) ?? []
        return names.filter { $0.lowercased().hasSuffix(".pnach") }.sorted().map { name in
            let groups = PS2Emulator.codeGroups(atPath: folder.appendingPathComponent(name).path(percentEncoded: false))
            return CodeFile(name: name, groups: groups.map { group in
                let about = [group["about"] ?? "", group["author"].map { $0.isEmpty ? "" : "By \($0)" } ?? ""].filter { !$0.isEmpty }
                return CodeFile.Group(name: group["name"] ?? "", about: about.joined(separator: "\n"))
            })
        }
    }

    func usesCodes(_ game: Game, file: String, group: String) -> Bool {
        library.first { $0.id == game.id }?.codes?[file]?.contains(group) ?? false
    }

    func setCodes(_ game: Game, file: String, group: String, on: Bool) {
        guard let i = library.firstIndex(where: { $0.id == game.id }) else { return }
        var codes = library[i].codes ?? [:]
        var groups = (codes[file] ?? []).filter { $0 != group }
        if on { groups.append(group) }
        codes[file] = groups.isEmpty ? nil : groups
        library[i].codes = codes.isEmpty ? nil : codes
        saveLibrary()
    }

    func removeCodes(_ game: Game, file: String) {
        try? FileManager.default.removeItem(at: modsFolder(game).appendingPathComponent(file))
        if let i = library.firstIndex(where: { $0.id == game.id }) { library[i].codes?[file] = nil; saveLibrary() }
    }

    /// Where a game's file is, ready to be read; stop accessing it afterwards if `scoped`.
    private func openFile(of game: Game) -> (url: URL, scoped: Bool)? {
        var stale = false
        guard let url = try? URL(resolvingBookmarkData: game.bookmark, bookmarkDataIsStale: &stale) else { return nil }
        return (url, url.startAccessingSecurityScopedResource())
    }

    /// Adds a mod to a game: codes are copied into the game's folder; a patch makes a new game out of it.
    /// Returns what there is to say about it.
    func addMod(_ url: URL, to game: Game) -> String? {
        let scoped = url.startAccessingSecurityScopedResource()
        let path = url.path(percentEncoded: false), kind = PS2Emulator.modKind(atPath: path)
        guard !kind.isEmpty else {
            if scoped { url.stopAccessingSecurityScopedResource() }
            return "\(url.lastPathComponent) isn't a mod the app knows. It can use xdelta, PPF and IPS patches, and codes in .pnach files. If it came in a ZIP or 7-Zip file, unpack that first."
        }
        if kind != "pnach" { return patch(game, with: url, scoped: scoped) }
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        let groups = PS2Emulator.codeGroups(atPath: path)
        guard !groups.isEmpty else { return "There are no codes in \(url.lastPathComponent)." }
        let folder = modsFolder(game), file = folder.appendingPathComponent(url.lastPathComponent)
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            try? FileManager.default.removeItem(at: file)
            try FileManager.default.copyItem(at: url, to: file)
        } catch { return "Couldn't add \(url.lastPathComponent): \(error.localizedDescription)" }
        CrashLogAppend("[mods] added \(url.lastPathComponent) to \(game.fileName)\n")
        // Codes outside any group have no switch in the file: adding them means using them.
        if groups.contains(where: { ($0["name"] ?? "").isEmpty }) { setCodes(game, file: url.lastPathComponent, group: "", on: true) }
        // The files are named after the program they were made for.
        let stem = url.deletingPathExtension().lastPathComponent
        if let range = stem.range(of: "(?<![0-9A-Fa-f])[0-9A-Fa-f]{8}(?![0-9A-Fa-f])", options: .regularExpression), let disc = openFile(of: game) {
            let number = PS2Emulator.programNumberOfDisc(atPath: disc.url.path(percentEncoded: false))
            if disc.scoped { disc.url.stopAccessingSecurityScopedResource() }
            if !number.isEmpty, stem[range].uppercased() != number {
                return "\(url.lastPathComponent) was made for another version of this game (yours is \(number)). It's added, but it may do nothing or make the game stop."
            }
        }
        return nil
    }

    /// Codes the player typed in become a file of codes of their own, switched on. Returns what is wrong with them.
    func addCodes(_ text: String, named name: String, to game: Game) -> String? {
        let clean = name.trimmingCharacters(in: .whitespacesAndNewlines).replacingOccurrences(of: "[/:\\\\\\[\\]]", with: "-", options: .regularExpression)
        let title = clean.isEmpty ? "My codes" : String(clean.prefix(40))
        var lines: [String] = [], raw = 0
        for (i, line) in text.components(separatedBy: .newlines).enumerated() {
            let one = line.trimmingCharacters(in: .whitespaces)
            if one.isEmpty || one.hasPrefix("//") { continue }
            if one.lowercased().hasPrefix("patch=") { lines.append(one); raw += 1; continue }
            let parts = one.split(whereSeparator: { $0 == " " || $0 == "\t" || $0 == ":" }).map(String.init)
            guard parts.count == 2, parts.allSatisfy({ $0.count == 8 && $0.allSatisfy(\.isHexDigit) }) else {
                return "Line \(i + 1) isn't a code: \(one.prefix(40))"
            }
            lines.append("patch=1,EE,\(parts[0].uppercased()),extended,\(parts[1].uppercased())")
            raw += 1
        }
        guard raw > 0 else { return "There are no codes in this text." }
        let folder = modsFolder(game), file = title + ".pnach"
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            guard !FileManager.default.fileExists(atPath: folder.appendingPathComponent(file).path(percentEncoded: false)) else { return "There are codes called \(title) already." }
            try ("[\(title)]\n" + lines.joined(separator: "\n") + "\n").write(to: folder.appendingPathComponent(file), atomically: true, encoding: .utf8)
        } catch { return "Couldn't keep them: \(error.localizedDescription)" }
        let groups = PS2Emulator.codeGroups(atPath: folder.appendingPathComponent(file).path(percentEncoded: false))
        guard !groups.isEmpty else {
            try? FileManager.default.removeItem(at: folder.appendingPathComponent(file))
            return "The app can't use any of these codes."
        }
        for group in groups { setCodes(game, file: file, group: group["name"] ?? "", on: true) }
        CrashLogAppend("[mods] \(raw) typed codes for \(game.fileName)\n")
        return nil
    }

    /// Makes a patched copy of a game, away from the main thread, and puts it on the shelf.
    /// Returns why it can't begin, if so.
    private func patch(_ game: Game, with url: URL, scoped: Bool) -> String? {
        func over() { if scoped { url.stopAccessingSecurityScopedResource() } }
        guard unpacking == nil else { over(); return "Another game is still being worked on. Add this again when it's done." }
        guard let disc = openFile(of: game) else {
            over()
            return "Couldn't find \(game.fileName). It may have been moved or deleted; import it again."
        }
        let folder = gamesFolder.path(percentEncoded: false), name = url.lastPathComponent
        let stop = Stopper()
        stopper = stop
        unpacking = Unpacking(name: name, title: "Patching")
        UIApplication.shared.isIdleTimerDisabled = true
        DispatchQueue.global(qos: .userInitiated).async {
            var made: String?, why = ""
            do {
                made = try PS2Emulator.applyPatch(atPath: url.path(percentEncoded: false), toGame: disc.url.path(percentEncoded: false), folder: folder) { done, total in
                    DispatchQueue.main.async { if self.unpacking != nil { self.unpacking = Unpacking(name: name, title: "Patching", done: Int64(done), total: Int64(total)) } }
                    return !stop.stopped
                }
            } catch { why = error.localizedDescription }
            over()
            if disc.scoped { disc.url.stopAccessingSecurityScopedResource() }
            let result = made, reason = why
            DispatchQueue.main.async {
                self.unpacking = nil
                self.stopper = nil
                UIApplication.shared.isIdleTimerDisabled = false
                CrashLogAppend("[mods] \(name) on \(game.fileName): \(result == nil ? reason : "done")\n")
                var failed: [String] = []
                if let result {
                    let file = URL(fileURLWithPath: result)
                    if let problem = self.addDisc(file, unpacked: true) { failed.append(problem); try? FileManager.default.removeItem(at: file) }
                } else if !stop.stopped { failed.append("\(name): \(reason)") }
                self.finishAdding(failed)
            }
        }
        return nil
    }

    /// Pictures being looked up: how many are done, out of how many.
    struct CoverSearch: Equatable { var done: Int, total: Int }
    @Published private(set) var coverSearch: CoverSearch?
    /// How the last search from Settings went.
    @Published private(set) var coverResult: String?
    private var coverTask: Task<Void, Never>?

    /// Looks up covers and disc labels for games that have none, at the addresses from Settings; `disc` for only one of
    /// the two. `tell` is for a search the player asked for: it says how it went.
    func findPictures(for games: [Game], disc only: Bool? = nil, replace: Bool = false, tell: Bool) {
        func has(_ game: Game, _ disc: Bool) -> Bool { GameArt.has(disc ? GameArt.discName(game.id) : GameArt.coverName(game.id)) }
        var jobs: [(game: Game, disc: Bool, address: String)] = [], problem: String?, asked = false
        for disc in [false, true] where only == nil || only == disc {
            let address = CoverFinder.address(disc: disc)
            // One of the two may be left empty.
            if address.isEmpty { continue }
            asked = true
            if let wrong = CoverFinder.problem(with: address) { problem = wrong; continue }
            jobs += games.filter { replace || !has($0, disc) }.map { (game: $0, disc: disc, address: address) }
        }
        guard !jobs.isEmpty else {
            if tell { coverResult = problem ?? (asked ? "Every game has its pictures already." : "Paste an address first.") }
            return
        }
        let before = coverTask, wanted = jobs
        if tell { coverResult = nil }
        coverTask = Task { @MainActor [weak self] in
            _ = await before?.value                                 // one search at a time
            var covers = 0, labels = 0, missing = 0, trouble: String?
            for (i, job) in wanted.enumerated() {
                guard let self, !Task.isCancelled else { break }
                self.coverSearch = CoverSearch(done: i, total: wanted.count)
                switch await CoverFinder.find(job.address, serial: job.game.gameID, title: job.game.name) {
                case .picture(let data):
                    // (The game may have been removed, or been given a picture by hand, meanwhile.)
                    guard self.library.contains(where: { $0.id == job.game.id }), replace || !has(job.game, job.disc) else { continue }
                    let id = job.game.id, disc = job.disc
                    let saved = await Task.detached(priority: .utility) { ArtDraft(data: data, disc: disc).map { GameArt.save($0, for: id) } ?? false }.value
                    guard saved else { trouble = "the site didn't send a picture"; break }
                    self.artChanged()
                    if disc { labels += 1 } else { covers += 1 }
                case .missing: missing += 1
                case .failed(let why): trouble = why
                }
                if trouble != nil { break }                         // the site or the internet is down: don't keep trying
            }
            guard let self else { return }
            let stopped = Task.isCancelled
            self.coverSearch = nil
            CrashLogAppend("[covers] \(covers) covers and \(labels) labels found, \(missing) not there\(trouble.map { ", stopped: " + $0 } ?? "")\n")
            guard tell else { return }
            var found: [String] = []
            if covers > 0 || labels == 0 { found.append(covers == 1 ? "1 cover" : "\(covers) covers") }
            if labels > 0 { found.append(labels == 1 ? "1 disc label" : "\(labels) disc labels") }
            var text = "Found " + found.joined(separator: " and ") + "."
            if missing > 0 { text += missing == 1 ? " 1 picture wasn't there." : " \(missing) pictures weren't there." }
            if stopped { text += " Stopped." } else if let trouble { text += " Stopped: \(trouble)." }
            self.coverResult = text
        }
    }
    func stopFindingCovers() { coverTask?.cancel() }

    /// Takes a game off the list. The disc file is left alone, unless it's a copy the app
    /// unpacked for itself from a compressed file.
    func remove(_ game: Game) {
        if paused == game.id { releaseDisc(); playing = nil }
        if game.unpacked == true {
            var stale = false
            if let url = try? URL(resolvingBookmarkData: game.bookmark, bookmarkDataIsStale: &stale),
               url.deletingLastPathComponent().lastPathComponent == "Games" { try? FileManager.default.removeItem(at: url) }
        }
        library.removeAll { $0.id == game.id }
        kept[game.id] = nil
        GameArt.removeAll(game.id)
        Manuals.shared.remove(game.id)
        saveLibrary()
    }

    func play(_ game: Game, from state: SavedState? = nil) {
        var stale = false
        guard let url = try? URL(resolvingBookmarkData: game.bookmark, bookmarkDataIsStale: &stale) else {
            alertMessage = "Couldn't find \(game.fileName). It may have been moved or deleted; import it again."
            CrashLogAppend("[library] \(game.fileName) isn't where it was\n")
            return
        }
        if let i = library.firstIndex(where: { $0.id == game.id }) {
            library[i].lastPlayed = Date()
            if stale, url.startAccessingSecurityScopedResource() {
                if let fresh = try? url.bookmarkData() { library[i].bookmark = fresh }
                url.stopAccessingSecurityScopedResource()
            }
            saveLibrary()
        }
        playing = nil
        playingSince = nil
        for card in slotCards where !card.isEmpty { CardBackups.make(of: card, in: memoryCardFolder) }
        let folder = modsFolder(game)
        let codes = library.first { $0.id == game.id }?.codes ?? [:]
        emulator.codes = Dictionary(uniqueKeysWithValues: codes.map { (folder.appendingPathComponent($0.key).path(percentEncoded: false), $0.value) })
        applySettings(for: library.first { $0.id == game.id })
        bootDisc(url: url, state: state)
        if inGame {
            playing = game.id; playingSince = Date(); marksRunning(true)
            sessionSeconds = 0; log.begin(game.id)
            waitingToNote = nil
            if state == nil { noteDisc(game) }
            if state == nil { setAside(game) }
            trophies.begin(game, disc: url.path(percentEncoded: false))
        }
    }

    /// The home button: back to the games, with this one kept as it is until it is continued,
    /// another one is started or iOS closes the app.
    func goHome() {
        guard inGame else { return }
        // Not from the list, or no longer running: there is nothing to continue.
        guard playing != nil, emulator.isRunning || haltedForSheet && !emulator.halted else { pausing = false; haltedForSheet = false; backToLibrary(); return }
        emulator.stop()                                            // only halts it; start() goes on from here
        haltedForSheet = false
        if let disc = waitingToNote { waitingToNote = nil; noteDisc(disc) }
        noteSession()
        playingSince = nil
        paused = playing
        pausing = false
        inGame = false
        marksRunning(false)
        keepMoment(wait: false)
        offerShortcuts()
        refreshRecordings()
        CrashLogAppend("[library] paused, back to the games\n")
    }

    /// The game waiting to be continued, and the one the player is asked about.
    @Published private(set) var paused: UUID?
    @Published var askingToContinue: Game?

    /// What the menu's play buttons do.
    func choose(_ game: Game) {
        if canContinue(game) { askingToContinue = game } else { play(game) }
    }

    func continuePaused() {
        guard paused != nil else { return }
        waitForStates()
        applySettings()
        paused = nil
        CrashLogAppend("[library] continued\n")
        emulator.start()
        inGame = true
        playingSince = Date()
        marksRunning(true)
    }

    /// Stops the game and goes back to the menu.
    func backToLibrary() {
        marksRunning(false)
        releaseDisc()
        noteSession()
        playing = nil
        playingSince = nil
        hasPicture = false
        status = ""
        inGame = false
        refreshRecordings()
    }

    private var discURL: URL?   // kept accessible while a disc is in use

    func load(url: URL) {
        if url.pathExtension.lowercased() != "elf" { bootDisc(url: url); return }
        releaseDisc()
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            let data = try Data(contentsOf: url)
            logLines.removeAll()
            hasPicture = false
            try emulator.loadELFData(data)
            emulator.start()
            inGame = true
            status = "Running \(url.lastPathComponent)"
        } catch {
            status = "Couldn't load \(url.lastPathComponent)"
            alertMessage = "Couldn't load \(url.lastPathComponent):\n\(error.localizedDescription)"
        }
    }

    func bootDisc(url: URL, state: SavedState? = nil) {
        releaseDisc()
        emulator.recordPath = newRecording(for: url)
        let scoped = url.startAccessingSecurityScopedResource()
        do {
            logLines.removeAll()
            hasPicture = false
            let path = url.path(percentEncoded: false)
            try emulator.bootDisc(atPath: path)
            if let state {
                do { try emulator.loadState(fromPath: state.file.path(percentEncoded: false)) } catch {
                    alertMessage = "Couldn't load the save state: \(error.localizedDescription). The game starts from the beginning."
                    if emulator.halted { try emulator.bootDisc(atPath: path) }
                }
            }
            if scoped { discURL = url }
            if state != nil { putWantedDisc() }
            emulator.start()
            inGame = true
            GameArt.forgetScenes()
            status = "Running \(emulator.gameID ?? url.lastPathComponent)"
        } catch {
            if scoped { url.stopAccessingSecurityScopedResource() }
            status = "Couldn't boot \(url.lastPathComponent)"
            alertMessage = "Couldn't boot \(url.lastPathComponent):\n\(error.localizedDescription)"
        }
    }

    // MARK: Changing the disc

    private static let discsKey = "discs"
    /// Which game's disc is which, by the emulator's label for it: a save state only knows that.
    private func noteDisc(_ game: Game) {
        let label = emulator.discLabel
        guard !label.isEmpty else { return }
        var all = UserDefaults.standard.dictionary(forKey: Self.discsKey) as? [String: String] ?? [:]
        guard all[label] != game.id.uuidString else { return }
        all[label] = game.id.uuidString
        UserDefaults.standard.set(all, forKey: Self.discsKey)
    }

    /// Puts another game's disc into the drive of the one that is on (and halted). Returns why that didn't work.
    @discardableResult func changeDisc(to game: Game, quietly: Bool = false) -> String? {
        guard let disc = openFile(of: game) else { return "Couldn't find \(game.fileName). It may have been moved or deleted." }
        do { try emulator.changeDisc(toPath: disc.url.path(percentEncoded: false), quietly: quietly) } catch {
            if disc.scoped { disc.url.stopAccessingSecurityScopedResource() }
            return "\(game.name) can't be put in: \(error.localizedDescription)."
        }
        discURL?.stopAccessingSecurityScopedResource()
        discURL = disc.scoped ? disc.url : nil
        if quietly { noteDisc(game) } else {
            // (The label is only there once the door has closed; it is noted when the game halts the next time.)
            waitingToNote = game
        }
        return nil
    }
    private var waitingToNote: Game?

    /// A state was made with another disc in the drive than the one that is there now.
    private func putWantedDisc() {
        let label = emulator.wantsDisc
        guard !label.isEmpty else { return }
        let all = UserDefaults.standard.dictionary(forKey: Self.discsKey) as? [String: String] ?? [:]
        if let id = all[label], let game = library.first(where: { $0.id.uuidString == id }), changeDisc(to: game, quietly: true) == nil { return }
        alertMessage = "This save was made with another disc in the drive. Hold Start and Select, or tap the screen and then the pause button, and choose Change disc."
    }

    private func releaseDisc() {
        waitForStates()
        emulator.stop()
        trophies.end()
        paused = nil
        discURL?.stopAccessingSecurityScopedResource()
        discURL = nil
    }

    // MARK: Recordings, for finding out why a game stops

    /// Packed recordings; in the Files app under On My iPhone › IS2 › Recordings.
    private var packedFolder: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0].appendingPathComponent("Recordings")
    }
    private var recordingFolder: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("Recordings")
    }
    private func files(in folder: URL) -> [URL] {
        ((try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.fileSizeKey])) ?? [])
            .sorted { $0.lastPathComponent.localizedStandardCompare($1.lastPathComponent) == .orderedAscending }
    }

    @Published private(set) var recordingBytes: Int64 = 0      // recorded and not packed yet
    @Published private(set) var packedRecordings: [URL] = []
    @Published private(set) var packing = false

    func refreshRecordings() {
        recordingBytes = files(in: recordingFolder).reduce(0) { sum, file in
            sum + Int64((try? file.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0)
        }
        packedRecordings = files(in: packedFolder).filter { $0.pathExtension == "zip" }
    }

    /// Where to record the disc that is about to start, if that is switched on. A game's
    /// new recording replaces its last one.
    private func newRecording(for disc: URL) -> String? {
        guard UserDefaults.standard.bool(forKey: "recordDiscs") else { return nil }
        let letters = disc.deletingPathExtension().lastPathComponent.unicodeScalars
            .filter { $0.isASCII && CharacterSet.alphanumerics.contains($0) }
        let name = letters.isEmpty ? "Game" : String(String.UnicodeScalarView(letters.prefix(24)))
        try? FileManager.default.createDirectory(at: recordingFolder, withIntermediateDirectories: true)
        for old in files(in: recordingFolder) where old.lastPathComponent.hasPrefix(name + ".") { try? FileManager.default.removeItem(at: old) }
        return recordingFolder.appendingPathComponent(name).path(percentEncoded: false)
    }

    /// Makes ZIP files of the recordings, each small enough to send.
    func packRecordings() {
        guard !packing else { return }
        packing = true
        let parts = files(in: recordingFolder), to = packedFolder
        let busy = inGame || paused != nil                        // a game may still be writing to them
        DispatchQueue.global(qos: .userInitiated).async {
            let fm = FileManager.default
            try? fm.createDirectory(at: to, withIntermediateDirectories: true)
            for part in parts {
                let folder = fm.temporaryDirectory.appendingPathComponent(part.lastPathComponent)      // iOS zips folders
                let zip = to.appendingPathComponent(part.lastPathComponent + ".zip")
                try? fm.removeItem(at: folder)
                try? fm.createDirectory(at: folder, withIntermediateDirectories: true)
                try? fm.copyItem(at: part, to: folder.appendingPathComponent(part.lastPathComponent))
                try? fm.removeItem(at: zip)
                var trouble: NSError?
                NSFileCoordinator().coordinate(readingItemAt: folder, options: .forUploading, error: &trouble) { made in
                    try? fm.copyItem(at: made, to: zip)
                }
                try? fm.removeItem(at: folder)
                if !busy && fm.fileExists(atPath: zip.path(percentEncoded: false)) { try? fm.removeItem(at: part) }
            }
            DispatchQueue.main.async {
                self.packing = false
                self.refreshRecordings()
            }
        }
    }

    func deleteRecordings() {
        for file in files(in: recordingFolder) + files(in: packedFolder) { try? FileManager.default.removeItem(at: file) }
        refreshRecordings()
    }

    /// This run's full session log (Documents/Logs), for the Share button.
    var sessionLogURL: URL { URL(fileURLWithPath: String(cString: CrashLogSessionPath())) }

    /// Everything useful for a bug report, as plain text.
    var reportText: String {
        ([status] + logLines).joined(separator: "\n")
    }

    func stop() { emulator.stop(); status = "Stopped" }

    private func pushButtons() { emulator.buttons = touchButtons.union(controllerButtons).rawValue }

    /// A stick (-1...1, up is positive) as the PS2 sees it: X in the low byte, Y above it, 0...255 with 0x80 at
    /// rest, Y growing downward. A PS2 stick reports its end values some way before the edge, on the diagonals too;
    /// today's sticks stop at a circle, 71% of the way on each axis. Without the difference made up for, a game
    /// that runs only on a full push (Crash) falls back to walking whenever the stick isn't pushed straight.
    private static func stick(_ x: CGFloat, _ y: CGFloat, rest: CGFloat = 0.05) -> UInt32 {
        let push = (x * x + y * y).squareRoot()
        guard push > rest else { return 0x8080 }
        let far = min(1, (push - rest) / (1 - rest))
        let scale = far / push * (1 + 0.4 * far * far)          // small moves (steering) stay as fine as they were
        func axis(_ v: CGFloat) -> UInt32 { UInt32(max(0, min(255, (v * scale + 1) * 127.5 + 0.5))) }
        return axis(x) | (axis(-y) << 8)
    }

    /// A touch stick, while held, replaces the controller's stick on that side.
    private func pushAnalog() {
        func pair(_ p: CGPoint) -> UInt32 { Self.stick(p.x, p.y) }
        var both = controllerAnalog
        if let p = touchStick { both = (both & 0x0000FFFF) | (pair(p) << 16) }
        if let p = touchRightStick { both = (both & 0xFFFF0000) | pair(CGPoint(x: controls.invertX ? -p.x : p.x, y: controls.invertY ? -p.y : p.y)) }
        emulator.analog = both
    }

    /// The button that chose the game in the menu isn't for the game: it counts there once it has been let go.
    private func moved(_ controller: GCController, _ pad: GCExtendedGamepad) {
        guard let place = pads.firstIndex(where: { $0 === controller }), place < 2 else { return }
        var now = PadButtons(gamepad: pad)
        if place == 0 {
            if inGame && !pausing { fromMenu.formIntersection(now) } else { fromMenu = now }
            now.subtract(fromMenu)
            watchForPause(now)
        }
        now = controls.apply(to: now)
        let left = pad.leftThumbstick, right = pad.rightThumbstick, rest = CGFloat(controls.deadZone)
        let a = Self.stick(CGFloat(left.xAxis.value), CGFloat(left.yAxis.value), rest: rest)
        let turn = CGPoint(x: CGFloat(right.xAxis.value) * (controls.invertX ? -1 : 1), y: CGFloat(right.yAxis.value) * (controls.invertY ? -1 : 1))
        let b = Self.stick(turn.x, turn.y, rest: rest)
        let sticks = controls.swapSticks ? a | (b << 16) : b | (a << 16)
        let port = place == 1 || touchFirst ? 1 : 0
        for (bit, value) in controls.apply(to: PadButtons.pressures(of: pad)).enumerated() { emulator.setPressure(value, ofButton: Int32(bit), port: Int32(port)) }
        if port == 0 { controllerButtons = now; controllerAnalog = sticks } else { emulator.buttons2 = now.rawValue; emulator.analog2 = sticks }
        if place == 0 { MenuPad.shared.update(pad) }           // (last: it may start a game right away)
    }

    /// Start and Select held together for a moment: the pause screen.
    private func watchForPause(_ now: PadButtons) {
        guard inGame, !pausing, now.contains([.start, .select]), UserDefaults.standard.object(forKey: Self.pauseKey) as? Bool ?? true else {
            pauseWait?.cancel(); pauseWait = nil
            return
        }
        guard pauseWait == nil else { return }
        let wait = DispatchWorkItem { [weak self] in self?.pauseWait = nil; self?.pause() }
        pauseWait = wait
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6, execute: wait)
    }
    static let pauseKey = "pauseWithButtons"
    private var pauseWait: DispatchWorkItem?

    /// Who plays with what, after a controller came or went.
    private func seat() {
        if pads.count != 1 { touchFirst = false }
        twoPlayers = pads.count > 1 || touchFirst
        padCount = pads.count
        controllerButtons = []; controllerAnalog = 0x80808080
        emulator.buttons2 = 0; emulator.analog2 = 0x80808080
        for port in 0..<2 { for bit in 0..<16 { emulator.setPressure(0, ofButton: Int32(bit), port: Int32(port)) } }
        emulator.secondPad = twoPlayers
        let first: GCController? = touchFirst ? nil : pads.first, second: GCController? = touchFirst ? pads.first : pads.count > 1 ? pads[1] : nil
        Rumble.shared.use(first, port: 0)
        Rumble.shared.use(second, port: 1)
        first?.playerIndex = .index1
        second?.playerIndex = .index2
        controllerName = pads.first.map { Self.name(of: $0) }
        if let pad = pads.first?.extendedGamepad { MenuPad.shared.learn(pad) }
    }
    /// The controllers change places. (Only one: it is player 2's now, and the touch controls are player 1's; or back.)
    func swapPlayers() {
        if pads.count > 1 { pads.swapAt(0, 1) } else if pads.count == 1 { touchFirst.toggle() }
        seat()
    }

    /// What to call it: "Backbone One", "DualSense Controller", "Xbox Controller".
    private static func name(of controller: GCController) -> String {
        let plain = ["", "controller", "gamepad", "unknown", "mfi"]
        for name in [controller.vendorName ?? "", controller.productCategory] {
            let short = name.replacingOccurrences(of: "Wireless Controller", with: "Controller").trimmingCharacters(in: .whitespacesAndNewlines)
            if !plain.contains(short.lowercased()) { return short }
        }
        return "Controller"
    }

    private func tell(_ name: String, on: Bool, player: Int? = nil, after wait: TimeInterval) {
        DispatchQueue.main.asyncAfter(deadline: .now() + wait) { [weak self] in
            guard let self else { return }
            let notice = ControllerNotice(name: name, on: on, player: player)
            self.controllerNotice = notice
            if !self.inGame { MenuSounds.play(on ? .plug : .unplug) }
            DispatchQueue.main.asyncAfter(deadline: .now() + 3.4) { if self.controllerNotice == notice { self.controllerNotice = nil } }
        }
    }

    private func detach(_ controller: GCController) {
        guard attached.remove(ObjectIdentifier(controller)) != nil else { return }
        if pads.first === controller { MenuPad.shared.unplugged() }
        pads.removeAll { $0 === controller }
        tell(Self.name(of: controller), on: false, after: 0.25)
        // Another one that is still there takes over.
        seat()
    }

    private func attach(_ controller: GCController) { attach(controller, tellAfter: 0.25) }
    /// (`tellAfter`: plugging one in often switches the sound to it as well; the chime waits for that.)
    private func attach(_ controller: GCController, tellAfter wait: TimeInterval) {
        guard let pad = controller.extendedGamepad else { return }
        guard attached.insert(ObjectIdentifier(controller)).inserted else { return }
        pads.append(controller)
        seat()
        tell(Self.name(of: controller), on: true, player: pads.count > 1 ? pads.count : nil, after: wait)
        pad.valueChangedHandler = { [weak self, weak controller] gamepad, _ in
            if let self, let controller { self.moved(controller, gamepad) }
        }
    }

    private func appendLog(_ text: String) {
        pendingLog += text
        while let nl = pendingLog.firstIndex(of: "\n") {
            logLines.append(String(pendingLog[..<nl]))
            pendingLog.removeSubrange(...nl)
        }
        if logLines.count > 300 { logLines.removeFirst(logLines.count - 300) }
    }
}
