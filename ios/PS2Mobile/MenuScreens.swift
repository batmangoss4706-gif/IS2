import PhotosUI
import SwiftUI
import UIKit

/// Everything outside a game: the living room (last game), all games, the first-start screen,
/// settings and profile, with the tab bar over them.
struct MenuView: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showImporter: Bool
    @Binding var showCards: Bool

    enum Tab { case games, settings, profile }
    @State private var tab = Tab.games
    @State private var showAll = false
    @State private var searching = false
    @State private var coverGame: EmulatorModel.Game?
    @State private var pickingCover = false
    @State private var pickedPhoto: PhotosPickerItem?

    private var light: Bool { tab == .games && model.library.isEmpty }

    var body: some View {
        GeometryReader { geo in
            let wide = geo.size.width > geo.size.height
            ZStack(alignment: .bottom) {
                content(wide: wide)
                MenuTabBar(tab: $tab, wide: wide, light: light, add: { showImporter = true }, home: {
                    showAll = false
                    searching = false
                })
            }
            .frame(width: geo.size.width, height: geo.size.height)
        }
        .ignoresSafeArea(.keyboard, edges: .bottom)
        .preferredColorScheme(light ? .light : .dark)
        .photosPicker(isPresented: $pickingCover, selection: $pickedPhoto, matching: .images)
        .onChange(of: pickedPhoto) { _, item in
            guard let item, let game = coverGame else { return }
            Task { await useCover(item, for: game) }
        }
    }

    @ViewBuilder private func content(wide: Bool) -> some View {
        switch tab {
        case .settings:
            SettingsScreen(model: model, showCards: $showCards)
        case .profile:
            ProfileScreen(model: model)
        case .games:
            if let game = model.featured {
                if showAll {
                    LibraryScreen(model: model, featured: game, wide: wide, searching: $searching,
                                  showCards: $showCards, back: { showAll = false; searching = false }, chooseCover: chooseCover)
                } else {
                    LivingRoomScreen(model: model, game: game, wide: wide, showCards: $showCards,
                                     search: { searching = true; showAll = true }, all: { showAll = true })
                }
            } else {
                StudioScreen(model: model, wide: wide, showImporter: $showImporter, showCards: $showCards)
            }
        }
    }

    private func chooseCover(_ game: EmulatorModel.Game) {
        coverGame = game
        pickedPhoto = nil
        pickingCover = true
    }

    @MainActor private func useCover(_ item: PhotosPickerItem, for game: EmulatorModel.Game) async {
        if let data = try? await item.loadTransferable(type: Data.self), let small = GameArt.coverData(from: data) {
            GameArt.saveCover(small, for: game.id)
            model.artChanged()
        } else {
            model.alertMessage = "Couldn't use that photo as a cover."
        }
        pickedPhoto = nil
    }
}

// MARK: - Shared pieces

private let ink = Color(red: 0.106, green: 0.090, blue: 0.078)
private let surface = Color(red: 0.071, green: 0.071, blue: 0.078)
private let accent = Color(red: 1.0, green: 0.353, blue: 0.271)

/// Glass for controls that float over the pictures.
private struct Glass<S: Shape>: ViewModifier {
    let shape: S
    func body(content: Content) -> some View {
        content
            .background(.ultraThinMaterial, in: shape)
            .overlay(shape.stroke(Color.white.opacity(0.18), lineWidth: 0.7))
            .shadow(color: .black.opacity(0.18), radius: 14, y: 8)
    }
}

private struct RoundIcon: View {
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

private struct MoreMenu: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showCards: Bool
    var body: some View {
        Menu {
            Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
            ShareLink(item: model.sessionLogURL) { Label("Share log", systemImage: "square.and.arrow.up") }
        } label: { RoundIcon(symbol: "ellipsis") }
        .accessibilityLabel("More")
    }
}

private struct PlayButton: View {
    var height: CGFloat = 52
    let action: () -> Void
    var body: some View {
        Button(action: action) {
            HStack(spacing: 9) {
                Image(systemName: "play.fill").font(.system(size: 16, weight: .semibold))
                Text("Play").font(.system(size: 17, weight: .semibold))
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
                    .frame(width: 104, height: 42)
                } else {
                    VStack(spacing: 3) {
                        Image(systemName: on ? symbol + ".fill" : symbol).font(.system(size: 19, weight: .medium))
                        Text(title).font(.system(size: 10.5, weight: on ? .semibold : .medium))
                    }
                    .frame(width: 84, height: 54)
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

/// A picture that comes with the app, filling the whole screen, and on its TV whatever the
/// game last showed. `tv` is where the tube sits in the picture (0...1).
private struct SceneImage: View {
    let name: String
    let size: CGSize
    var tv: CGRect?
    var maskName = ""
    var shot: UIImage?

    var body: some View {
        GeometryReader { geo in
            let scale = max(geo.size.width / size.width, geo.size.height / size.height)
            let w = size.width * scale, h = size.height * scale
            let x = (geo.size.width - w) / 2
            ZStack(alignment: .topLeading) {
                if let image = GameArt.bundled(name) {
                    Image(uiImage: image).resizable().frame(width: w, height: h)
                }
                if let tv {
                    tube
                        .frame(width: tv.width * w, height: tv.height * h)
                        .offset(x: tv.minX * w, y: tv.minY * h)
                }
            }
            .frame(width: w, height: h, alignment: .topLeading)
            .offset(x: x)
        }
        .ignoresSafeArea()
        .accessibilityHidden(true)
    }

    private var tube: some View {
        ZStack {
            if let shot {
                Image(uiImage: shot).resizable()
                RadialGradient(colors: [.clear, .black.opacity(0.45)], center: .center, startRadius: 40, endRadius: 170)
            } else {
                Color.black
                RadialGradient(colors: [Color(red: 0.16, green: 0.12, blue: 0.34), .black], center: .center, startRadius: 0, endRadius: 150)
                GeometryReader { g in
                    ISMark().fill(Color.white.opacity(0.88))
                        .frame(width: g.size.width * 0.3, height: g.size.height * 0.42)
                        .position(x: g.size.width / 2, y: g.size.height / 2)
                }
            }
        }
        .mask {
            if let mask = GameArt.bundled(maskName) { Image(uiImage: mask).resizable() } else { Color.black }
        }
    }
}

// MARK: - Living room: the last game

private struct LivingRoomScreen: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    let wide: Bool
    @Binding var showCards: Bool
    let search: () -> Void
    let all: () -> Void

    var body: some View {
        ZStack {
            Color(red: 0.043, green: 0.035, blue: 0.027).ignoresSafeArea()
            if wide {
                SceneImage(name: "SceneLivingWide.jpg", size: SceneInfo.wide, tv: SceneInfo.tvWide,
                           maskName: "TubeWide.png", shot: GameArt.shot(game.id))
                LinearGradient(colors: [.black.opacity(0.62), .black.opacity(0.35), .clear], startPoint: .leading, endPoint: .trailing)
                    .ignoresSafeArea()
            } else {
                SceneImage(name: "SceneLiving.jpg", size: SceneInfo.tall, tv: SceneInfo.tvTall,
                           maskName: "Tube.png", shot: GameArt.shot(game.id))
                LinearGradient(stops: [.init(color: .black.opacity(0.4), location: 0), .init(color: .clear, location: 0.17),
                                       .init(color: .clear, location: 0.47), .init(color: .black.opacity(0.72), location: 0.63),
                                       .init(color: .black.opacity(0.93), location: 0.82)], startPoint: .top, endPoint: .bottom)
                    .ignoresSafeArea()
            }
            VStack(alignment: .leading, spacing: 0) {
                header
                Spacer(minLength: 0)
                HStack(spacing: 0) {
                    info.frame(maxWidth: wide ? 330 : .infinity, alignment: .leading)
                    if wide { Spacer(minLength: 0) }
                }
            }
            .padding(.horizontal, 21)
            .padding(.top, 8)
            .padding(.bottom, wide ? 74 : 104)
        }
    }

    private var header: some View {
        HStack(spacing: 10) {
            ISMark().fill(.white).frame(width: 25, height: 27).accessibilityHidden(true)
            Spacer()
            Button(action: search) { RoundIcon(symbol: "magnifyingglass") }.buttonStyle(.plain).accessibilityLabel("Search")
            MoreMenu(model: model, showCards: $showCards)
        }
    }

    private var info: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text(game.lastPlayed == nil ? "Ready to play" : "Last played")
                .font(.system(size: 13, weight: .semibold)).opacity(0.7)
            Text(game.name)
                .font(.system(size: wide ? 30 : 38, weight: .bold)).tracking(-0.8)
                .lineLimit(2).minimumScaleFactor(0.65)
                .padding(.top, 6)
            Text(game.playedText).font(.system(size: 15)).opacity(0.7).padding(.top, 7)
            HStack(spacing: 10) {
                PlayButton(height: wide ? 46 : 52) { model.choose(game) }
                Button(action: all) {
                    Text("All games").font(.system(size: 17, weight: .semibold))
                        .frame(width: 132, height: wide ? 46 : 52)
                        .contentShape(Capsule())
                        .modifier(Glass(shape: Capsule()))
                }
                .buttonStyle(.plain)
            }
            .padding(.top, wide ? 14 : 20)
        }
        .foregroundStyle(.white)
    }
}

// MARK: - All games

private struct LibraryScreen: View {
    @ObservedObject var model: EmulatorModel
    let featured: EmulatorModel.Game
    let wide: Bool
    @Binding var searching: Bool
    @Binding var showCards: Bool
    let back: () -> Void
    let chooseCover: (EmulatorModel.Game) -> Void

    @AppStorage("librarySort") private var sort = "recent"
    @State private var query = ""
    @State private var removing: EmulatorModel.Game?
    @FocusState private var typing: Bool

    private var games: [EmulatorModel.Game] {
        var list = model.library
        let q = query.trimmingCharacters(in: .whitespaces)
        if searching && !q.isEmpty { list = list.filter { $0.name.localizedCaseInsensitiveContains(q) || $0.gameID.localizedCaseInsensitiveContains(q) } }
        if sort == "recent" { list.sort { ($0.lastPlayed ?? $0.added) > ($1.lastPlayed ?? $1.added) } }
        return list
    }

    var body: some View {
        ZStack(alignment: .top) {
            surface.ignoresSafeArea()
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if searching { Color.clear.frame(height: 72) } else { hero }
                    HStack {
                        Text(searching ? "Results" : "Library").font(.system(size: 21, weight: .semibold))
                        Spacer()
                        Menu {
                            Picker("Sort", selection: $sort) {
                                Text("Recent").tag("recent")
                                Text("Name").tag("name")
                            }
                        } label: {
                            HStack(spacing: 4) {
                                Text(sort == "recent" ? "Recent" : "Name")
                                Image(systemName: "chevron.down").font(.system(size: 11, weight: .semibold))
                            }
                            .font(.system(size: 14.5, weight: .medium)).foregroundStyle(.secondary)
                            .frame(minHeight: 44)
                        }
                    }
                    .padding(.horizontal, 21)
                    if games.isEmpty {
                        Text("No game with that name.").foregroundStyle(.secondary).padding(21)
                    }
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 100, maximum: 170), spacing: 13)], spacing: 20) {
                        ForEach(games) { game in tile(game) }
                    }
                    .padding(.horizontal, 21)
                    .padding(.bottom, 116)
                }
            }
            .ignoresSafeArea(edges: searching ? [] : .top)
            .scrollDismissesKeyboard(.immediately)
            header
        }
        .foregroundStyle(.white)
        .onAppear { typing = searching }
        .confirmationDialog("Remove this game?", isPresented: Binding(get: { removing != nil }, set: { if !$0 { removing = nil } }),
                            titleVisibility: .visible, presenting: removing) { game in
            Button("Remove \(game.name)", role: .destructive) { model.remove(game) }
        } message: { game in
            Text(game.unpacked == true
                 ? "The copy the app unpacked is deleted. The compressed file it came from and your memory cards stay."
                 : "It only leaves this list. The disc file and your memory cards stay.")
        }
    }

    private var header: some View {
        HStack(spacing: 10) {
            Button(action: back) { RoundIcon(symbol: "chevron.left") }.buttonStyle(.plain).accessibilityLabel("Back")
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
            }
            Button {
                searching.toggle()
                query = ""
                typing = searching
            } label: { RoundIcon(symbol: searching ? "xmark" : "magnifyingglass") }
            .buttonStyle(.plain).accessibilityLabel(searching ? "Stop searching" : "Search")
            if !searching { MoreMenu(model: model, showCards: $showCards) }
        }
        .padding(.horizontal, 21)
        .padding(.top, 8)
        .padding(.bottom, 10)
        .background(LinearGradient(colors: [.black.opacity(0.6), .clear], startPoint: .top, endPoint: .bottom).ignoresSafeArea())
    }

    private var hero: some View {
        ZStack(alignment: .bottomLeading) {
            Color.black
                .overlay {
                    if let art = GameArt.shot(featured.id) ?? GameArt.cover(featured.id) {
                        Image(uiImage: art).resizable().scaledToFill()
                    } else {
                        NameArt(title: featured.name, showTitle: false)
                    }
                }
                .clipped()
            LinearGradient(stops: [.init(color: .clear, location: 0.35), .init(color: surface.opacity(0.85), location: 0.8),
                                   .init(color: surface, location: 1)], startPoint: .top, endPoint: .bottom)
            VStack(alignment: .leading, spacing: 0) {
                Text(featured.lastPlayed == nil ? "Ready to play" : "Last played")
                    .font(.system(size: 13, weight: .semibold)).opacity(0.75)
                Text(featured.name).font(.system(size: wide ? 28 : 34, weight: .bold)).tracking(-0.7)
                    .lineLimit(2).minimumScaleFactor(0.7).padding(.top, 5)
                HStack(spacing: 16) {
                    PlayButton(height: 48) { model.choose(featured) }.frame(width: 142)
                    Text(featured.playedText).font(.system(size: 13, weight: .medium)).opacity(0.75).lineLimit(2)
                }
                .padding(.top, 14)
            }
            .padding(.horizontal, 21)
            .padding(.bottom, 14)
        }
        .frame(height: wide ? 300 : 450)
        .padding(.bottom, 12)
    }

    private func tile(_ game: EmulatorModel.Game) -> some View {
        Button { model.choose(game) } label: {
            VStack(alignment: .leading, spacing: 3) {
                Color.black
                    .aspectRatio(3.0 / 4.0, contentMode: .fit)
                    .overlay {
                        if let cover = GameArt.cover(game.id) {
                            Image(uiImage: cover).resizable().scaledToFill()
                        } else {
                            NameArt(title: game.name, shot: GameArt.shot(game.id))
                        }
                    }
                    .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                    .overlay(RoundedRectangle(cornerRadius: 12, style: .continuous).stroke(Color.white.opacity(0.16), lineWidth: 0.7))
                Text(game.name).font(.system(size: 13.5, weight: .semibold)).lineLimit(1).padding(.top, 6)
                Text(game.lastPlayed.map { $0.formatted(.relative(presentation: .named)) } ?? "Not played yet")
                    .font(.system(size: 12.5)).foregroundStyle(.secondary).lineLimit(1)
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .contextMenu {
            Button { model.choose(game) } label: { Label("Play", systemImage: "play") }
            Button { chooseCover(game) } label: { Label("Choose cover", systemImage: "photo") }
            if GameArt.cover(game.id) != nil {
                Button { GameArt.removeCover(game.id); model.artChanged() } label: { Label("Remove cover", systemImage: "xmark.circle") }
            }
            Button(role: .destructive) { removing = game } label: { Label("Remove game", systemImage: "trash") }
        }
    }
}

/// Stands in for a cover: the last picture from the game (or a colour of its own) and the name.
private struct NameArt: View {
    let title: String
    var shot: UIImage?
    var showTitle = true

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
                Text(title).font(.system(size: 17, weight: .bold)).tracking(-0.3)
                    .lineLimit(4).minimumScaleFactor(0.7).multilineTextAlignment(.leading)
                    .foregroundStyle(.white).padding(11)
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
            SceneImage(name: wide ? "SceneStudioWide.jpg" : "SceneStudio.jpg", size: wide ? SceneInfo.wide : SceneInfo.tall)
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
    @AppStorage("eeFast") private var eeBlocks = true
    @AppStorage("vuLag") private var vuLag = true
    @AppStorage("gpuRenderer") private var gpuRenderer = true
    @AppStorage("gpuRaster") private var gpuRaster = true
    @AppStorage("smoothPicture") private var smoothPicture = true

    var body: some View {
        NavigationStack {
            Form {
                Section("Picture") {
                    Toggle("Smooth picture", isOn: $smoothPicture)
                    Toggle("Show FPS", isOn: $showStats)
                }
                Section {
                    Toggle("Skip frames when needed", isOn: $autoSkip)
                    Picker("Game speed or accuracy", selection: $eeCycleRate) {
                        Text("Fastest").tag(2.0)
                        Text("Balanced").tag(1.5)
                        Text("Most accurate").tag(1.0)
                    }
                } header: { Text("Speed") } footer: {
                    Text("Frames are only skipped when the graphics chip can't keep up.")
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
                Section("Help") {
                    ShareLink(item: model.sessionLogURL) { Label("Share log", systemImage: "square.and.arrow.up") }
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
        .onChange(of: eeCycleRate) { _, rate in model.setEeCycleRate(rate) }
        .onChange(of: gpuRenderer) { _, on in model.setGpuRenderer(on) }
        .onChange(of: gpuRaster) { _, on in model.setGpuRaster(on) }
        .onChange(of: eeBlocks) { _, on in model.setEeBlocks(on) }
        .onChange(of: vuThread) { _, on in model.setVuThread(on) }
        .onChange(of: vuLag) { _, on in model.setVuLag(on) }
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
