import QuartzCore
import SwiftUI
import UIKit

private var glow: Color { ThemeStore.glow }
private var paleGlow: Color { ThemeStore.paleGlow }

/// How something flat is turned: where its picture's right and down point (x right, y down, z towards the player).
/// `yaw` turns it about the upright line, then `pitch` tips it. Degrees; tools/disc/preview.py does the same.
struct DiscTurn: Equatable {
    let right: (x: CGFloat, y: CGFloat, z: CGFloat), down: (x: CGFloat, y: CGFloat, z: CGFloat)
    init(yaw: CGFloat, pitch: CGFloat) {
        let a = yaw * .pi / 180, p = pitch * .pi / 180
        right = (cos(a), sin(a) * sin(p), -sin(a) * cos(p))
        down = (0, cos(p), sin(p))
    }
    static func == (a: DiscTurn, b: DiscTurn) -> Bool { a.right == b.right && a.down == b.down }
    /// Straight out of its printed side.
    var out: (x: CGFloat, y: CGFloat, z: CGFloat) {
        (right.y * down.z - right.z * down.y, right.z * down.x - right.x * down.z, right.x * down.y - right.y * down.x)
    }
    var rightWay: DiscWay { DiscWay(x: Double(right.x), y: Double(right.y), z: Double(right.z)) }
    var downWay: DiscWay { DiscWay(x: Double(down.x), y: Double(down.y), z: Double(down.z)) }

    /// Puts a flat picture into space and onto the screen: its point `middle` comes to (x, y), `lift` in front of that;
    /// the eye is `far` away.
    func place(middle: CGPoint, lift: CGFloat, far: CGFloat, x: CGFloat, y: CGFloat) -> ProjectionTransform {
        let n = out
        let cx: CGFloat = -right.x * middle.x - down.x * middle.y + n.x * lift
        let cy: CGFloat = -right.y * middle.x - down.y * middle.y + n.y * lift
        let cz: CGFloat = -right.z * middle.x - down.z * middle.y + n.z * lift
        var m = ProjectionTransform()
        m.m13 = -right.z / far
        m.m23 = -down.z / far
        m.m33 = 1 - cz / far
        m.m11 = right.x + x * m.m13
        m.m21 = down.x + x * m.m23
        m.m31 = cx + x * m.m33
        m.m12 = right.y + y * m.m13
        m.m22 = down.y + y * m.m23
        m.m32 = cy + y * m.m33
        return m
    }

    /// Where a point (from the middle, along the picture's right and down) comes to on the screen.
    func point(_ u: CGFloat, _ v: CGFloat, lift: CGFloat, far: CGFloat, x: CGFloat, y: CGFloat) -> CGPoint {
        let n = out
        let px: CGFloat = right.x * u + down.x * v + n.x * lift
        let py: CGFloat = right.y * u + down.y * v + n.y * lift
        let pz: CGFloat = right.z * u + down.z * v + n.z * lift
        let k: CGFloat = 1 / max(0.05, 1 - pz / far)
        return CGPoint(x: x + px * k, y: y + py * k)
    }
}

/// A disc held in the room, `width` wide, its middle at (x, y): its label on one side, the rainbow on the other.
struct DiscInSpace: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    let yaw: CGFloat, pitch: CGFloat
    let x: CGFloat, y: CGFloat
    /// How much light plays on it (0 while it lies in the box).
    var light: Double = 1

    var body: some View {
        let turn = DiscTurn(yaw: yaw, pitch: pitch)
        // A disc is 120 mm wide and 1.2 mm thick.
        let far = width * 3, thick = width * 0.01
        let facing = turn.out.z
        ZStack(alignment: .topLeading) {
            rim(turn, far: far, thick: thick).opacity(light > 0 ? 1 : 0)
            if facing > 0.012 {
                let side = width / ShelfInfo.discEdge
                GameDisc(game: game, size: side)
                    .overlay { shine(turn) }
                    .projectionEffect(turn.place(middle: CGPoint(x: side * ShelfInfo.discMiddle.x, y: side * ShelfInfo.discMiddle.y), lift: thick / 2, far: far, x: x, y: y))
            } else if facing < -0.012 {
                DiscUnderside(turn: turn, size: width, blue: isBlue)
                    .projectionEffect(turn.place(middle: CGPoint(x: width / 2, y: width / 2), lift: -thick / 2, far: far, x: x, y: y))
            }
        }
    }

    /// The console's CDs are blue underneath, its DVDs silver. A CD holds no more than 360,000 sectors.
    private var isBlue: Bool {
        let kind = (game.fileName as NSString).pathExtension.lowercased()
        return kind == "bin" || kind == "cue" || kind == "iso" && game.size > 0 && game.size <= 360_000 * 2048
    }

    private func shine(_ turn: DiscTurn) -> some View {
        let hole = width * ShelfInfo.discHole
        return Group {
            if let image = DiscPainter.gloss(right: turn.rightWay, down: turn.downWay, size: 56) {
                Image(uiImage: image).resizable().interpolation(.high)
                    .mask { Circle().strokeBorder(Color.black, lineWidth: (width - hole) / 2) }
                    .frame(width: width, height: width)
                    .opacity(light)
            }
        }
    }

    /// Its edge: the disc again and again from its back to its front.
    private func rim(_ turn: DiscTurn, far: CGFloat, thick: CGFloat) -> some View {
        let n = turn.out
        let seen = thick * sqrt(max(0, 1 - n.z * n.z))
        let layers = min(26, max(2, Int((seen / 0.7).rounded(.up)) + 1))
        let r = width / 2, inner = width * ShelfInfo.discHole / 2
        return Canvas { context, _ in
            for i in 0..<layers {
                // (From the far side to the near one.)
                let part = CGFloat(i) / CGFloat(layers - 1) - 0.5
                let lift = thick * (n.z >= 0 ? part : -part)
                var ring = Path(), edge = Path()
                for k in 0..<96 {
                    let a = CGFloat(k) / 96 * 2 * .pi
                    let p = turn.point(cos(a) * r, sin(a) * r, lift: lift, far: far, x: x, y: y)
                    if k == 0 { edge.move(to: p) } else { edge.addLine(to: p) }
                }
                edge.closeSubpath()
                ring.addPath(edge)
                for k in 0..<48 {
                    let a = CGFloat(k) / 48 * 2 * .pi
                    let p = turn.point(cos(a) * inner, sin(a) * inner, lift: lift, far: far, x: x, y: y)
                    if k == 0 { ring.move(to: p) } else { ring.addLine(to: p) }
                }
                ring.closeSubpath()
                let white = 0.42 + 0.34 * Double(1 - abs(part) * 1.4)
                context.fill(ring, with: .color(Color(white: white)), style: FillStyle(eoFill: true))
                context.stroke(edge, with: .color(Color(white: min(1, white + 0.12))), lineWidth: 0.6)
            }
        }
    }
}

/// The side that is read. DiscOptics.h works out the light; the parts round the hole are drawn here.
private struct DiscUnderside: View {
    let turn: DiscTurn
    let size: CGFloat
    let blue: Bool

    var body: some View {
        ZStack {
            if let image = DiscPainter.underside(right: turn.rightWay, down: turn.downWay, blue: blue, size: 176) {
                Image(uiImage: image).resizable().interpolation(.high)
            }
            // Where the tracks begin, and the mirror inside that.
            ring(from: 0.30, to: 0.385).foregroundStyle(Color.black.opacity(0.24))
            ring(from: 0.383, to: 0.388).foregroundStyle(Color.white.opacity(0.35))
            // Clear plastic round the hole, with the ridge that keeps discs in a stack apart.
            ring(from: ShelfInfo.discHole, to: 0.30).foregroundStyle(Color(white: blue ? 0.20 : 0.34))
            ring(from: ShelfInfo.discHole, to: 0.30).foregroundStyle(LinearGradient(colors: [.white.opacity(0.42), .white.opacity(0.04), .white.opacity(0.22)], startPoint: .topLeading, endPoint: .bottomTrailing))
            ring(from: 0.255, to: 0.275).foregroundStyle(Color.white.opacity(0.22))
            ring(from: 0.275, to: 0.282).foregroundStyle(Color.black.opacity(0.30))
            // The rim has no tracks.
            ring(from: 0.975, to: 0.980).foregroundStyle(Color.white.opacity(0.18))
            ring(from: 0.980, to: 1).foregroundStyle(Color.black.opacity(0.20))
        }
        .frame(width: size, height: size)
        .mask { ring(from: ShelfInfo.discHole, to: 1) }
    }

    private func ring(from: CGFloat, to: CGFloat) -> some View {
        Circle().inset(by: size * (1 - to) / 2).strokeBorder(lineWidth: size * (to - from) / 2).frame(width: size, height: size)
    }
}

// MARK: - The case and where everything in it is

/// Everything that moves while a case is looked at. One value, so that it all moves together.
struct CasePose: VectorArithmetic {
    /// 0 on the shelf ... 1 in front of the player.
    var enter = 0.0
    /// The case open, and its disc out (0...1).
    var opened = 0.0, out = 0.0
    var zoom = 1.0, panX = 0.0, panY = 0.0
    /// How the case and the disc are turned.
    var yaw = 0.0, spin = 0.0, pitch = 0.0
    /// The manual out of its clips and in front of the player (0...1).
    var read = 0.0

    static let zero = CasePose(enter: 0, opened: 0, out: 0, zoom: 0, panX: 0, panY: 0, yaw: 0, spin: 0, pitch: 0, read: 0)
    private static func both(_ a: CasePose, _ b: CasePose, _ f: (Double, Double) -> Double) -> CasePose {
        CasePose(enter: f(a.enter, b.enter), opened: f(a.opened, b.opened), out: f(a.out, b.out), zoom: f(a.zoom, b.zoom),
                 panX: f(a.panX, b.panX), panY: f(a.panY, b.panY), yaw: f(a.yaw, b.yaw), spin: f(a.spin, b.spin), pitch: f(a.pitch, b.pitch), read: f(a.read, b.read))
    }
    static func + (a: CasePose, b: CasePose) -> CasePose { both(a, b, +) }
    static func - (a: CasePose, b: CasePose) -> CasePose { both(a, b, -) }
    mutating func scale(by k: Double) { self = Self.both(self, self) { v, _ in v * k } }
    var magnitudeSquared: Double {
        let a = enter * enter + opened * opened + out * out
        let b = zoom * zoom + panX * panX + panY * panY
        return a + b + yaw * yaw + spin * spin + pitch * pitch + read * read
    }
}

/// Where the case and its disc are on the screen.
struct CaseLayout {
    let size: CGSize
    /// The part of the screen between the buttons.
    let room: CGRect
    /// Where it stood on the shelf; empty: it only fades in.
    let from: CGRect
    /// The manual: a page's width / height, and whether two of them are side by side.
    var page: CGFloat = 0.7
    var two = false

    var closedWidth: CGFloat { min(room.width * 0.80, room.height * 0.97 / ShelfInfo.boxShape) }
    var openWidth: CGFloat { min(room.width * 0.475, closedWidth) }
    var discWidth: CGFloat { min(room.width * 0.88, room.height * 0.92) }

    private func mix(_ a: CGFloat, _ b: CGFloat, _ k: Double) -> CGFloat { a + (b - a) * CGFloat(k) }

    /// The case, or its tray when it is open.
    func box(_ p: CasePose) -> CGRect {
        let w = mix(closedWidth, openWidth, p.opened) * CGFloat(p.zoom)
        let x = room.midX + CGFloat(p.panX) + w / 2 * CGFloat(p.opened), y = room.midY + CGFloat(p.panY)
        let start = from.width > 1 ? from : CGRect(x: room.midX - closedWidth * 0.43, y: room.midY - closedWidth * 0.43 * ShelfInfo.boxShape,
                                                   width: closedWidth * 0.86, height: closedWidth * 0.86 * ShelfInfo.boxShape)
        let width = mix(start.width, w, p.enter), height = width * ShelfInfo.boxShape
        return CGRect(x: mix(start.midX, x, p.enter) - width / 2, y: mix(start.midY, y, p.enter) - height / 2, width: width, height: height)
    }

    /// The disc: in its tray, or held in front of it.
    func disc(_ p: CasePose) -> CGRect {
        let tray = box(p)
        let inside = tray.width * ShelfInfo.disc * ShelfInfo.discEdge
        let w = mix(inside, discWidth * CGFloat(p.zoom), p.out)
        let x = mix(tray.midX, room.midX + CGFloat(p.panX), p.out), y = mix(tray.midY, room.midY + CGFloat(p.panY), p.out)
        return CGRect(x: x - w / 2, y: y - w / 2, width: w, height: w)
    }

    /// The manual when it is open.
    var book: CGRect {
        // (Upright there is a slider under it.)
        let high = room.height - (two ? 0 : 40), wide = (room.width - (two ? 150 : 28)) / (two ? 2 : 1)
        let h = min(high, wide / page), w = h * page * (two ? 2 : 1)
        return CGRect(x: room.midX - w / 2, y: room.minY + (high - h) / 2, width: w, height: h)
    }
    /// Its front page: under the clips of the open case, or where the open manual has it.
    func manual(_ p: CasePose) -> CGRect {
        let tray = box(p), w = tray.width / ShelfInfo.boxOutline.width, h = w * ShelfInfo.boxPicture.height / ShelfInfo.boxPicture.width
        let b = ShelfInfo.booklet, o = ShelfInfo.boxOutline
        let there = CGRect(x: tray.minX - tray.width + (b.minX - o.minX) * w, y: tray.minY + (b.minY - o.minY) * h, width: b.width * w, height: b.height * h)
        let open = book, front = two ? CGRect(x: open.midX, y: open.minY, width: open.width / 2, height: open.height) : open
        return CGRect(x: mix(there.minX, front.minX, p.read), y: mix(there.minY, front.minY, p.read),
                      width: mix(there.width, front.width, p.read), height: mix(there.height, front.height, p.read))
    }

    /// How far it can be moved while it is larger than the screen.
    func limit(_ p: CasePose) -> CGSize {
        let z = CGFloat(p.zoom)
        guard z > 1.01 else { return .zero }
        var shown = CGSize(width: closedWidth, height: closedWidth * ShelfInfo.boxShape)
        if p.out > 0.5 {
            shown = CGSize(width: discWidth, height: discWidth)
        } else if p.opened > 0.5 {
            shown = CGSize(width: openWidth * 2, height: openWidth * ShelfInfo.boxShape)
        }
        let x: CGFloat = (shown.width * z - room.width) / 2 + room.width * 0.2
        let y: CGFloat = (shown.height * z - room.height) / 2 + room.height * 0.2
        return CGSize(width: max(0, x), height: max(0, y))
    }
}

/// Draws the case the way `pose` says.
private struct CaseScene: View, Animatable {
    let game: EmulatorModel.Game
    let layout: CaseLayout
    /// Changes with the game's manual.
    let manuals: Int
    /// The manual is open: its pages are drawn elsewhere.
    let reading: Bool
    var pose: CasePose
    var animatableData: CasePose {
        get { pose }
        set { pose = newValue }
    }

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        let box = layout.box(pose), disc = layout.disc(pose)
        let there = min(1, max(0, pose.enter)), out = min(1, max(0, pose.out)), read = min(1, max(0, pose.read))
        ZStack(alignment: .topLeading) {
            Color.black.opacity(0.95 * there)
            RadialGradient(colors: [glow.opacity(0.42), .clear], center: .center, startRadius: 10, endRadius: layout.room.height * 0.62)
                .frame(width: layout.room.height * 1.24, height: layout.room.height * 1.24)
                .position(x: layout.room.midX, y: layout.room.midY)
                .opacity(there)
            Group {
                if pose.opened > 0.0005 {
                    OpenBox(game: game, width: box.width, opened: min(1, CGFloat(pose.opened)), discInside: out <= 0.0005, manualOut: read > 0.0005)
                        .offset(x: box.minX, y: box.minY)
                        .opacity(1 - 0.86 * max(out, read))
                } else {
                    BoxInSpace(game: game, width: box.width, yaw: CGFloat(pose.yaw), x: box.midX, y: box.midY)
                }
            }
            .opacity(layout.from.width > 1 ? 1 : there)
            if out > 0.0005 {
                DiscInSpace(game: game, width: disc.width, yaw: CGFloat(pose.spin), pitch: CGFloat(pose.pitch), x: disc.midX, y: disc.midY, light: out)
            }
            if read > 0.0005, !reading, let cover = Manuals.cover(game.id) {
                let page = layout.manual(pose)
                Image(uiImage: cover).resizable()
                    .frame(width: page.width, height: page.height)
                    .shadow(color: .black.opacity(0.55), radius: 16 * read, y: 10 * read)
                    .position(x: page.midX, y: page.midY)
            }
        }
        .frame(width: layout.size.width, height: layout.size.height, alignment: .topLeading)
        .clipped()
    }
}

/// Calls back for every picture the screen shows, until told that it is enough.
private final class FrameClock: NSObject, ObservableObject {
    private var link: CADisplayLink?
    private var step: ((Double) -> Bool)?
    func run(_ step: @escaping (Double) -> Bool) {
        stop()
        self.step = step
        let link = CADisplayLink(target: self, selector: #selector(tick(_:)))
        link.add(to: .main, forMode: .common)
        self.link = link
    }
    var isRunning: Bool { link != nil }
    func stop() { link?.invalidate(); link = nil; step = nil }
    @objc private func tick(_ link: CADisplayLink) {
        if step?(min(0.05, max(0.001, link.targetTimestamp - link.timestamp))) != true { stop() }
    }
}

// MARK: - Looking at it

/// A game's case up close: turn it, zoom in to read it, open it, take the disc out and spin it.
struct CaseView: View {
    @ObservedObject var model: EmulatorModel
    let looking: EmulatorModel.Looking
    let size: CGSize
    let insets: EdgeInsets

    private enum Stage { case closed, open, disc, manual }
    @State private var stage = Stage.closed
    @State private var pose: CasePose
    /// Something is on its way by itself; it isn't disturbed.
    @State private var busy = true
    @State private var dragFrom: CasePose?
    @State private var dragStart = CGSize.zero
    @State private var pinchFrom: CasePose?
    /// The manual once it is out, and whether its pages are there already.
    @State private var reading: ManualReading?
    @State private var pagesOpen = false
    @ObservedObject private var manuals = Manuals.shared
    @StateObject private var clock = FrameClock()
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    init(model: EmulatorModel, looking: EmulatorModel.Looking, size: CGSize, insets: EdgeInsets) {
        self.model = model; self.looking = looking; self.size = size; self.insets = insets
        _pose = State(initialValue: CasePose(yaw: Double(looking.yaw)))
    }

    private var game: EmulatorModel.Game { looking.game }
    private var wide: Bool { size.width > size.height }
    private var padded: Bool { model.controllerName != nil }
    private var layout: CaseLayout {
        let top = insets.top + (wide ? 14 : 64), bottom = insets.bottom + (wide ? (padded ? 90 : 66) : 118)
        return CaseLayout(size: size, room: CGRect(x: 0, y: top, width: size.width, height: max(100, size.height - top - bottom)), from: looking.from,
                          page: reading?.book.shape ?? 0.7, two: wide)
    }
    private static let most = 6.0
    private var zoomed: Bool { pose.zoom > 1.02 }

    var body: some View {
        ZStack(alignment: .topLeading) {
            CaseScene(game: game, layout: layout, manuals: manuals.version, reading: pagesOpen, pose: pose)
                .environment(\.closeUp, true)
                .allowsHitTesting(false)
            Color.clear.contentShape(Rectangle())
                .gesture(taps)
                .simultaneousGesture(moves)
                .accessibilityElement()
                .accessibilityLabel(spoken)
                .accessibilityAddTraits(.isImage)
                .accessibilityAction(.escape) { back() }
            // So that the buttons can be read with print behind them.
            LinearGradient(stops: shade, startPoint: .top, endPoint: .bottom)
                .opacity(zoomed ? 1 : 0).allowsHitTesting(false)
            if pagesOpen, let reading {
                ManualPagesView(reading: reading, two: wide, frame: layout.book)
                    .frame(width: size.width, height: size.height)
                    .id(wide)
            }
            controls
                .opacity(pose.enter > 0.5 ? 1 : 0)
        }
        .frame(width: size.width, height: size.height)
        .foregroundStyle(.white)
        .onAppear {
            MenuSounds.play(.turn)
            move(0.5) { $0.enter = 1; $0.yaw = nearest(pose.yaw, 0, every: 360) }
        }
        .onDisappear { clock.stop(); manuals.asking = false }
        .onChange(of: manuals.version) { _, _ in
            // It was taken away while it was open.
            if stage == .manual, !Manuals.has(game.id) { pagesOpen = false; reading = nil; pose.read = 0; stage = .open; busy = false }
        }
        .confirmationDialog("No manual in this case yet", isPresented: $manuals.asking, titleVisibility: .visible) {
            ManualButtons(game: game)
        } message: { Text(Manuals.problem == nil ? "Look it up on your page with manuals, or add a PDF." : "Add a PDF. To look manuals up, put the address of a page that lists them into Settings, Covers and manuals.") }
        .onReceive(MenuPad.shared.closeUp) { pressed($0) }
        .onReceive(MenuPad.shared.spin) { by in
            guard !busy, model.fitting == nil else { return }
            clock.stop()
            if stage == .closed { pose.yaw += Double(by) } else if stage == .disc { pose.spin += Double(by) * 1.4 }
        }
        // Turned to its other way: what was larger than the screen may be out of it.
        .onChange(of: size) { _, _ in pose.panX = 0; pose.panY = 0; pose.zoom = 1 }
    }

    private var shade: [Gradient.Stop] {
        let top: CGFloat = wide ? 0.26 : 0.17, low: CGFloat = wide ? 0.72 : 0.80
        return [Gradient.Stop(color: Color.black.opacity(0.7), location: 0), Gradient.Stop(color: Color.clear, location: top),
                Gradient.Stop(color: Color.clear, location: low), Gradient.Stop(color: Color.black.opacity(0.8), location: 0.94)]
    }

    private var spoken: String {
        switch stage {
        case .closed: return "\(game.name), the closed case"
        case .open: return "\(game.name), the open case with its disc"
        case .disc: return "\(game.name), the disc, \(showsLabel ? "label side" : "shiny side")"
        case .manual: return "\(game.name), the manual"
        }
    }
    private var showsLabel: Bool { cos(pose.spin * .pi / 180) >= 0 }

    // MARK: Buttons

    private var controls: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                Button { leave() } label: { RoundIcon(symbol: "xmark") }.buttonStyle(.plain).accessibilityLabel("Back to the shelf")
                Text(game.name).font(.system(size: 16, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.7)
                    .frame(maxWidth: .infinity)
                    .shadow(color: .black.opacity(0.7), radius: 3)
                    // (Held sideways the case reaches up to here, and so does a manual that is zoomed in.)
                    .opacity(wide || stage == .manual ? 0 : 1)
                Menu { ArtButtons(model: model, game: game) } label: { RoundIcon(symbol: "photo.badge.plus") }
                    .accessibilityLabel("Cover, disc label and manual")
            }
            .padding(.top, insets.top + 10)
            Spacer(minLength: 0)
            if wide && padded { PadHints(hints: hints).padding(.bottom, 6) }
            if stage == .manual {
                if let reading, pagesOpen { ManualControls(reading: reading, two: wide) { putManualBack() } }
            } else {
                buttons
            }
        }
        .padding(.leading, max(insets.leading, 18))
        .padding(.trailing, max(insets.trailing, 18))
        .padding(.bottom, insets.bottom + (wide ? 8 : 18))
    }

    private var buttons: some View {
        VStack(spacing: 0) {
            if !wide && !zoomed {
                Text(hint).font(.system(size: 13, weight: .medium)).foregroundStyle(.white.opacity(0.62))
                    .multilineTextAlignment(.center).padding(.bottom, 12)
                    .shadow(color: .black.opacity(0.8), radius: 3)
            }
            HStack(spacing: 10) {
                switch stage {
                case .closed:
                    big("Turn over", "arrow.triangle.2.circlepath") { turnOver() }
                    big("Open", "book") { open() }
                case .open:
                    big("Close", "xmark.rectangle.portrait") { close() }.accessibilityLabel("Close the case")
                    big("Manual", "book") { takeManual() }.accessibilityLabel("Take out the manual")
                    big("Disc", "opticaldisc") { takeOut() }.accessibilityLabel("Take out the disc")
                case .disc:
                    big("Turn over", "arrow.triangle.2.circlepath") { turnOver() }
                    big("Put back", "tray.and.arrow.down") { putIn() }
                case .manual:
                    EmptyView()
                }
                Button { toggleZoom(at: nil) } label: { RoundIcon(symbol: zoomed ? "minus.magnifyingglass" : "plus.magnifyingglass") }
                    .buttonStyle(.plain)
                    .accessibilityLabel(zoomed ? "Zoom out" : "Zoom in")
            }
            .frame(maxWidth: 460)
        }
    }

    private var hint: String {
        switch stage {
        case .closed: return "Drag to turn it, pinch to zoom."
        case .open: return "Tap the disc or the manual to take it out."
        case .disc: return "Drag to spin it, pinch to zoom."
        case .manual: return ""
        }
    }

    private var hints: [PadHints.Hint] {
        let s = MenuPad.shared.signs
        if stage == .manual {
            return [PadHints.Hint(signs: [s.tabLeft, s.tabRight], text: "Turn the page"), PadHints.Hint(signs: [s.star], text: "Zoom"), PadHints.Hint(signs: [s.back], text: "Put back")]
        }
        let main = stage == .closed ? "Open" : stage == .open ? "Disc" : "Put back"
        var all = [PadHints.Hint(signs: [s.select], text: main), PadHints.Hint(signs: [s.star], text: zoomed ? "Zoom out" : "Zoom in"), PadHints.Hint(signs: [s.back], text: "Back")]
        if stage != .open { all.insert(contentsOf: [PadHints.Hint(signs: [s.turn], text: "Turn over"), PadHints.Hint(signs: [s.stick], text: "Spin")], at: 1) } else { all.insert(PadHints.Hint(signs: [s.turn], text: "Manual"), at: 1) }
        return all
    }

    private func big(_ title: String, _ symbol: String, _ act: @escaping () -> Void) -> some View {
        Button(action: act) {
            Label(title, systemImage: symbol)
                .font(.system(size: 16, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.75)
                .padding(.horizontal, 8)
                .frame(maxWidth: .infinity).frame(height: wide ? 44 : 50)
                .contentShape(Capsule())
                .modifier(Glass(shape: Capsule()))
        }
        .buttonStyle(.plain)
    }

    // MARK: Fingers

    private var taps: some Gesture {
        SpatialTapGesture(count: 2).exclusively(before: SpatialTapGesture()).onEnded { value in
            switch value {
            case .first(let twice): toggleZoom(at: twice.location)
            case .second(let once): tapped(once.location)
            }
        }
    }

    private func tapped(_ p: CGPoint) {
        guard !busy else { return }
        if clock.isRunning { clock.stop(); return }
        let disc = layout.disc(pose)
        let onDisc = hypot(p.x - disc.midX, p.y - disc.midY) < disc.width / 2
        switch stage {
        case .closed:
            if layout.box(pose).insetBy(dx: -20, dy: -20).contains(p) { turnOver() }
        case .open:
            if onDisc { takeOut() } else if layout.manual(pose).contains(p) { takeManual() } else if p.x < layout.box(pose).minX { close() }
        case .disc:
            if onDisc { turnOver() } else { putIn() }
        case .manual: break
        }
    }

    private var moves: some Gesture {
        DragGesture(minimumDistance: 5)
            .onChanged { value in
                guard !busy else { dragFrom = nil; return }
                // (Two fingers zoom; when one of them is lifted the other goes on from there.)
                guard pinchFrom == nil else { dragFrom = nil; return }
                if dragFrom == nil { clock.stop(); dragFrom = pose; dragStart = value.translation }
                guard let was = dragFrom else { return }
                let dx = Double(value.translation.width - dragStart.width), dy = Double(value.translation.height - dragStart.height)
                if zoomed {
                    pose.panX = was.panX + dx; pose.panY = was.panY + dy
                } else if stage == .closed {
                    pose.yaw = was.yaw + dx * 0.6
                } else if stage == .disc {
                    pose.spin = was.spin + dx * 0.62
                    pose.pitch = min(55, max(-55, was.pitch - dy * 0.35))
                }
            }
            .onEnded { value in
                guard dragFrom != nil else { return }
                dragFrom = nil
                guard !busy, pinchFrom == nil else { return }
                if zoomed { settle(); return }
                coast(Double(value.velocity.width) * 0.6)
            }
            .simultaneously(with: MagnifyGesture(minimumScaleDelta: 0.01)
                .onChanged { value in
                    guard !busy else { return }
                    if pinchFrom == nil { clock.stop(); pinchFrom = pose }
                    guard let was = pinchFrom else { return }
                    zoom(was, to: was.zoom * Double(value.magnification), at: value.startLocation)
                }
                .onEnded { _ in
                    guard pinchFrom != nil else { return }
                    pinchFrom = nil
                    if !busy { settle() }
                })
    }

    /// Larger or smaller, with the point under the fingers staying where it is. The case straightens up on the way.
    private func zoom(_ was: CasePose, to wanted: Double, at point: CGPoint) {
        let z = min(Self.most, max(0.85, wanted)), k = z / max(was.zoom, 0.01)
        let px = Double(point.x - layout.room.midX), py = Double(point.y - layout.room.midY)
        pose.zoom = z
        pose.panX = px - (px - was.panX) * k
        pose.panY = py - (py - was.panY) * k
        if stage == .closed {
            pose.yaw = was.yaw + (nearest(was.yaw, 0, every: 90) - was.yaw) * min(1, max(0, (z - 1) / 0.4))
        }
    }

    private func toggleZoom(at point: CGPoint?) {
        guard !busy else { return }
        clock.stop()
        if zoomed { move(0.4) { $0.zoom = 1; $0.panX = 0; $0.panY = 0 }; return }
        let was = pose, middle = CGPoint(x: layout.room.midX, y: layout.room.midY)
        zoom(was, to: 2.6, at: point ?? middle)
        let to = held(pose)
        pose = was
        move(0.4) { $0 = to }
    }

    /// Back onto the screen after moving or zooming.
    private func settle() {
        let to = held(pose)
        guard to != pose else { return }
        move(0.3, wait: false) { $0 = to }
    }
    private func held(_ p: CasePose) -> CasePose {
        var p = p
        guard p.zoom > 1.06 else { p.zoom = 1; p.panX = 0; p.panY = 0; return p }
        let most = layout.limit(p)
        p.panX = min(max(p.panX, -Double(most.width)), Double(most.width))
        p.panY = min(max(p.panY, -Double(most.height)), Double(most.height))
        return p
    }

    /// Goes on turning when it is let go, slower and slower. (Not an animation: a finger can catch it on the way.)
    private func coast(_ speed: Double) {
        guard stage == .closed || stage == .disc, abs(speed) > 40, !reduceMotion else { return }
        if abs(speed) > 260 { MenuSounds.play(.turn) }
        var now = min(1500, max(-1500, speed))
        let disc = stage == .disc
        clock.run { dt in
            if disc { pose.spin += now * dt } else { pose.yaw += now * dt }
            // The disc is let go in the air and runs longer.
            now *= exp(-dt * (disc ? 1.1 : 3.2))
            return abs(now) > 5
        }
    }

    // MARK: What can be done with it

    /// The turn nearest to `yaw` that is `side` plus any number of times `every`.
    private func nearest(_ yaw: Double, _ side: Double, every: Double) -> Double { side + every * ((yaw - side) / every).rounded() }

    /// Changes the pose smoothly; `then` afterwards.
    private func move(_ time: Double, wait: Bool = true, _ change: (inout CasePose) -> Void, then: (() -> Void)? = nil) {
        clock.stop()
        var to = pose
        change(&to)
        if wait { busy = true }
        let real = reduceMotion ? min(time, 0.2) : time
        withAnimation(.timingCurve(0.3, 0, 0.15, 1, duration: real)) { pose = to }
        guard wait || then != nil else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + real + 0.02) {
            if let then { then() } else { busy = false }
        }
    }

    private func turnOver() {
        guard !busy, stage == .closed || stage == .disc else { return }
        MenuSounds.play(.turn)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
        let disc = stage == .disc
        let now = disc ? pose.spin : pose.yaw
        let front = cos(now * .pi / 180) >= 0
        var goal = nearest(now, front ? 180 : 0, every: 360)
        // (Always on the same way round, so that turning over twice is once round.)
        if goal <= now { goal += 360 }
        move(disc ? 0.9 : 0.7) { p in
            if disc { p.spin = goal; p.pitch = 0 } else { p.yaw = goal }
        }
    }

    private func open() {
        guard !busy, stage == .closed else { return }
        let straight = nearest(pose.yaw, 0, every: 360)
        let ready = abs(straight - pose.yaw) < 0.5 && !zoomed
        move(ready ? 0.01 : 0.4, { $0.yaw = straight; $0.zoom = 1; $0.panX = 0; $0.panY = 0 }, then: {
            MenuSounds.play(.pull)
            UIImpactFeedbackGenerator(style: .rigid).impactOccurred()
            stage = .open
            move(0.75) { $0.opened = 1; $0.spin = 0; $0.pitch = 0 }
        })
    }

    private func close() {
        guard !busy, stage == .open else { return }
        stage = .closed
        move(0.65, { $0.opened = 0; $0.zoom = 1; $0.panX = 0; $0.panY = 0 }, then: {
            MenuSounds.play(.put)
            UIImpactFeedbackGenerator(style: .rigid).impactOccurred()
            busy = false
        })
    }

    private func takeOut() {
        guard !busy, stage == .open else { return }
        MenuSounds.play(.pull)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
        stage = .disc
        // It comes out a little tipped, so that the light runs over it.
        move(0.75) { $0.out = 1; $0.zoom = 1; $0.panX = 0; $0.panY = 0; $0.spin = 14; $0.pitch = 6 }
    }

    private func putIn() {
        guard !busy, stage == .disc else { return }
        stage = .open
        let flat = nearest(pose.spin, 0, every: 360)
        move(0.7, { $0.out = 0; $0.spin = flat; $0.pitch = 0; $0.zoom = 1; $0.panX = 0; $0.panY = 0 }, then: {
            MenuSounds.play(.put)
            UIImpactFeedbackGenerator(style: .light).impactOccurred()
            pose.spin = 0
            busy = false
        })
    }

    /// The manual out of its clips and open. Without one: asks for it.
    private func takeManual() {
        guard !busy, stage == .open else { return }
        guard Manuals.has(game.id) else { manuals.asking = true; return }
        busy = true
        let file = Manuals.file(game.id)
        Task { @MainActor in
            let book = await Task.detached(priority: .userInitiated) { ManualBook(file) }.value
            guard let book, stage == .open else {
                busy = false
                if stage == .open { manuals.trouble = "This manual can't be read any more. Remove it and add it again." }
                return
            }
            reading = ManualReading(book)
            book.load(0, width: 1800)
            stage = .manual
            MenuSounds.play(.pull)
            UIImpactFeedbackGenerator(style: .light).impactOccurred()
            move(0.6, { $0.read = 1; $0.zoom = 1; $0.panX = 0; $0.panY = 0 }, then: { pagesOpen = stage == .manual; busy = false })
        }
    }

    private func putManualBack() {
        guard !busy, stage == .manual else { return }
        pagesOpen = false
        stage = .open
        move(0.55, { $0.read = 0 }, then: {
            MenuSounds.play(.put)
            UIImpactFeedbackGenerator(style: .light).impactOccurred()
            reading = nil
            busy = false
        })
    }

    /// One step back: the disc into its tray, the case closed, back to the shelf.
    private func back() {
        guard !busy else { return }
        if zoomed { toggleZoom(at: nil); return }
        switch stage {
        case .manual: if reading?.zoomed == true { reading?.toggleZoom() } else { putManualBack() }
        case .disc: putIn()
        case .open: close()
        case .closed: leave()
        }
    }

    /// Back to the shelf from wherever it is.
    private func leave() {
        guard !busy else { return }
        let home = { [stage] in
            move(stage == .closed ? 0.4 : 0.35, { p in
                p.enter = 0
                p.zoom = 1; p.panX = 0; p.panY = 0
                p.yaw = nearest(p.yaw, Double(looking.yaw), every: 360)
            }, then: {
                MenuSounds.play(.put)
                model.looking = nil
            })
        }
        guard stage != .closed else { home(); return }
        let flat = nearest(pose.spin, 0, every: 360)
        pagesOpen = false
        move(0.45, { $0.out = 0; $0.read = 0; $0.opened = 0; $0.spin = flat; $0.pitch = 0; $0.zoom = 1; $0.panX = 0; $0.panY = 0 }, then: { stage = .closed; home() })
    }

    // MARK: Controller

    private func pressed(_ press: MenuPad.Press) {
        guard model.fitting == nil else { return }
        let first = !press.held
        if stage == .manual { turnPages(press); return }
        switch press.key {
        case .select:
            guard first, press.take() else { return }
            switch stage {
            case .closed: open()
            case .open: takeOut()
            case .disc: putIn()
            case .manual: break
            }
        case .back: if first, press.take() { back() }
        case .turn: if first, press.take() { if stage == .open { takeManual() } else { turnOver() } }
        case .star: if first, press.take() { toggleZoom(at: nil) }
        case .left, .right, .up, .down:
            guard press.take(), !busy else { return }
            if zoomed {
                let step = 46.0
                var to = pose
                if press.key == .left { to.panX += step }
                if press.key == .right { to.panX -= step }
                if press.key == .up { to.panY += step }
                if press.key == .down { to.panY -= step }
                let end = held(to)
                move(0.14, wait: false) { $0 = end }
            } else if press.key == .left || press.key == .right, stage != .open {
                let by = press.key == .left ? -30.0 : 30.0, disc = stage == .disc
                move(0.16, wait: false) { p in if disc { p.spin += by } else { p.yaw += by } }
            } else if stage == .disc {
                let by = press.key == .up ? 8.0 : -8.0
                move(0.16, wait: false) { p in p.pitch = min(55, max(-55, p.pitch + by)) }
            }
        default: break
        }
    }

    /// The controller while the manual is open.
    private func turnPages(_ press: MenuPad.Press) {
        guard press.take(), !busy, let reading else { return }
        let first = !press.held
        switch press.key {
        case .left: if reading.zoomed { reading.move(x: -70, y: 0) } else { reading.flip(-1) }
        case .right: if reading.zoomed { reading.move(x: 70, y: 0) } else { reading.flip(1) }
        case .up: reading.move(x: 0, y: -70)
        case .down: reading.move(x: 0, y: 70)
        case .tabLeft: reading.flip(-1)
        case .tabRight, .select: reading.flip(1)
        case .star: if first { reading.toggleZoom() }
        case .back: if first { back() }
        case .turn: break
        }
    }
}

/// What is under the open manual: where in it you are, and the way back into the case.
private struct ManualControls: View {
    @ObservedObject var reading: ManualReading
    let two: Bool
    let putBack: () -> Void

    var body: some View {
        if two {
            HStack(spacing: 12) {
                back.frame(width: 140)
                slider
                zoom
            }
        } else {
            VStack(spacing: 12) {
                slider
                HStack(spacing: 10) {
                    arrow("chevron.left", "Page before", -1)
                    back
                    arrow("chevron.right", "Next page", 1)
                    zoom
                }
            }
        }
    }

    private var text: String {
        let n = reading.book.count, at = reading.leaf + 1
        return two && at > 1 && at < n ? "Pages \(at) and \(at + 1) of \(n)" : "Page \(at) of \(n)"
    }

    private var slider: some View {
        HStack(spacing: 12) {
            Text(text).font(.system(size: 13, weight: .semibold).monospacedDigit()).lineLimit(1).fixedSize()
            Slider(value: Binding(get: { Double(reading.leaf) }, set: { reading.go(to: Int($0.rounded())) }), in: 0...Double(max(1, reading.book.count - 1)))
                .tint(ThemeStore.paleGlow)
                .disabled(reading.book.count < 2)
                .accessibilityLabel("Page")
                .accessibilityValue(text)
        }
        // (Zoomed in, the paper is behind it.)
        .opacity(reading.zoomed ? 0 : 1)
        .allowsHitTesting(!reading.zoomed)
    }

    private var back: some View {
        Button(action: putBack) {
            Label("Put back", systemImage: "tray.and.arrow.down")
                .font(.system(size: 16, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.75)
                .padding(.horizontal, 8)
                .frame(maxWidth: .infinity).frame(height: two ? 44 : 50)
                .contentShape(Capsule())
                .modifier(Glass(shape: Capsule()))
        }
        .buttonStyle(.plain)
    }

    private func arrow(_ symbol: String, _ label: String, _ by: Int) -> some View {
        Button { reading.flip(by) } label: { RoundIcon(symbol: symbol) }.buttonStyle(.plain).accessibilityLabel(label)
    }

    private var zoom: some View {
        Button { reading.toggleZoom() } label: { RoundIcon(symbol: reading.zoomed ? "minus.magnifyingglass" : "plus.magnifyingglass") }
            .buttonStyle(.plain)
            .accessibilityLabel(reading.zoomed ? "Zoom out" : "Zoom in")
    }
}

// MARK: - Pictures for the case

/// What can be done about a game's cover, its disc's label and its manual, for a menu.
struct ArtButtons: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    var body: some View {
        Menu { choices(disc: false) } label: { Label("Cover", systemImage: "photo") }
        Menu { choices(disc: true) } label: { Label("Disc label", systemImage: "opticaldisc") }
        Menu { ManualButtons(game: game) } label: { Label("Manual", systemImage: "book") }
    }

    @ViewBuilder private func choices(disc: Bool) -> some View {
        Button { model.choosePicture(for: game, disc: disc, files: false) } label: { Label("Choose from Photos", systemImage: "photo.on.rectangle") }
        Button { model.choosePicture(for: game, disc: disc, files: true) } label: { Label("Choose from Files", systemImage: "folder") }
        if CoverFinder.problem(with: CoverFinder.address(disc: disc)) == nil {
            Button { model.findPictures(for: [game], disc: disc, replace: true, tell: false) } label: { Label("Look up", systemImage: "arrow.down.circle") }
        }
        if GameArt.canAdjust(game.id, disc: disc) {
            Button { model.adjustPicture(of: game, disc: disc) } label: { Label("Line up again", systemImage: "arrow.up.left.and.down.right.magnifyingglass") }
        }
        if GameArt.has(disc ? GameArt.discName(game.id) : GameArt.coverName(game.id)) {
            Button(role: .destructive) {
                if disc { GameArt.removeDisc(game.id) } else { GameArt.removeCover(game.id) }
                model.artChanged()
            } label: { Label("Remove", systemImage: "xmark.circle") }
        }
    }
}
