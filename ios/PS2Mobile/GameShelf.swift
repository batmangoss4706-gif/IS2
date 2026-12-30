import SwiftUI
import UIKit

/// The numbers that tie the shelf's pictures together. They come from the 3D scene the pictures
/// were made from; lengths are in the pictures' own pixels unless it says otherwise.
enum ShelfInfo {
    /// Everything about one way of holding the phone.
    struct Side {
        let room: String, roomSize: CGSize
        /// Where the cabinet's top ends in the room picture; the first shelf starts there.
        let seam: CGFloat
        let row: String, rowSize: CGSize
        /// In a row picture: where boxes stand, the middle of the shelf's front edge, and a box's width.
        let base: CGFloat, edge: CGFloat, box: CGFloat
        let columns: Int
        /// Part of the width that boxes may use (0...1).
        let from: CGFloat, to: CGFloat
        let console: String, consoleLit: String
        /// The disc slot in the close-up of the console, as parts of its size, and which way a disc
        /// in it goes: `out` of the slot and `up`, as parts of the picture's width.
        let slot: CGPoint, out: CGVector, up: CGVector
        let discRadius: CGFloat
    }
    static let tall = Side(room: "SceneLiving.jpg", roomSize: SceneInfo.tall, seam: 1400,
                           row: "ShelfRow.jpg", rowSize: CGSize(width: 1179, height: 543), base: 464.9, edge: 512.8, box: 269.7,
                           columns: 3, from: 0.015, to: 0.985, console: "SceneConsole.jpg", consoleLit: "SceneConsoleLit.jpg",
                           slot: CGPoint(x: 0.4088, y: 0.44677), out: CGVector(dx: -0.14011, dy: 0.01344), up: CGVector(dx: 0, dy: -0.17417), discRadius: 1.16)
    static let wide = Side(room: "SceneLivingWide.jpg", roomSize: SceneInfo.wide, seam: 630,
                           row: "ShelfRowWide.jpg", rowSize: CGSize(width: 1704, height: 338), base: 288.8, edge: 318.5, box: 167.5,
                           columns: 6, from: 0.135, to: 0.985, console: "SceneConsoleWide.jpg", consoleLit: "SceneConsoleWideLit.jpg",
                           slot: CGPoint(x: 0.33181, y: 0.38454), out: CGVector(dx: -0.06625, dy: 0.0062), up: CGVector(dx: 0, dy: -0.08039), discRadius: 1.16)

    /// GameBox.png, BoxTray.png and BoxInside.png all show a closed box's outline with a little room
    /// around it. Parts of the picture (0...1): the box itself, and its paper with the art.
    static let boxPicture = CGSize(width: 660, height: 916)
    static let boxOutline = CGRect(x: 0.0354, y: 0.0383, width: 0.9292, height: 0.9362)
    static let paper = CGRect(x: 0.059, y: 0.1245, width: 0.882, height: 0.8362)
    /// Where a sleeve that goes round the box is: also over the strip with the mark.
    static let sleeve = CGRect(x: 0.059, y: 0.0535, width: 0.882, height: 0.9072)
    /// A box's height for its width, and a disc's width for its box's.
    static let boxShape: CGFloat = 1.3968
    static let disc: CGFloat = 0.889
    /// In GameDisc.png there is a little room round the disc: how wide the disc itself is, and where its middle is.
    static let discEdge: CGFloat = 0.975
    static let discMiddle = CGPoint(x: 0.5008, y: 0.5)
    /// Its hole and its clear middle, as parts of its width.
    static let discHole: CGFloat = 0.128, discHub: CGFloat = 0.379
    /// In BoxInside.png (parts of the picture): the booklet, and the two clips that hold it.
    static let booklet = CGRect(x: 0.1106, y: 0.1135, width: 0.7833, height: 0.7861)
    static let clips = [CGRect(x: 0.826, y: 0.238, width: 0.098, height: 0.117), CGRect(x: 0.826, y: 0.664, width: 0.098, height: 0.117)]
}

/// Goes up when a cover changes, so that every box shows the new one.
private struct ArtVersionKey: EnvironmentKey { static let defaultValue = 0 }
extension EnvironmentValues {
    var artVersion: Int {
        get { self[ArtVersionKey.self] }
        set { self[ArtVersionKey.self] = newValue }
    }
}

/// On while a box is looked at from close by: its print has to be as sharp as it can be.
private struct CloseUpKey: EnvironmentKey { static let defaultValue = false }
extension EnvironmentValues {
    var closeUp: Bool {
        get { self[CloseUpKey.self] }
        set { self[CloseUpKey.self] = newValue }
    }
}

/// What's printed on a game's box and disc: its cover, or a stand-in with its name.
struct GamePrint: View {
    let game: EmulatorModel.Game
    var fontSize: CGFloat = 13
    var showTitle = true
    /// For a box that is held up close.
    var sharp = false
    /// Which part stays when it isn't the paper's shape. On a box the bottom: the top is under the strip with the mark.
    var alignment = Alignment.center
    @Environment(\.artVersion) private var artVersion
    @Environment(\.closeUp) private var closeUp
    var body: some View {
        let _ = artVersion
        if let cover = sharp ? GameArt.print(GameArt.coverName(game.id), closeUp: closeUp) : GameArt.small(GameArt.coverName(game.id)) {
            Color.black.overlay(alignment: alignment) { Image(uiImage: cover).resizable().scaledToFill() }.clipped()
        } else {
            NameArt(title: game.name, shot: GameArt.small(GameArt.shotName(game.id)), showTitle: showTitle, fontSize: fontSize)
        }
    }
}

/// A picture made for the box, laid out so that the box itself is `width` wide.
private struct BoxPart<Under: View>: View {
    let name: String
    let width: CGFloat
    @ViewBuilder let under: Under
    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        let w = width / ShelfInfo.boxOutline.width
        let h = w * ShelfInfo.boxPicture.height / ShelfInfo.boxPicture.width
        let p = ShelfInfo.paper
        ZStack(alignment: .topLeading) {
            under
                .frame(width: p.width * w + 1, height: p.height * h + 1)
                .offset(x: p.minX * w - 0.5, y: p.minY * h - 0.5)
            if let image = GameArt.bundled(name) { Image(uiImage: image).resizable().frame(width: w, height: h) }
        }
        .frame(width: w, height: h, alignment: .topLeading)
        .offset(x: -ShelfInfo.boxOutline.minX * w, y: -ShelfInfo.boxOutline.minY * h)
        .frame(width: width, height: width * ShelfInfo.boxShape, alignment: .topLeading)
    }
}

/// A game as a closed box.
struct GameBox: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    var sharp = false
    @Environment(\.artVersion) private var artVersion
    @Environment(\.closeUp) private var closeUp
    var body: some View {
        let _ = artVersion
        if GameArt.has(GameArt.spineName(game.id)), let front = sharp ? GameArt.print(GameArt.coverName(game.id), closeUp: closeUp) : GameArt.small(GameArt.coverName(game.id)) {
            SleeveSide(picture: front, width: width)
        } else {
            BoxPart(name: "GameBox.png", width: width) { GamePrint(game: game, fontSize: width * 0.145, sharp: sharp, alignment: .bottom) }
        }
    }
}

/// The front or the back of a box whose sleeve goes all the way round.
private struct SleeveSide: View {
    let picture: UIImage
    let width: CGFloat
    var body: some View {
        let w = width / ShelfInfo.boxOutline.width, h = w * ShelfInfo.boxPicture.height / ShelfInfo.boxPicture.width
        let p = ShelfInfo.sleeve, o = ShelfInfo.boxOutline
        BoxPart(name: "GameBox.png", width: width) { Color.black }
            .overlay(alignment: .topLeading) {
                SleevePrint(picture: picture, corner: width * 0.008)
                    .frame(width: p.width * w, height: p.height * h)
                    .offset(x: (p.minX - o.minX) * w, y: (p.minY - o.minY) * h)
            }
    }
}

/// Printed paper behind the box's clear foil.
struct SleevePrint: View {
    let picture: UIImage
    let corner: CGFloat
    var body: some View {
        Image(uiImage: picture).resizable()
            .overlay {
                LinearGradient(stops: [.init(color: .white.opacity(0.13), location: 0), .init(color: .white.opacity(0.03), location: 0.42), .init(color: .black.opacity(0.10), location: 1)],
                               startPoint: .topLeading, endPoint: .bottomTrailing)
            }
            .clipShape(RoundedRectangle(cornerRadius: corner))
            .overlay { RoundedRectangle(cornerRadius: corner).strokeBorder(Color.white.opacity(0.12), lineWidth: 0.6) }
    }
}

/// The back of a closed box: the sleeve's, or one made from the last picture of the game.
struct GameBack: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    @Environment(\.artVersion) private var artVersion
    @Environment(\.closeUp) private var closeUp
    var body: some View {
        let _ = artVersion
        if let back = GameArt.print(GameArt.backName(game.id), closeUp: closeUp) {
            SleeveSide(picture: back, width: width)
        } else {
            BoxPart(name: "GameBox.png", width: width) { plain }
        }
    }

    private var plain: some View {
        VStack(alignment: .leading, spacing: width * 0.04) {
            Color.clear.aspectRatio(4 / 3, contentMode: .fit)
                .overlay { NameArt(title: game.name, shot: GameArt.small(GameArt.shotName(game.id)), showTitle: false) }
                .clipShape(RoundedRectangle(cornerRadius: width * 0.015))
            Text(game.name).font(.system(size: width * 0.085, weight: .bold)).tracking(-0.3).lineLimit(3).minimumScaleFactor(0.7)
            Text(game.gameID).font(.system(size: width * 0.05, weight: .medium)).opacity(0.6)
            Spacer(minLength: 0)
        }
        .foregroundStyle(.white)
        .padding(width * 0.05)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(LinearGradient(colors: [Color(white: 0.17), Color(white: 0.07)], startPoint: .top, endPoint: .bottom))
    }
}

/// The side a box opens at: leather, with the line between its two halves and the dent for a finger.
struct GameEdge: View {
    let width: CGFloat, height: CGFloat
    var body: some View {
        ZStack {
            Color(white: 0.09)
            if let leather = GameArt.leather() { Image(uiImage: leather).resizable().colorMultiply(Color(red: 0.62, green: 0.50, blue: 0.40)).opacity(0.8) }
            LinearGradient(stops: [.init(color: .black.opacity(0.65), location: 0), .init(color: .clear, location: 0.22), .init(color: .clear, location: 0.78), .init(color: .black.opacity(0.65), location: 1)],
                           startPoint: .leading, endPoint: .trailing)
            RoundedRectangle(cornerRadius: width * 0.18).fill(LinearGradient(colors: [.black.opacity(0.7), .black.opacity(0.35)], startPoint: .top, endPoint: .bottom))
                .overlay { RoundedRectangle(cornerRadius: width * 0.18).strokeBorder(Color.white.opacity(0.10), lineWidth: 0.6) }
                .frame(width: width * 0.62, height: height * 0.15)
            HStack(spacing: 0) {
                Color.black.opacity(0.85).frame(width: max(1, width * 0.05))
                Color.white.opacity(0.14).frame(width: max(0.5, width * 0.02))
            }
        }
        .frame(width: width, height: height)
        .clipShape(RoundedRectangle(cornerRadius: width * 0.12))
    }
}

/// A game's disc: with its own label, or made from its cover.
struct GameDisc: View {
    let game: EmulatorModel.Game
    let size: CGFloat
    @Environment(\.artVersion) private var artVersion
    @Environment(\.themeVersion) private var themeVersion
    @Environment(\.closeUp) private var closeUp
    var body: some View {
        let _ = (artVersion, themeVersion)
        ZStack {
            if let label = GameArt.print(GameArt.discName(game.id), closeUp: closeUp) {
                own(label)
            } else {
                GamePrint(game: game, showTitle: false, sharp: closeUp)
                    .frame(width: size * 0.985, height: size * 0.985)
                    .mask { Circle().strokeBorder(Color.black, lineWidth: size * 0.39) }
                if let image = GameArt.bundled("GameDisc.png") { Image(uiImage: image).resizable() }
            }
        }
        .frame(width: size, height: size)
    }

    /// The label is a square round the disc: its edge comes to lie on the disc's, its middle on the hole.
    private func own(_ label: UIImage) -> some View {
        let d = size * ShelfInfo.discEdge, hole = d * ShelfInfo.discHole
        return Image(uiImage: label).resizable()
            .overlay {
                LinearGradient(stops: [.init(color: .white.opacity(0.12), location: 0), .init(color: .white.opacity(0.02), location: 0.45), .init(color: .black.opacity(0.10), location: 1)],
                               startPoint: .topLeading, endPoint: .bottomTrailing)
            }
            .mask { Circle().strokeBorder(Color.black, lineWidth: (d - hole) / 2) }
            .overlay { Circle().strokeBorder(Color.white.opacity(0.30), lineWidth: max(0.5, d * 0.004)) }
            .overlay { Circle().stroke(Color.black.opacity(0.35), lineWidth: max(0.5, d * 0.004)).frame(width: hole, height: hole) }
            .frame(width: d, height: d)
            .position(x: size * ShelfInfo.discMiddle.x, y: size * ShelfInfo.discMiddle.y)
    }
}

/// The inside of a box's front: its manual under the two clips, or a plain booklet.
private struct InsideOfLid: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    let manualOut: Bool
    var body: some View {
        let w = width / ShelfInfo.boxOutline.width, h = w * ShelfInfo.boxPicture.height / ShelfInfo.boxPicture.width
        let b = ShelfInfo.booklet, o = ShelfInfo.boxOutline
        BoxPart(name: "BoxInside.png", width: width) { Color.clear }
            .overlay(alignment: .topLeading) {
                if let cover = Manuals.cover(game.id) {
                    ZStack(alignment: .topLeading) {
                        paper(cover)
                            .frame(width: b.width * w, height: b.height * h)
                            .offset(x: (b.minX - o.minX) * w, y: (b.minY - o.minY) * h)
                        // The clips are over the paper.
                        BoxPart(name: "BoxInside.png", width: width) { Color.clear }
                            .mask(alignment: .topLeading) {
                                ZStack(alignment: .topLeading) {
                                    clip(ShelfInfo.clips[0], w, h)
                                    clip(ShelfInfo.clips[1], w, h)
                                }
                            }
                    }
                }
            }
    }

    /// As large as its place; one that is wide instead of tall lies in the middle.
    private func front(_ cover: UIImage) -> some View {
        let shape = cover.size.width / max(cover.size.height, 1)
        let place = ShelfInfo.booklet.width * ShelfInfo.boxPicture.width / (ShelfInfo.booklet.height * ShelfInfo.boxPicture.height)
        let shown: CGFloat = shape > 0.62 && shape < 0.83 ? place : shape
        return Image(uiImage: cover).resizable()
            .aspectRatio(shown, contentMode: .fit)
            .overlay { LinearGradient(colors: [.black.opacity(0.10), .black.opacity(0.30)], startPoint: .topLeading, endPoint: .bottomTrailing) }
            .shadow(color: .black.opacity(0.7), radius: 2, x: 1, y: 1)
    }

    private func paper(_ cover: UIImage) -> some View {
        ZStack {
            // Its place, empty.
            LinearGradient(colors: [Color(white: 0.10), Color(white: 0.06)], startPoint: .top, endPoint: .bottom)
                .overlay { Rectangle().strokeBorder(Color.black.opacity(0.5), lineWidth: 1) }
            if !manualOut { front(cover) }
        }
    }

    private func clip(_ r: CGRect, _ w: CGFloat, _ h: CGFloat) -> some View {
        let o = ShelfInfo.boxOutline
        return RoundedRectangle(cornerRadius: w * 0.012).frame(width: r.width * w, height: r.height * h)
            .offset(x: (r.minX - o.minX) * w, y: (r.minY - o.minY) * h)
    }
}

/// A box lying open like a book (0: closed ... 1), `width` being its closed one's: the tray, and its front turned over to the left.
struct OpenBox: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    let opened: CGFloat
    let discInside: Bool
    /// Its manual is in the player's hands.
    var manualOut = false
    var body: some View {
        let height = width * ShelfInfo.boxShape
        let angle = 176 * Double(opened)
        ZStack(alignment: .topLeading) {
            if opened > 0 {
                BoxPart(name: "BoxTray.png", width: width) { Color.clear }
                if discInside {
                    GameDisc(game: game, size: width * ShelfInfo.disc)
                        .offset(x: width * (1 - ShelfInfo.disc) / 2, y: (height - width * ShelfInfo.disc) / 2)
                }
            }
            Group {
                if angle < 90 {
                    GameBox(game: game, width: width, sharp: true)
                } else {
                    InsideOfLid(game: game, width: width, manualOut: manualOut).scaleEffect(x: -1)
                }
            }
            .rotation3DEffect(.degrees(-angle), axis: (x: 0, y: 1, z: 0), anchor: .leading, perspective: 0.45)
        }
        .frame(width: width, height: height, alignment: .topLeading)
    }
}

private struct PullOut: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .scaleEffect(configuration.isPressed ? 1.05 : 1, anchor: .bottom)
            .brightness(configuration.isPressed ? 0.06 : 0)
            .animation(.easeOut(duration: 0.14), value: configuration.isPressed)
    }
}

/// One box standing on the shelf. A game that was just added drops into its place.
private struct ShelfBox: View {
    let game: EmulatorModel.Game
    let width: CGFloat
    let isNew: Bool
    let isPaused: Bool
    let isOut: Bool
    let isChosen: Bool
    let open: (CGRect) -> Void
    @State private var landed: Bool

    init(game: EmulatorModel.Game, width: CGFloat, isNew: Bool, isPaused: Bool, isOut: Bool, isChosen: Bool, open: @escaping (CGRect) -> Void) {
        self.game = game; self.width = width; self.isNew = isNew; self.isPaused = isPaused; self.isOut = isOut; self.isChosen = isChosen; self.open = open
        _landed = State(initialValue: !isNew)
    }

    var body: some View {
        let height = width * ShelfInfo.boxShape
        ZStack(alignment: .bottom) {
            // Its shadow: long and soft on the wall (the lamp is on the right), short and dark where it stands.
            Group {
                RoundedRectangle(cornerRadius: 4).fill(Color.black.opacity(0.62))
                    .frame(width: width * 0.98, height: height * 0.95).blur(radius: 9).offset(x: -width * 0.10, y: 2)
                Ellipse().fill(Color.black.opacity(0.75))
                    .frame(width: width * 1.10, height: width * 0.085).blur(radius: 3).offset(x: -width * 0.02, y: width * 0.035)
            }
            .opacity(isOut ? 0 : landed ? 1 : 0.15)
            GeometryReader { g in
                Button { open(g.frame(in: .global)) } label: {
                    GameBox(game: game, width: width)
                        .overlay {
                            // The board above keeps the lamp off the top, the wood is dark below.
                            LinearGradient(stops: [.init(color: .black.opacity(0.34), location: 0), .init(color: .clear, location: 0.22),
                                                   .init(color: .clear, location: 0.80), .init(color: .black.opacity(0.26), location: 1)],
                                           startPoint: .top, endPoint: .bottom)
                                .clipShape(RoundedRectangle(cornerRadius: width * 0.02))
                        }
                        .overlay(alignment: .bottom) { if isPaused { pausedTag } }
                        .contentShape(Rectangle())
                        .modifier(PadRing(on: isChosen, shape: RoundedRectangle(cornerRadius: width * 0.03)))
                }
                .buttonStyle(PullOut())
                .onReceive(MenuPad.shared.menu) { press in
                    if isChosen, press.key == .select, !press.held, press.take() { open(g.frame(in: .global)) }
                }
            }
            .frame(width: width, height: height)
            .opacity(landed && !isOut ? 1 : 0)
            .offset(y: landed ? 0 : -width * 1.1)
        }
        .frame(width: width, height: height)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(isPaused ? "\(game.name), can be continued" : game.name)
        .accessibilityAddTraits(.isButton)
        .accessibilityAction { open(.zero) }
        .onAppear {
            guard !landed else { return }
            // After the camera has come down to the shelf.
            withAnimation(.spring(response: 0.42, dampingFraction: 0.6).delay(1.55)) { landed = true }
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.78) { UIImpactFeedbackGenerator(style: .medium).impactOccurred(); MenuSounds.play(.put) }
        }
    }

    private var pausedTag: some View {
        Text("Continue").font(.system(size: 10.5, weight: .bold)).foregroundStyle(.white)
            .padding(.horizontal, 8).padding(.vertical, 3)
            .background(ThemeStore.shared.current == .original ? Color(red: 0.48, green: 0.27, blue: 0.95) : ThemeStore.badge, in: Capsule())
            .padding(.bottom, 8)
    }
}

/// The player has a real controller in hand: the one on the table is gone, only its stand is left. A piece of the
/// room without it, laid over the room; its edges are the same as what is under them.
struct EmptyStand: View {
    let stand: SceneInfo.Stand
    /// Of the whole room.
    let width: CGFloat, height: CGFloat
    let away: Bool
    static let fade = Animation.easeInOut(duration: 0.55)
    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        if let image = GameArt.bundled(stand.picture, matching: stand.room) {
            Image(uiImage: image).resizable()
                .frame(width: stand.part.width * width, height: stand.part.height * height)
                .offset(x: stand.part.minX * width, y: stand.part.minY * height)
                .opacity(away ? 1 : 0)
                .animation(Self.fade, value: away)
                .accessibilityHidden(true)
        }
    }
}

/// The room and, under the TV, the shelf with every game. `shelf` moves the camera between them.
struct RoomView: View {
    @ObservedObject var model: EmulatorModel
    let games: [EmulatorModel.Game]
    let featured: EmulatorModel.Game
    let shelf: Bool
    /// The game whose box is being opened.
    let out: UUID?
    let size: CGSize
    let topInset: CGFloat
    /// Only the picture, without boxes and scrolling (behind the other kind of shelf).
    var still = false
    /// The box the controller is at.
    var chosen: Int?
    /// The TV's channel, if there are others to switch to.
    var channel: Int?
    let open: (EmulatorModel.Game, CGRect) -> Void
    let remove: (EmulatorModel.Game) -> Void
    @State private var slides: [UIImage] = []

    static let pan = Animation.timingCurve(0.5, 0, 0.15, 1, duration: 0.95)

    private var wide: Bool { size.width > size.height }
    private var side: ShelfInfo.Side { wide ? ShelfInfo.wide : ShelfInfo.tall }
    private var roomScale: CGFloat { max(size.width / side.roomSize.width, size.height / side.roomSize.height) }
    private var seam: CGFloat { side.seam * roomScale }
    private var rowScale: CGFloat { size.width / side.rowSize.width }
    private var rowHeight: CGFloat { side.rowSize.height * rowScale }
    /// How far the camera goes down: until a strip of the cabinet's top is left under the title.
    private var drop: CGFloat { max(0, seam - topInset - (wide ? 84 : 92)) }
    private var rows: Int {
        let used = (games.count + side.columns - 1) / side.columns
        return max(used + 1, Int((size.height / rowHeight).rounded(.up)) + 1)
    }

    private var everything: some View {
        VStack(spacing: 0) {
            room.id("room")
            ForEach(0..<rows, id: \.self) { row($0) }
        }
        .frame(width: size.width)
    }

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        if still { everything.frame(width: size.width, height: size.height, alignment: .top) } else { scrolling }
    }

    private var scrolling: some View {
        ScrollViewReader { proxy in
            ScrollView(.vertical, showsIndicators: false) {
                everything
                .offset(y: shelf ? -drop : 0)
                .padding(.bottom, shelf ? -drop : 0)
            }
            .scrollDisabled(!shelf)
            .onChange(of: chosen) { _, i in
                guard shelf, let i else { return }
                MenuPad.scroll(to: CGFloat(max(0, i / side.columns - (wide ? 0 : 1))) * rowHeight)
            }
            .onChange(of: shelf) { _, on in
                if !on { withAnimation(Self.pan) { proxy.scrollTo("room", anchor: .top) } }
            }
        }
        .frame(width: size.width, height: size.height)
    }

    private var room: some View {
        let w = side.roomSize.width * roomScale, h = side.roomSize.height * roomScale
        let tv = wide ? SceneInfo.tvWide : SceneInfo.tvTall
        let stand = wide ? SceneInfo.standWide : SceneInfo.standTall, away = model.controllerName != nil
        return ZStack(alignment: .topLeading) {
            if let image = GameArt.bundled(side.room) { Image(uiImage: image).resizable().frame(width: w, height: h) }
            EmptyStand(stand: stand, width: w, height: h, away: away)
            // What the TV throws on its frame, the table and the console, in the picture's own colours.
            if let light = GameArt.bundled(wide ? "TubeLightWide.jpg" : "TubeLight.jpg") {
                let reach = w * light.size.height / light.size.width
                ZStack {
                    Image(uiImage: light).resizable()
                    // (Without the controller in its way.)
                    if let free = GameArt.bundled(wide ? "TubeLightWideOut.jpg" : "TubeLightOut.jpg") {
                        Image(uiImage: free).resizable().opacity(away ? 1 : 0).animation(EmptyStand.fade, value: away)
                    }
                    Group {
                        if let colours = GameArt.screenLight(featured.id, tube: tv, lit: reach / h) {
                            Image(uiImage: colours).resizable().interpolation(.high)
                        } else {
                            ThemeStore.idle.brightness(0.12)
                        }
                    }
                    .blendMode(.multiply)
                }
                .compositingGroup()
                .frame(width: w, height: reach)
                .blendMode(.plusLighter)
            }
            TubePicture(shot: GameArt.shot(featured.id), maskName: wide ? "TubeWide.png" : "Tube.png", room: GameArt.bundled(side.room), tube: tv, stand: stand, away: away, channel: channel, slides: slides)
                .task(id: featured.id) {
                    slides = []
                    slides = await model.tvPictures(of: featured)
                }
                .frame(width: tv.width * w, height: tv.height * h)
                .offset(x: tv.minX * w, y: tv.minY * h)
        }
        .frame(width: w, height: h, alignment: .topLeading)
        .frame(width: size.width, height: seam, alignment: .top)
        .clipped()
        .accessibilityHidden(true)
    }

    private func row(_ r: Int) -> some View {
        let w = side.box * rowScale, h = w * ShelfInfo.boxShape
        let pitch = (side.to - side.from) * size.width / CGFloat(side.columns)
        return ZStack(alignment: .topLeading) {
            if let image = GameArt.bundled(side.row) {
                Image(uiImage: image).resizable().frame(width: size.width, height: rowHeight).accessibilityHidden(true)
            }
            ForEach(0..<side.columns, id: \.self) { c in
                let i = r * side.columns + c
                if i < games.count {
                    let game = games[i]
                    let x = side.from * size.width + pitch * (CGFloat(c) + 0.5)
                    Text(game.name)
                        .font(.system(size: 10.5, weight: .semibold)).lineLimit(1)
                        .foregroundStyle(.white.opacity(0.92))
                        .shadow(color: .black.opacity(0.8), radius: 2, y: 1)
                        .frame(width: pitch - 10, height: 16)
                        .offset(x: x - pitch / 2 + 5, y: side.edge * rowScale - 8)
                        .opacity(shelf ? 1 : 0)
                        .accessibilityHidden(true)
                    ShelfBox(game: game, width: w, isNew: model.arrived.contains(game.id), isPaused: model.canContinue(game),
                             isOut: out == game.id, isChosen: chosen == i, open: { open(game, $0) })
                        .contextMenu {
                            Button { open(game, .zero) } label: { Label("Play", systemImage: "play") }
                            ShelfButtons(model: model, game: game)
                            Button { model.showingSettings = game } label: { Label("Settings for this game", systemImage: "slider.horizontal.3") }
                            Button { model.showingStates = game } label: { Label("Save states", systemImage: "clock.arrow.circlepath") }
                            Button { model.showingTrophies = game } label: { Label("Achievements", systemImage: "trophy") }
                            Button { model.showingMods = game } label: { Label("Mods", systemImage: "puzzlepiece.extension") }
                            Button { model.look(at: game) } label: { Label("Look at the case", systemImage: "plus.magnifyingglass") }
                            ArtButtons(model: model, game: game)
                            Button(role: .destructive) { remove(game) } label: { Label("Remove game", systemImage: "trash") }
                        }
                        .id(game.id)
                        .offset(x: x - w / 2, y: side.base * rowScale - h)
                }
            }
        }
        .frame(width: size.width, height: rowHeight, alignment: .topLeading)
    }
}

/// A game being started: its box comes off the shelf and opens, the disc comes out and goes into
/// the console. A tap skips the rest. Everything is worked out from the time since it began.
struct DiscShow: View {
    let game: EmulatorModel.Game
    /// Where the box was on the screen; empty: it comes up from below.
    let from: CGRect
    /// How the box was turned there: 0 with its cover to the front.
    var yaw: CGFloat = 0
    /// Only the disc on its last bit of way into the console, a little faster.
    var short = false
    let done: () -> Void

    static let length = 3.45
    private static let discIn = 2.62
    /// Where the short one starts, and how much faster it goes.
    private static let shortFrom = 1.72, shortSpeed = 1.5
    @State private var start = Date()
    @State private var finished = false

    @Environment(\.themeVersion) private var themeVersion
    var body: some View {
        let _ = themeVersion
        GeometryReader { geo in
            TimelineView(.animation) { line in
                let gone = line.date.timeIntervalSince(start)
                picture(at: short ? Self.shortFrom + gone * Self.shortSpeed : gone, size: geo.size)
                    .opacity(short ? min(1, max(0, gone / 0.14)) : 1)
            }
        }
        .contentShape(Rectangle())
        .onTapGesture { finish() }
        .onReceive(MenuPad.shared.menu) { press in
            if press.key == .select || press.key == .back, !press.held, press.take() { finish() }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Starting \(game.name)")
        .task {
            let tap = UIImpactFeedbackGenerator(style: .light), click = UIImpactFeedbackGenerator(style: .rigid)
            tap.prepare()
            MenuSounds.play(.start)
            if short {
                // (The slide takes as long here as in its sound.)
                MenuSounds.play(.disc)
                click.prepare()
                let caught = (Self.discIn - Self.shortFrom) / Self.shortSpeed, all = (Self.length - Self.shortFrom) / Self.shortSpeed
                try? await Task.sleep(nanoseconds: UInt64(caught * 1_000_000_000))
                if Task.isCancelled { return }
                click.impactOccurred()
                try? await Task.sleep(nanoseconds: UInt64((all - caught) * 1_000_000_000))
                if !Task.isCancelled { finish() }
                return
            }
            try? await Task.sleep(nanoseconds: 520_000_000)
            if Task.isCancelled { return }
            tap.impactOccurred()
            click.prepare()
            // The sound of the slot: the disc slides for a while, then it is caught.
            try? await Task.sleep(nanoseconds: UInt64((Self.discIn - 0.52 - 0.6) * 1_000_000_000))
            if Task.isCancelled { return }
            MenuSounds.play(.disc)
            try? await Task.sleep(nanoseconds: 600_000_000)
            if Task.isCancelled { return }
            click.impactOccurred()
            try? await Task.sleep(nanoseconds: UInt64((Self.length - Self.discIn) * 1_000_000_000))
            if !Task.isCancelled { finish() }
        }
    }

    private func finish() {
        guard !finished else { return }
        finished = true
        done()
    }

    /// 0 before `a`, 1 after `b`, smoothly in between.
    private func ease(_ t: Double, _ a: Double, _ b: Double) -> CGFloat {
        let x = min(max((t - a) / (b - a), 0), 1)
        return CGFloat(x * x * (3 - 2 * x))
    }
    private func mix(_ a: CGFloat, _ b: CGFloat, _ k: CGFloat) -> CGFloat { a + (b - a) * k }

    @ViewBuilder private func picture(at t: Double, size: CGSize) -> some View {
        let wide = size.width > size.height
        let side = wide ? ShelfInfo.wide : ShelfInfo.tall
        // The box: off the shelf to the middle, then open like a book.
        let lift = ease(t, 0, 0.5), opened = ease(t, 0.48, 1.0), leave = ease(t, 1.2, 1.6)
        let big = wide ? size.height * 0.60 / ShelfInfo.boxShape : size.width * 0.44
        let begin = from.width > 1 ? from : CGRect(x: (size.width - big * 0.6) / 2, y: size.height + 20, width: big * 0.6, height: big * 0.6 * ShelfInfo.boxShape)
        let boxW = mix(begin.width, big, lift)
        let boxX = mix(begin.midX, size.width / 2 + big / 2 * opened, lift)
        let boxY = mix(begin.midY, size.height * (wide ? 0.5 : 0.46), lift) + leave * size.height * 0.10
        // The disc: out of the box, over to the console, into the slot.
        let rise = ease(t, 0.98, 1.4), fly = ease(t, 1.38, 1.95), push = ease(t, 2.0, Self.discIn)
        let scene = ease(t, 1.38, 1.8), lit = ease(t, 2.58, 2.9), end = ease(t, 2.95, 3.4)
        let zoom = 1.07 - 0.07 * ease(t, 1.38, 2.2) + 0.10 * end

        ZStack(alignment: .topLeading) {
            Color.black.opacity(0.78 * ease(t, 0, 0.45))
            console(side, size: size, scene: scene, lit: lit)
                .overlay(alignment: .topLeading) {
                    if t >= 0.98 {
                        disc(side, size: size, boxW: boxW, boxCentre: CGPoint(x: boxX, y: boxY - leave * size.height * 0.10), rise: rise, fly: fly, push: push)
                    }
                }
                .scaleEffect(fly > 0 ? 1 + (zoom - 1) * fly : 1)
            if leave < 1 {
                Group {
                    if yaw != 0, lift < 1 {
                        BoxInSpace(game: game, width: boxW, yaw: yaw * (1 - lift), x: boxW / 2, y: boxW * ShelfInfo.boxShape / 2)
                            .frame(width: boxW, height: boxW * ShelfInfo.boxShape, alignment: .topLeading)
                    } else {
                        box(width: boxW, opened: opened, discInside: t < 0.98, lift: lift)
                    }
                }
                    .offset(x: boxX - boxW / 2, y: boxY - boxW * ShelfInfo.boxShape / 2)
                    .opacity(1 - leave)
                    .allowsHitTesting(false)
            }
            Color.black.opacity(end)
        }
        .frame(width: size.width, height: size.height)
        .clipped()
    }

    private func box(width: CGFloat, opened: CGFloat, discInside: Bool, lift: CGFloat) -> some View {
        OpenBox(game: game, width: width, opened: opened, discInside: discInside)
        // Close to the shelf the shadow is small and dark; it spreads as the box comes forward.
        .shadow(color: .black.opacity(0.75 - 0.3 * Double(lift)), radius: 4 + 18 * lift, x: -2 - 7 * lift, y: 3 + 13 * lift)
    }

    private func console(_ side: ShelfInfo.Side, size: CGSize, scene: CGFloat, lit: CGFloat) -> some View {
        let f = Fit(side, size)
        return ZStack(alignment: .topLeading) {
            if scene > 0 {
                if let image = GameArt.bundled(side.console) { Image(uiImage: image).resizable().frame(width: f.width, height: f.height) }
                if lit > 0, let image = GameArt.bundled(side.consoleLit) {
                    Image(uiImage: image).resizable().frame(width: f.width, height: f.height).opacity(lit)
                }
            }
        }
        .offset(x: f.x, y: f.y)
        .frame(width: size.width, height: size.height, alignment: .topLeading)
        .opacity(scene)
    }

    /// How a scene picture lies on the screen: it fills it, the same way round everywhere.
    private struct Fit {
        let width: CGFloat, height: CGFloat, x: CGFloat, y: CGFloat
        init(_ side: ShelfInfo.Side, _ size: CGSize) {
            let k = max(size.width / side.roomSize.width, size.height / side.roomSize.height)
            width = side.roomSize.width * k; height = side.roomSize.height * k
            x = (size.width - width) / 2; y = (size.height - height) / 2
        }
    }

    private func disc(_ side: ShelfInfo.Side, size: CGSize, boxW: CGFloat, boxCentre: CGPoint, rise: CGFloat, fly: CGFloat, push: CGFloat) -> some View {
        let f = Fit(side, size)
        let slot = CGPoint(x: f.x + side.slot.x * f.width, y: f.y + side.slot.y * f.height)
        let r = side.discRadius
        let out = CGVector(dx: side.out.dx * f.width, dy: side.out.dy * f.width)
        let up = CGVector(dx: side.up.dx * f.width, dy: side.up.dy * f.width)
        // In front of the slot, seen from the side as the console is; then in, past its edge.
        let away = mix(r * 1.12, -r * 1.05, push)
        let there = CGPoint(x: slot.x + out.dx * away, y: slot.y + out.dy * away)
        // In the box, then up out of it towards the player.
        let flat = boxW * ShelfInfo.disc / 2 * (1 + 0.16 * rise)
        let here = CGPoint(x: mix(boxCentre.x, size.width / 2, rise), y: boxCentre.y - rise * size.height * 0.05)
        // The disc's centre and its half-axes to the right and down, on the screen.
        let c = CGPoint(x: mix(here.x, there.x, fly), y: mix(here.y, there.y, fly) - sin(.pi * fly) * size.height * 0.04)
        let ux = mix(flat, -out.dx * r, fly), uy = mix(0, -out.dy * r, fly)
        let vx = mix(0, -up.dx * r, fly), vy = mix(flat, -up.dy * r, fly)
        let d: CGFloat = 260
        let place = CGAffineTransform(a: 2 * ux / d, b: 2 * uy / d, c: 2 * vx / d, d: 2 * vy / d,
                                      tx: c.x - ux - vx, ty: c.y - uy - vy)
        // On the wood under the disc: faint at first, clear when it is over the table, gone with it.
        let ground = CGPoint(x: c.x - r * 0.16, y: f.y + (size.width > size.height ? 0.958 : 0.742) * f.height)
        return ZStack(alignment: .topLeading) {
            Ellipse().fill(Color.black.opacity(0.7 * Double(fly * fly * (1 - push))))
                .frame(width: r * 1.5, height: r * 0.17).blur(radius: 6)
                .offset(x: ground.x - r * 0.75, y: ground.y - r * 0.085)
            GameDisc(game: game, size: d)
                .transformEffect(place)
                .frame(width: size.width, height: size.height, alignment: .topLeading)
                .shadow(color: .black.opacity(0.5), radius: mix(20, 5, fly), x: mix(-6, -3, fly), y: mix(18, 4, fly))
        }
            .frame(width: size.width, height: size.height, alignment: .topLeading)
            .mask(alignment: .topLeading) {
                // What has gone into the slot can't be seen any more.
                Rectangle().frame(width: push > 0 ? max(0, slot.x) : size.width, height: size.height)
            }
            .allowsHitTesting(false)
    }
}
