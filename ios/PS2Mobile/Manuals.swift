import SwiftUI
import UIKit
import UniformTypeIdentifiers

/// The booklets in the cases: PDF files the player adds, or gets from a page whose address they typed into Settings.
/// The app comes without either. They are in Application Support/manuals, named after the game's id.
final class Manuals: ObservableObject {
    static let shared = Manuals()
    static let key = "manualAddress"

    /// Goes up when a manual comes or goes.
    @Published private(set) var version = 0
    /// What is being fetched, and how much of it is there (nil: not known).
    struct Job: Equatable { let game: UUID; var text: String; var part: Double? }
    @Published private(set) var job: Job?
    /// Nothing on the page is surely this game's: the closest ones, to choose from.
    struct Found: Identifiable { let title: String, url: URL; var id: URL { url } }
    struct Choices { let game: EmulatorModel.Game, list: [Found] }
    @Published var choices: Choices?
    /// What went wrong, for an alert.
    @Published var trouble: String?
    /// An open case without a manual: whether to add one.
    @Published var asking = false
    /// The game a PDF is to be chosen for from Files.
    @Published var wish: EmulatorModel.Game?

    private var search: Task<Void, Never>?
    private var download: URLSessionDownloadTask?
    private var watching: NSKeyValueObservation?
    private lazy var session: URLSession = {
        let settings = URLSessionConfiguration.ephemeral
        settings.timeoutIntervalForRequest = 30
        settings.timeoutIntervalForResource = 1800
        settings.httpShouldSetCookies = false
        return URLSession(configuration: settings)
    }()

    // MARK: Files

    private static let folder: URL = {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        var dir = base.appendingPathComponent("manuals", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        // They can be fetched again: no need to fill up a backup.
        var values = URLResourceValues()
        values.isExcludedFromBackup = true
        try? dir.setResourceValues(values)
        return dir
    }()
    static func file(_ id: UUID) -> URL { folder.appendingPathComponent("\(id.uuidString).pdf") }
    private static func coverFile(_ id: UUID) -> URL { folder.appendingPathComponent("\(id.uuidString).jpg") }
    private static let covers = NSCache<NSUUID, UIImage>()
    /// Games that have none, so that the disk isn't asked again and again.
    private static let none = NSCache<NSUUID, NSNumber>()

    /// Its front page, for the case; nil: there is no manual.
    static func cover(_ id: UUID) -> UIImage? {
        let key = id as NSUUID
        if let hit = covers.object(forKey: key) { return hit }
        if none.object(forKey: key) != nil { return nil }
        guard let image = UIImage(contentsOfFile: coverFile(id).path) else { none.setObject(1, forKey: key); return nil }
        let made = image.preparingForDisplay() ?? image
        covers.setObject(made, forKey: key)
        return made
    }
    static func has(_ id: UUID) -> Bool { cover(id) != nil }

    private static func forget(_ id: UUID) { covers.removeObject(forKey: id as NSUUID); none.removeObject(forKey: id as NSUUID) }

    func remove(_ id: UUID) {
        try? FileManager.default.removeItem(at: Self.file(id))
        try? FileManager.default.removeItem(at: Self.coverFile(id))
        Self.forget(id)
        version += 1
    }

    /// Puts a PDF into a game's case. False: it can't be read. Slow: not on the main thread.
    private static func keep(_ file: URL, for id: UUID) -> Bool {
        let fm = FileManager.default, new = folder.appendingPathComponent("\(id.uuidString)-new.pdf")
        try? fm.removeItem(at: new)
        guard (try? fm.copyItem(at: file, to: new)) != nil else { return false }
        defer { try? fm.removeItem(at: new) }
        guard let book = ManualBook(new), let cover = book.draw(0, width: 900)?.jpegData(compressionQuality: 0.88) else { return false }
        try? fm.removeItem(at: Self.file(id))
        guard (try? fm.moveItem(at: new, to: Self.file(id))) != nil, (try? cover.write(to: coverFile(id), options: .atomic)) != nil else { return false }
        return true
    }

    /// A PDF from Files.
    func use(_ file: URL, for game: EmulatorModel.Game) {
        guard job == nil else { return }
        job = Job(game: game.id, text: "Adding the manual", part: nil)
        search = Task { @MainActor in
            let id = game.id
            let kept = await Task.detached(priority: .userInitiated) { () -> Bool in
                let open = file.startAccessingSecurityScopedResource()
                defer { if open { file.stopAccessingSecurityScopedResource() } }
                return Self.keep(file, for: id)
            }.value
            finish(kept ? nil : "That file couldn't be read. A manual has to be a PDF without a password.", id, new: kept)
        }
    }

    // MARK: Looking one up

    static var address: String { (UserDefaults.standard.string(forKey: key) ?? "").trimmingCharacters(in: .whitespacesAndNewlines) }
    /// What's wrong with the address, or nil if it can be used.
    static var problem: String? {
        let text = address
        if text.isEmpty { return "Add the address of a page with manuals in Settings first." }
        if !text.lowercased().hasPrefix("https://") { return "The address for manuals in Settings has to start with https://" }
        return url(text, serial: "ABCD-12345", title: "Test") == nil ? "The address for manuals in Settings doesn't work. Check it for typing mistakes." : nil
    }
    private static func isTemplate(_ text: String) -> Bool { text.contains("${serial}") || text.contains("${title}") }
    private static func url(_ text: String, serial: String, title: String) -> URL? {
        if isTemplate(text) { return CoverFinder.link(text, serial: serial, title: title) }
        guard let url = URL(string: text), url.scheme?.lowercased() == "https", url.host?.isEmpty == false else { return nil }
        return url
    }
    /// A link from a page. (An http one on the same site is asked for safely.)
    private static func link(_ href: String, on page: URL) -> URL? {
        guard let url = URL(string: href, relativeTo: page)?.absoluteURL, var parts = URLComponents(url: url, resolvingAgainstBaseURL: true) else { return nil }
        if parts.scheme?.lowercased() == "http" { parts.scheme = "https" }
        return parts.scheme?.lowercased() == "https" ? parts.url : nil
    }

    private struct Trouble: Error { let text: String }

    @MainActor private func page(_ url: URL) async throws -> String {
        let (data, response) = try await session.data(from: url)
        let code = (response as? HTTPURLResponse)?.statusCode ?? 0
        guard code == 200 else { throw Trouble(text: "The page with manuals answered with error \(code).") }
        guard data.count < 8_000_000, let text = String(data: data, encoding: .utf8) ?? String(data: data, encoding: .isoLatin1) else { throw Trouble(text: "The page with manuals couldn't be read.") }
        return text
    }

    /// Looks for a game's manual and puts it into its case.
    func find(for game: EmulatorModel.Game) {
        guard job == nil else { return }
        if let problem = Self.problem { trouble = problem; return }
        job = Job(game: game.id, text: "Looking for the manual", part: nil)
        search = Task { @MainActor in
            do {
                let text = Self.address
                guard let start = Self.url(text, serial: game.gameID, title: game.name) else { throw Trouble(text: "This game has no ID to look for.") }
                if Self.isTemplate(text) { try await fetch(start, for: game); return }
                let first = try await page(start)
                var all: [Found] = []
                func add(_ html: String, _ base: URL) {
                    for one in ManualFinder.manuals(in: html) {
                        if let url = Self.link(one.href, on: base), !all.contains(where: { $0.url == url }) { all.append(Found(title: one.title, url: url)) }
                    }
                }
                add(first, start)
                for href in ManualFinder.pages(in: first, game: game.name).prefix(2) {
                    guard let url = Self.link(href, on: start), url != start else { continue }
                    // (A letter's page may be missing: what the first one lists is still something.)
                    do { add(try await page(url), url) } catch where all.isEmpty == false && !Self.stopped(error) {}
                }
                try Task.checkCancellation()
                if all.isEmpty { throw Trouble(text: "There are no PDF manuals on that page.") }
                let ranked = all.map { (one: $0, points: ManualFinder.likeness(of: $0.title, game: game.name, serial: game.gameID)) }
                    .sorted { $0.points > $1.points }
                if let best = ranked.first, best.points >= 88 { try await fetch(best.one, for: game); return }
                let near = ranked.filter { $0.points >= 30 }.prefix(7).map(\.one)
                if near.isEmpty { throw Trouble(text: "There is no manual for \(game.name) on that page.") }
                job = nil
                choices = Choices(game: game, list: Array(near))
            } catch let error as Trouble { finish(error.text, game.id)
            } catch { finish(Self.stopped(error) ? nil : "Couldn't get the manual: \(error.localizedDescription)", game.id) }
        }
    }

    /// One of the choices.
    func get(_ one: Found, for game: EmulatorModel.Game) {
        guard job == nil else { return }
        job = Job(game: game.id, text: "Getting the manual", part: nil)
        search = Task { @MainActor in
            do { try await fetch(one, for: game)
            } catch let error as Trouble { finish(error.text, game.id)
            } catch { finish(Self.stopped(error) ? nil : "Couldn't get the manual: \(error.localizedDescription)", game.id) }
        }
    }

    func stop() { search?.cancel(); download?.cancel() }
    private static func stopped(_ error: Error) -> Bool { error is CancellationError || (error as? URLError)?.code == .cancelled }

    @MainActor private func fetch(_ one: Found, for game: EmulatorModel.Game) async throws { try await fetch(one.url, for: game) }
    @MainActor private func fetch(_ url: URL, for game: EmulatorModel.Game) async throws {
        try Task.checkCancellation()
        job = Job(game: game.id, text: "Getting the manual", part: nil)
        let file: URL = try await withCheckedThrowingContinuation { done in
            let task = session.downloadTask(with: url) { got, response, error in
                let code = (response as? HTTPURLResponse)?.statusCode ?? 0
                guard let got else { done.resume(throwing: error ?? URLError(.unknown)); return }
                guard code == 200 else { done.resume(throwing: Trouble(text: code == 404 ? "That manual isn't there any more." : "The site answered with error \(code).")); return }
                // (The file is gone once this returns.)
                let mine = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".pdf")
                do { try FileManager.default.moveItem(at: got, to: mine); done.resume(returning: mine) } catch { done.resume(throwing: error) }
            }
            watching = task.progress.observe(\.fractionCompleted) { [weak self] progress, _ in
                let part = progress.isIndeterminate ? nil : progress.fractionCompleted
                DispatchQueue.main.async { if self?.job?.game == game.id { self?.job?.part = part } }
            }
            download = task
            task.resume()
        }
        defer { try? FileManager.default.removeItem(at: file) }
        try Task.checkCancellation()
        let id = game.id
        let kept = await Task.detached(priority: .userInitiated) { Self.keep(file, for: id) }.value
        finish(kept ? nil : "What the site sent isn't a PDF that can be read.", id, new: kept)
    }

    /// `new`: there is another manual in the case now.
    @MainActor private func finish(_ why: String?, _ id: UUID, new: Bool = false) {
        watching = nil; download = nil; search = nil; job = nil
        Self.forget(id)
        version += 1
        if let why { trouble = why } else if new { MenuSounds.play(.put) }
        CrashLogAppend("[manual] \(why ?? (new ? "in its case" : "stopped"))\n")
    }
}

/// A manual that is open: its pages in order, drawn when they are needed.
final class ManualBook {
    private let file: CGPDFDocument
    /// 3 * the file's page, plus 1 for its left half or 2 for its right one (see ManualFinder).
    private let leaves: [Int]
    var count: Int { leaves.count }
    /// Width / height of its pages.
    let shape: CGFloat
    private let queue = DispatchQueue(label: "ps2.manual", qos: .userInitiated)
    private let cache = NSCache<NSNumber, UIImage>()

    init?(_ url: URL) {
        guard let file = CGPDFDocument(url as CFURL), file.numberOfPages > 0, file.isUnlocked || file.unlockWithPassword("") else { return nil }
        self.file = file
        let sizes: [CGSize] = (1...file.numberOfPages).map { file.page(at: $0).map(ManualBook.size) ?? CGSize(width: 7, height: 10) }
        let made = ManualFinder.leaves(shapes: sizes.map { NSNumber(value: Double($0.width / max($0.height, 1))) }).map(\.intValue)
        leaves = made
        let shapes = made.map { leaf -> CGFloat in
            let s = sizes[leaf / 3]
            return s.width / max(s.height, 1) / (leaf % 3 == 0 ? 1 : 2)
        }.sorted()
        shape = shapes.isEmpty ? 0.7 : min(1.8, max(0.45, shapes[shapes.count / 2]))
        cache.countLimit = 7
        guard !made.isEmpty else { return nil }
    }

    /// A page's size the way it is to be read.
    private static func size(_ page: CGPDFPage) -> CGSize {
        let box = page.getBoxRect(.cropBox)
        guard box.width > 1, box.height > 1 else { return CGSize(width: 7, height: 10) }
        return abs(page.rotationAngle) % 180 == 90 ? CGSize(width: box.height, height: box.width) : box.size
    }

    /// One page, `width` pixels wide, on white paper. Slow.
    func draw(_ index: Int, width: CGFloat) -> UIImage? {
        guard leaves.indices.contains(index), let page = file.page(at: leaves[index] / 3 + 1) else { return nil }
        let half = leaves[index] % 3, whole = Self.size(page), box = page.getBoxRect(.cropBox)
        let wide = half == 0 ? whole.width : whole.width / 2
        let paper = CGSize(width: width.rounded(), height: (width / shape).rounded())
        // As large as fits onto the paper; nearly the same shape: right to its edges.
        let fit = min(paper.width / wide, paper.height / whole.height), fill = max(paper.width / wide, paper.height / whole.height)
        let near = fill / fit < 1.06
        let sx = near ? paper.width / wide : fit, sy = near ? paper.height / whole.height : fit
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = true
        format.preferredRange = .standard
        return UIGraphicsImageRenderer(size: paper, format: format).image { context in
            UIColor.white.setFill()
            context.fill(CGRect(origin: .zero, size: paper))
            let c = context.cgContext
            c.interpolationQuality = .high
            let w = wide * sx, h = whole.height * sy
            let place = CGRect(x: (paper.width - w) / 2, y: (paper.height - h) / 2, width: w, height: h)
            c.clip(to: place)
            // PDF pages have their origin at the bottom left.
            c.translateBy(x: place.minX - (half == 2 ? w : 0), y: place.maxY)
            c.scaleBy(x: sx, y: -sy)
            switch ((page.rotationAngle % 360) + 360) % 360 {
            case 90: c.concatenate(CGAffineTransform(a: 0, b: -1, c: 1, d: 0, tx: -box.minY, ty: box.maxX))
            case 180: c.concatenate(CGAffineTransform(a: -1, b: 0, c: 0, d: -1, tx: box.maxX, ty: box.maxY))
            case 270: c.concatenate(CGAffineTransform(a: 0, b: 1, c: -1, d: 0, tx: box.maxY, ty: -box.minX))
            default: c.translateBy(x: -box.minX, y: -box.minY)
            }
            c.drawPDFPage(page)
        }
    }

    /// The page if it is drawn already.
    func ready(_ index: Int) -> UIImage? { cache.object(forKey: NSNumber(value: index)) }
    /// Draws it in the background, one after the other.
    func load(_ index: Int, width: CGFloat, then: ((UIImage) -> Void)? = nil) {
        guard leaves.indices.contains(index) else { return }
        if let hit = ready(index) { then?(hit); return }
        queue.async { [weak self] in
            guard let self else { return }
            let image = self.ready(index) ?? autoreleasepool { self.draw(index, width: width) }
            guard let image else { return }
            self.cache.setObject(image, forKey: NSNumber(value: index))
            if let then { DispatchQueue.main.async { then(image) } }
        }
    }
}

// MARK: - In the menu

/// What can be done about a game's manual, for a menu.
struct ManualButtons: View {
    let game: EmulatorModel.Game
    var body: some View {
        if Manuals.problem == nil {
            Button { Manuals.shared.find(for: game) } label: { Label("Look up", systemImage: "arrow.down.circle") }
        }
        Button { Manuals.shared.wish = game } label: { Label("Choose from Files", systemImage: "folder") }
        if Manuals.has(game.id) {
            Button(role: .destructive) { Manuals.shared.remove(game.id) } label: { Label("Remove", systemImage: "xmark.circle") }
        }
    }
}

/// Everything about manuals that comes up over the menu: the file picker, the choice, how far a download is.
struct ManualDialogs: ViewModifier {
    @ObservedObject var manuals = Manuals.shared
    @State private var picking = false
    @State private var game: EmulatorModel.Game?

    func body(content: Content) -> some View {
        content
            .overlay(alignment: .top) { bubble }
            .background { Color.clear.fileImporter(isPresented: $picking, allowedContentTypes: [.pdf]) { picked($0) } }
            .background { chooser }
            .onChange(of: manuals.wish) { _, new in
                guard let new else { return }
                game = new
                // (The menu it was chosen from is still closing.)
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { manuals.wish = nil; picking = true }
            }
            .alert("Manual", isPresented: Binding(get: { manuals.trouble != nil }, set: { if !$0 { manuals.trouble = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(manuals.trouble ?? "") }
    }

    private func picked(_ result: Result<URL, Error>) {
        if let game, case .success(let url) = result { manuals.use(url, for: game) }
    }

    private var chooser: some View {
        Color.clear.confirmationDialog("Which one is it?", isPresented: Binding(get: { manuals.choices != nil }, set: { if !$0 { manuals.choices = nil } }),
                                       titleVisibility: .visible, presenting: manuals.choices) { choices in
            ForEach(choices.list) { one in Button(one.title) { manuals.get(one, for: choices.game) } }
            Button("None of these", role: .cancel) {}
        } message: { choices in Text("No manual has exactly the name \(choices.game.name).") }
    }

    @ViewBuilder private var bubble: some View {
        if let job = manuals.job {
            HStack(spacing: 12) {
                if let part = job.part, part > 0 { ProgressView(value: min(1, part)).frame(width: 60) } else { ProgressView() }
                Text(job.text).font(.system(size: 14, weight: .semibold)).lineLimit(1)
                Button("Stop") { manuals.stop() }.font(.system(size: 14, weight: .bold)).buttonStyle(.plain).padding(.leading, 4)
            }
            .tint(ThemeStore.paleGlow)
            .foregroundStyle(.white)
            .padding(.horizontal, 18).padding(.vertical, 11)
            .modifier(Glass(shape: Capsule()))
            .environment(\.colorScheme, .dark)
            .padding(.top, 58)
            .transition(.opacity)
        }
    }
}
