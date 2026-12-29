import PhotosUI
import SwiftUI
import UIKit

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
    @State private var coverGame: EmulatorModel.Game?
    @State private var pickingCover = false
    @State private var pickedPhoto: PhotosPickerItem?
    @State private var opening: Opening?
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @ObservedObject var theme = ThemeStore.shared

    /// A game whose disc is on its way into the console.
    private struct Opening: Equatable {
        let game: EmulatorModel.Game
        let from: CGRect
        let yaw: CGFloat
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
                    DiscShow(game: opening.game, from: opening.from, yaw: opening.yaw) {
                        self.opening = nil
                        model.play(opening.game)
                    }
                    .ignoresSafeArea()
                }
            }
            .frame(width: geo.size.width, height: geo.size.height)
        }
        .ignoresSafeArea(.keyboard, edges: .bottom)
        .preferredColorScheme(light ? .light : .dark)
        .environment(\.artVersion, model.artVersion)
        .environment(\.themeVersion, theme.version)
        .photosPicker(isPresented: $pickingCover, selection: $pickedPhoto, matching: .images)
        .onChange(of: pickedPhoto) { _, item in
            guard let item, let game = coverGame else { return }
            Task { await useCover(item, for: game) }
        }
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
                           back: goToTV, chooseCover: chooseCover, open: { open($0, from: $1) },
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
        if fresh && reduceMotion { model.play(game); return }
        // A paused game's disc is still in the console.
        if !fresh && (model.paused == game.id || reduceMotion) { model.choose(game); return }
        searching = false
        opening = Opening(game: game, from: from, yaw: yaw)
    }

    private func chooseCover(_ game: EmulatorModel.Game) {
        coverGame = game
        pickedPhoto = nil
        pickingCover = true
    }

    @MainActor private func useCover(_ item: PhotosPickerItem, for game: EmulatorModel.Game) async {
        if let data = try? await item.loadTransferable(type: Data.self), let cover = GameArt.coverParts(from: data) {
            GameArt.saveCover(cover, for: game.id)
            model.artChanged()
        } else {
            model.alertMessage = "Couldn't use that photo as a cover."
        }
        pickedPhoto = nil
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
    @Environment(\.themeVersion) private var themeVersion

    var body: some View {
        let _ = themeVersion
        ZStack {
            if let shot {
                Image(uiImage: shot).resizable()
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
    }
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
    let chooseCover: (EmulatorModel.Game) -> Void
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
    /// At the TV, what the controller is at: Play or All games.
    @State private var onAll = false
    @ObservedObject var pad = MenuPad.shared
    private var padded: Bool { model.controllerName != nil }

    private var games: [EmulatorModel.Game] {
        var list = model.library
        let q = query.trimmingCharacters(in: .whitespaces)
        if searching && !q.isEmpty { list = list.filter { $0.name.localizedCaseInsensitiveContains(q) || $0.gameID.localizedCaseInsensitiveContains(q) } }
        if sort == "recent" { list.sort { ($0.lastPlayed ?? $0.added) > ($1.lastPlayed ?? $1.added) } }
        return list
    }

    var body: some View {
        ZStack {
            Color(red: 0.043, green: 0.035, blue: 0.027).ignoresSafeArea()
            GeometryReader { full in
                if style == "spines" {
                    SpineShelf(model: model, games: games, featured: featured, shelf: shelf, playing: out, size: full.size, topInset: topInset,
                               selected: $selected, picked: $picked, play: start, chooseCover: chooseCover, remove: { removing = $0 })
                } else {
                    RoomView(model: model, games: games, featured: featured, shelf: shelf, out: out, size: full.size, topInset: topInset, chosen: padded && shelf && !searching ? selected : nil,
                             open: open, chooseCover: chooseCover, remove: { removing = $0 })
                }
            }
            .ignoresSafeArea()
            // At the TV the shelf is only a glimpse behind the words; a tap on it or a swipe up goes there.
            shade
                .contentShape(Rectangle())
                .onTapGesture { point in if point.y > (wide ? 300 : 440) { goToShelf() } }
                .gesture(DragGesture(minimumDistance: 24).onEnded { if $0.translation.height < -40 { goToShelf() } })
                .ignoresSafeArea()
                .opacity(shelf ? 0 : 1)
                .allowsHitTesting(!shelf)
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 0) {
                Spacer(minLength: 0)
                HStack(spacing: 0) {
                    info.frame(maxWidth: wide ? 330 : .infinity, alignment: .leading)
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
        .onReceive(pad.menu) { pressed($0) }
        .onChange(of: selected) { _, _ in if style != "spines", shelf { MenuSounds.play(.move) } }
        .onChange(of: sort) { _, _ in selected = 0 }
        .onChange(of: query) { _, _ in selected = 0 }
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
        onAll = false
        back()
    }

    /// The controller, at the TV and in front of the shelf. (SpineShelf has the row of boxes and the one that is out.)
    private func pressed(_ press: MenuPad.Press) {
        guard out == nil else { return }
        let first = !press.held
        guard shelf else {
            switch press.key {
            case .left, .right:
                guard first, press.take() else { return }
                let to = press.key == .right
                MenuSounds.play(to == onAll ? .end : .move)
                onAll = to
            case .down: if first, press.take() { goToShelf() }
            case .select:
                guard first, press.take() else { return }
                if onAll { goToShelf() } else { open(featured, .zero) }
            default: break
            }
            return
        }
        guard picked == nil else { return }
        if press.key == .back { if first, press.take() { leaveShelf() }; return }
        guard style != "spines" else {
            if press.key == .up, first, press.take() { leaveShelf() }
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
        if by == -across, selected < across { if first { leaveShelf() }; return }
        // (Down from the last full row: to the last box, if there is one further down at all.)
        let last = games.count - 1, to = by == across && selected / across < last / across ? min(selected + by, last) : selected + by
        if games.indices.contains(to) { withAnimation(.easeOut(duration: 0.12)) { selected = to } } else if first { MenuSounds.play(.end) }
    }

    private var hintList: [PadHints.Hint] {
        let s = pad.signs
        func hint(_ text: String, _ signs: String...) -> PadHints.Hint { PadHints.Hint(signs: signs, text: text) }
        if !shelf { return [hint("Select", s.select), hint("Tabs", s.tabLeft, s.tabRight)] }
        if picked != nil { return [hint("Select", s.select), hint("Turn over", s.turn), hint("Spin", s.stick), hint("Put back", s.back)] }
        return [hint(style == "spines" ? "Take out" : "Play", s.select), hint("TV", s.back), hint("Tabs", s.tabLeft, s.tabRight)]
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
                Text("Games").font(.system(size: 30, weight: .bold)).tracking(-0.6)
                Spacer()
                Menu {
                    Picker("Sort", selection: $sort) {
                        Text("Recent").tag("recent")
                        Text("Name").tag("name")
                    }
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

    private var info: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text(model.paused == featured.id ? "Paused" : featured.lastPlayed == nil ? "Ready to play" : "Last played")
                .font(.system(size: 13, weight: .semibold)).opacity(0.7)
            Text(featured.name)
                .font(.system(size: wide ? 30 : 38, weight: .bold)).tracking(-0.8)
                .lineLimit(2).minimumScaleFactor(0.65)
                .padding(.top, 6)
            Text(featured.playedText).font(.system(size: 15)).opacity(0.7).padding(.top, 7)
            HStack(spacing: 10) {
                PlayButton(height: wide ? 46 : 52) { open(featured, .zero) }
                    .modifier(PadRing(on: padded && !onAll, shape: Capsule()))
                Button(action: goToShelf) {
                    Text("All games").font(.system(size: 17, weight: .semibold))
                        .frame(width: 132, height: wide ? 46 : 52)
                        .contentShape(Capsule())
                        .modifier(Glass(shape: Capsule()))
                }
                .buttonStyle(.plain)
                .modifier(PadRing(on: padded && onAll, shape: Capsule()))
            }
            .padding(.top, wide ? 14 : 20)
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
    @AppStorage("eeFast") private var eeBlocks = true
    @AppStorage("originalDiscSpeed") private var originalDiscSpeed = false
    @AppStorage("ownPadDriver") private var ownPadDriver = false
    @AppStorage("recordDiscs") private var recordDiscs = false
    @AppStorage("vuLag") private var vuLag = true
    @AppStorage("gpuRenderer") private var gpuRenderer = true
    @AppStorage("gpuRaster") private var gpuRaster = true
    @AppStorage("smoothPicture") private var smoothPicture = true
    @AppStorage("shelfStyle") private var shelfStyle = "spines"
    @AppStorage(MenuSounds.key) private var menuSounds = true
    @AppStorage(CoverFinder.key) private var coverAddress = ""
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
                Section("Menu") {
                    Toggle("Menu sounds", isOn: $menuSounds)
                    Picker("Boxes on the shelf", selection: $shelfStyle) {
                        Text("Side by side").tag("spines")
                        Text("Covers to the front").tag("covers")
                    }
                }
                covers
                RetroSection()
                Section("Picture") {
                    Toggle("Smooth picture", isOn: $smoothPicture)
                    Toggle("Show FPS", isOn: $showStats)
                }
                Section {
                    Toggle("Skip frames when needed", isOn: $autoSkip)
                    Toggle("Cool down when hot", isOn: $coolWhenHot)
                    Picker("Game speed or accuracy", selection: $eeCycleRate) {
                        Text("Fastest").tag(2.0)
                        Text("Balanced").tag(1.5)
                        Text("Most accurate").tag(1.0)
                    }
                } header: { Text("Speed") } footer: {
                    Text("Frames are only skipped when the iPhone can't keep up. When it is hot, games that run at 60 pictures a second are shown at 30 until it has cooled down.")
                }
                Section {
                    Toggle("Original disc speed", isOn: $originalDiscSpeed)
                } header: { Text("Disc") } footer: {
                    Text("Loading takes as long as on the console. Try it for a game that freezes while loading.")
                }
                Section {
                    Toggle("Use the game's own driver", isOn: $ownPadDriver)
                } header: { Text("Controller") } footer: {
                    Text("Try it for a game that doesn't see the controller. Start the game again afterwards.")
                }
                Section {
                    Toggle("Draw with the graphics chip", isOn: $gpuRenderer)
                    Toggle("Cool drawing (3D hardware)", isOn: $gpuRaster).disabled(!gpuRenderer)
                    Toggle("Fast processor engine", isOn: $eeBlocks)
                    Toggle("Separate graphics thread", isOn: $vuThread)
                    Toggle("Work ahead", isOn: $vuLag)
                } header: { Text("Advanced") } footer: {
                    Text("Keep these on. Turning one off makes games slower, and is only useful for finding out why a game misbehaves.")
                }
                Section("Saves") {
                    Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
                }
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
        .onChange(of: smoothPicture) { _, on in model.setSmoothPicture(on) }
        .onChange(of: autoSkip) { _, on in model.setAutoSkip(on) }
        .onChange(of: coolWhenHot) { _, on in model.setCoolWhenHot(on) }
        .onChange(of: eeCycleRate) { _, rate in model.setEeCycleRate(rate) }
        .onChange(of: gpuRenderer) { _, on in model.setGpuRenderer(on) }
        .onChange(of: gpuRaster) { _, on in model.setGpuRaster(on) }
        .onChange(of: eeBlocks) { _, on in model.setEeBlocks(on) }
        .onChange(of: originalDiscSpeed) { _, on in model.setOriginalDiscSpeed(on) }
        .onChange(of: ownPadDriver) { _, on in model.setOwnPadDriver(on) }
        .onChange(of: vuThread) { _, on in model.setVuThread(on) }
        .onChange(of: vuLag) { _, on in model.setVuLag(on) }
        .onChange(of: menuSounds) { _, on in if on { MenuSounds.play(.start) } }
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
            TextField("https://", text: $coverAddress)
                .focused($typingAddress)
                .keyboardType(.URL)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()
                .submitLabel(.done)
                .accessibilityLabel("Web address for covers")
            if let search = model.coverSearch {
                HStack {
                    ProgressView(value: Double(search.done), total: Double(max(1, search.total)))
                    Text("\(search.done) of \(search.total)").font(.footnote.monospacedDigit()).foregroundStyle(.secondary)
                    Button("Stop") { model.stopFindingCovers() }.buttonStyle(.borderless)
                }
            } else {
                Button {
                    typingAddress = false
                    model.findCovers(for: model.library, tell: true)
                } label: { Label("Get missing covers", systemImage: "arrow.down.circle") }
                .disabled(coverAddress.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || model.library.isEmpty)
            }
            if let result = model.coverResult, model.coverSearch == nil { Text(result).font(.footnote).foregroundStyle(.secondary) }
        } header: { Text("Box covers") } footer: {
            Text(verbatim: "Empty: nothing is looked up. To use a cover site, paste its address with ${serial} where the game's ID goes, for example https://example.com/covers/${serial}.jpg. New games are then looked up when you add them. Covers you chose yourself are kept.")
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
                Section("Playing") {
                    LabeledContent("Time played", value: EmulatorModel.timeText(total))
                    LabeledContent("Games", value: "\(model.library.count)")
                    LabeledContent("Memory cards", value: "\(model.memoryCards.count)")
                    LabeledContent("Controller", value: model.controllerName ?? "Touch")
                }
                if !most.isEmpty {
                    Section("Most played") {
                        ForEach(most) { game in
                            LabeledContent(game.name, value: EmulatorModel.timeText(game.secondsPlayed ?? 0))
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
