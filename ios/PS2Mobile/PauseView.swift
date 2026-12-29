import SwiftUI

/// Over a game that waits: everything there is to do, for a thumb or a controller.
struct PauseView: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showCards: Bool

    private enum Item: Int, Identifiable {
        case goOn, save, back, states, trophies, picture, settings, cards, players, leave
        var id: Int { rawValue }
    }
    @State private var spot = Item.goOn
    /// "Go back" asks once: the second press does it.
    @State private var sure = false
    @State private var saved: Date?
    @State private var saving = false

    private var padded: Bool { model.controllerName != nil }
    private var items: [Item] {
        var all: [Item] = [.goOn, .save]
        if last != nil { all.append(.back) }
        all += [.states, .trophies, .picture, .settings, .cards]
        if model.padCount > 0 { all.append(.players) }
        return all + [.leave]
    }
    /// The newest state the player could want to go back to.
    private var last: EmulatorModel.SavedState? { model.states.first { $0.note == nil } }

    var body: some View {
        GeometryReader { geo in
            let wide = geo.size.width > geo.size.height
            ZStack {
                Color.black.opacity(0.35).ignoresSafeArea().background(.ultraThinMaterial).ignoresSafeArea()
                ScrollViewReader { proxy in
                    ScrollView {
                        VStack(alignment: .leading, spacing: 0) {
                            title
                            LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 12), count: wide ? 2 : 1), spacing: wide ? 10 : 11) {
                                ForEach(items) { item in button(item, wide: wide).id(item.id) }
                            }
                            .padding(.top, wide ? 14 : 22)
                        }
                        .padding(.horizontal, 24).padding(.vertical, wide ? 18 : 40)
                        .frame(maxWidth: wide ? 720 : 460)
                        .frame(maxWidth: .infinity, minHeight: geo.size.height)
                    }
                    .scrollBounceBehavior(.basedOnSize)
                    .onChange(of: spot) { _, to in withAnimation(.easeOut(duration: 0.15)) { proxy.scrollTo(to.id, anchor: .center) } }
                }
            }
            .onReceive(MenuPad.shared.pause) { pressed($0, across: wide ? 2 : 1) }
        }
        .environment(\.colorScheme, .dark)
        .disabled(model.stateBusy)
        .onChange(of: model.stateBusy) { _, busy in
            // (Only what was started here: the list of states says so itself.)
            if !busy && saving { saving = false; if model.stateNote == nil { saved = Date(); MenuSounds.play(.put) } }
        }
        .onChange(of: spot) { _, _ in sure = false }
        .alert("Save states", isPresented: Binding(get: { model.stateNote != nil && model.showingStates == nil }, set: { if !$0 { model.stateNote = nil } })) {
            Button("OK", role: .cancel) {}
        } message: { Text(model.stateNote ?? "") }
    }

    private var title: some View {
        VStack(alignment: .leading, spacing: 3) {
            Text("Paused").font(.system(size: 13, weight: .semibold)).opacity(0.7)
            Text(model.playingGame?.name ?? "Game").font(.system(size: 28, weight: .bold)).tracking(-0.5).lineLimit(1).minimumScaleFactor(0.6)
        }
        .foregroundStyle(.white)
    }

    private func button(_ item: Item, wide: Bool) -> some View {
        let first = item == .goOn, shape = RoundedRectangle(cornerRadius: 16)
        return Button { spot = item; act(item) } label: {
            HStack(spacing: 13) {
                Image(systemName: symbol(item)).font(.system(size: 18, weight: .semibold)).frame(width: 26)
                VStack(alignment: .leading, spacing: 1) {
                    Text(name(item)).font(.system(size: 16.5, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.8)
                    if let more = detail(item) { Text(more).font(.system(size: 12.5, weight: .medium)).opacity(0.7).lineLimit(1).minimumScaleFactor(0.8) }
                }
                Spacer(minLength: 0)
                if item == .save && saving { ProgressView().tint(.white) }
            }
            .foregroundStyle(first ? Color.black : item == .back && sure ? Color.orange : Color.white)
            .padding(.horizontal, 16)
            .frame(height: 54)
            .background(first ? Color.white : Color.white.opacity(0.13), in: shape)
            .contentShape(shape)
        }
        .buttonStyle(.plain)
        .modifier(PadRing(on: padded && spot == item, shape: shape, gap: 3))
    }

    private func symbol(_ item: Item) -> String {
        switch item {
        case .goOn: return "play.fill"
        case .save: return "plus.circle"
        case .back: return "arrow.uturn.backward"
        case .states: return "clock.arrow.circlepath"
        case .trophies: return "trophy"
        case .picture: return "tv"
        case .settings: return "slider.horizontal.3"
        case .cards: return "sdcard"
        case .players: return "person.2"
        case .leave: return "house"
        }
    }
    private func name(_ item: Item) -> String {
        switch item {
        case .goOn: return "Continue"
        case .save: return "Save this moment"
        case .back: return sure ? "Press again to go back" : "Go back to the last save"
        case .states: return "Save states"
        case .trophies: return "Achievements"
        case .picture: return "Retro filter"
        case .settings: return "Settings for this game"
        case .cards: return "Memory cards"
        case .players: return model.padCount > 1 ? "Swap players" : "Controller plays as"
        case .leave: return "Leave the game"
        }
    }
    private func detail(_ item: Item) -> String? {
        switch item {
        case .save: return saved.map { "Saved at \($0.formatted(date: .omitted, time: .shortened))" }
        case .back:
            guard let last else { return nil }
            let when = last.date.formatted(.relative(presentation: .named))
            if let name = last.called { return "\(name), \(when)" }
            return when
        case .picture: return (RetroLook(rawValue: model.playSettings.retroLook) ?? RetroLook.allCases[0]).name
        case .settings:
            let count = model.playingGame.map { model.ownSettings($0).count } ?? 0
            return count == 0 ? nil : "\(count) changed"
        case .players: return model.padCount > 1 ? nil : model.touchFirst ? "Player 2, touch is player 1" : "Player 1"
        case .leave: return "It waits where you are"
        default: return nil
        }
    }

    private func act(_ item: Item) {
        guard let game = model.playingGame, !model.stateBusy else { return }
        switch item {
        case .goOn: model.unpause()
        case .save: saving = true; model.saveState(game)
        case .back:
            guard let last else { return }
            if sure { sure = false; MenuSounds.play(.start); model.loadState(last, of: game) } else { sure = true; MenuSounds.play(.turn) }
        case .states: model.showingStates = game
        case .trophies: model.showingTrophies = game
        case .picture: turnFilter(1)
        case .settings: model.showingSettings = game
        case .cards: showCards = true
        case .players: MenuSounds.play(.turn); model.swapPlayers()
        case .leave: MenuSounds.play(.up); model.goHome()
        }
    }
    private func turnFilter(_ by: Int) {
        let all = RetroLook.allCases.map { $0.rawValue }, now = all.firstIndex(of: model.playSettings.retroLook) ?? 0
        MenuSounds.play(.channel)
        model.change(\.retroLook, RetroLook.key, to: all[(now + by + all.count) % all.count])
    }

    private func pressed(_ press: MenuPad.Press, across: Int) {
        guard !model.stateBusy, model.stateNote == nil else { return }
        let first = !press.held, all = items
        let at = all.firstIndex(of: spot) ?? 0
        var by = 0
        switch press.key {
        case .select: if first, press.take() { act(spot) }; return
        case .back: if first, press.take() { model.unpause() }; return
        case .left, .right:
            let step = press.key == .right ? 1 : -1
            if spot == .picture && across == 1 { if first, press.take() { turnFilter(step) }; return }
            guard across > 1, (at % across == 0) == (step > 0) else { return }
            by = step
        case .up: by = -across
        case .down: by = across
        default: return
        }
        guard press.take() else { return }
        var to = at + by
        if to >= all.count, at / across < (all.count - 1) / across { to = all.count - 1 }
        guard all.indices.contains(to) else { if first { MenuSounds.play(.end) }; return }
        spot = all[to]
        MenuSounds.play(.move)
    }
}
