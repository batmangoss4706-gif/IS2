import SwiftUI
import UIKit

/// The small thing that belongs to a save state. Each is a sheet of pictures (Keep*.webp, 8 across and 4 down):
/// 24 of it going round, then 8 in which it loses heart.
enum Keepsake: Int, CaseIterable {
    case lantern, flask, mushroom, rocket, chest, cactus, robot, crystal, bell, car, planet, boat
    static let round = 24, sinking = 8

    var name: String {
        switch self {
        case .lantern: return "Lantern"
        case .flask: return "Potion"
        case .mushroom: return "Mushroom"
        case .rocket: return "Rocket"
        case .chest: return "Chest"
        case .cactus: return "Cactus"
        case .robot: return "Robot"
        case .crystal: return "Crystal"
        case .bell: return "Bell"
        case .car: return "Toy car"
        case .planet: return "Planet"
        case .boat: return "Boat"
        }
    }

    // MARK: Which one

    private static let store = "keepsakes"
    /// Chosen by the player, or else one that follows from the file's name: always the same.
    static func of(_ state: EmulatorModel.SavedState) -> Keepsake {
        let file = state.key
        if let all = UserDefaults.standard.dictionary(forKey: store) as? [String: Int], let number = all[file], let one = Keepsake(rawValue: number) { return one }
        var sum: UInt32 = 2_166_136_261
        for byte in file.utf8 { sum = (sum ^ UInt32(byte)) &* 16_777_619 }
        return Keepsake(rawValue: Int((sum >> 7) % UInt32(allCases.count))) ?? .lantern
    }
    static func choose(_ one: Keepsake?, for state: EmulatorModel.SavedState) {
        var all = UserDefaults.standard.dictionary(forKey: store) as? [String: Int] ?? [:]
        all[state.key] = one?.rawValue
        UserDefaults.standard.set(all, forKey: store)
    }

    // MARK: Pictures

    private var sheet: UIImage? {
        guard let path = Bundle.main.path(forResource: "Keep" + String(describing: self).capitalized, ofType: "webp") else { return nil }
        return UIImage(contentsOfFile: path)
    }
    /// All of them, for the one that is looked at up close. Drawn once here, so that nothing has to be unpacked while it moves.
    func pictures() -> [UIImage] {
        guard let whole = sheet?.cgImage else { return [] }
        let w = whole.width / 8, h = whole.height / 4
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        return (0..<Self.round + Self.sinking).compactMap { i in
            guard let part = whole.cropping(to: CGRect(x: i % 8 * w, y: i / 8 * h, width: w, height: h)) else { return nil }
            return UIGraphicsImageRenderer(size: CGSize(width: w, height: h), format: format).image { _ in
                UIImage(cgImage: part).draw(in: CGRect(x: 0, y: 0, width: w, height: h))
            }
        }
    }
    /// At rest, for the list: a small sheet with all twelve side by side, in the order above.
    private static let stills: [UIImage] = {
        guard let path = Bundle.main.path(forResource: "KeepStills", ofType: "webp"), let whole = UIImage(contentsOfFile: path)?.cgImage else { return [] }
        let w = whole.width / allCases.count
        return allCases.compactMap { one in
            whole.cropping(to: CGRect(x: one.rawValue * w, y: 0, width: w, height: whole.height)).map { UIImage(cgImage: $0) }
        }
    }()
    var still: UIImage? { Self.stills.indices.contains(rawValue) ? Self.stills[rawValue] : nil }
}

/// One up close. It hops when it is picked up and goes round slowly; `sad`: it turns to the player and hangs its head.
struct KeepsakeView: View {
    let kind: Keepsake
    let sad: Bool
    let size: CGFloat
    @State private var pictures: [UIImage] = []
    @State private var since = Date()
    /// Where in its round it was when it heard.
    @State private var from = 0.0
    @State private var cheered = false
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private static let pace = 7.0, facing = 0.28, sinking = 0.55, rising = 0.40, hop = 0.42

    var body: some View {
        TimelineView(.animation(minimumInterval: 1 / 30, paused: reduceMotion || pictures.isEmpty)) { line in
            let now = max(0, line.date.timeIntervalSince(since))
            let up = lift(now)
            ZStack(alignment: .bottom) {
                Ellipse().fill(Color.black.opacity(0.45 * (1 - 0.5 * up)))
                    .frame(width: size * 0.62, height: size * 0.10).blur(radius: size * 0.03).offset(y: -size * 0.015)
                if pictures.indices.contains(number(now)) {
                    Image(uiImage: pictures[number(now)]).resizable().frame(width: size, height: size)
                        .offset(y: -CGFloat(up) * size * 0.13)
                }
            }
            .frame(width: size, height: size)
        }
        .onAppear { pictures = kind.pictures(); since = Date() }
        .onChange(of: kind) { _, new in pictures = new.pictures(); from = 0; cheered = false; since = Date() }
        .onChange(of: sad) { _, now in
            let gone = Date().timeIntervalSince(since)
            from = now ? spin(gone) : 0
            cheered = !now
            since = Date()
        }
        .accessibilityElement()
        .accessibilityLabel(kind.name)
    }

    /// How far round (0..<24) while it is happy.
    private func spin(_ t: Double) -> Double {
        let begun = t - (cheered ? Self.rising : 0)
        return begun > 0 ? (begun * Self.pace).truncatingRemainder(dividingBy: Double(Keepsake.round)) : 0
    }
    private func number(_ t: Double) -> Int {
        let round = Keepsake.round, last = round + Keepsake.sinking - 1
        if reduceMotion { return sad ? last : 0 }
        if sad {
            if t < Self.facing {
                let end = from > Double(round) / 2 ? Double(round) : 0, k = t / Self.facing
                return Int(from + (end - from) * k * (2 - k)) % round
            }
            return min(last, round + Int((t - Self.facing) / Self.sinking * Double(Keepsake.sinking)))
        }
        if cheered && t < Self.rising { return max(round, last - Int(t / Self.rising * Double(Keepsake.sinking))) }
        return Int(spin(t)) % round
    }
    /// 0...1: how high it is in its hop.
    private func lift(_ t: Double) -> Double {
        let begun = t - (cheered ? Self.rising : 0)
        guard !sad, !reduceMotion, begun > 0, begun < Self.hop else { return 0 }
        return sin(.pi * begun / Self.hop)
    }
}

/// A game's save states: save as many as wanted, go back to any of them.
struct StatesView: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss
    @State private var chosen: EmulatorModel.SavedState?
    @State private var deleting = false
    @State private var renaming = false
    @State private var newName = ""
    /// Goes up when another keepsake was chosen.
    @State private var swaps = 0
    /// What the controller is at: 0 is "Save this moment", if there is that.
    @State private var spot = 0

    private var current: Bool { model.isCurrent(game) }
    private var padded: Bool { model.controllerName != nil }
    private var lead: Int { current ? 1 : 0 }

    var body: some View {
        NavigationStack {
            ScrollViewReader { proxy in
                list.onChange(of: spot) { _, to in
                    if model.states.indices.contains(to - lead) { withAnimation { proxy.scrollTo(model.states[to - lead].id, anchor: .center) } }
                }
            }
            .disabled(model.stateBusy)
            .overlay { if let state = chosen { close(state) } }
            .overlay { if model.stateBusy { ProgressView().controlSize(.large) } }
            .navigationTitle("Save states")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() }.disabled(model.stateBusy) }
            .interactiveDismissDisabled(model.stateBusy)
            .onAppear { model.refreshStates(game) }
            .onReceive(MenuPad.shared.sheet) { pressed($0) }
            .alert("Name this save", isPresented: $renaming, presenting: chosen) { state in
                TextField("Before the boss", text: $newName)
                Button("Save") { if let new = model.rename(state, to: newName, of: game) { chosen = new } }
                Button("Cancel", role: .cancel) {}
            } message: { _ in Text("Leave it empty to go back to the date.") }
            .alert("Save states", isPresented: Binding(get: { model.stateNote != nil }, set: { if !$0 { model.stateNote = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(model.stateNote ?? "") }
        }
    }

    private var list: some View {
        List {
            if current {
                Section {
                    Button { model.saveState(game) } label: { Label("Save this moment", systemImage: "plus") }
                        .listRowBackground(shade(padded && spot == 0))
                }
            }
            Section {
                ForEach(Array(model.states.enumerated()), id: \.element.id) { i, state in
                    Button { open(state, deleting: false) } label: { row(state) }
                        .foregroundStyle(.primary)
                        .listRowBackground(shade(padded && spot == i + lead))
                        .swipeActions {
                            if !model.isLocked(state) { Button { open(state, deleting: true) } label: { Label("Delete", systemImage: "trash") }.tint(.red) }
                        }
                        .id(state.id)
                }
            } footer: { Text(footer) }
        }
    }
    private func shade(_ on: Bool) -> Color { on ? ThemeStore.badge.opacity(0.75) : Color(uiColor: .secondarySystemGroupedBackground) }

    private var footer: String {
        let first = !model.states.isEmpty ? "Tap one to go back to it.\n\n" : current ? "" : "No save states yet. Make one from the bar at the top of the screen while you play.\n\n"
        return first + "Keep saving in the game too: an update of the app can make save states unusable. Your memory cards aren't part of a save state and stay as they are."
    }

    private func open(_ state: EmulatorModel.SavedState, deleting: Bool) {
        self.deleting = deleting
        MenuSounds.play(deleting ? .sad : .pull)
        withAnimation(.spring(response: 0.35, dampingFraction: 0.8)) { chosen = state }
    }
    private func shut() {
        MenuSounds.play(.put)
        withAnimation(.easeOut(duration: 0.18)) { chosen = nil }
        deleting = false
    }
    private func ask() { deleting = true; MenuSounds.play(.sad) }
    private func lock(_ state: EmulatorModel.SavedState) {
        let on = !model.isLocked(state)
        model.setLocked(state, on)
        MenuSounds.play(on ? .put : .pull)
    }
    private func spare() { deleting = false; MenuSounds.play(.pull) }
    private func delete(_ state: EmulatorModel.SavedState) {
        withAnimation(.easeOut(duration: 0.18)) { chosen = nil }
        deleting = false
        Keepsake.choose(nil, for: state)
        model.deleteState(state, of: game)
        spot = min(spot, max(0, model.states.count + lead - 1))
    }
    private func load(_ state: EmulatorModel.SavedState) {
        MenuSounds.play(.start)
        chosen = nil
        model.loadState(state, of: game)
    }

    private func pressed(_ press: MenuPad.Press) {
        guard !model.stateBusy, model.stateNote == nil else { return }
        let first = !press.held
        if let state = chosen {
            guard first, press.take() else { return }
            switch press.key {
            case .select: if deleting { spare() } else { load(state) }
            case .turn: if deleting { delete(state) } else if model.isLocked(state) { MenuSounds.play(.end) } else { ask() }
            case .star: if !deleting { lock(state) }
            case .back: if deleting { spare() } else { shut() }
            default: break
            }
            return
        }
        switch press.key {
        case .up, .down:
            guard press.take() else { return }
            let to = spot + (press.key == .down ? 1 : -1)
            if to >= 0, to < model.states.count + lead { spot = to; MenuSounds.play(.move) } else if first { MenuSounds.play(.end) }
        case .select:
            guard first, press.take() else { return }
            if current && spot == 0 { model.saveState(game) } else if model.states.indices.contains(spot - lead) { open(model.states[spot - lead], deleting: false) }
        default: break
        }
    }

    private func row(_ state: EmulatorModel.SavedState) -> some View {
        let _ = swaps
        return HStack(spacing: 14) {
            shot(state).frame(width: 112, height: 84).clipShape(RoundedRectangle(cornerRadius: 8))
            VStack(alignment: .leading, spacing: 3) {
                if let name = state.name { Text(name).lineLimit(2) }
                Text(state.date.formatted(date: .abbreviated, time: .shortened)).font(state.name == nil ? .body : .caption)
                    .foregroundStyle(state.name == nil ? Color.primary : Color.secondary)
                Text(ByteCountFormatter.string(fromByteCount: state.size, countStyle: .file)).font(.caption).foregroundStyle(.secondary)
            }
            Spacer(minLength: 0)
            if model.isLocked(state) { Image(systemName: "lock.fill").font(.caption).foregroundStyle(.secondary) }
            if let thing = Keepsake.of(state).still { Image(uiImage: thing).resizable().frame(width: 58, height: 58).accessibilityHidden(true) }
        }
        .contentShape(Rectangle())
    }

    private func shot(_ state: EmulatorModel.SavedState) -> some View {
        ZStack {
            Color.white.opacity(0.08)
            if let picture = UIImage(contentsOfFile: state.picture.path(percentEncoded: false)) {
                Image(uiImage: picture).resizable().scaledToFill()
            } else {
                Image(systemName: "photo").foregroundStyle(.secondary)      // it was dark at that moment
            }
        }
    }

    /// One state up close: its keepsake, and what can be done with it.
    private func close(_ state: EmulatorModel.SavedState) -> some View {
        let _ = swaps
        let kind = Keepsake.of(state)
        return ZStack {
            Color.black.opacity(0.72).ignoresSafeArea()
            GeometryReader { geo in ScrollView {
                VStack(spacing: 14) {
                    HStack(spacing: 6) {
                        swap("chevron.left", "Previous keepsake", kind, -1, state)
                        KeepsakeView(kind: kind, sad: deleting, size: 168)
                            .onTapGesture { change(state, kind, 1) }
                        swap("chevron.right", "Next keepsake", kind, 1, state)
                    }
                    words(state)
                    choices(state)
                }
                .padding(22)
                .frame(maxWidth: 340)
                .background(Color(red: 0.105, green: 0.105, blue: 0.118), in: RoundedRectangle(cornerRadius: 24))
                .overlay { RoundedRectangle(cornerRadius: 24).strokeBorder(ThemeStore.glow.opacity(0.45), lineWidth: 1) }
                .shadow(color: ThemeStore.glow.opacity(0.3), radius: 24)
                .onTapGesture {}                          // (only beside it a tap closes it)
                .padding(.vertical, 16)
                .frame(maxWidth: .infinity, minHeight: geo.size.height)
                .contentShape(Rectangle())
                .onTapGesture { shut() }
            }
            .scrollBounceBehavior(.basedOnSize) }
        }
        .transition(.opacity)
        .environment(\.colorScheme, .dark)
    }

    private func words(_ state: EmulatorModel.SavedState) -> some View {
        let title: String = deleting ? "Delete this save?" : (state.name ?? "Go back to this moment?")
        var text: String = deleting ? "It can't be brought back." : state.date.formatted(date: .abbreviated, time: .shortened)
        if current && !deleting { text += "\nLoading loses what you did since you last saved." }
        return VStack(spacing: 4) {
            Text(title).font(.title3.weight(.bold))
            Text(text).font(.subheadline).foregroundStyle(.secondary)
        }
        .multilineTextAlignment(.center)
    }

    @ViewBuilder private func choices(_ state: EmulatorModel.SavedState) -> some View {
        let signs = MenuPad.shared.signs, locked = model.isLocked(state)
        if deleting {
            big("Keep it", signs.select, white: true) { spare() }
            big("Delete", signs.turn, white: false, tint: .red) { delete(state) }
        } else {
            big("Load", signs.select, white: true) { load(state) }
            if current && state.note == nil && !locked { big("Save over it", nil, white: false) { chosen = nil; model.saveState(game, over: state) } }
            HStack(spacing: 10) {
                if state.note == nil { big("Rename", nil, white: false) { newName = state.called ?? ""; renaming = true } }
                big(locked ? "Unlock" : "Lock", signs.star, white: false) { lock(state) }
            }
            if !locked { big("Delete", signs.turn, white: false, tint: .red) { ask() } }
        }
    }

    private func change(_ state: EmulatorModel.SavedState, _ kind: Keepsake, _ by: Int) {
        guard !deleting else { return }
        let all = Keepsake.allCases.count
        Keepsake.choose(Keepsake(rawValue: (kind.rawValue + by + all) % all), for: state)
        swaps += 1
        MenuSounds.play(.move)
    }
    private func swap(_ symbol: String, _ label: String, _ kind: Keepsake, _ by: Int, _ state: EmulatorModel.SavedState) -> some View {
        Button { change(state, kind, by) } label: {
            Image(systemName: symbol).font(.system(size: 18, weight: .bold)).foregroundStyle(.white.opacity(0.7)).frame(width: 44, height: 90).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .opacity(deleting ? 0 : 1)
        .accessibilityLabel(label)
    }

    private func big(_ title: String, _ sign: String?, white: Bool, tint: Color = .white, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            HStack(spacing: 8) {
                if padded, let sign { Image(systemName: sign).font(.system(size: 17, weight: .medium)) }
                Text(title).font(.system(size: 17, weight: .semibold))
            }
            .foregroundStyle(white ? Color.black : tint)
            .frame(maxWidth: .infinity).frame(height: 48)
            .background(white ? Color.white : Color.white.opacity(0.10), in: Capsule())
            .contentShape(Capsule())
        }
        .buttonStyle(.plain)
    }
}
