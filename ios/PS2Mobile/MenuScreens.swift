import PhotosUI
import SwiftUI
import UIKit
import UniformTypeIdentifiers

/// Everything outside a game: the room with the TV (last game) and the shelf (all games), the first-start screen,
/// settings and profile, with the tab bar over them.
struct MenuView: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showImporter: Bool
    @Binding var showCards: Bool

    enum Tab: CaseIterable { case games, trophies, settings, profile }
    @State private var tab = Tab.games
    /// The camera is down at the shelf (all games) instead of at the TV (the last game).
    @State private var shelf = false
    @State private var searching = false
    @State private var opening: Opening?
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @ObservedObject var theme = ThemeStore.shared

    /// A game whose disc is on its way into the console.
    private struct Opening: Equatable {
        let game: EmulatorModel.Game
        let from: CGRect
        let yaw: CGFloat
        let short: Bool
        static func == (a: Opening, b: Opening) -> Bool { a.game.id == b.game.id }
    }

    private var light: Bool { tab == .games && model.library.isEmpty }

    var body: some View {
        GeometryReader { geo in
            let wide = geo.size.width > geo.size.height
            ZStack(alignment: .bottom) {
                content(wide: wide, topInset: geo.safeAreaInsets.top)
                MenuTabBar(tab: $tab, wide: wide, light: light, add: { showImporter = true }, home: { goToTV() })
                if let opening {
                    DiscShow(game: opening.game, from: opening.from, yaw: opening.yaw, short: opening.short) {
                        self.opening = nil
                        model.play(opening.game)
                    }
                    .ignoresSafeArea()
                }
                closeUp(geo.safeAreaInsets)
            }
            .frame(width: geo.size.width, height: geo.size.height)
        }
        .ignoresSafeArea(.keyboard, edges: .bottom)
        .preferredColorScheme(light ? .light : .dark)
        .environment(\.artVersion, model.artVersion)
        .environment(\.themeVersion, theme.version)
        .modifier(ShelfDialogs(model: model))
        .modifier(PictureChooser(model: model))
        .modifier(ManualDialogs())
        .onChange(of: model.arrived) { _, new in if !new.isEmpty { showArrivals() } }
        .onChange(of: tab) { _, _ in MenuSounds.play(.tab) }
        .onChange(of: shelf) { _, down in MenuSounds.play(down ? .down : .up) }
        .onReceive(MenuPad.shared.menu) { pressed($0) }
        .onAppear {
            MenuSounds.getReady()
            if !model.arrived.isEmpty { showArrivals() }
            let owner = model, games = model.library.map(\.id)
            DispatchQueue.global(qos: .utility).async {
                if GameArt.cutOldSleeves(games) { DispatchQueue.main.async { owner.artChanged() } }
            }
            GameArt.warmUp(["SceneConsole.jpg", "SceneConsoleLit.jpg", "BoxTray.png", "BoxInside.png", "GameDisc.png", "ShelfClose.jpg", "GameSpine.png"])
        }
    }

    @ViewBuilder private func content(wide: Bool, topInset: CGFloat) -> some View {
        switch tab {
        case .trophies:
            TrophiesScreen(model: model, trophies: model.trophies)
        case .settings:
            SettingsScreen(model: model, showCards: $showCards)
        case .profile:
            ProfileScreen(model: model)
        case .games:
            if let game = model.featured {
                HomeScreen(model: model, featured: game, wide: wide, topInset: topInset, out: opening?.game.id,
                           shelf: $shelf, searching: $searching, showCards: $showCards,
                           back: goToTV, open: { open($0, from: $1) },
                           start: { open($0, from: $1, yaw: $2, fresh: true) })
            } else {
                StudioScreen(model: model, wide: wide, showImporter: $showImporter, showCards: $showCards)
            }
        }
    }

    /// The controller's buttons, as far as they aren't for what the Games tab shows.
    private func pressed(_ press: MenuPad.Press) {
        guard opening == nil else { return }
        switch press.key {
        case .tabLeft, .tabRight:
            guard !press.held, press.take(), let i = Tab.allCases.firstIndex(of: tab) else { return }
            let to = i + (press.key == .tabLeft ? -1 : 1)
            if Tab.allCases.indices.contains(to) { tab = Tab.allCases[to] } else { MenuSounds.play(.end) }
        case .up, .down:
            guard tab != .games, press.take() else { return }
            let went = MenuPad.scroll(by: press.key == .up ? -190 : 190)
            if went { MenuSounds.play(.move) } else if !press.held { MenuSounds.play(.end) }
        case .back:
            if tab != .games, !press.held, press.take() { tab = .games }
        case .select:
            if tab == .games, model.library.isEmpty, !press.held, press.take() { showImporter = true }
        default: break
        }
    }

    private func goToTV() {
        withAnimation(RoomView.pan) { shelf = false; searching = false }
    }

    /// Goes down to the shelf, where the new boxes drop into place.
    private func showArrivals() {
        tab = .games
        searching = false
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.55) { withAnimation(RoomView.pan) { shelf = true } }
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { model.arrived = [] }
    }

    private func open(_ game: EmulatorModel.Game, from: CGRect) { open(game, from: from, yaw: 0, fresh: false) }

    /// `fresh` starts a paused game over instead of asking.
    private func open(_ game: EmulatorModel.Game, from: CGRect, yaw: CGFloat, fresh: Bool) {
        guard opening == nil else { return }
        // It can go on where it was left: asks which it shall be.
        if !fresh && model.canContinue(game) { model.choose(game); return }
        let motion = DiscMotion.chosen
        if reduceMotion || motion == .none { MenuSounds.play(.start); model.play(game); return }
        searching = false
        opening = Opening(game: game, from: from, yaw: yaw, short: motion == .short || motion == .first && game.lastPlayed != nil)
    }

    /// A case that is looked at, over everything else; and over that a picture that is being lined up.
    @ViewBuilder private func closeUp(_ safe: EdgeInsets) -> some View {
        if model.looking != nil || model.fitting != nil || model.readingPicture {
            GeometryReader { full in
                ZStack {
                    if let looking = model.looking {
                        CaseView(model: model, looking: looking, size: full.size, insets: safe).id(looking.game.id)
                    }
                    if let fitting = model.fitting {
                        ArtFitter(model: model, fitting: fitting, size: full.size, insets: safe).id(fitting.id).transition(.opacity)
                    }
                    if model.readingPicture {
                        ZStack { Color.black.opacity(0.45); ProgressView().controlSize(.large).tint(.white) }
                    }
                }
            }
            .ignoresSafeArea()
        }
    }
}

/// Asks for a picture, from Photos or from Files, when the model wants one.
private struct PictureChooser: ViewModifier {
    @ObservedObject var model: EmulatorModel
    @State private var wish: EmulatorModel.PictureWish?
    @State private var pickingPhoto = false
    @State private var photo: PhotosPickerItem?

    func body(content: Content) -> some View {
        content
            .photosPicker(isPresented: $pickingPhoto, selection: $photo, matching: .images)
            .onChange(of: photo) { _, item in
                guard let item, let wish else { return }
                Task { await use(item, for: wish) }
            }
            .onChange(of: model.pictureWish) { _, new in
                guard let new else { return }
                wish = new
                photo = nil
                // (The menu it was chosen from is still closing.)
                Task { @MainActor in
                    try? await Task.sleep(nanoseconds: 350_000_000)
                    model.pictureWish = nil
                    if new.files {
                        FilePicker.shared.choose([.image], copy: true, trouble: { model.alertMessage = $0 }) { use($0, for: new) }
                    } else { pickingPhoto = true }
                }
            }
    }

    @MainActor private func use(_ item: PhotosPickerItem, for wish: EmulatorModel.PictureWish) async {
        let data = try? await item.loadTransferable(type: Data.self)
        photo = nil
        model.fit(data, for: wish.game, disc: wish.disc)
    }

    @MainActor private func use(_ url: URL, for wish: EmulatorModel.PictureWish) {
        let open = url.startAccessingSecurityScopedResource()
        defer { if open { url.stopAccessingSecurityScopedResource() } }
        model.fit(try? Data(contentsOf: url), for: wish.game, disc: wish.disc)
    }
}

// MARK: - Shared pieces

private let ink = Color(red: 0.106, green: 0.090, blue: 0.078)
let surface = Color(red: 0.071, green: 0.071, blue: 0.078)
private var accent: Color { ThemeStore.accent }

/// Glass for controls that float over the pictures.
struct Glass<S: Shape>: ViewModifier {
    let shape: S
    func body(content: Content) -> some View {
        content
            .background(.ultraThinMaterial, in: shape)
            .overlay(shape.stroke(Color.white.opacity(0.18), lineWidth: 0.7))
            .shadow(color: .black.opacity(0.18), radius: 14, y: 8)
    }
}

struct RoundIcon: View {
    let symbol: String
    var body: some View {
        Image(systemName: symbol)
            .font(.system(size: 18, weight: .semibold))
            .foregroundStyle(.primary)
            .frame(width: 44, height: 44)
            .contentShape(Circle())
            .modifier(Glass(shape: Circle()))
    }
}

struct MoreMenu: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showCards: Bool
    var body: some View {
        Menu {
            Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
            Button { model.makeReport() } label: { Label("Report a problem", systemImage: "square.and.arrow.up") }
        } label: { RoundIcon(symbol: "ellipsis") }
        .accessibilityLabel("More")
    }
}

struct PlayButton: View {
    var title = "Play"
    var height: CGFloat = 52
    let action: () -> Void
    var body: some View {
        Button(action: action) {
            HStack(spacing: 9) {
                Image(systemName: "play.fill").font(.system(size: 16, weight: .semibold))
                Text(title).font(.system(size: 17, weight: .semibold))
            }
            .foregroundStyle(ink)
            .frame(maxWidth: .infinity)
            .frame(height: height)
            .background(Color.white, in: Capsule())
        }
        .buttonStyle(.plain)
    }
}

private struct MenuTabBar: View {
    @Binding var tab: MenuView.Tab
    let wide: Bool
    let light: Bool
    let add: () -> Void
    let home: () -> Void

    var body: some View {
        HStack {
            HStack(spacing: 0) {
                item(.games, "Games", "gamecontroller")
                item(.trophies, "Trophies", "trophy")
                item(.settings, "Settings", "gearshape")
                item(.profile, "Profile", "person")
            }
            .padding(4)
            .modifier(Glass(shape: Capsule()))
            Spacer(minLength: 12)
            Button(action: add) {
                Image(systemName: "plus")
                    .font(.system(size: 23, weight: .medium))
                    .foregroundStyle(.primary)
                    .frame(width: wide ? 50 : 62, height: wide ? 50 : 62)
                    .contentShape(Circle())
                    .modifier(Glass(shape: Circle()))
            }
            .buttonStyle(.plain)
            .accessibilityLabel("Add a game")
        }
        .padding(.horizontal, 21)
        .padding(.bottom, 4)
    }

    private func item(_ which: MenuView.Tab, _ title: String, _ symbol: String) -> some View {
        let on = tab == which
        return Button {
            if on && which == .games { home() }
            tab = which
        } label: {
            Group {
                if wide {
                    HStack(spacing: 7) {
                        Image(systemName: on ? symbol + ".fill" : symbol).font(.system(size: 16, weight: .medium))
                        Text(title).font(.system(size: 13, weight: on ? .semibold : .medium))
                    }
                    .frame(width: 98, height: 42)
                } else {
                    VStack(spacing: 3) {
                        Image(systemName: on ? symbol + ".fill" : symbol).font(.system(size: 19, weight: .medium))
                        Text(title).font(.system(size: 10.5, weight: on ? .semibold : .medium))
                    }
                    .frame(width: 63, height: 54)
                }
            }
            .foregroundStyle(.primary)
            .opacity(on ? 1 : 0.7)
            .background(on ? Color.primary.opacity(light ? 0.09 : 0.16) : Color.clear, in: Capsule())
            .contentShape(Capsule())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(title)
        .accessibilityAddTraits(on ? [.isSelected] : [])
    }
}

/// A picture that comes with the app, filling the whole screen.
private struct SceneImage: View {
    let name: String
    let size: CGSize
    let stand: SceneInfo.Stand
    let away: Bool
    @Environment(\.themeVersion) private var themeVersion

    var body: some View {
        let _ = themeVersion
        GeometryReader { geo in
            let scale = max(geo.size.width / size.width, geo.size.height / size.height)
            let w = size.width * scale, h = size.height * scale
            let x = (geo.size.width - w) / 2
            ZStack(alignment: .topLeading) {
                if let image = GameArt.bundled(name) {
                    Image(uiImage: image).resizable().frame(width: w, height: h)
                }
                EmptyStand(stand: stand, width: w, height: h, away: away)
            }
            .frame(width: w, height: h, alignment: .topLeading)
            .offset(x: x)
        }
        .ignoresSafeArea()
        .accessibilityHidden(true)
    }
}

/// What's on the TV: the game's last picture in the shape of the tube, behind its glass.
struct TubePicture: View {
    let shot: UIImage?
    let maskName: String
    /// The room with the TV switched off: in place of the tube it shows what the glass reflects.
    let room: UIImage?
    /// Where the tube is in the room (0...1).
    let tube: CGRect
    /// The controller shows in the glass too, as long as it is there.
    let stand: SceneInfo.Stand
    let away: Bool
    /// Shown for a moment when it changes, with some snow; nil: there is only one.
    let channel: Int?
    /// More pictures of the same game: the TV goes through them after a while.
    var slides: [UIImage] = []
    @Environment(\.themeVersion) private var themeVersion
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var slide = 0
    @State private var snow = 0.0
    @State private var numbered = false
    @State private var hiding: Task<Void, Never>?

    var body: some View {
        let _ = themeVersion
        ZStack {
            if let shot {
                Image(uiImage: shot).resizable()
                if slide > 0, slides.indices.contains(slide - 1) {
                    Image(uiImage: slides[slide - 1]).resizable().id(slide).transition(.opacity)
                }
                TubeLines()
                // The tube is thick: less light comes out towards its edge.
                GeometryReader { g in
                    RadialGradient(stops: [.init(color: .clear, location: 0.45), .init(color: .black.opacity(0.22), location: 0.78), .init(color: .black.opacity(0.68), location: 1)],
                                   center: .center, startRadius: 0, endRadius: g.size.width * 0.62)
                }
            } else {
                Color.black
                RadialGradient(colors: [ThemeStore.idle, .black], center: .center, startRadius: 0, endRadius: 150)
                GeometryReader { g in
                    ISMark().fill(Color.white.opacity(0.88))
                        .frame(width: g.size.width * 0.3, height: g.size.height * 0.42)
                        .position(x: g.size.width / 2, y: g.size.height / 2)
                }
            }
            Image(uiImage: Self.flakes).resizable().interpolation(.none).opacity(snow)
            if numbered, let channel {
                GeometryReader { g in
                    Text("CH \(channel + 1)")
                        .font(.system(size: g.size.width * 0.075, weight: .heavy, design: .monospaced))
                        .foregroundStyle(ThemeStore.paleGlow)
                        .shadow(color: ThemeStore.glow, radius: 5)
                        .shadow(color: .black.opacity(0.8), radius: 1)
                        .padding(.top, g.size.height * 0.10).padding(.trailing, g.size.width * 0.09)
                        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topTrailing)
                }
                .transition(.opacity)
            }
            if let room {
                GeometryReader { g in
                    let w = g.size.width / tube.width, h = g.size.height / tube.height
                    ZStack(alignment: .topLeading) {
                        Image(uiImage: room).resizable().frame(width: w, height: h)
                        EmptyStand(stand: stand, width: w, height: h, away: away)
                    }
                        .frame(width: w, height: h, alignment: .topLeading)
                        .offset(x: -tube.minX * w, y: -tube.minY * h)
                        .frame(width: g.size.width, height: g.size.height, alignment: .topLeading)
                        .clipped()
                }
                .blendMode(.plusLighter)
            }
        }
        .compositingGroup()
        .mask {
            if let mask = GameArt.bundled(maskName) { Image(uiImage: mask).resizable() } else { Color.black }
        }
        .task(id: slides.count) {
            slide = 0
            guard !slides.isEmpty else { return }
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 6_000_000_000)
                if Task.isCancelled { return }
                withAnimation(reduceMotion ? nil : .easeInOut(duration: 1.1)) { slide = (slide + 1) % (slides.count + 1) }
            }
        }
        .onChange(of: channel) { _, now in
            guard now != nil else { numbered = false; return }
            snow = reduceMotion ? 0 : 0.85
            numbered = true
            DispatchQueue.main.async { withAnimation(.easeOut(duration: 0.32)) { snow = 0 } }
            hiding?.cancel()
            hiding = Task { @MainActor in
                try? await Task.sleep(nanoseconds: 1_700_000_000)
                if !Task.isCancelled { withAnimation(.easeOut(duration: 0.3)) { numbered = false } }
            }
        }
    }

    /// A TV between two channels.
    private static let flakes: UIImage = {
        let w = 120, h = 90
        var seed: UInt32 = 2_463_534_242
        let grey: [UInt8] = (0..<w * h).map { _ in
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5
            let v = seed >> 24
            return UInt8(truncatingIfNeeded: v * v / 300)
        }
        guard let data = CGDataProvider(data: Data(grey) as CFData),
              let image = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 8, bytesPerRow: w, space: CGColorSpaceCreateDeviceGray(),
                                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue), provider: data, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
        else { return UIImage() }
        return UIImage(cgImage: image)
    }()
}

/// The fine dark lines of a tube.
private struct TubeLines: View {
    var body: some View {
        Canvas { context, size in
            var lines = Path()
            var y: CGFloat = 0
            while y < size.height { lines.addRect(CGRect(x: 0, y: y, width: size.width, height: 0.67)); y += 2 }
            context.fill(lines, with: .color(.black.opacity(0.16)))
        }
    }
}

// MARK: - The room: the last game on the TV, and the shelf with all of them

private struct HomeScreen: View {
    @ObservedObject var model: EmulatorModel
    let featured: EmulatorModel.Game
    let wide: Bool
    let topInset: CGFloat
    let out: UUID?
    @Binding var shelf: Bool
    @Binding var searching: Bool
    @Binding var showCards: Bool
    let back: () -> Void
    let open: (EmulatorModel.Game, CGRect) -> Void
    let start: (EmulatorModel.Game, CGRect, CGFloat) -> Void

    @AppStorage("librarySort") private var sort = "recent"
    /// "spines": one shelf close by, boxes side by side; "covers": all shelves, covers to the front.
    @AppStorage("shelfStyle") private var style = "spines"
    @State private var selected = 0
    @State private var picked: EmulatorModel.Game?
    @State private var query = ""
    @State private var removing: EmulatorModel.Game?
    @FocusState private var typing: Bool
    /// The TV's channel: which of the games played last it shows.
    @State private var channel = 0
    /// The board of the cabinet the camera is at, and the way it went there.
    @State private var row = ShelfRow.all
    @State private var goingDown = true
    @ObservedObject var pad = MenuPad.shared
    private var padded: Bool { model.controllerName != nil }

    /// What is on the TV.
    private var tuned: EmulatorModel.Game {
        let all = model.recent
        return all.indices.contains(channel) ? all[channel] : featured
    }

    private var games: [EmulatorModel.Game] {
        var list = searching ? model.library : model.games(on: row)
        let q = query.trimmingCharacters(in: .whitespaces)
        if searching && !q.isEmpty { list = list.filter { $0.name.localizedCaseInsensitiveContains(q) || $0.gameID.localizedCaseInsensitiveContains(q) } }
        return (ShelfSort(rawValue: sort) ?? .recent).sorted(list)
    }

    private var stage: some View {
        ZStack {
            Color(red: 0.043, green: 0.035, blue: 0.027).ignoresSafeArea()
            GeometryReader { full in
                if style == "spines" {
                    SpineShelf(model: model, games: games, featured: tuned, channel: model.recent.count > 1 ? channel : nil, row: row, goingDown: goingDown, goOn: { changeRow(down: $0) },
                               shelf: shelf, playing: out, size: full.size, topInset: topInset,
                               selected: $selected, picked: $picked, play: start, remove: { removing = $0 })
                } else {
                    RoomView(model: model, games: games, featured: tuned, shelf: shelf, out: out, size: full.size, topInset: topInset, chosen: padded && shelf && !searching ? selected : nil,
                             channel: model.recent.count > 1 ? channel : nil,
                             open: open, remove: { removing = $0 })
                }
            }
            .ignoresSafeArea()
            // At the TV the shelf is only a glimpse behind the words; a tap on it or a swipe up goes there.
            shade
                .contentShape(Rectangle())
                .onTapGesture { point in if point.y > (wide ? 300 : 440) { goToShelf() } }
                .gesture(swipe)
                .ignoresSafeArea()
                .opacity(shelf ? 0 : 1)
                .allowsHitTesting(!shelf)
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 0) {
                Spacer(minLength: 0)
                HStack(spacing: 0) {
                    info.frame(maxWidth: wide ? 360 : .infinity, alignment: .leading).contentShape(Rectangle()).gesture(swipe)
                    if wide { Spacer(minLength: 0) }
                }
            }
            .padding(.horizontal, 21)
            .padding(.bottom, wide ? 74 : 104)
            .opacity(shelf ? 0 : 1)
            .offset(y: shelf ? -90 : 0)
            .allowsHitTesting(!shelf)
            .accessibilityHidden(shelf)
            VStack(spacing: 0) {
                ZStack {
                    roomHeader.opacity(shelf ? 0 : 1).allowsHitTesting(!shelf).accessibilityHidden(shelf)
                    shelfHeader.opacity(shelf ? 1 : 0).allowsHitTesting(shelf).accessibilityHidden(!shelf)
                }
                .padding(.horizontal, 21)
                .padding(.top, 8)
                .padding(.bottom, 10)
                .background(LinearGradient(colors: [.black.opacity(shelf ? 0.8 : 0), .clear], startPoint: .top, endPoint: .bottom).ignoresSafeArea())
                .opacity(picked == nil ? 1 : 0)
                .animation(.easeOut(duration: 0.2), value: picked == nil)
                .allowsHitTesting(picked == nil)
                if searching && games.isEmpty {
                    Text("No game with that name.").foregroundStyle(.white.opacity(0.75)).padding(.top, 60)
                }
                Spacer(minLength: 0)
            }
            if style == "spines" && !games.isEmpty { browser }
            if wide && padded && !searching { hints }
        }
        .foregroundStyle(.white)
    }

    var body: some View {
        stage
        .onReceive(pad.menu) { pressed($0) }
        .onChange(of: selected) { _, _ in if style != "spines", shelf { MenuSounds.play(.move) } }
        .onChange(of: sort) { _, _ in selected = 0 }
        .onChange(of: query) { _, _ in selected = 0 }
        .onChange(of: model.arrived) { _, new in if !new.isEmpty { row = .all } }
        // The last game was taken off it.
        .onChange(of: model.rows) { _, now in if !now.contains(row) { row = .all; selected = 0 } }
        .confirmationDialog("Remove this game?", isPresented: Binding(get: { removing != nil }, set: { if !$0 { removing = nil } }),
                            titleVisibility: .visible, presenting: removing) { game in
            Button("Remove \(game.name)", role: .destructive) { model.remove(game) }
        } message: { game in
            Text(game.unpacked == true
                 ? "The copy the app unpacked is deleted. The compressed file it came from and your memory cards stay."
                 : "It only leaves this list. The disc file and your memory cards stay.")
        }
    }

    /// The chosen game's name and the glowing bar.
    private var browser: some View {
        let on = shelf && picked == nil
        let i = min(max(selected, 0), games.count - 1), game = games[i]
        return VStack(spacing: 0) {
            Spacer(minLength: 0)
            if !wide {
                Text(game.name).font(.system(size: 25, weight: .bold)).tracking(-0.5).lineLimit(1).minimumScaleFactor(0.6)
                Text(model.paused == game.id ? "Paused" : "\(i + 1) of \(games.count)")
                    .font(.system(size: 14, weight: .medium)).foregroundStyle(.white.opacity(0.65)).padding(.top, 5).padding(.bottom, 22)
            }
            HStack(spacing: 0) {
                if wide { Spacer().frame(width: 336) }
                GlowBar(count: games.count, selected: $selected)
                if wide { Spacer().frame(width: 66) }
            }
        }
        .padding(.horizontal, 21)
        .padding(.bottom, wide ? 1 : 96)
        .opacity(on ? 1 : 0)
        .offset(y: shelf ? 0 : 60)
        .allowsHitTesting(on)
        .accessibilityHidden(!on)
        .animation(.easeOut(duration: 0.25), value: picked == nil)
    }

    private func goToShelf() { withAnimation(RoomView.pan) { shelf = true } }
    private func leaveShelf() {
        typing = false
        query = ""
        back()
    }

    /// Sideways: another channel. Up: down to the shelf.
    private var swipe: some Gesture {
        DragGesture(minimumDistance: 24).onEnded { value in
            let x = value.translation.width, y = value.translation.height
            if y < -40 && abs(y) > abs(x) { goToShelf() } else if abs(x) > 40 { tune(x < 0 ? 1 : -1) }
        }
    }

    private func tune(_ by: Int) {
        let to = channel + by
        guard model.recent.indices.contains(to) else { MenuSounds.play(.end); return }
        channel = to
        MenuSounds.play(.channel)
        UISelectionFeedbackGenerator().selectionChanged()
    }

    /// The TV's button.
    private func playTuned() {
        if model.canContinue(tuned) { MenuSounds.play(.start); model.resume(tuned) } else { open(tuned, .zero) }
    }

    private func go(to next: ShelfRow, down: Bool) {
        guard next != row else { return }
        goingDown = down
        MenuSounds.play(down ? .down : .up)
        // (One step later, so that the shelf that goes already knows which way.)
        DispatchQueue.main.async {
            withAnimation(.timingCurve(0.45, 0, 0.15, 1, duration: 0.6)) { row = next }
            selected = 0
        }
    }
    /// The next board down or up; above the first one is the TV.
    private func changeRow(down: Bool) {
        let all = model.rows
        guard !searching, let i = all.firstIndex(of: row) else { if !down { leaveShelf() }; return }
        if down { if i + 1 < all.count { go(to: all[i + 1], down: true) } else { MenuSounds.play(.end) } }
        else if i > 0 { go(to: all[i - 1], down: false) } else { leaveShelf() }
    }

    /// The controller, at the TV and in front of the shelf. (SpineShelf has the row of boxes and the one that is out.)
    private func pressed(_ press: MenuPad.Press) {
        guard out == nil else { return }
        let first = !press.held
        guard shelf else {
            switch press.key {
            case .left, .right:
                guard first, press.take() else { return }
                tune(press.key == .right ? 1 : -1)
            case .down: if first, press.take() { goToShelf() }
            case .select: if first, press.take() { playTuned() }
            case .turn: if first, model.canContinue(tuned), press.take() { model.askingToContinue = tuned }
            case .star: if first, press.take() { star(tuned) }
            default: break
            }
            return
        }
        guard picked == nil else { return }
        if press.key == .back { if first, press.take() { leaveShelf() }; return }
        if press.key == .star {
            if first, games.indices.contains(selected), press.take() { star(games[selected]) }
            return
        }
        guard style != "spines" else {
            if press.key == .up || press.key == .down, first, press.take() { changeRow(down: press.key == .down) }
            return
        }
        let across = (wide ? ShelfInfo.wide : ShelfInfo.tall).columns, by: Int
        switch press.key {
        case .left: by = -1
        case .right: by = 1
        case .up: by = -across
        case .down: by = across
        default: return
        }
        guard !games.isEmpty, press.take() else { return }
        if by == -across, selected < across { if first { changeRow(down: false) }; return }
        // (Down from the last full row: to the last box, if there is one further down at all.)
        let last = games.count - 1
        if by == across, selected / across == last / across { if first { changeRow(down: true) }; return }
        let to = by == across && selected / across < last / across ? min(selected + by, last) : selected + by
        if games.indices.contains(to) { withAnimation(.easeOut(duration: 0.12)) { selected = to } } else if first { MenuSounds.play(.end) }
    }

    /// Runs along the shelf and stops at a game, rather one that hasn't been played for long.
    private func surprise() {
        let all = games
        guard all.count > 2 else { return }
        let old = all.indices.filter { $0 != selected && (all[$0].lastPlayed ?? .distantPast) < Date().addingTimeInterval(-7 * 86400) }
        guard let goal = (old.isEmpty ? all.indices.filter { $0 != selected } : old).randomElement() else { return }
        let steps = min(16, max(6, all.count)), from = selected
        Task { @MainActor in
            for i in 1...steps {
                let part = Double(i) / Double(steps)
                // There and a little past it in quick steps, then slower and slower.
                let at = i == steps ? goal : (from + Int(Double(all.count + goal - from) * part)) % all.count
                withAnimation(.easeOut(duration: 0.12)) { selected = at }
                try? await Task.sleep(nanoseconds: UInt64(60_000_000 + 190_000_000 * part * part))
            }
            UIImpactFeedbackGenerator(style: .medium).impactOccurred()
            MenuSounds.play(.pull)
        }
    }

    private func star(_ game: EmulatorModel.Game) {
        let on = !model.isFavorite(game)
        model.setFavorite(game, on)
        MenuSounds.play(on ? .pull : .put)
    }

    private var hintList: [PadHints.Hint] {
        let s = pad.signs
        func hint(_ text: String, _ signs: String...) -> PadHints.Hint { PadHints.Hint(signs: signs, text: text) }
        if !shelf {
            let goesOn = model.canContinue(tuned)
            return [hint(goesOn ? "Continue" : "Play", s.select)] + (goesOn ? [hint("Start over", s.turn)] : [])
                + (model.recent.count > 1 ? [hint("Channels and shelf", s.cross)] : [hint("Shelf", s.cross)])
        }
        if picked != nil { return [hint("Select", s.select), hint("Turn over", s.turn), hint("Favorite", s.star), hint("Spin", s.stick), hint("Put back", s.back)] }
        return [hint(style == "spines" ? "Take out" : "Play", s.select), hint("Favorite", s.star), hint("TV", s.back), hint("Tabs", s.tabLeft, s.tabRight)]
    }

    private var hints: some View {
        return VStack(spacing: 0) {
            PadHints(hints: hintList).padding(.top, 20)
            Spacer(minLength: 0)
        }
        .frame(maxWidth: .infinity)
        .opacity(model.controllerNotice == nil && out == nil ? 1 : 0)
        .animation(.easeOut(duration: 0.2), value: model.controllerNotice == nil)
        .allowsHitTesting(false)
    }

    @ViewBuilder private var shade: some View {
        if wide {
            LinearGradient(colors: [.black.opacity(0.62), .black.opacity(0.35), .clear], startPoint: .leading, endPoint: .trailing)
        } else {
            LinearGradient(stops: [.init(color: .black.opacity(0.4), location: 0), .init(color: .clear, location: 0.17),
                                   .init(color: .clear, location: 0.52), .init(color: .black.opacity(0.82), location: 0.65),
                                   .init(color: .black.opacity(0.95), location: 0.8)], startPoint: .top, endPoint: .bottom)
        }
    }

    private var roomHeader: some View {
        HStack(spacing: 10) {
            ISMark().fill(.white).frame(width: 25, height: 27).accessibilityHidden(true)
            Spacer()
            Button {
                searching = true
                goToShelf()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { typing = true }
            } label: { RoundIcon(symbol: "magnifyingglass") }
            .buttonStyle(.plain).accessibilityLabel("Search")
            MoreMenu(model: model, showCards: $showCards)
        }
    }

    private var shelfHeader: some View {
        HStack(spacing: 10) {
            Button(action: leaveShelf) { RoundIcon(symbol: "chevron.up") }
            .buttonStyle(.plain).accessibilityLabel("Back to the TV")
            if searching {
                TextField("Search games", text: $query)
                    .focused($typing)
                    .submitLabel(.search)
                    .autocorrectionDisabled()
                    .padding(.horizontal, 16)
                    .frame(height: 44)
                    .modifier(Glass(shape: Capsule()))
            } else {
                rowMenu
                Spacer(minLength: 0)
                Menu {
                    Picker("Sort", selection: $sort) {
                        ForEach(ShelfSort.allCases) { Text($0.title).tag($0.rawValue) }
                    }
                    if games.count > 2 { Button { surprise() } label: { Label("Surprise me", systemImage: "dice") } }
                    Picker("Shelf", selection: $style) {
                        Label("Side by side", systemImage: "books.vertical").tag("spines")
                        Label("Covers", systemImage: "square.grid.2x2").tag("covers")
                    }
                } label: { RoundIcon(symbol: "arrow.up.arrow.down") }
                .accessibilityLabel("Sort and shelf style")
            }
            Button {
                searching.toggle()
                query = ""
                let on = searching
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { typing = on }
            } label: { RoundIcon(symbol: searching ? "xmark" : "magnifyingglass") }
            .buttonStyle(.plain).accessibilityLabel(searching ? "Stop searching" : "Search")
            if !searching { MoreMenu(model: model, showCards: $showCards) }
        }
    }

    /// The board's name; a tap shows the others.
    private var rowMenu: some View {
        Menu {
            ForEach(model.rows, id: \.self) { one in
                Button { go(to: one, down: (model.rows.firstIndex(of: one) ?? 0) > (model.rows.firstIndex(of: row) ?? 0)) } label: {
                    if one == row { Label(model.name(of: one), systemImage: "checkmark") } else { Text(model.name(of: one)) }
                }
            }
            Divider()
            Button { model.namingShelf = EmulatorModel.NewShelf(game: nil) } label: { Label("New shelf", systemImage: "plus") }
            if !model.shelves.isEmpty { Button { model.editingShelves = true } label: { Label("Edit shelves", systemImage: "pencil") } }
        } label: {
            HStack(spacing: 6) {
                Text(model.name(of: row)).font(.system(size: 30, weight: .bold)).tracking(-0.6).lineLimit(1).minimumScaleFactor(0.55)
                Image(systemName: "chevron.down").font(.system(size: 14, weight: .bold)).opacity(0.7)
            }
            .foregroundStyle(.white)
            .frame(height: 44)
            .contentShape(Rectangle())
        }
        .accessibilityLabel("Shelf: \(model.name(of: row))")
    }

    /// Where in the row of channels the TV is.
    private var channels: some View {
        HStack(spacing: 0) {
            Button { tune(-1) } label: { Image(systemName: "chevron.left").frame(width: 32, height: 34, alignment: .leading).contentShape(Rectangle()) }
                .opacity(channel > 0 ? 0.9 : 0.25).accessibilityLabel("Previous channel")
            HStack(spacing: 6) {
                ForEach(0..<model.recent.count, id: \.self) { i in
                    Capsule().fill(i == channel ? ThemeStore.paleGlow : Color.white.opacity(0.35)).frame(width: i == channel ? 18 : 6, height: 6)
                        .shadow(color: i == channel ? ThemeStore.glow : .clear, radius: 5)
                }
            }
            .animation(.easeOut(duration: 0.2), value: channel)
            Button { tune(1) } label: { Image(systemName: "chevron.right").frame(width: 32, height: 34, alignment: .trailing).contentShape(Rectangle()) }
                .opacity(channel < model.recent.count - 1 ? 0.9 : 0.25).accessibilityLabel("Next channel")
        }
        .font(.system(size: 14, weight: .bold))
        .buttonStyle(.plain)
    }

    private var info: some View {
        let featured = tuned, goesOn = model.canContinue(featured)
        return VStack(alignment: .leading, spacing: 0) {
            Text(model.paused == featured.id ? "Paused" : goesOn ? "Ready to continue" : featured.lastPlayed == nil ? "Ready to play" : "Last played")
                .font(.system(size: 13, weight: .semibold)).opacity(0.7)
            Text(featured.name)
                .font(.system(size: wide ? 30 : 38, weight: .bold)).tracking(-0.8)
                .lineLimit(2).minimumScaleFactor(0.65)
                .padding(.top, 6)
            Text(featured.playedText).font(.system(size: 15)).opacity(0.7).padding(.top, 7)
            if let place = featured.place, !place.isEmpty { Text(place).font(.system(size: 14, weight: .medium)).opacity(0.85).lineLimit(1).padding(.top, 3) }
            if model.recent.count > 1 { channels.padding(.top, wide ? 2 : 6) }
            HStack(spacing: 10) {
                PlayButton(title: goesOn ? "Continue" : "Play", height: wide ? 46 : 52) { playTuned() }
                    .modifier(PadRing(on: padded, shape: Capsule()))
                Button(action: goToShelf) {
                    Text("All games").font(.system(size: 17, weight: .semibold))
                        .frame(width: 114, height: wide ? 46 : 52)
                        .contentShape(Capsule())
                        .modifier(Glass(shape: Capsule()))
                }
                .buttonStyle(.plain)
                if goesOn {
                    Button { model.askingToContinue = featured } label: { RoundIcon(symbol: "arrow.counterclockwise") }
                        .buttonStyle(.plain).accessibilityLabel("Start over")
                }
            }
            .padding(.top, model.recent.count > 1 ? (wide ? 6 : 10) : (wide ? 14 : 20))
        }
        .foregroundStyle(.white)
    }
}

/// Stands in for a cover: the last picture from the game (or a colour of its own) and the name.
struct NameArt: View {
    let title: String
    var shot: UIImage?
    var showTitle = true
    var fontSize: CGFloat = 17

    private var hue: Double {
        var sum: UInt32 = 7
        for c in title.unicodeScalars { sum = sum &* 31 &+ c.value }
        return Double(sum % 360) / 360
    }

    var body: some View {
        ZStack(alignment: .topLeading) {
            if let shot {
                Color.black.overlay { Image(uiImage: shot).resizable().scaledToFill() }.clipped()
                LinearGradient(colors: [.black.opacity(0.75), .black.opacity(0.1)], startPoint: .top, endPoint: .bottom)
            } else {
                LinearGradient(colors: [Color(hue: hue, saturation: 0.45, brightness: 0.42), Color(hue: hue, saturation: 0.55, brightness: 0.12)],
                               startPoint: .topLeading, endPoint: .bottomTrailing)
            }
            if showTitle {
                Text(title).font(.system(size: fontSize, weight: .bold)).tracking(-0.3)
                    .lineLimit(4).minimumScaleFactor(0.7).multilineTextAlignment(.leading)
                    .foregroundStyle(.white).padding(fontSize * 0.65)
            }
        }
    }
}

// MARK: - First start

private struct StudioScreen: View {
    @ObservedObject var model: EmulatorModel
    let wide: Bool
    @Binding var showImporter: Bool
    @Binding var showCards: Bool

    var body: some View {
        ZStack {
            Color(red: 0.84, green: 0.80, blue: 0.76).ignoresSafeArea()
            SceneImage(name: wide ? "SceneStudioWide.jpg" : "SceneStudio.jpg", size: wide ? SceneInfo.wide : SceneInfo.tall,
                       stand: wide ? SceneInfo.studioWide : SceneInfo.studioTall, away: model.controllerName != nil)
            VStack(alignment: .leading, spacing: 0) {
                HStack {
                    ISMark().fill(ink).frame(width: 25, height: 27).accessibilityHidden(true)
                    Spacer()
                    MoreMenu(model: model, showCards: $showCards)
                }
                Spacer(minLength: 0)
                VStack(alignment: .leading, spacing: 0) {
                    Text("Add your first game").font(.system(size: wide ? 30 : 35, weight: .bold)).tracking(-0.9)
                        .lineLimit(2).minimumScaleFactor(0.8)
                    Text("Choose a disc image from Files. Your progress saves on this iPhone.")
                        .font(.system(size: 16)).foregroundStyle(Color(red: 0.30, green: 0.26, blue: 0.22))
                        .fixedSize(horizontal: false, vertical: true).padding(.top, 9)
                    Button { showImporter = true } label: {
                        HStack(spacing: 9) {
                            Image(systemName: "folder").font(.system(size: 17, weight: .medium))
                            Text("Choose a file").font(.system(size: 17, weight: .semibold))
                        }
                        .foregroundStyle(.white)
                        .frame(maxWidth: .infinity)
                        .frame(height: wide ? 46 : 52)
                        .background(ink, in: Capsule())
                    }
                    .buttonStyle(.plain)
                    .modifier(PadRing(on: model.controllerName != nil, shape: Capsule()))
                    .padding(.top, wide ? 14 : 20)
                }
                .foregroundStyle(ink)
                .frame(maxWidth: wide ? 330 : .infinity, alignment: .leading)
            }
            .padding(.horizontal, 21)
            .padding(.top, 8)
            .padding(.bottom, wide ? 74 : 96)
        }
    }
}

// MARK: - Settings

private struct SettingsScreen: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showCards: Bool
    @AppStorage("showStats") private var showStats = true
    @AppStorage("vuThread") private var vuThread = true
    @AppStorage("eeCycleRate") private var eeCycleRate = 2.0
    @AppStorage("autoSkip") private var autoSkip = true
    @AppStorage("coolWhenHot") private var coolWhenHot = true
    @AppStorage("usePowerCarefully") private var usePowerCarefully = true
    @AppStorage("eeFast") private var eeBlocks = true
    @AppStorage("originalDiscSpeed") private var originalDiscSpeed = false
    @AppStorage("ownPadDriver") private var ownPadDriver = false
    @AppStorage("recordDiscs") private var recordDiscs = false
    @AppStorage("vuLag") private var vuLag = true
    @AppStorage("gpuRenderer") private var gpuRenderer = true
    @AppStorage("gpuRaster") private var gpuRaster = true
    @AppStorage("smoothPicture") private var smoothPicture = true
    @AppStorage("vibration") private var vibration = 1.0
    @AppStorage(BatterySaver.key) private var saver = BatterySaver.auto.rawValue
    @AppStorage("touchStrength") private var touchStrength = 1.0
    @AppStorage("touchSize") private var touchSize = 1.0
    @AppStorage("touchClicks") private var touchClicks = true
    @AppStorage(EmulatorModel.pauseKey) private var pauseButtons = true
    @AppStorage(ScreenShape.key) private var screenShape = 0
    @AppStorage("shelfStyle") private var shelfStyle = "spines"
    @AppStorage(MenuSounds.key) private var menuSounds = true
    @AppStorage(MenuSounds.volumeKey) private var menuVolume = 1.0
    @AppStorage(DiscMotion.key) private var discMotion = 0
    @AppStorage(EmulatorModel.autoSaveKey) private var autoSave = true
    @AppStorage(CoverFinder.key) private var coverAddress = ""
    @AppStorage(CoverFinder.discKey) private var discAddress = ""
    @AppStorage(Manuals.key) private var manualAddress = ""
    @FocusState private var typingAddress: Bool
    @ObservedObject var theme = ThemeStore.shared

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    NavigationLink { ThemeScreen() } label: {
                        HStack(spacing: 12) {
                            Text("Console color")
                            Spacer(minLength: 8)
                            Text(theme.current.name).foregroundStyle(.secondary).lineLimit(1)
                            Circle().fill(Color(hex: theme.current.shell)).frame(width: 22, height: 22)
                                .overlay { Circle().strokeBorder(Color(hex: theme.current.light), lineWidth: 3) }
                        }
                    }
                } footer: { Text("\(ConsoleTheme.all.count - 1) more colors for the console, the controller and their lights.") }
                menuPart
                covers
                RetroSection()
                picturePart
                speedPart
                controllerPart
                touchPart
                insidePart
                Group {
                    Section {
                        Button { model.makeReport() } label: { Label("Report a problem", systemImage: "square.and.arrow.up") }.disabled(model.makingReport)
                        ShareLink(item: model.sessionLogURL) { Label("Share only the log", systemImage: "doc.text") }
                    } header: { Text("Help") } footer: {
                        Text("Do it while the game is paused or stuck. The report is one ZIP file with the logs and the console's memory. Send it only to whoever fixes the app: it contains parts of the game.")
                    }
                    recordings
                    Section { NavigationLink("Licenses") { LicensesScreen() } }
                }
            }
            .scrollContentBackground(.hidden)
            .background(surface.ignoresSafeArea())
            .navigationTitle("Settings")
            .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
        }
        .tint(accent)
        .onChange(of: [smoothPicture, autoSkip, coolWhenHot, usePowerCarefully, originalDiscSpeed, ownPadDriver]) { _, _ in model.applySettings() }
        .onChange(of: eeCycleRate) { _, _ in model.applySettings() }
        .onChange(of: saver) { _, _ in model.applySettings() }
        .onChange(of: vibration) { _, _ in model.applySettings(); Rumble.shared.knock() }
        .onChange(of: autoSave) { _, _ in model.refreshKept() }
        .onChange(of: gpuRenderer) { _, on in model.setGpuRenderer(on) }
        .onChange(of: gpuRaster) { _, on in model.setGpuRaster(on) }
        .onChange(of: eeBlocks) { _, on in model.setEeBlocks(on) }
        .onChange(of: vuThread) { _, on in model.setVuThread(on) }
        .onChange(of: vuLag) { _, on in model.setVuLag(on) }
        .onChange(of: menuSounds) { _, on in if on { MenuSounds.play(.start) } }
    }

    @ViewBuilder private var speedPart: some View {
        Section {
            Toggle("Skip frames when needed", isOn: $autoSkip)
            Toggle("Use less power when possible", isOn: $usePowerCarefully)
            Toggle("Cool down when hot", isOn: $coolWhenHot)
            Picker("Battery saver", selection: $saver) { ForEach(BatterySaver.allCases) { Text($0.name).tag($0.rawValue) } }
            Picker("Game speed or accuracy", selection: $eeCycleRate) {
                Text("Fastest").tag(2.0)
                Text("Balanced").tag(1.5)
                Text("Most accurate").tag(1.0)
            }
        } header: { Text("Speed") } footer: {
            Text("Frames are only skipped when the iPhone can't keep up. Using less power moves work to the iPhone's small, cool cores while there is time to spare; the pictures stay the same. When it is hot, games that run at 60 pictures a second are shown at 30 until it has cooled down. The battery saver does the same whatever the temperature.")
        }
        Section {
            Toggle("Original disc speed", isOn: $originalDiscSpeed)
        } header: { Text("Disc") } footer: {
            Text("Loading takes as long as on the console. Try it for a game that freezes while loading.")
        }
    }

    @ViewBuilder private var insidePart: some View {
        Section {
            Toggle("Draw with the graphics chip", isOn: $gpuRenderer)
            Toggle("Cool drawing (3D hardware)", isOn: $gpuRaster).disabled(!gpuRenderer)
            Toggle("Fast processor engine", isOn: $eeBlocks)
            Toggle("Separate graphics thread", isOn: $vuThread)
            Toggle("Work ahead", isOn: $vuLag)
        } header: { Text("Advanced") } footer: {
            Text("Keep these on. Turning one off makes games slower, and is only useful for finding out why a game misbehaves. The last three are on again the next time the app opens.")
        }
        Section {
            Toggle("Keep my place in games", isOn: $autoSave)
            Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
        } header: { Text("Saves") } footer: {
            Text("When you leave a game, IS2 saves the moment, so that Continue works another day too. About 20 MB for each game. Keep saving in the game as well.")
        }
    }

    private var menuPart: some View {
        Section("Menu") {
            Toggle("Menu sounds", isOn: $menuSounds)
            if menuSounds {
                HStack(spacing: 12) {
                    Image(systemName: "speaker.wave.1").foregroundStyle(.secondary)
                    Slider(value: $menuVolume, in: 0.1...1) { moving in if !moving { MenuSounds.play(.pull) } }
                    Image(systemName: "speaker.wave.3").foregroundStyle(.secondary)
                }
                .accessibilityElement(children: .contain)
            }
            Picker("Disc animation", selection: $discMotion) {
                ForEach(DiscMotion.allCases) { Text($0.name).tag($0.rawValue) }
            }
            Picker("Boxes on the shelf", selection: $shelfStyle) {
                Text("Side by side").tag("spines")
                Text("Covers to the front").tag("covers")
            }
        }
    }

    private var picturePart: some View {
        Section("Picture") {
            Toggle("Smooth picture", isOn: $smoothPicture)
            Picker("Shape", selection: $screenShape) {
                ForEach(ScreenShape.allCases) { Text($0.name).tag($0.rawValue) }
            }
            Toggle("Show FPS", isOn: $showStats)
        }
    }

    private var touchPart: some View {
        Section("Touch controls") {
            Picker("Size", selection: $touchSize) {
                Text("Small").tag(0.88)
                Text("Normal").tag(1.0)
                Text("Large").tag(1.12)
            }
            HStack(spacing: 12) {
                Text("See-through")
                Slider(value: Binding(get: { 1 - touchStrength }, set: { touchStrength = 1 - $0 }), in: 0...0.75)
            }
            Toggle("Click when pressed", isOn: $touchClicks)
        }
    }

    private var controllerPart: some View {
        Section {
            Picker("Vibration", selection: $vibration) {
                ForEach(SettingsText.vibration.indices, id: \.self) { i in Text(SettingsText.vibration[i].0).tag(SettingsText.vibration[i].1) }
            }
            NavigationLink("Controller buttons") { ControlsView(model: model, game: nil) }
            if model.padCount > 0 { PlayersRow(model: model) }
            Toggle("Start and Select pause", isOn: $pauseButtons)
            Toggle("Use the game's own driver", isOn: $ownPadDriver)
        } header: { Text("Controller") } footer: {
            Text("A controller that can't vibrate leaves it to the iPhone. Hold Start and Select together in a game for the pause screen. The game's own driver is for a game that doesn't see the controller; start the game again afterwards.")
        }
    }

    /// For a game that doesn't run: the parts of the disc it read, to try it out away from the phone.
    private var recordings: some View {
        Section {
            Toggle("Record games that don't run", isOn: $recordDiscs)
            if model.packing {
                HStack(spacing: 10) { ProgressView(); Text("Packing").foregroundStyle(.secondary) }
            } else if model.recordingBytes > 0 {
                Button { model.packRecordings() } label: {
                    Label("Pack recordings (\(model.recordingBytes.formatted(.byteCount(style: .file))))", systemImage: "archivebox")
                }
            }
            if !model.packedRecordings.isEmpty && !model.packing {
                ShareLink(items: model.packedRecordings) {
                    Label(model.packedRecordings.count == 1 ? "Share 1 recording" : "Share \(model.packedRecordings.count) recordings", systemImage: "square.and.arrow.up")
                }
            }
            if model.recordingBytes > 0 || !model.packedRecordings.isEmpty {
                Button("Delete recordings", role: .destructive) { model.deleteRecordings() }.disabled(model.packing)
            }
        } header: { Text("Fixing a game") } footer: {
            Text("Switch this on, start the game, let it freeze, and come back here. The recording holds the parts of the disc the game read, up to 112 MB. Switch it off again afterwards. Packed recordings are also in the Files app, under IS2 > Recordings.")
        }
        .onAppear { model.refreshRecordings() }
    }

    private var covers: some View {
        Section {
            address("Covers", $coverAddress)
            address("Disc labels", $discAddress)
            address("Manuals", $manualAddress)
            if let search = model.coverSearch {
                HStack {
                    ProgressView(value: Double(search.done), total: Double(max(1, search.total)))
                    Text("\(search.done) of \(search.total)").font(.footnote.monospacedDigit()).foregroundStyle(.secondary)
                    Button("Stop") { model.stopFindingCovers() }.buttonStyle(.borderless)
                }
            } else {
                Button {
                    typingAddress = false
                    model.findPictures(for: model.library, tell: true)
                } label: { Label("Get missing pictures", systemImage: "arrow.down.circle") }
                .disabled((coverAddress + discAddress).trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || model.library.isEmpty)
            }
            if let result = model.coverResult, model.coverSearch == nil { Text(result).font(.footnote).foregroundStyle(.secondary) }
        } header: { Text("Covers and manuals") } footer: {
            Text(verbatim: "Empty: nothing is looked up. To use a cover site, paste its address with ${serial} where the game's ID goes, for example https://example.com/covers/${serial}.jpg. New games are then looked up when you add them. Pictures you chose yourself are kept. To add one by hand, hold a game on the shelf or open its menu. For manuals, paste the address of any page that lists PDF manuals, with or without other pages for other letters. They are looked up one at a time: open the case and tap the booklet.")
        }
    }

    private func address(_ name: String, _ text: Binding<String>) -> some View {
        LabeledContent(name) {
            TextField("https://", text: text)
                .focused($typingAddress)
                .keyboardType(.URL)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()
                .submitLabel(.done)
                .multilineTextAlignment(.trailing)
                .accessibilityLabel("Web address for \(name.lowercased())")
        }
    }
}

/// What the libraries in the app ask to be shown.
private struct LicensesScreen: View {
    private let rcheevos = """
        MIT License

        Copyright (c) 2018 RetroAchievements.org

        Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

        The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

        THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
        """
    var body: some View {
        Form { Section("rcheevos (achievements)") { Text(rcheevos).font(.footnote).foregroundStyle(.secondary) } }
            .scrollContentBackground(.hidden)
            .background(surface.ignoresSafeArea())
            .navigationTitle("Licenses")
            .navigationBarTitleDisplayMode(.inline)
            .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
    }
}

// MARK: - Profile

private struct ProfileScreen: View {
    @ObservedObject var model: EmulatorModel
    @AppStorage("playerName") private var playerName = ""
    @State private var month = false
    private var finished: Int { model.library.filter { $0.status == .finished }.count }
    @ViewBuilder private var streak: some View {
        let run = model.log.streak
        if run.best > 1 {
            LabeledContent("Days in a row", value: run.now == run.best ? "\(run.now), your best" : "\(run.now), best \(run.best)")
        }
    }

    private var total: Double { model.library.reduce(0) { $0 + ($1.secondsPlayed ?? 0) } }
    private var most: [EmulatorModel.Game] {
        Array(model.library.filter { ($0.secondsPlayed ?? 0) >= 60 }.sorted { ($0.secondsPlayed ?? 0) > ($1.secondsPlayed ?? 0) }.prefix(5))
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("Your name", text: $playerName).submitLabel(.done)
                } footer: { Text("Only kept on this iPhone.") }
                Section(month ? "The last 30 days" : "This week") {
                    PlayBars(days: model.log.last(month ? 30 : 7))
                    Picker("Days", selection: $month) {
                        Text("Week").tag(false)
                        Text("Month").tag(true)
                    }
                    .pickerStyle(.segmented)
                    streak
                }
                Section("Playing") {
                    LabeledContent("Time played", value: EmulatorModel.timeText(total))
                    LabeledContent("Games", value: "\(model.library.count)")
                    if finished > 0 { LabeledContent("Finished", value: "\(finished)") }
                    LabeledContent("Memory cards", value: "\(model.memoryCards.count)")
                    LabeledContent("Controller", value: model.controllerName ?? "Touch")
                }
                if !most.isEmpty {
                    Section("Most played") {
                        ForEach(most) { game in
                            Button { model.showingHistory = game } label: {
                                LabeledContent(game.name, value: EmulatorModel.timeText(game.secondsPlayed ?? 0)).contentShape(Rectangle())
                            }
                            .foregroundStyle(.primary)
                        }
                    }
                }
            }
            .scrollContentBackground(.hidden)
            .background(surface.ignoresSafeArea())
            .navigationTitle(playerName.isEmpty ? "Profile" : playerName)
            .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
        }
        .tint(accent)
    }
}
