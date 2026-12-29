import SwiftUI

/// How a real controller works a game: which button does what, and the sticks.
struct ControlSettings: Codable, Equatable {
    /// Only what is different: from the controller's button (its bit in PadButtons) to the console's.
    /// `nothing`: it does nothing at all.
    var map: [Int: Int] = [:]
    var invertX = false, invertY = false           // the right stick, mostly the camera
    var swapSticks = false
    /// How far a stick has to go before it counts (0-0.3).
    var deadZone = 0.05

    static let nothing = -1
    static let key = "controls"

    /// The same for every game that has none of its own.
    static var general: ControlSettings {
        get {
            guard let data = UserDefaults.standard.data(forKey: key), let made = try? JSONDecoder().decode(ControlSettings.self, from: data) else { return ControlSettings() }
            return made
        }
        set { if let data = try? JSONEncoder().encode(newValue) { UserDefaults.standard.set(data, forKey: key) } }
    }

    /// The console's buttons, in the order they are listed: bit and name.
    struct Button: Identifiable { let bit: Int, name: String; var id: Int { bit } }
    static let buttons: [Button] = [
        Button(bit: 14, name: "Cross"), Button(bit: 13, name: "Circle"), Button(bit: 15, name: "Square"), Button(bit: 12, name: "Triangle"),
        Button(bit: 10, name: "L1"), Button(bit: 11, name: "R1"), Button(bit: 8, name: "L2"), Button(bit: 9, name: "R2"),
        Button(bit: 1, name: "L3"), Button(bit: 2, name: "R3"), Button(bit: 4, name: "Up"), Button(bit: 6, name: "Down"),
        Button(bit: 7, name: "Left"), Button(bit: 5, name: "Right"), Button(bit: 3, name: "Start"), Button(bit: 0, name: "Select"),
    ]

    func target(of bit: Int) -> Int { map[bit] ?? bit }

    func apply(to pressed: PadButtons) -> PadButtons {
        guard !map.isEmpty else { return pressed }
        var out: UInt32 = 0
        for bit in 0..<16 where pressed.rawValue >> UInt32(bit) & 1 == 1 {
            let to = target(of: bit)
            if to >= 0 { out |= 1 << UInt32(to) }
        }
        return PadButtons(rawValue: out)
    }

    /// For each of the console's buttons how hard it is pressed, from the same for the controller's.
    func apply(to pressure: [UInt8]) -> [UInt8] {
        guard !map.isEmpty else { return pressure }
        var out = [UInt8](repeating: 0, count: 16)
        for bit in 0..<16 {
            let to = target(of: bit)
            if to >= 0 { out[to] = max(out[to], pressure[bit]) }
        }
        return out
    }
}

/// Choosing all that: for every game, or for one.
struct ControlsView: View {
    @ObservedObject var model: EmulatorModel
    /// nil: what counts for every game.
    let game: EmulatorModel.Game?
    @State private var now = ControlSettings()

    var body: some View {
        Form {
            Section {
                ForEach(ControlSettings.buttons) { button in row(button.bit, button.name) }
            } header: { Text("Buttons") } footer: {
                Text("On the left the controller's button by where it is, on the right what it does in the game. (The bottom one of the four is Cross, the right one Circle.)")
            }
            Section {
                Toggle("Camera up and down reversed", isOn: change(\.invertY))
                Toggle("Camera left and right reversed", isOn: change(\.invertX))
                Toggle("Swap the sticks", isOn: change(\.swapSticks))
                Picker("Dead spot in the middle", selection: change(\.deadZone)) {
                    Text("Small").tag(0.05)
                    Text("Medium").tag(0.12)
                    Text("Large").tag(0.2)
                }
            } header: { Text("Sticks") } footer: { Text("A larger dead spot helps when the camera or a character moves by itself.") }
            Section {
                Button("Back to normal", role: .destructive) { now = ControlSettings(); save() }.disabled(now == ControlSettings())
                if game != nil {
                    Button("As for every other game") { model.setControls(nil, for: game); now = ControlSettings.general }
                        .disabled(model.ownControls(game) == nil)
                }
            }
        }
        .navigationTitle(game == nil ? "Controller buttons" : "Buttons for this game")
        .navigationBarTitleDisplayMode(.inline)
        .onAppear { now = model.ownControls(game) ?? ControlSettings.general }
    }

    private func row(_ bit: Int, _ name: String) -> some View {
        Picker(selection: Binding(get: { now.target(of: bit) }, set: { to in
            now.map[bit] = to == bit ? nil : to
            save()
        })) {
            ForEach(ControlSettings.buttons) { Text($0.name).tag($0.bit) }
            Text("Nothing").tag(ControlSettings.nothing)
        } label: {
            HStack(spacing: 8) {
                if now.map[bit] != nil { Circle().fill(ThemeStore.accent).frame(width: 8, height: 8).accessibilityLabel("Changed") }
                Text(name)
            }
        }
        .pickerStyle(.menu)
    }

    private func change<T>(_ path: WritableKeyPath<ControlSettings, T>) -> Binding<T> {
        Binding(get: { now[keyPath: path] }, set: { now[keyPath: path] = $0; save() })
    }
    private func save() { model.setControls(now, for: game) }
}

/// Who plays with what, and a way to change places.
struct PlayersRow: View {
    @ObservedObject var model: EmulatorModel
    var body: some View {
        let two = model.padCount > 1
        Button { model.swapPlayers() } label: {
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text(two ? "Swap players 1 and 2" : model.touchFirst ? "Controller is player 2" : "Controller is player 1")
                    Text(two ? "Two controllers are connected." : model.touchFirst ? "The touch controls are player 1. Tap to change back." : "Tap to make it player 2, with the touch controls as player 1.")
                        .font(.caption).foregroundStyle(.secondary)
                }
                Spacer(minLength: 8)
                Image(systemName: "arrow.up.arrow.down").foregroundStyle(.secondary)
            }
            .contentShape(Rectangle())
        }
        .foregroundStyle(.primary)
    }
}
