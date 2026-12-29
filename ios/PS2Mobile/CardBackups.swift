import Foundation

/// Copies of the memory cards, made whenever a game is started and a card has changed since the last one. Should a
/// save go wrong, or a card be deleted, an earlier one can be put back. (Files that are the same take no extra room.)
enum CardBackups {
    struct Backup: Identifiable, Equatable {
        let card: String, date: Date, folder: URL
        var id: String { folder.path }
    }
    private static let most = 8

    private static var home: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("CardBackups")
    }
    private static let stamp: DateFormatter = {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd HH.mm.ss"
        return f
    }()

    /// What tells one state of a card from another: every file's place, size and time.
    private static func sign(of folder: URL) -> String {
        let keys: [URLResourceKey] = [.fileSizeKey, .contentModificationDateKey, .isRegularFileKey]
        guard let all = FileManager.default.enumerator(at: folder, includingPropertiesForKeys: keys) else { return "" }
        var lines: [String] = []
        let base = folder.standardizedFileURL.pathComponents.count
        for case let file as URL in all {
            guard let v = try? file.resourceValues(forKeys: Set(keys)), v.isRegularFile == true else { continue }
            let place = file.standardizedFileURL.pathComponents.dropFirst(base).joined(separator: "/")
            lines.append("\(place) \(v.fileSize ?? 0) \(Int(v.contentModificationDate?.timeIntervalSince1970 ?? 0))")
        }
        return lines.sorted().joined(separator: "\n")
    }

    /// The newest first.
    static func all(of card: String) -> [Backup] {
        let folder = home.appendingPathComponent(card)
        let names = (try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []
        return names.compactMap { name in stamp.date(from: name).map { Backup(card: card, date: $0, folder: folder.appendingPathComponent(name)) } }
            .sorted { $0.date > $1.date }
    }

    /// Cards that are gone but still have copies.
    static func lost(besides cards: [String]) -> [Backup] {
        let names = (try? FileManager.default.contentsOfDirectory(atPath: home.path)) ?? []
        return names.filter { !cards.contains($0) }.sorted().compactMap { all(of: $0).first }
    }

    static func make(of card: String, in folder: URL) {
        let from = folder.appendingPathComponent(card), files = FileManager.default
        let now = sign(of: from)
        let before = all(of: card)
        guard !now.isEmpty, before.first.map({ sign(of: $0.folder) }) != now else { return }
        let to = home.appendingPathComponent(card).appendingPathComponent(stamp.string(from: Date()))
        do {
            try files.createDirectory(at: to.deletingLastPathComponent(), withIntermediateDirectories: true)
            guard !files.fileExists(atPath: to.path) else { return }
            try files.copyItem(at: from, to: to)
        } catch {
            try? files.removeItem(at: to)
            CrashLogAppend("[cards] no copy of \(card): \(error.localizedDescription)\n")
            return
        }
        for old in before.dropFirst(most - 1) { try? files.removeItem(at: old.folder) }
    }

    static func rename(_ card: String, to name: String) {
        let to = home.appendingPathComponent(name)
        guard !FileManager.default.fileExists(atPath: to.path) else { return }      // (a deleted card of that name has some)
        try? FileManager.default.moveItem(at: home.appendingPathComponent(card), to: to)
    }

    static func restore(_ backup: Backup, in folder: URL) -> String? {
        let files = FileManager.default, card = folder.appendingPathComponent(backup.card)
        let fresh = home.appendingPathComponent(".fresh")
        do {
            try? files.removeItem(at: fresh)
            try files.copyItem(at: backup.folder, to: fresh)
            // (After the copy: making room for this one may take the oldest away.)
            make(of: backup.card, in: folder)
            if files.fileExists(atPath: card.path) { _ = try files.replaceItemAt(card, withItemAt: fresh) } else { try files.moveItem(at: fresh, to: card) }
            CrashLogAppend("[cards] \(backup.card) is as on \(stamp.string(from: backup.date)) again\n")
            return nil
        } catch {
            try? files.removeItem(at: fresh)
            return error.localizedDescription
        }
    }
}
