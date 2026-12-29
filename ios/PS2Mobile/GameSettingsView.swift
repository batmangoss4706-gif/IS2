import SwiftUI

/// Favorites and the player's own shelves, for a game's menus.
struct ShelfButtons: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    var body: some View {
        let favorite = model.isFavorite(game)
        Button { model.setFavorite(game, !favorite) } label: {
            Label(favorite ? "Remove from favorites" : "Add to favorites", systemImage: favorite ? "star.slash" : "star")
        }
        Menu {
            ForEach(model.shelves) { shelf in
                let on = model.isOn(shelf, game)
                Button { model.put(game, on: shelf, !on) } label: { if on { Label(shelf.name, systemImage: "checkmark") } else { Text(shelf.name) } }
            }
            Button { model.namingShelf = EmulatorModel.NewShelf(game: game) } label: { Label("New shelf", systemImage: "plus") }
        } label: { Label("Put on a shelf", systemImage: "books.vertical") }
        Menu {
            Picker("Status", selection: Binding(get: { model.gameStatus(of: game) }, set: { model.setStatus($0, for: game) })) {
                Text("None").tag(GameStatus?.none)
                ForEach(GameStatus.allCases) { Label($0.name, systemImage: $0.symbol).tag(GameStatus?.some($0)) }
            }
        } label: { Label("How far you are", systemImage: model.gameStatus(of: game)?.symbol ?? "flag") }
        Button { model.showingHistory = game } label: { Label("Play history", systemImage: "chart.bar") }
    }
}

/// Naming a new shelf, and the list of them.
struct ShelfDialogs: ViewModifier {
    @ObservedObject var model: EmulatorModel
    @State private var name = ""
    func body(content: Content) -> some View {
        content
            .alert("New shelf", isPresented: Binding(get: { model.namingShelf != nil }, set: { if !$0 { model.namingShelf = nil } }), presenting: model.namingShelf) { wanted in
                TextField("Playing now", text: $name)
                Button("Make it") { model.addShelf(name, with: wanted.game); name = "" }
                Button("Cancel", role: .cancel) { name = "" }
            } message: { wanted in
                Text(wanted.game.map { "\($0.name) goes on it." } ?? "Put games on it from their menus. A shelf shows once something is on it.")
            }
            .sheet(isPresented: $model.editingShelves) { ShelfEditor(model: model).preferredColorScheme(.dark) }
    }
}

private struct ShelfEditor: View {
    @ObservedObject var model: EmulatorModel
    @Environment(\.dismiss) private var dismiss
    var body: some View {
        NavigationStack {
            List {
                Section {
                    ForEach(model.shelves) { shelf in
                        HStack {
                            TextField("Name", text: Binding(get: { model.shelves.first { $0.id == shelf.id }?.name ?? "" }, set: { model.renameShelf(shelf, to: $0) }))
                            Text("\(model.games(on: .own(shelf.id)).count)").foregroundStyle(.secondary)
                        }
                    }
                    .onDelete { model.deleteShelves(at: $0) }
                    .onMove { model.moveShelves(from: $0, to: $1) }
                } footer: { Text("Tap a name to change it, drag to change the order. Deleting a shelf leaves its games in Games.") }
            }
            .environment(\.editMode, .constant(.active))
            .navigationTitle("Shelves")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() } }
        }
    }
}

enum SettingsText {
    static let vibration: [(String, Double)] = [("Full", 1.0), ("Light", 0.55), ("Off", 0.0)]
}

/// What is different for one game alone.
struct GameSettingsView: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss

    private var own: GameSettings { model.ownSettings(game) }
    private var general: PlaySettings { .general }

    var body: some View {
        NavigationStack {
            Form {
                speed
                picture
                controller
                fixes
                reset
            }
            .navigationTitle(game.name)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() } }
        }
        .tint(ThemeStore.accent)
    }

    private var speed: some View {
        Section("Speed") {
            row("Speed or accuracy", \.eeCycleRate, [("Fastest", 2.0), ("Balanced", 1.5), ("Most accurate", 1.0)], general.eeCycleRate)
            row("Skip frames when needed", \.autoSkip, Self.onOff, general.autoSkip)
            row("Cool down when hot", \.coolWhenHot, Self.onOff, general.coolWhenHot)
            row("Battery saver", \.saver, BatterySaver.allCases.map { ($0.name, $0.rawValue) }, general.saver)
        }
    }

    private var picture: some View {
        Section {
            row("Smooth picture", \.smoothPicture, Self.onOff, general.smoothPicture)
            row("Retro filter", \.retroLook, RetroLook.allCases.map { ($0.name, $0.rawValue) }, general.retroLook)
            if let look = own.retroLook, look != 0 {
                row("Filter strength", \.retroAmount, [("Light", 0.4), ("Medium", 0.7), ("Full", 1.0)], general.retroAmount)
            }
            row("Shape of the picture", \.screenShape, ScreenShape.allCases.map { ($0.name, $0.rawValue) }, general.screenShape)
        } header: { Text("Picture") } footer: {
            Text("Most games draw for 4:3 and look stretched in widescreen. Choose it for a game that has a widescreen option of its own, once that is on.")
        }
    }

    private var controller: some View {
        Section("Controller") {
            row("Vibration", \.vibration, SettingsText.vibration, general.vibration)
            NavigationLink { ControlsView(model: model, game: game) } label: {
                HStack(spacing: 8) {
                    if own.controls != nil { Circle().fill(ThemeStore.accent).frame(width: 8, height: 8).accessibilityLabel("Changed") }
                    Text("Controller buttons")
                }
            }
        }
    }

    private var fixes: some View {
        Section {
            row("Original disc speed", \.originalDiscSpeed, Self.onOff, general.originalDiscSpeed)
            row("The game's own controller driver", \.ownPadDriver, Self.onOff, general.ownPadDriver)
        } header: { Text("Fixes") } footer: { Text("The controller driver counts from the next time the game is started.") }
    }

    private var reset: some View {
        Section {
            Button("Reset this game", role: .destructive) { model.setOwn(GameSettings(), for: game) }.disabled(own.count == 0)
        } footer: {
            Text(own.count == 0 ? "Everything is as in the Settings tab." : "What has a dot is different for this game. Everything else follows the Settings tab.")
        }
    }

    private static let onOff: [(String, Bool)] = [("On", true), ("Off", false)]

    /// One setting: as in the Settings tab (and what that is now), or one of its values.
    private func row<T: Hashable>(_ title: String, _ path: WritableKeyPath<GameSettings, T?>, _ values: [(String, T)], _ general: T) -> some View {
        let now = model.ownSettings(game)[keyPath: path]
        let usual = values.first { $0.1 == general }?.0 ?? "Settings"
        return Picker(selection: Binding<T?>(get: { now }, set: { set(path, to: $0) })) {
            Text("As in Settings (\(usual))").tag(T?.none)
            ForEach(values.indices, id: \.self) { i in Text(values[i].0).tag(T?.some(values[i].1)) }
        } label: {
            HStack(spacing: 8) {
                if now != nil { Circle().fill(ThemeStore.accent).frame(width: 8, height: 8).accessibilityLabel("Changed") }
                Text(title)
            }
        }
        .pickerStyle(.menu)
    }

    private func set<T>(_ path: WritableKeyPath<GameSettings, T?>, to value: T?) {
        var own = model.ownSettings(game)
        own[keyPath: path] = value
        if own.retroLook == nil || own.retroLook == 0 { own.retroAmount = nil }       // (goes with the filter)
        model.setOwn(own, for: game)
    }
}
