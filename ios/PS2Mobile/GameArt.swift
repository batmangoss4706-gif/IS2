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
    /// A cover that goes all the way round the box is kept as three pictures: its front is the game's cover.
    static func spineName(_ id: UUID) -> String { "\(id.uuidString)-spine.jpg" }
    static func backName(_ id: UUID) -> String { "\(id.uuidString)-back.jpg" }
    static func shot(_ id: UUID) -> UIImage? { load(shotName(id)) }
    /// The disc's label: a square that ends where the disc does.
    static func discName(_ id: UUID) -> String { "\(id.uuidString)-disc.jpg" }

    /// The same picture, small enough to have a whole shelf of them in memory.
    static func small(_ name: String) -> UIImage? { small(name, limit: 560, tag: "small-") }
    /// For a box that is held up; for a look from close by the whole of it.
    static func print(_ name: String, closeUp: Bool) -> UIImage? { closeUp ? load(name) : small(name, limit: 1140, tag: "held-") }

    private static func small(_ name: String, limit: CGFloat, tag: String) -> UIImage? {
        let key = tag + name
        if let hit = cache.object(forKey: key as NSString) { return hit }
        guard has(name), let image = UIImage(contentsOfFile: folder.appendingPathComponent(name).path),
              image.size.width > 0, image.size.height > 0 else { return nil }
        let scale = min(1, limit / max(image.size.width, image.size.height))
        let made = image.preparingThumbnail(of: CGSize(width: image.size.width * scale, height: image.size.height * scale)) ?? image
        cache.setObject(made, forKey: key as NSString)
        return made
    }
    static func saveCover(_ cover: Cover, for id: UUID) {
        save(cover.front, coverName(id))
        if let spine = cover.spine, let back = cover.back {
            save(spine, spineName(id))
            save(back, backName(id))
        } else {
            remove(spineName(id))
            remove(backName(id))
        }
    }

    // The picture a cover or label was cut from, and how it lay: so that it can be lined up again.
    private static func sourceNames(_ id: UUID, disc: Bool) -> [String] {
        let name = "\(id.uuidString)-\(disc ? "disc" : "cover")-source"
        return [name + ".jpg", name + ".json"]
    }
    private struct Kept: Codable { let kind: ArtKind, placement: ArtPlacement }

    /// Cuts out what goes on the box or the disc and keeps the rest for later. Slow: not on the main thread.
    static func save(_ draft: ArtDraft, for id: UUID) -> Bool {
        let p = draft.placement
        func jpeg(_ from: CGFloat, _ to: CGFloat, _ limit: CGFloat) -> Data? { draft.print(from: from, to: to, limit: limit).jpegData(compressionQuality: 0.9) }
        switch draft.kind {
        case .disc:
            guard let label = jpeg(0, 1, 1800) else { return false }
            save(label, discName(id))
        case .front:
            guard let front = jpeg(0, 1, 2000) else { return false }
            saveCover(Cover(front: front), for: id)
        case .sleeve:
            guard let front = jpeg(p.to, 1, 2000), let spine = jpeg(p.from, p.to, 2000), let back = jpeg(0, p.from, 2000) else { return false }
            saveCover(Cover(front: front, spine: spine, back: back), for: id)
        }
        let names = sourceNames(id, disc: draft.kind == .disc)
        if let picture = draft.flat.jpegData(compressionQuality: 0.9), let how = try? JSONEncoder().encode(Kept(kind: draft.kind, placement: p)) {
            save(picture, names[0]); save(how, names[1])
        }
        return true
    }

    static func canAdjust(_ id: UUID, disc: Bool) -> Bool { sourceNames(id, disc: disc).allSatisfy(has) }
    /// The picture as it was chosen and how it lies now. Slow: not on the main thread.
    static func draft(_ id: UUID, disc: Bool) -> ArtDraft? {
        let names = sourceNames(id, disc: disc)
        guard let data = try? Data(contentsOf: folder.appendingPathComponent(names[1])), let kept = try? JSONDecoder().decode(Kept.self, from: data),
              let picture = UIImage(contentsOfFile: folder.appendingPathComponent(names[0]).path) else { return nil }
        return ArtDraft(kind: kept.kind, picture: picture.preparingForDisplay() ?? picture, placement: kept.placement)
    }

    static func saveShot(_ data: Data, for id: UUID) { save(data, "\(id.uuidString)-shot.jpg") }
    static func removeCover(_ id: UUID) { for name in [coverName(id), spineName(id), backName(id)] + sourceNames(id, disc: false) { remove(name) } }
    static func removeDisc(_ id: UUID) { for name in [discName(id)] + sourceNames(id, disc: true) { remove(name) } }
    static func removeAll(_ id: UUID) {
        removeCover(id)
        removeDisc(id)
        remove(shotName(id))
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

    /// A picture that is laid over part of `room`, in the same colours as that is now; nil while only one of them is painted.
    static func bundled(_ name: String, matching room: String) -> UIImage? {
        func painted(_ name: String) -> Bool { ThemeStore.place(of: name).file.map { FileManager.default.fileExists(atPath: $0.path) } ?? false }
        return painted(room) == painted(name) ? bundled(name) : nil
    }

    /// The light a game's last picture gives off, over the part of the room that is `lit` (from the
    /// top): next to the tube the colours that are near its edge. A few pixels, to be drawn large.
    static func screenLight(_ id: UUID, tube: CGRect, lit: CGFloat) -> UIImage? {
        let key = "light-\(shotName(id))-\(Int(tube.minX * 1000))" as NSString
        if let hit = cache.object(forKey: key) { return hit }
        guard let picture = shot(id)?.cgImage, let space = CGColorSpace(name: CGColorSpace.sRGB), lit > 0 else { return nil }
        let flags = CGImageAlphaInfo.noneSkipLast.rawValue | CGBitmapInfo.byteOrder32Big.rawValue
        let across = 7, down = 5
        var few = [UInt8](repeating: 0, count: across * down * 4)
        let drawn = few.withUnsafeMutableBytes { raw -> Bool in
            guard let c = CGContext(data: raw.baseAddress, width: across, height: down, bitsPerComponent: 8, bytesPerRow: across * 4, space: space, bitmapInfo: flags) else { return false }
            c.interpolationQuality = .medium
            c.draw(picture, in: CGRect(x: 0, y: 0, width: across, height: down))
            return true
        }
        guard drawn else { return nil }
        let w = 40, h = 40
        var out = [UInt8](repeating: 255, count: w * h * 4)
        for y in 0..<h {
            for x in 0..<w {
                // Where on the tube, or the nearest place on its edge.
                let u = ((CGFloat(x) + 0.5) / CGFloat(w) - tube.minX) / tube.width, v = ((CGFloat(y) + 0.5) / CGFloat(h) * lit - tube.minY) / tube.height
                let px = min(max(u * CGFloat(across) - 0.5, 0), CGFloat(across - 1)), py = min(max(v * CGFloat(down) - 0.5, 0), CGFloat(down - 1))
                let ix = min(Int(px), across - 2), iy = min(Int(py), down - 2), fx = px - CGFloat(ix), fy = py - CGFloat(iy)
                for k in 0..<3 {
                    func at(_ dx: Int, _ dy: Int) -> CGFloat { CGFloat(few[((iy + dy) * across + ix + dx) * 4 + k]) }
                    let top = at(0, 0) * (1 - fx) + at(1, 0) * fx, low = at(0, 1) * (1 - fx) + at(1, 1) * fx
                    out[(y * w + x) * 4 + k] = UInt8(min(255, (top * (1 - fy) + low * fy) * 2.1))
                }
            }
        }
        let image = out.withUnsafeMutableBytes { raw -> CGImage? in
            CGContext(data: raw.baseAddress, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4, space: space, bitmapInfo: flags)?.makeImage()
        }
        guard let image else { return nil }
        let made = UIImage(cgImage: image)
        cache.setObject(made, forKey: key)
        return made
    }

    /// What goes on a box: only a front, or a whole sleeve.
    struct Cover {
        var front: Data
        var spine: Data?
        var back: Data?
    }

    /// A box's paper laid flat is 273 mm wide and 184 mm high: the back, 14 mm of spine, the front.
    static let spineFrom: CGFloat = 0.4737, spineTo: CGFloat = 0.5263
    private static func isSleeve(_ size: CGSize) -> Bool { size.height > 0 && (1.38...1.62).contains(size.width / size.height) }

    /// A photo made small enough for a cover, and cut into its sides if it goes all the way round.
    static func coverParts(from data: Data) -> Cover? {
        guard let image = UIImage(data: data), image.size.width > 0, image.size.height > 0 else { return nil }
        guard isSleeve(image.size) else { return part(of: image, from: 0, to: 1, limit: 900).map { Cover(front: $0) } }
        guard let front = part(of: image, from: spineTo, to: 1, limit: 1140), let spine = part(of: image, from: spineFrom, to: spineTo, limit: 1140),
              let back = part(of: image, from: 0, to: spineFrom, limit: 1140) else { return nil }
        return Cover(front: front, spine: spine, back: back)
    }

    /// An upright strip of a picture, `from` and `to` being parts of its width.
    private static func part(of image: UIImage, from: CGFloat, to: CGFloat, limit: CGFloat) -> Data? {
        let wide = image.size.width * (to - from)
        let scale = min(1, limit / max(wide, image.size.height))
        let size = CGSize(width: max(1, (wide * scale).rounded()), height: max(1, (image.size.height * scale).rounded()))
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = true
        let whole = size.width / (to - from)
        let made = UIGraphicsImageRenderer(size: size, format: format).image { _ in
            image.draw(in: CGRect(x: -from * whole, y: 0, width: whole, height: size.height))
        }
        return made.jpegData(compressionQuality: 0.88)
    }

    /// Covers from before sleeves were cut up. True if there were any.
    static func cutOldSleeves(_ games: [UUID]) -> Bool {
        var any = false
        for id in games where !FileManager.default.fileExists(atPath: folder.appendingPathComponent(spineName(id)).path) {
            let file = folder.appendingPathComponent(coverName(id))
            guard let image = UIImage(contentsOfFile: file.path), isSleeve(image.size),
                  let data = try? Data(contentsOf: file), let cover = coverParts(from: data) else { continue }
            saveCover(cover, for: id)
            any = true
        }
        return any
    }

    /// The leather of the box, from its inside: for the side it opens at.
    static func leather() -> UIImage? {
        let key = "leather" as NSString
        if let hit = cache.object(forKey: key) { return hit }
        guard let part = bundled("BoxTray.png")?.cgImage?.cropping(to: CGRect(x: 40, y: 64, width: 540, height: 62)) else { return nil }
        let made = UIImage(cgImage: part, scale: 1, orientation: .right)
        cache.setObject(made, forKey: key)
        return made
    }

    /// Files that aren't there, so that a shelf of games without them doesn't ask the disk for every picture it draws.
    private static let gone = NSCache<NSString, NSNumber>()
    static func has(_ name: String) -> Bool {
        if gone.object(forKey: name as NSString) != nil { return false }
        if FileManager.default.fileExists(atPath: folder.appendingPathComponent(name).path) { return true }
        gone.setObject(1, forKey: name as NSString)
        // (It may have been saved in this moment.)
        guard FileManager.default.fileExists(atPath: folder.appendingPathComponent(name).path) else { return false }
        gone.removeObject(forKey: name as NSString)
        return true
    }

    private static func load(_ name: String) -> UIImage? {
        if let hit = cache.object(forKey: name as NSString) { return hit }
        guard has(name), let file = UIImage(contentsOfFile: folder.appendingPathComponent(name).path) else { return nil }
        let image = file.preparingForDisplay() ?? file
        cache.setObject(image, forKey: name as NSString)
        return image
    }

    private static func save(_ data: Data, _ name: String) {
        try? data.write(to: folder.appendingPathComponent(name), options: .atomic)
        forget(name)
    }
    private static func forget(_ name: String) {
        gone.removeObject(forKey: name as NSString)
        cache.removeObject(forKey: "held-" + name as NSString)
        cache.removeObject(forKey: name as NSString)
        cache.removeObject(forKey: "small-" + name as NSString)
        for tube in [SceneInfo.tvTall, SceneInfo.tvWide] { cache.removeObject(forKey: "light-\(name)-\(Int(tube.minX * 1000))" as NSString) }
    }

    private static func remove(_ name: String) {
        try? FileManager.default.removeItem(at: folder.appendingPathComponent(name))
        forget(name)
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

    /// The part of a room with the controller's stand, without the controller (0...1).
    struct Stand { let picture: String, room: String, part: CGRect }
    static let standTall = Stand(picture: "OutLiving.jpg", room: "SceneLiving.jpg", part: CGRect(x: 0.261238, y: 0.375587, width: 0.597116, height: 0.172144))
    static let standWide = Stand(picture: "OutLivingWide.jpg", room: "SceneLivingWide.jpg", part: CGRect(x: 0.548709, y: 0.432570, width: 0.296362, height: 0.371501))
    static let studioTall = Stand(picture: "OutStudio.jpg", room: "SceneStudio.jpg", part: CGRect(x: 0.118745, y: 0.430360, width: 0.695505, height: 0.179969))
    static let studioWide = Stand(picture: "OutStudioWide.jpg", room: "SceneStudioWide.jpg", part: CGRect(x: 0.516432, y: 0.489822, width: 0.272887, height: 0.305344))
}
