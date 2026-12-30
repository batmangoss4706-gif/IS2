import SwiftUI
import UIKit

// The other way to show the games: the camera goes right up to one shelf, where the boxes stand
// side by side with their backs to the player. A glowing bar goes through them; tapping one pulls
// it out, turns it round and tells about the game.

private var glow: Color { ThemeStore.glow }
private var paleGlow: Color { ThemeStore.paleGlow }

/// Sizes for a screen. `big` is how it looks at the shelf; from the TV the same shelf is `zoom`
/// times smaller and further down.
struct SpineMetrics {
    let size: CGSize, topInset: CGFloat
    var wide: Bool { size.width > size.height }
    private var side: ShelfInfo.Side { wide ? ShelfInfo.wide : ShelfInfo.tall }

    // ShelfClose.jpg, in its own pixels: its size, where boxes stand, the shelf's front edge, a box's height.
    static let picture = CGSize(width: 1179, height: 2700)
    private static let pictureBase: CGFloat = 1309.5, pictureEdge: CGFloat = 1407.0, pictureBox: CGFloat = 767.7
    /// A box's thickness for its width.
    static let thickness: CGFloat = 0.1587

    var height: CGFloat { wide ? min(200, size.height * 0.51) : min(size.width * 0.667, size.height * 0.31) }
    var width: CGFloat { height / ShelfInfo.boxShape }
    var depth: CGFloat { width * Self.thickness }
    var pitch: CGFloat { depth + 1 }
    /// Extra room on both sides of the chosen box.
    var gap: CGFloat { depth * 0.42 }
    var base: CGFloat { wide ? 62 + height + 20 : topInset + height * 1.42 }
    var pictureScale: CGFloat { height / Self.pictureBox }
    var pictureTop: CGFloat { base - Self.pictureBase * pictureScale }
    var edge: CGFloat { base + (Self.pictureEdge - Self.pictureBase) * pictureScale }

    private var roomScale: CGFloat { max(size.width / side.roomSize.width, size.height / side.roomSize.height) }
    private var rowScale: CGFloat { size.width / side.rowSize.width }
    var homeBase: CGFloat { side.seam * roomScale + side.base * rowScale }
    var zoom: CGFloat { height / (side.box * rowScale * ShelfInfo.boxShape) }

    /// Where the cabinet's own top board ends; above it the TV's part of the room goes on.
    var ceiling: CGFloat { base - side.base * rowScale * zoom }

    /// The place in a row of `count` boxes that is in the middle of the screen while box `at` is
    /// chosen. A short row stays put; a long one moves, but never leaves half a shelf empty.
    func camera(at: CGFloat, count: Int) -> CGFloat {
        let last = CGFloat(max(0, count - 1)), half = (size.width / 2 - depth - 14) / pitch
        return last <= 2 * half ? last / 2 : min(max(at, half), last - half)
    }
    /// Where the middle of box `i` is when box `at` is chosen.
    func x(_ i: Int, at: CGFloat, count: Int) -> CGFloat {
        let place = CGFloat(i), d = place - at
        return size.width / 2 + (place - camera(at: at, count: count)) * pitch + gap * min(max(d, -1), 1)
    }
}

/// The back of a game's box: a strip of its cover with the name along it.
struct GameSpine: View {
    let game: EmulatorModel.Game
    let width: CGFloat, height: CGFloat
    /// GameSpine.png has a little room around the box. Parts of the picture (0...1).
    private static let outline = CGRect(x: 0.0968, y: 0.0133, width: 0.8065, height: 0.9735)
    private static let paper = CGRect(x: 0.1613, y: 0.1427, width: 0.6774, height: 0.8296)
    /// Where a sleeve that goes round the box is: also over the part with the mark.
    private static let sleeve = CGRect(x: 0.1613, y: 0.0300, width: 0.6774, height: 0.9423)

    @Environment(\.themeVersion) private var themeVersion
    @Environment(\.artVersion) private var artVersion
    @Environment(\.closeUp) private var closeUp
    var body: some View {
        let _ = (themeVersion, artVersion)
        let sleeve = GameArt.print(GameArt.spineName(game.id), closeUp: closeUp)
        let w = width / Self.outline.width, h = height / Self.outline.height
        let pw = Self.paper.width * w + 1, ph = Self.paper.height * h + 1
        ZStack(alignment: .topLeading) {
            if sleeve == nil { ZStack {
                GamePrint(game: game, showTitle: false).frame(width: pw, height: ph).clipped()
                LinearGradient(stops: [.init(color: .black.opacity(0.8), location: 0.45), .init(color: .black.opacity(0.12), location: 0.85)], startPoint: .top, endPoint: .bottom)
                Text(game.name)
                    .font(.system(size: width * 0.47, weight: .bold)).lineLimit(1).minimumScaleFactor(0.55)
                    .foregroundStyle(.white).shadow(color: .black.opacity(0.7), radius: 1.5)
                    .frame(width: ph - width * 0.7, height: pw, alignment: .leading)
                    .rotationEffect(.degrees(90))
                    .frame(width: pw, height: ph)
            }
            .frame(width: pw, height: ph)
            .offset(x: Self.paper.minX * w - 0.5, y: Self.paper.minY * h - 0.5) }
            if let image = GameArt.bundled("GameSpine.png") { Image(uiImage: image).resizable().frame(width: w, height: h) }
            if let sleeve {
                SleevePrint(picture: sleeve, corner: width * 0.05)
                    .frame(width: Self.sleeve.width * w, height: Self.sleeve.height * h)
                    .offset(x: Self.sleeve.minX * w, y: Self.sleeve.minY * h)
            }
        }
        .frame(width: w, height: h, alignment: .topLeading)
        .offset(x: -Self.outline.minX * w, y: -Self.outline.minY * h)
        .frame(width: width, height: height, alignment: .topLeading)
    }
}

/// A closed box in space, turned by `yaw` degrees: 0 shows its cover, 90 its spine, 180 its back and 270
/// the side it opens at.
/// The point of it nearest to the player is always at its true size.
struct BoxInSpace: View, Animatable {
    let game: EmulatorModel.Game
    var width: CGFloat
    var yaw: CGFloat
    var x: CGFloat, y: CGFloat

    var animatableData: AnimatablePair<AnimatablePair<CGFloat, CGFloat>, AnimatablePair<CGFloat, CGFloat>> {
        get { AnimatablePair(AnimatablePair(width, yaw), AnimatablePair(x, y)) }
        set { width = newValue.first.first; yaw = newValue.first.second; x = newValue.second.first; y = newValue.second.second }
    }

    var body: some View {
        let h = width * ShelfInfo.boxShape, t = width * SpineMetrics.thickness
        let a = yaw * .pi / 180
        let s = sin(a), c = cos(a)
        let far = h * 3.2, back = -(width / 2 * abs(s) + t / 2 * abs(c))
        // A side can be seen when it faces the player's eye.
        let coverSide: CGFloat = c * far - t / 2 - back * c, spineSide: CGFloat = s * far - width / 2 - back * s
        let cover = coverSide > 0, spine = spineSide > 0
        let rearSide: CGFloat = -c * (far - back) - t / 2, openSide: CGFloat = -s * (far - back) - width / 2
        let rear = rearSide > 0, edge = openSide > 0
        ZStack(alignment: .topLeading) {
            if spine {
                GameSpine(game: game, width: t, height: h)
                    .colorMultiply(Color(white: 0.5 + 0.5 * Double(max(0, s))))
                    .projectionEffect(place(fromX: -width / 2, fromZ: -t / 2, alongX: 0, alongZ: 1, s: s, c: c, far: far, back: back, h: h))
            }
            if cover {
                GameBox(game: game, width: width, sharp: true)
                    .colorMultiply(Color(white: 0.55 + 0.45 * Double(max(0, c))))
                    .projectionEffect(place(fromX: -width / 2, fromZ: t / 2, alongX: 1, alongZ: 0, s: s, c: c, far: far, back: back, h: h))
            }
            if edge {
                GameEdge(width: t, height: h)
                    .colorMultiply(Color(white: 0.5 + 0.5 * Double(max(0, -s))))
                    .projectionEffect(place(fromX: width / 2, fromZ: t / 2, alongX: 0, alongZ: -1, s: s, c: c, far: far, back: back, h: h))
            }
            if rear {
                GameBack(game: game, width: width)
                    .colorMultiply(Color(white: 0.55 + 0.45 * Double(max(0, -c))))
                    .projectionEffect(place(fromX: width / 2, fromZ: -t / 2, alongX: -1, alongZ: 0, s: s, c: c, far: far, back: back, h: h))
            }
        }
    }

    /// Puts a flat side in space and onto the screen. Its top left corner is at (fromX, fromZ)
    /// seen from the box's middle, and its width goes along (alongX, alongZ).
    private func place(fromX: CGFloat, fromZ: CGFloat, alongX: CGFloat, alongZ: CGFloat,
                       s: CGFloat, c: CGFloat, far: CGFloat, back: CGFloat, h: CGFloat) -> ProjectionTransform {
        let px = fromX * c + fromZ * s, pz = -fromX * s + fromZ * c + back
        let ux = alongX * c + alongZ * s, uz = -alongX * s + alongZ * c
        var m = ProjectionTransform()
        m.m13 = -uz / far
        m.m23 = 0
        m.m33 = 1 - pz / far
        m.m11 = ux + x * m.m13
        m.m21 = 0
        m.m31 = px + x * m.m33
        m.m12 = y * m.m13
        m.m22 = 1
        m.m32 = -h / 2 + y * m.m33
        return m
    }
}

/// The shelf seen from close by, with the boxes on it. `at` is the place in the row that is in
/// the middle of the screen, `landed` how far a new game has dropped (0...1).
private struct ShelfRun: View, Animatable {
    let games: [EmulatorModel.Game]
    let metrics: SpineMetrics
    let out: UUID?
    let new: Set<UUID>
    let paused: Set<UUID>
    let picture: Bool
    var at: CGFloat
    var landed: CGFloat

    var animatableData: AnimatablePair<CGFloat, CGFloat> {
        get { AnimatablePair(at, landed) }
        set { at = newValue.first; landed = newValue.second }
    }

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        let m = metrics
        let camera: CGFloat = m.camera(at: at, count: games.count)
        let lightX: CGFloat = m.size.width / 2 + (at - camera) * m.pitch - m.depth * 1.7
        ZStack(alignment: .topLeading) {
            background(camera).opacity(picture ? 1 : 0)
            if !games.isEmpty { shadows(camera) }
            // The light under the chosen box.
            Ellipse().fill(glow.opacity(games.isEmpty ? 0 : 0.75)).frame(width: m.depth * 3.4, height: m.height * 0.05)
                .blur(radius: 9).offset(x: lightX, y: m.base - m.height * 0.02)
            ForEach(Array(visible), id: \.self) { i in
                let game = games[i]
                let near: CGFloat = max(0, 1 - abs(CGFloat(i) - at))
                let drop: CGFloat = new.contains(game.id) ? landed : 1
                let left: CGFloat = m.x(i, at: at, count: games.count) - m.depth / 2
                let above: CGFloat = (1 - drop) * m.height * 0.8
                let top: CGFloat = m.base - m.height + near * 2 - above
                let seen: Double = out == game.id ? 0 : Double(min(1, max(0, drop * 1.6)))
                GameSpine(game: game, width: m.depth, height: m.height)
                    .overlay(Color.black.opacity(0.14 * Double(1 - near)))
                    .overlay { shade(beside: CGFloat(i) - at, near: near) }
                    .overlay(alignment: .bottom) {
                        if paused.contains(game.id) { Circle().fill(paleGlow).frame(width: 7, height: 7).shadow(color: glow, radius: 5).padding(.bottom, 9) }
                    }
                    .scaleEffect(1 + 0.055 * near, anchor: .bottom)
                    .shadow(color: .black.opacity(0.65 * Double(near)), radius: 7, x: -3, y: 3)
                    .opacity(seen)
                    .offset(x: left, y: top)
            }
        }
        .frame(width: m.size.width, height: m.size.height, alignment: .topLeading)
    }

    /// The whole row's shadow: on the wall behind it, to the left (the lamp is on the right), and on
    /// the wood in front, where the boxes keep the light of the wall away.
    private func shadows(_ camera: CGFloat) -> some View {
        let m = metrics
        let first: CGFloat = m.x(0, at: at, count: games.count) - m.depth / 2
        let last: CGFloat = m.x(games.count - 1, at: at, count: games.count) + m.depth / 2
        let left = max(first, -60), right = min(last, m.size.width + 60), wide = max(1, right - left)
        let front = max(6, m.edge - m.base)
        return ZStack(alignment: .topLeading) {
            Rectangle().fill(Color.black.opacity(0.72))
                .frame(width: wide, height: m.height * 0.96).blur(radius: 13)
                .offset(x: left - m.height * 0.09, y: m.base - m.height * 0.95)
            LinearGradient(colors: [.black.opacity(0.78), .black.opacity(0.28), .clear], startPoint: .top, endPoint: .bottom)
                .frame(width: wide + m.depth * 0.6, height: front * 0.82).blur(radius: 3)
                .offset(x: left - m.depth * 0.5, y: m.base - 3)
        }
        .opacity(Double(landed) * 0.8 + 0.2)
        .allowsHitTesting(false)
    }

    /// Light on one spine: little at the top under the board and down at the wood, rounded at its
    /// edges, and in the shadow of the chosen box if it stands next to that.
    private func shade(beside d: CGFloat, near: CGFloat) -> some View {
        let next = Double(max(0, 1 - abs(abs(d) - 1)) * (d < 0 ? 1 : 0.55))
        return ZStack {
            LinearGradient(stops: [.init(color: .black.opacity(0.26 - 0.18 * Double(near)), location: 0), .init(color: .clear, location: 0.20),
                                   .init(color: .clear, location: 0.78), .init(color: .black.opacity(0.36), location: 1)], startPoint: .top, endPoint: .bottom)
            LinearGradient(stops: [.init(color: .black.opacity(0.34), location: 0), .init(color: .clear, location: 0.28),
                                   .init(color: .white.opacity(0.11), location: 0.72), .init(color: .black.opacity(0.16), location: 1)], startPoint: .leading, endPoint: .trailing)
            LinearGradient(colors: [.black.opacity(0.62 * next), .clear], startPoint: d < 0 ? .trailing : .leading, endPoint: d < 0 ? .leading : .trailing)
        }
        .clipShape(RoundedRectangle(cornerRadius: 2))
    }

    private var visible: Range<Int> {
        let middle = metrics.camera(at: at, count: games.count)
        let half = metrics.size.width / 2 / metrics.pitch * (picture ? 1 : metrics.zoom) + 2
        let from = max(0, Int((middle - half).rounded(.down))), to = min(games.count, Int((middle + half).rounded(.up)) + 1)
        return from..<max(from, to)
    }

    /// The picture again and again, every other one mirrored, so that there is no seam.
    private func background(_ camera: CGFloat) -> some View {
        let m = metrics
        let w = SpineMetrics.picture.width * m.pictureScale, h = SpineMetrics.picture.height * m.pictureScale
        let shift = (camera * m.pitch).truncatingRemainder(dividingBy: 2 * w)
        let count = Int((m.size.width / w).rounded(.up)) + 4
        return HStack(spacing: -1) {                                  // (overlapping a little: no hairlines)
            ForEach(0..<count, id: \.self) { i in
                if let image = GameArt.bundled("ShelfClose.jpg") {
                    Image(uiImage: image).resizable().frame(width: w + 1, height: h).scaleEffect(x: i % 2 == 0 ? 1 : -1)
                }
            }
        }
        .fixedSize()
        .offset(x: m.size.width / 2 - 2.5 * w - shift, y: m.pictureTop)
        .frame(width: m.size.width, height: m.size.height, alignment: .topLeading)
        .mask(alignment: .bottom) { Rectangle().frame(height: max(0, m.size.height - m.ceiling)) }
        .clipped()
    }
}

struct SpineShelf: View {
    @ObservedObject var model: EmulatorModel
    let games: [EmulatorModel.Game]
    let featured: EmulatorModel.Game
    /// The TV's channel, if there are others.
    let channel: Int?
    /// The board of the cabinet, and which way the camera went to get there.
    let row: ShelfRow
    let goingDown: Bool
    /// To the next board down (true) or up.
    let goOn: (Bool) -> Void
    let shelf: Bool
    /// The game whose disc is on its way.
    let playing: UUID?
    let size: CGSize
    let topInset: CGFloat
    @Binding var selected: Int
    @Binding var picked: EmulatorModel.Game?
    let play: (EmulatorModel.Game, CGRect, CGFloat) -> Void
    let remove: (EmulatorModel.Game) -> Void

    @State private var drag: CGFloat = 0
    @State private var landed: CGFloat = 1
    /// New games that have already dropped into their place. (They come on the first board: it may have to be gone to first.)
    @State private var greeted: Set<UUID> = []
    private struct Arrival: Equatable { let new: Set<UUID>; let row: ShelfRow }
    @State private var pulled = false
    @State private var pulledFrom: CGFloat = 0
    @State private var turn: CGFloat = 0
    @State private var turning: CGFloat = 0
    /// How far round the box is when it stands on the shelf: 90, or whole turns more or less, so that it doesn't unwind.
    @State private var home: CGFloat = 90
    /// What the controller is at while a box is out.
    private enum Spot { case play, putBack, trophies }
    @State private var spot = Spot.play
    private var padded: Bool { model.controllerName != nil }

    private var m: SpineMetrics { SpineMetrics(size: size, topInset: topInset) }
    private var at: CGFloat { min(max(CGFloat(selected) + drag, -0.45), CGFloat(max(games.count, 1)) - 0.55) }

    var body: some View {
        let m = self.m
        ZStack(alignment: .topLeading) {
            // From the TV down to the shelf and up to it.
            RoomView(model: model, games: [], featured: featured, shelf: false, out: nil, size: size, topInset: topInset, still: true, channel: channel,
                     open: { _, _ in }, remove: { _ in })
                .scaleEffect(shelf ? m.zoom : 1, anchor: UnitPoint(x: 0.5, y: m.homeBase / max(size.height, 1)))
                .offset(y: shelf ? m.base - m.homeBase : 0)
                .allowsHitTesting(false)
            ShelfRun(games: games, metrics: m, out: picked?.id, new: model.arrived, paused: model.waiting, picture: shelf, at: at, landed: landed)
                .scaleEffect(shelf ? 1 : 1 / m.zoom, anchor: UnitPoint(x: 0.5, y: m.base / max(size.height, 1)))
                .offset(y: shelf ? 0 : m.homeBase - m.base)
                .allowsHitTesting(false)
                .id(row)
                .transition(.asymmetric(insertion: .move(edge: goingDown ? .bottom : .top), removal: .move(edge: goingDown ? .top : .bottom)))
            LinearGradient(stops: [.init(color: .clear, location: 0.5), .init(color: .black.opacity(0.55), location: 0.66), .init(color: .black.opacity(0.88), location: 0.85)],
                           startPoint: .top, endPoint: .bottom)
                .opacity(shelf && !m.wide ? 1 : 0).allowsHitTesting(false)
            Color.clear.contentShape(Rectangle())
                .gesture(slide)
                .onTapGesture { tapped($0) }
                .allowsHitTesting(shelf && picked == nil)
                .accessibilityHidden(true)
            if let game = picked { info(game) }
        }
        .frame(width: size.width, height: size.height, alignment: .topLeading)
        .clipped()
        .onChange(of: Arrival(new: model.arrived, row: row), initial: true) { _, now in
            guard let i = games.firstIndex(where: { now.new.contains($0.id) && !greeted.contains($0.id) }) else { return }
            greeted.formUnion(now.new)
            selected = i
            landed = 0
            // After the camera has come down.
            withAnimation(.spring(response: 0.42, dampingFraction: 0.62).delay(1.55)) { landed = 1 }
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.78) { UIImpactFeedbackGenerator(style: .medium).impactOccurred(); MenuSounds.play(.put) }
        }
        .onChange(of: shelf) { _, on in if !on { picked = nil; pulled = false } }
        .onChange(of: Int(at.rounded())) { _, _ in if shelf && picked == nil { MenuSounds.play(.move) } }
        .onReceive(MenuPad.shared.menu) { pressed($0) }
        .onReceive(MenuPad.shared.spin) { if picked != nil && pulled && model.looking == nil { turn += $0 } }
        .onChange(of: games.count) { _, n in if selected >= n { selected = max(0, n - 1) } }
    }

    // MARK: Going through the row

    private var slide: some Gesture {
        DragGesture(minimumDistance: 8)
            .onChanged { drag = -$0.translation.width / m.pitch }
            .onEnded { value in
                // Up or down: another board of the cabinet.
                if abs(value.translation.height) > 60, abs(value.translation.height) > abs(value.translation.width) * 1.4 {
                    withAnimation(.spring(response: 0.3, dampingFraction: 0.9)) { drag = 0 }
                    goOn(value.translation.height < 0)
                    return
                }
                let to = CGFloat(selected) - value.predictedEndTranslation.width / m.pitch
                withAnimation(.spring(response: 0.42, dampingFraction: 0.85)) {
                    selected = min(max(Int(to.rounded()), 0), max(0, games.count - 1))
                    drag = 0
                }
            }
    }

    /// The controller: along the row, and what can be done with the box that is out.
    private func pressed(_ press: MenuPad.Press) {
        guard shelf, playing == nil, !games.isEmpty else { return }
        let first = !press.held
        guard let game = picked else {
            switch press.key {
            case .left, .right:
                guard press.take() else { return }
                let to = selected + (press.key == .right ? 1 : -1)
                guard games.indices.contains(to) else { if first { MenuSounds.play(.end) }; return }
                UISelectionFeedbackGenerator().selectionChanged()
                withAnimation(.spring(response: 0.3, dampingFraction: 0.86)) { selected = to }
            case .select: if first, press.take() { pull(min(max(selected, 0), games.count - 1)) }
            default: break
            }
            return
        }
        guard pulled, first else { return }
        func go(_ to: Spot) { MenuSounds.play(to == spot ? .end : .move); spot = to }
        switch press.key {
        case .left: if press.take() { go(.play) }
        case .right: if press.take() { go(.putBack) }
        case .down: if press.take() { go(.trophies) }
        case .up: if press.take() { go(.play) }
        case .turn: if press.take() { turnOver() }
        case .star: if press.take() { star(game) }
        case .back: if press.take() { putBack() }
        case .select:
            guard press.take() else { return }
            switch spot {
            case .play: start(game)
            case .putBack: putBack()
            case .trophies: model.showingTrophies = game
            }
        default: break
        }
    }

    private func start(_ game: EmulatorModel.Game) {
        if model.canContinue(game) { MenuSounds.play(.start); model.resume(game) } else { play(game, shown, facing) }
    }

    private func star(_ game: EmulatorModel.Game) {
        let on = !model.isFavorite(game)
        model.setFavorite(game, on)
        MenuSounds.play(on ? .pull : .put)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
    }

    private func place(_ i: Int) -> CGFloat { m.x(i, at: at, count: games.count) }

    private func tapped(_ p: CGPoint) {
        guard p.y > m.base - m.height * 1.15, p.y < m.edge + 20 else { return }
        let nearest = games.indices.min { abs(place($0) - p.x) < abs(place($1) - p.x) }
        guard let i = nearest, abs(place(i) - p.x) < m.pitch else { return }
        pull(i)
    }

    // MARK: One game, pulled out

    private func pull(_ i: Int) {
        guard picked == nil, games.indices.contains(i) else { return }
        pulledFrom = place(i)
        pulled = false
        turn = 0; turning = 0; home = 90; spot = .play
        picked = games[i]
        MenuSounds.play(.pull)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
        withAnimation(.spring(response: 0.4, dampingFraction: 0.85)) { selected = i; drag = 0 }
        DispatchQueue.main.async { withAnimation(.spring(response: 0.62, dampingFraction: 0.8)) { pulled = true } }
    }
    private func putBack() {
        // (It may have a new place meanwhile: a star less, and the row is another one.)
        if let i = games.firstIndex(where: { $0.id == picked?.id }) { selected = i }
        pulledFrom = place(selected)
        home = 90 + 360 * ((yaw - 90) / 360).rounded()
        MenuSounds.play(.put)
        withAnimation(.spring(response: 0.45, dampingFraction: 0.9)) { pulled = false }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.42) { if !pulled { picked = nil } }
    }

    /// The pulled-out box: how wide it is and where its middle is.
    private var shown: CGRect {
        let w = m.wide ? size.height * 0.68 / ShelfInfo.boxShape : min(size.width * 0.5, size.height * 0.31 / ShelfInfo.boxShape)
        let h = w * ShelfInfo.boxShape
        let c = m.wide ? CGPoint(x: size.width * 0.30, y: size.height * 0.45) : CGPoint(x: size.width / 2, y: topInset + 22 + h / 2)
        return CGRect(x: c.x - w / 2, y: c.y - h / 2, width: w, height: h)
    }
    private var yaw: CGFloat { 24 + turn + turning }
    /// The same without whole turns (-180...180), for the way to the disc.
    private var facing: CGFloat { yaw - 360 * (yaw / 360).rounded() }

    /// To its other side, past the spine.
    private func turnOver() {
        let goal: CGFloat = abs(facing) < 90 ? 156 : 24
        var way = goal - facing
        way -= 360 * (way / 360).rounded()
        MenuSounds.play(.turn)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
        withAnimation(.spring(response: 0.75, dampingFraction: 0.82)) { turn += way }
    }

    /// The case up close: from where it is now.
    private func lookCloser(_ game: EmulatorModel.Game) {
        guard pulled, model.looking == nil else { return }
        turn = yaw - 24 - 360 * (yaw / 360).rounded(); turning = 0
        model.look(at: game, from: shown, yaw: facing)
    }

    private func closer(_ game: EmulatorModel.Game, on: Bool) -> some View {
        Button { lookCloser(game) } label: { RoundIcon(symbol: "plus.magnifyingglass") }
            .buttonStyle(.plain)
            .accessibilityLabel("Look at the case")
            .opacity(on ? 1 : 0)
            .allowsHitTesting(on)
    }

    private func info(_ game: EmulatorModel.Game) -> some View {
        let to = shown, near = m.width * 1.055
        // While its disc is on the way, only the dark room is left here.
        let here = playing != game.id, closeUp = model.looking != nil
        return ZStack(alignment: .topLeading) {
            Color.black.opacity(pulled ? 0.82 : 0).contentShape(Rectangle()).onTapGesture { putBack() }
            RadialGradient(colors: [glow.opacity(0.5), .clear], center: .center, startRadius: 10, endRadius: to.height * 0.85)
                .frame(width: to.height * 1.7, height: to.height * 1.7)
                .position(x: to.midX, y: to.midY)
                .opacity(pulled ? 1 : 0).allowsHitTesting(false)
            BoxInSpace(game: game, width: pulled ? to.width : near, yaw: pulled ? yaw : home,
                       x: pulled ? to.midX : pulledFrom, y: pulled ? to.midY : m.base - near * ShelfInfo.boxShape / 2 + 2)
                .opacity(here && !closeUp ? 1 : 0)
                .allowsHitTesting(false)
            // Turning it with a finger, all the way round; a tap turns it over.
            Color.clear.contentShape(Rectangle())
                .frame(width: to.width * 1.35, height: to.height)
                .onTapGesture { turnOver() }
                .gesture(DragGesture(minimumDistance: 4)
                    .onChanged { if model.looking == nil { turning = $0.translation.width * 0.8 } }
                    .onEnded { value in
                        // (Two fingers brought it up close: it stays as it is here.)
                        guard model.looking == nil else { turning = 0; return }
                        let on = min(max((value.predictedEndTranslation.width - value.translation.width) * 0.8, -220), 220)
                        if abs(on) > 45 { MenuSounds.play(.turn) }
                        withAnimation(.spring(response: 0.8, dampingFraction: 0.95)) { turn += turning + on; turning = 0 }
                    })
                .simultaneousGesture(MagnifyGesture(minimumScaleDelta: 0.06).onChanged { if $0.magnification > 1 { lookCloser(game) } })
                .accessibilityElement()
                .accessibilityLabel("Game box")
                .accessibilityHint("Turns it over")
                .accessibilityAddTraits(.isButton)
                .accessibilityAction { turnOver() }
                .position(x: to.midX, y: to.midY)
            closer(game, on: pulled && here && !closeUp).position(x: min(to.maxX + 40, size.width - 40), y: to.maxY - 22)
            facts(game)
                .frame(width: m.wide ? min(size.width * 0.38, 330) : size.width - 42)
                .frame(maxHeight: .infinity, alignment: m.wide ? .center : .top)
                .padding(.top, m.wide ? 0 : to.maxY + 26)
                .padding(.bottom, m.wide ? size.height * 0.1 : 0)
                .offset(x: m.wide ? size.width * 0.5 : 21, y: pulled ? 0 : 26)
                .opacity(pulled && here ? 1 : 0)
                .allowsHitTesting(pulled && here)
        }
    }

    private func facts(_ game: EmulatorModel.Game) -> some View {
        let waiting = model.canContinue(game), favorite = model.isFavorite(game), own = model.ownSettings(game).count
        return VStack(alignment: .leading, spacing: 0) {
            HStack(alignment: .top, spacing: 10) {
                Text(game.name).font(.system(size: m.wide ? 25 : 30, weight: .bold)).tracking(-0.6).lineLimit(2).minimumScaleFactor(0.7)
                Spacer(minLength: 0)
                Button { star(game) } label: {
                    Image(systemName: favorite ? "star.fill" : "star").font(.system(size: 20, weight: .semibold))
                        .foregroundStyle(favorite ? paleGlow : Color.white.opacity(0.7))
                        .shadow(color: favorite ? glow : .clear, radius: 7)
                        .frame(width: 44, height: 38).contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel(favorite ? "Remove from favorites" : "Add to favorites")
            }
            LazyVGrid(columns: [GridItem(.flexible(), alignment: .leading), GridItem(.flexible(), alignment: .leading)], alignment: .leading, spacing: m.wide ? 9 : 14) {
                fact("Last played", game.lastPlayed.map { $0.formatted(.relative(presentation: .named)) } ?? "Not yet")
                fact("Time played", (game.secondsPlayed ?? 0) >= 60 ? EmulatorModel.timeText(game.secondsPlayed ?? 0) : "None yet")
                fact("Game ID", game.gameID.isEmpty ? "Unknown" : game.gameID)
                if let status = model.gameStatus(of: game) { fact("Status", status.name) }
                else { fact("Size", ByteCountFormatter.string(fromByteCount: game.size, countStyle: .file)) }
            }
            .padding(.top, m.wide ? 12 : 18)
            HStack(spacing: 10) {
                PlayButton(title: waiting ? "Continue" : "Play", height: m.wide ? 46 : 52) { start(game) }
                    .modifier(PadRing(on: padded && spot == .play, shape: Capsule()))
                Button(action: putBack) {
                    Text("Put back").font(.system(size: 17, weight: .semibold))
                        .frame(width: m.wide ? 104 : 116, height: m.wide ? 46 : 52)
                        .contentShape(Capsule())
                        .modifier(Glass(shape: Capsule()))
                }
                .buttonStyle(.plain)
                .modifier(PadRing(on: padded && spot == .putBack, shape: Capsule()))
                Menu {
                    if waiting { Button { play(game, shown, facing) } label: { Label("Start over", systemImage: "arrow.counterclockwise") } }
                    ShelfButtons(model: model, game: game)
                    Button { model.showingSettings = game } label: { Label(own == 0 ? "Settings for this game" : "Settings for this game (\(own) changed)", systemImage: "slider.horizontal.3") }
                    Button { model.showingStates = game } label: { Label("Save states", systemImage: "clock.arrow.circlepath") }
                    Button { model.showingTrophies = game } label: { Label("Achievements", systemImage: "trophy") }
                    Button { model.showingMods = game } label: { Label("Mods", systemImage: "puzzlepiece.extension") }
                    Button { lookCloser(game) } label: { Label("Look at the case", systemImage: "plus.magnifyingglass") }
                    ArtButtons(model: model, game: game)
                    Button(role: .destructive) { putBack(); remove(game) } label: { Label("Remove game", systemImage: "trash") }
                } label: { RoundIcon(symbol: "ellipsis") }
                .accessibilityLabel("More")
            }
            .padding(.top, m.wide ? 16 : 24)
            TrophyLine(trophies: model.trophies, game: game, height: m.wide ? 42 : 50) { model.showingTrophies = game }
                .modifier(PadRing(on: padded && spot == .trophies, shape: Capsule()))
                .padding(.top, 10)
        }
        .foregroundStyle(.white)
    }

    private func fact(_ title: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(title).font(.system(size: 12.5, weight: .medium)).foregroundStyle(.white.opacity(0.6))
            Text(value).font(.system(size: 15.5, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.7)
        }
        .accessibilityElement(children: .combine)
    }
}

/// The glowing bar under the shelf: an arrow at both ends (a tap goes one game on, holding keeps
/// going, faster and faster) and in between where in the row you are, which can be dragged.
struct GlowBar: View {
    let count: Int
    @Binding var selected: Int

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        HStack(spacing: 6) {
            HoldArrow(symbol: "chevron.left", label: "Previous game", enabled: selected > 0) { step(-1) }
            track
            HoldArrow(symbol: "chevron.right", label: "Next game", enabled: selected < count - 1) { step(1) }
        }
        .padding(5)
        .background(ThemeStore.shared.current == .original ? Color(red: 0.10, green: 0.05, blue: 0.20).opacity(0.72) : Color.black.opacity(0.66), in: Capsule())
        .overlay(Capsule().stroke(LinearGradient(colors: [paleGlow, glow], startPoint: .top, endPoint: .bottom), lineWidth: 1.6))
        .shadow(color: glow.opacity(0.85), radius: 7)
        .shadow(color: glow.opacity(0.55), radius: 20)
    }

    /// False at the end of the row.
    @discardableResult private func step(_ by: Int) -> Bool {
        let to = selected + by
        guard to >= 0, to < count else { return false }
        UISelectionFeedbackGenerator().selectionChanged()
        withAnimation(.spring(response: 0.3, dampingFraction: 0.86)) { selected = to }
        return true
    }

    private var track: some View {
        GeometryReader { g in
            let room = max(1, g.size.width - 26)
            let part = count > 1 ? CGFloat(min(max(selected, 0), count - 1)) / CGFloat(count - 1) : 0.5
            ZStack(alignment: .leading) {
                Capsule().fill(Color.white.opacity(0.16)).frame(width: room, height: 4).offset(x: 13)
                Capsule().fill(paleGlow).frame(width: max(4, room * part), height: 4).offset(x: 13).shadow(color: glow, radius: 5)
                Circle().fill(.white).frame(width: 16, height: 16).shadow(color: glow, radius: 8).shadow(color: glow, radius: 3)
                    .offset(x: 5 + room * part)
            }
            .frame(width: g.size.width, height: g.size.height, alignment: .leading)
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0).onChanged { value in
                guard count > 1 else { return }
                let to = Int(((value.location.x - 13) / room * CGFloat(count - 1)).rounded())
                if to != selected { step(min(max(to, 0), count - 1) - selected) }
            })
        }
        .frame(height: 46)
        .accessibilityElement()
        .accessibilityLabel("Game \(selected + 1) of \(count)")
        .accessibilityAdjustableAction { step($0 == .increment ? 1 : -1) }
    }
}

private struct HoldArrow: View {
    let symbol: String, label: String
    let enabled: Bool
    let step: () -> Bool
    @State private var down = false
    @State private var going: Task<Void, Never>?

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        Image(systemName: symbol)
            .font(.system(size: 19, weight: .bold))
            .foregroundStyle(enabled ? paleGlow : Color.white.opacity(0.25))
            .shadow(color: glow.opacity(enabled ? 1 : 0), radius: down ? 10 : 5)
            .frame(width: 58, height: 46)
            .background(glow.opacity(down ? 0.5 : 0.2), in: Capsule())
            .contentShape(Capsule())
            .scaleEffect(down ? 0.95 : 1)
            .animation(.easeOut(duration: 0.12), value: down)
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { _ in
                    guard !down else { return }
                    down = true
                    guard step() else { return }
                    going = Task { @MainActor in
                        try? await Task.sleep(nanoseconds: 380_000_000)
                        var wait: UInt64 = 170_000_000
                        while !Task.isCancelled, step() {
                            try? await Task.sleep(nanoseconds: wait)
                            wait = max(60_000_000, wait * 88 / 100)
                        }
                    }
                }
                .onEnded { _ in stop() })
            .onDisappear { stop() }
            .accessibilityElement()
            .accessibilityLabel(label)
            .accessibilityAddTraits(.isButton)
            .accessibilityAction { _ = step() }
    }
    private func stop() {
        down = false
        going?.cancel()
        going = nil
    }
}
