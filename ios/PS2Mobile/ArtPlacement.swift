import SwiftUI
import UIKit

/// What a picture the player adds is for.
enum ArtKind: String, Codable {
    /// The disc's label.
    case disc
    /// A box: only its front, or a sleeve that goes all the way round.
    case front, sleeve

    /// The paper's height for its width. (A sleeve laid flat is 273 mm wide and 184 mm high. A front goes under the
    /// box's strip with the mark: that part of it isn't seen.)
    var shape: CGFloat {
        switch self {
        case .disc: return 1
        case .front: return ShelfInfo.paper.height * ShelfInfo.boxPicture.height / (ShelfInfo.paper.width * ShelfInfo.boxPicture.width)
        case .sleeve: return 184.0 / 273.0
        }
    }
}

/// How a picture lies on what it is printed on. Lengths are parts of the print's width: a disc's own width, a paper's.
struct ArtPlacement: Codable, Equatable {
    /// The picture's width.
    var width: CGFloat = 1
    /// From the middle of the print to the middle of the picture.
    var x: CGFloat = 0, y: CGFloat = 0
    /// In degrees.
    var angle: CGFloat = 0
    /// The folds beside a sleeve's spine.
    var from: CGFloat = GameArt.spineFrom, to: CGFloat = GameArt.spineTo
    /// Print the disc's clear middle over the picture.
    var hub = false
    /// How much higher the picture is than it was made, for a sleeve that isn't quite the paper's shape. (Not in what older versions kept.)
    var stretch: CGFloat?
    var high: CGFloat { stretch ?? 1 }

    /// Larger or smaller, and round, about the middle of the print.
    func scaled(by k: CGFloat) -> ArtPlacement {
        var p = self
        let to = min(max(width * k, 0.2), 12), real = to / max(width, 0.001)
        p.width = to; p.x = x * real; p.y = y * real
        return p
    }
    func turned(by degrees: CGFloat) -> ArtPlacement {
        var p = self
        let a = degrees * .pi / 180
        p.x = x * cos(a) - y * sin(a); p.y = x * sin(a) + y * cos(a)
        p.angle = (angle + degrees).truncatingRemainder(dividingBy: 360)
        return p
    }

    /// Where the picture has to go so that a disc's edge in it is the disc's edge, or its paper is the paper.
    static func automatic(_ image: UIImage, for kind: ArtKind) -> ArtPlacement {
        let size = image.size
        guard size.width > 0, size.height > 0 else { return ArtPlacement() }
        let tall = size.height / size.width
        var p = ArtPlacement()
        if kind == .disc {
            let disc = DiscPainter.disc(in: image)
            let r = max(CGFloat(disc.r), 0.05)
            p.width = 1 / (2 * r)
            p.x = (0.5 - CGFloat(disc.x)) * p.width
            p.y = (tall / 2 - CGFloat(disc.y)) * p.width
            p.hub = !disc.sure
            return p
        }
        let paper = DiscPainter.paper(in: image)
        var left = CGFloat(paper.left), w = max(CGFloat(paper.right) - left, 0.1)
        let top = CGFloat(paper.top), h = max(CGFloat(paper.bottom) - top, 0.1)
        // Only the front of a sleeve: what is to the right of its spine.
        if kind == .front, paper.folded, isWrap(w / (h * tall)) { left += CGFloat(paper.to) * w; w *= 1 - CGFloat(paper.to) }
        // As wide as the print, or wider if it would not reach its top and bottom.
        let paperShape = h * tall / w
        let off = kind.shape / paperShape
        if kind == .sleeve, (0.86...1.16).contains(off) {
            // Not quite the paper's shape (cut close, or drawn without measuring): all of it, rather than one without its edges.
            p.width = 1 / w
            p.stretch = off
        } else {
            p.width = max(1, off) / w
        }
        p.x = (0.5 - left - w / 2) * p.width
        p.y = (0.5 - top - h / 2) * tall * p.width * p.high
        if kind == .front {
            // What is too much goes at the top: there the box has its own strip.
            let over = (h * tall * p.width - kind.shape) / 2
            if over > 0, over < 0.12 { p.y -= over }
        } else if paper.folded {
            // (The picture can be wider than the paper: the folds go with it.)
            let k = p.width * w
            p.from = 0.5 + (CGFloat(paper.from) - 0.5) * k
            p.to = 0.5 + (CGFloat(paper.to) - 0.5) * k
        }
        return p
    }

    /// A box picture that shows the back too: one with a spine in the middle, or of the shape of the whole paper.
    static func kind(ofCover image: UIImage) -> ArtKind {
        let size = image.size
        guard size.width > 0, size.height > 0 else { return .front }
        guard size.width > size.height else { return .front }
        let paper = DiscPainter.paper(in: image)
        let w = size.width * CGFloat(paper.right - paper.left), h = size.height * CGFloat(paper.bottom - paper.top)
        guard h > 0 else { return .front }
        // (A 4:3 screenshot is 1.33 wide: without a spine to be seen it isn't a sleeve.)
        return paper.folded && isWrap(w / h) || (1.36...1.64).contains(w / h) ? .sleeve : .front
    }
    private static func isWrap(_ shape: CGFloat) -> Bool { (1.15...1.95).contains(shape) }
}

/// A picture on its way to a box or a disc, with everything needed to line it up again later.
struct ArtDraft {
    var kind: ArtKind
    let picture: UIImage
    var placement: ArtPlacement

    /// Reads and lines up a picture. nil: it isn't one. Slow: not on the main thread.
    init?(data: Data, disc: Bool) {
        guard let image = UIImage(data: data), image.size.width > 0, image.size.height > 0 else { return nil }
        // Upright and not larger than needed.
        let k = min(1, 2600 / max(image.size.width * image.scale, image.size.height * image.scale))
        let size = CGSize(width: max(1, (image.size.width * image.scale * k).rounded()), height: max(1, (image.size.height * image.scale * k).rounded()))
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = false
        format.preferredRange = .standard
        let made = UIGraphicsImageRenderer(size: size, format: format).image { _ in image.draw(in: CGRect(origin: .zero, size: size)) }
        picture = made
        kind = disc ? .disc : ArtPlacement.kind(ofCover: made)
        placement = ArtPlacement.automatic(made, for: kind)
    }
    init(kind: ArtKind, picture: UIImage, placement: ArtPlacement) { self.kind = kind; self.picture = picture; self.placement = placement }

    /// The whole picture without its see-through parts, for a file.
    var flat: UIImage {
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = true
        format.preferredRange = .standard
        return UIGraphicsImageRenderer(size: picture.size, format: format).image { context in
            (kind == .disc ? UIColor(white: 0.74, alpha: 1) : UIColor.black).setFill()
            context.fill(CGRect(origin: .zero, size: picture.size))
            picture.draw(at: .zero)
        }
    }

    /// The print from `from` to `to` (parts of its width), as sharp as the picture allows.
    func print(from: CGFloat = 0, to: CGFloat = 1, limit: CGFloat) -> UIImage {
        let whole = min(picture.size.width / max(placement.width, 0.01), limit / max(to - from, kind.shape))
        let wide = max(200, whole)
        let size = CGSize(width: max(1, (wide * (to - from)).rounded()), height: max(1, (wide * kind.shape).rounded()))
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = true
        format.preferredRange = .standard
        let tall = picture.size.height / picture.size.width
        return UIGraphicsImageRenderer(size: size, format: format).image { context in
            // Paper is black, a disc is silver, where there is no picture.
            (kind == .disc ? UIColor(white: 0.74, alpha: 1) : UIColor.black).setFill()
            context.fill(CGRect(origin: .zero, size: size))
            let c = context.cgContext
            c.saveGState()
            c.interpolationQuality = .high
            c.translateBy(x: (0.5 + placement.x - from) * wide, y: (kind.shape / 2 + placement.y) * wide)
            c.rotate(by: placement.angle * .pi / 180)
            let w = placement.width * wide, h = w * tall * placement.high
            picture.draw(in: CGRect(x: -w / 2, y: -h / 2, width: w, height: h))
            c.restoreGState()
            if kind == .disc && placement.hub { Self.drawHub(c, size: size.width) }
        }
    }

    /// The part round the hole that isn't printed on: a pale ring, clear plastic inside it. (The numbers are GameDisc.png's.)
    private static func drawHub(_ c: CGContext, size: CGFloat) {
        for (r, white, alpha) in [(0.379, 0.70, 1.0), (0.279, 0.30, 1.0), (0.177, 0.35, 1.0)] {
            c.setFillColor(UIColor(white: white, alpha: alpha).cgColor)
            let w = size * r
            c.fillEllipse(in: CGRect(x: (size - w) / 2, y: (size - w) / 2, width: w, height: w))
        }
    }
}
