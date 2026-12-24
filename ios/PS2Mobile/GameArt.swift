import SwiftUI
import UIKit

/// Pictures that belong to a game: a cover the player chose, and the last thing that was on
/// screen. Both are JPEG files in Application Support/art, named after the game's id.
enum GameArt {
    private static let cache = NSCache<NSString, UIImage>()

    private static let folder: URL = {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        let dir = base.appendingPathComponent("art", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }()

    static func coverName(_ id: UUID) -> String { "\(id.uuidString)-cover.jpg" }
    static func shotName(_ id: UUID) -> String { "\(id.uuidString)-shot.jpg" }
    static func cover(_ id: UUID) -> UIImage? { load(coverName(id)) }
    static func shot(_ id: UUID) -> UIImage? { load(shotName(id)) }

    /// The same picture, small enough to have a whole shelf of them in memory.
    static func small(_ name: String) -> UIImage? {
        let key = "small-" + name
        if let hit = cache.object(forKey: key as NSString) { return hit }
        guard let image = UIImage(contentsOfFile: folder.appendingPathComponent(name).path),
              image.size.width > 0, image.size.height > 0 else { return nil }
        let scale = min(1, 560 / max(image.size.width, image.size.height))
        let made = image.preparingThumbnail(of: CGSize(width: image.size.width * scale, height: image.size.height * scale)) ?? image
        cache.setObject(made, forKey: key as NSString)
        return made
    }
    static func saveCover(_ data: Data, for id: UUID) { save(data, "\(id.uuidString)-cover.jpg") }
    static func saveShot(_ data: Data, for id: UUID) { save(data, "\(id.uuidString)-shot.jpg") }
    static func removeCover(_ id: UUID) { remove("\(id.uuidString)-cover.jpg") }
    static func removeAll(_ id: UUID) {
        remove("\(id.uuidString)-cover.jpg")
        remove("\(id.uuidString)-shot.jpg")
    }

    /// One of the pictures that come with the app, in the colours of the theme if it is painted already.
    static func bundled(_ name: String) -> UIImage? {
        let place = ThemeStore.place(of: name)
        if let painted = place.file {
            let key = "\(place.theme)/\(name)" as NSString
            if let hit = cache.object(forKey: key) { return hit }
            if let file = UIImage(contentsOfFile: painted.path) {
                let image = file.preparingForDisplay() ?? file
                cache.setObject(image, forKey: key)
                return image
            }
        }
        if let hit = cache.object(forKey: name as NSString) { return hit }
        guard let path = Bundle.main.path(forResource: name, ofType: nil),
              let file = UIImage(contentsOfFile: path) else { return nil }
        let image = file.preparingForDisplay() ?? file
        cache.setObject(image, forKey: name as NSString)
        return image
    }

    /// A photo made small enough for a cover.
    static func coverData(from data: Data) -> Data? {
        guard let image = UIImage(data: data), image.size.width > 0, image.size.height > 0 else { return nil }
        let scale = min(1, 900 / max(image.size.width, image.size.height))
        let size = CGSize(width: image.size.width * scale, height: image.size.height * scale)
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        let small = UIGraphicsImageRenderer(size: size, format: format).image { _ in
            image.draw(in: CGRect(origin: .zero, size: size))
        }
        return small.jpegData(compressionQuality: 0.85)
    }

    private static func load(_ name: String) -> UIImage? {
        if let hit = cache.object(forKey: name as NSString) { return hit }
        guard let image = UIImage(contentsOfFile: folder.appendingPathComponent(name).path) else { return nil }
        cache.setObject(image, forKey: name as NSString)
        return image
    }

    private static func save(_ data: Data, _ name: String) {
        try? data.write(to: folder.appendingPathComponent(name), options: .atomic)
        cache.removeObject(forKey: name as NSString)
        cache.removeObject(forKey: "small-" + name as NSString)
    }

    private static func remove(_ name: String) {
        try? FileManager.default.removeItem(at: folder.appendingPathComponent(name))
        cache.removeObject(forKey: name as NSString)
        cache.removeObject(forKey: "small-" + name as NSString)
    }

    /// Lets go of the big menu pictures: a running game needs the memory more.
    static func forgetScenes() { cache.removeAllObjects() }
    /// Gets the pictures for starting a game ready, so that the first time is smooth too.
    static func warmUp(_ names: [String]) {
        DispatchQueue.global(qos: .utility).async { for name in names { _ = bundled(name) } }
    }
}

/// The app's mark: an upright bar and a folded ribbon.
struct ISMark: Shape {
    func path(in rect: CGRect) -> Path {
        let parts: [[(CGFloat, CGFloat)]] = [
            [(8, 10), (24, 2), (24, 90), (8, 98)],
            [(36, 26), (60, 2), (98, 2), (82, 18), (66, 18), (52, 32), (52, 42), (82, 42), (98, 58),
             (98, 74), (74, 98), (36, 98), (52, 82), (68, 82), (82, 68), (82, 58), (52, 58), (36, 42)],
        ]
        let s = min(rect.width / 90, rect.height / 96)
        let x0 = rect.midX - 53 * s, y0 = rect.midY - 50 * s
        var path = Path()
        for part in parts {
            for (i, p) in part.enumerated() {
                let point = CGPoint(x: x0 + p.0 * s, y: y0 + p.1 * s)
                if i == 0 { path.move(to: point) } else { path.addLine(to: point) }
            }
            path.closeSubpath()
        }
        return path
    }
}

/// The rooms that come with the app: their sizes, and where the TV's tube is in them (0...1).
enum SceneInfo {
    static let tall = CGSize(width: 1179, height: 2556)
    static let wide = CGSize(width: 1704, height: 786)
    static let tvTall = CGRect(x: 0.29208, y: 0.23403, width: 0.59196, height: 0.19513)
    static let tvWide = CGRect(x: 0.56464, y: 0.16364, width: 0.25608, height: 0.39286)
}
