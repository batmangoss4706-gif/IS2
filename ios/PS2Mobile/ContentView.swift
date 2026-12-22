import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct ContentView: View {
    @StateObject private var model = EmulatorModel()
    @State private var showImporter = false
    @State private var showLog = false
    @State private var showControls = true
    @State private var showCards = false
    @AppStorage("showStats") private var showStats = true
    @AppStorage("vuThread") private var vuThread = true
    @AppStorage("eeCycleRate") private var eeCycleRate = 2.0
    @AppStorage("autoSkip") private var autoSkip = true
    @AppStorage("eeFast") private var eeBlocks = true
    @AppStorage("vuLag") private var vuLag = true
    @AppStorage("gpuRenderer") private var gpuRenderer = true
    @AppStorage("smoothPicture") private var smoothPicture = true

    var body: some View {
        Group {
            if model.inGame { gameScreen } else {
                LibraryView(model: model, showImporter: $showImporter, showCards: $showCards)
            }
        }
        .sheet(isPresented: $showCards) { MemoryCardsView(model: model) }
        .preferredColorScheme(.dark)
        .fileImporter(isPresented: $showImporter, allowedContentTypes: [.item], allowsMultipleSelection: true) { result in
            switch result {
            case .success(let urls): model.importFiles(urls)
            case .failure(let error): model.alertMessage = "Couldn't open that file:\n\(error.localizedDescription)"
            }
        }
        .alert("PS2 Mobile", isPresented: Binding(
            get: { model.alertMessage != nil },
            set: { if !$0 { model.alertMessage = nil } })
        ) {
            Button("Copy details") { UIPasteboard.general.string = model.reportText }
            Button("OK", role: .cancel) {}
        } message: {
            Text(model.alertMessage ?? "")
        }
        .onAppear { model.setVuThread(vuThread); model.setEeCycleRate(eeCycleRate); model.setAutoSkip(autoSkip); model.setGpuRenderer(gpuRenderer); model.setSmoothPicture(smoothPicture); model.setEeBlocks(eeBlocks); model.setVuLag(vuLag) }
    }

    private var gameScreen: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            VStack(spacing: 8) {
                topBar
                screen
                if showLog { logView }
            }
            .padding(.horizontal, 8)

            if showControls {
                TouchControls(model: model)
                    .padding(.horizontal, 24)
                    .padding(.bottom, 12)
            }
        }
        .persistentSystemOverlays(.hidden)
    }

    private var topBar: some View {
        HStack(spacing: 14) {
            Button { model.backToLibrary() } label: { Label("Menu", systemImage: "house") }
            Button { showLog.toggle() } label: { Label("Log", systemImage: "text.alignleft") }
            Button { UIPasteboard.general.string = model.reportText } label: {
                Label("Copy log", systemImage: "doc.on.doc")
            }
            // The whole session log file (everything since the app started), ready to send.
            ShareLink(item: model.sessionLogURL) {
                Label("Share log", systemImage: "square.and.arrow.up")
            }
            Button { showControls.toggle() } label: {
                Label("Touch", systemImage: showControls ? "hand.tap.fill" : "hand.tap")
            }
            Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
            Button { showStats.toggle() } label: {
                Label("FPS", systemImage: showStats ? "speedometer" : "gauge.with.dots.needle.0percent")
            }
            Button {
                vuThread.toggle()
                model.setVuThread(vuThread)
            } label: {
                // Multithreaded VU1 (faster); turn off if a game misbehaves.
                Label("VU thread", systemImage: vuThread ? "cpu.fill" : "cpu")
            }
            Button {
                // EE cycle rate: 2.0 (fastest) -> 1.5 -> 1.0 (most accurate) -> 2.0
                eeCycleRate = eeCycleRate >= 2.0 ? 1.5 : eeCycleRate >= 1.5 ? 1.0 : 2.0
                model.setEeCycleRate(eeCycleRate)
            } label: {
                Text(String(format: "EE %.1fx", eeCycleRate)).font(.caption.bold())
            }
            .labelStyle(.titleOnly)
            Button {
                autoSkip.toggle()
                model.setAutoSkip(autoSkip)
            } label: {
                // Leave out a picture now and then when a scene is too heavy, instead of slowing the game down.
                Text(autoSkip ? "Skip auto" : "Skip off").font(.caption.bold())
            }
            Button {
                eeBlocks.toggle()
                model.setEeBlocks(eeBlocks)
            } label: {
                // EE block engine on/off (off = the plain interpreter, for comparison).
                Text(eeBlocks ? "Blocks" : "Interp").font(.caption.bold())
            }
            Button {
                vuLag.toggle()
                model.setVuLag(vuLag)
            } label: {
                // CPU and VU1/GS threads overlapping across frames (off = in lockstep at every vblank).
                Text(vuLag ? "Overlap" : "Lockstep").font(.caption.bold())
            }
            Button {
                gpuRenderer.toggle()
                model.setGpuRenderer(gpuRenderer)
            } label: {
                // Draw with Metal on the GPU, or on the CPU.
                Text(gpuRenderer ? "GPU" : "CPU draw").font(.caption.bold())
            }
            Button {
                smoothPicture.toggle()
                model.setSmoothPicture(smoothPicture)
            } label: {
                // Smoothed and sharpened picture, or the game's plain pixels.
                Text(smoothPicture ? "Smooth" : "Pixels").font(.caption.bold())
            }
            Spacer()
            if let name = model.controllerName {
                Text(name).font(.caption).foregroundStyle(.green)
            }
            Text(model.status).font(.caption.monospaced()).foregroundStyle(.secondary).lineLimit(1)
        }
        .labelStyle(.iconOnly)
        .font(.title3)
        .padding(.top, 4)
    }

    @ViewBuilder private var screen: some View {
        if model.hasPicture {
            GameScreen(display: model.display)
                .aspectRatio(4.0 / 3.0, contentMode: .fit)
                .overlay(alignment: .topLeading) { if showStats { statsBadge } }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
            Text("No picture yet").foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }

    /// Frame counter: the game's own frames per second, emulation speed vs a real PS2, and MIPS.
    private var statsBadge: some View {
        let color: Color = model.speedPercent >= 95 ? .green : model.speedPercent >= 50 ? .yellow : .red
        return Text(String(format: "%.0f FPS  ·  %.0f%%  ·  %.0f MIPS\n", model.fps, model.speedPercent, model.mips) + model.breakdown)
            .multilineTextAlignment(.leading)
            .font(.caption.monospacedDigit().bold())
            .foregroundStyle(color)
            .padding(.horizontal, 6).padding(.vertical, 3)
            .background(.black.opacity(0.6), in: RoundedRectangle(cornerRadius: 5))
            .padding(6)
            .allowsHitTesting(false)
    }

    private var logView: some View {
        ScrollViewReader { proxy in
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 2) {
                    ForEach(Array(model.logLines.enumerated()), id: \.offset) { i, line in
                        Text(line).font(.caption2.monospaced()).id(i)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .frame(height: 110)
            .background(Color.white.opacity(0.06), in: RoundedRectangle(cornerRadius: 8))
            .onChange(of: model.logLines.count) { _, count in
                if count > 0 { proxy.scrollTo(count - 1, anchor: .bottom) }
            }
        }
    }
}

/// The emulator's own Metal view inside SwiftUI. It draws by itself; nothing here runs per frame.
struct GameScreen: UIViewRepresentable {
    let display: GameDisplay
    func makeUIView(context: Context) -> GameDisplay { display }
    func updateUIView(_ view: GameDisplay, context: Context) {}
}

/// The game menu: every imported disc, ready to start. Importing only adds a game here.
struct LibraryView: View {
    @ObservedObject var model: EmulatorModel
    @Binding var showImporter: Bool
    @Binding var showCards: Bool

    var body: some View {
        NavigationStack {
            Group {
                if model.library.isEmpty {
                    ContentUnavailableView {
                        Label("No games yet", systemImage: "opticaldisc")
                    } description: {
                        Text("Import a PS2 disc image (.iso or .bin) from the Files app. It stays where it is; the app only remembers where to find it.")
                    } actions: {
                        Button("Import ISO") { showImporter = true }.buttonStyle(.borderedProminent)
                    }
                } else {
                    List {
                        ForEach(model.library) { game in
                            Button { model.play(game) } label: { GameRow(game: game) }
                        }
                        .onDelete { model.removeGames(at: $0) }
                    }
                }
            }
            .navigationTitle("Games")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button { showCards = true } label: { Label("Memory cards", systemImage: "sdcard") }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    ShareLink(item: model.sessionLogURL) { Label("Share log", systemImage: "square.and.arrow.up") }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button { showImporter = true } label: { Label("Import ISO", systemImage: "plus") }
                }
            }
        }
    }
}

struct GameRow: View {
    let game: EmulatorModel.Game

    var body: some View {
        HStack(spacing: 14) {
            Image(systemName: "opticaldisc.fill")
                .font(.system(size: 30))
                .foregroundStyle(.blue)
                .frame(width: 44)
            VStack(alignment: .leading, spacing: 3) {
                Text(game.title).font(.headline).foregroundStyle(.primary).lineLimit(2)
                Text([game.gameID, game.platform, ByteCountFormatter.string(fromByteCount: game.size, countStyle: .file)]
                        .filter { !$0.isEmpty }.joined(separator: "  ·  "))
                    .font(.caption).foregroundStyle(.secondary)
                if let played = game.lastPlayed {
                    Text("Last played \(played.formatted(.relative(presentation: .named)))")
                        .font(.caption2).foregroundStyle(.tertiary)
                }
            }
            Spacer()
            Image(systemName: "play.circle.fill").font(.title).foregroundStyle(.green)
        }
        .padding(.vertical, 6)
    }
}

/// On-screen controls: shoulder buttons along the top, D-pad and left analog stick on
/// the left, face buttons on the right, SELECT/START (and L3/R3) in the middle. Each
/// button holds its bit while a finger is on it.
struct TouchControls: View {
    @ObservedObject var model: EmulatorModel

    var body: some View {
        VStack {
            HStack {
                VStack(spacing: 6) {
                    PadKey(text: "L2", bit: .l2, model: model, shoulder: true)
                    PadKey(text: "L1", bit: .l1, model: model, shoulder: true)
                }
                Spacer()
                VStack(spacing: 6) {
                    PadKey(text: "R2", bit: .r2, model: model, shoulder: true)
                    PadKey(text: "R1", bit: .r1, model: model, shoulder: true)
                }
            }
            .padding(.top, 44)
            Spacer()
            HStack(alignment: .bottom) {
                VStack(alignment: .leading, spacing: 10) {
                    VStack(spacing: 0) {
                        PadKey(symbol: "arrowtriangle.up.fill", bit: .up, model: model, mini: true)
                        HStack(spacing: 30) {
                            PadKey(symbol: "arrowtriangle.left.fill", bit: .left, model: model, mini: true)
                            PadKey(symbol: "arrowtriangle.right.fill", bit: .right, model: model, mini: true)
                        }
                        PadKey(symbol: "arrowtriangle.down.fill", bit: .down, model: model, mini: true)
                    }
                    TouchStick(model: model)
                }
                Spacer()
                VStack(spacing: 10) {
                    HStack(spacing: 18) {
                        PadKey(text: "SELECT", bit: .select, model: model, small: true)
                        PadKey(text: "START", bit: .start, model: model, small: true)
                    }
                    HStack(spacing: 18) {
                        PadKey(text: "L3", bit: .l3, model: model, small: true)
                        PadKey(text: "R3", bit: .r3, model: model, small: true)
                    }
                }
                Spacer()
                VStack(spacing: 2) {
                    PadKey(symbol: "triangle", bit: .triangle, model: model)
                    HStack(spacing: 46) {
                        PadKey(symbol: "square", bit: .square, model: model)
                        PadKey(symbol: "circle", bit: .circle, model: model)
                    }
                    PadKey(symbol: "xmark", bit: .cross, model: model)
                }
            }
        }
    }
}

/// Left analog stick: drag anywhere in the ring; the knob follows the finger and
/// springs back to the centre on release.
struct TouchStick: View {
    @ObservedObject var model: EmulatorModel
    @State private var knob: CGSize = .zero
    private let radius: CGFloat = 52

    var body: some View {
        ZStack {
            Circle().fill(Color.white.opacity(0.10))
            Circle().stroke(Color.white.opacity(0.30), lineWidth: 2)
            Circle().fill(Color.white.opacity(knob == .zero ? 0.30 : 0.55))
                .frame(width: radius, height: radius)
                .offset(knob)
        }
        .frame(width: radius * 2, height: radius * 2)
        .contentShape(Circle())
        .gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { g in
                    var dx = g.location.x - radius, dy = g.location.y - radius
                    let len = (dx * dx + dy * dy).squareRoot()
                    if len > radius { dx *= radius / len; dy *= radius / len }
                    knob = CGSize(width: dx, height: dy)
                    model.touchStick = CGPoint(x: dx / radius, y: -dy / radius)
                }
                .onEnded { _ in
                    knob = .zero
                    model.touchStick = nil
                }
        )
    }
}

struct PadKey: View {
    var symbol: String? = nil
    var text: String? = nil
    let bit: PadButtons
    @ObservedObject var model: EmulatorModel
    var small = false
    var shoulder = false
    var mini = false
    @State var pressed = false

    var body: some View {
        let round = !(small || shoulder)
        Group {
            if let symbol { Image(systemName: symbol).font(.system(size: mini ? 15 : 20, weight: .bold)) }
            else { Text(text ?? "").font(shoulder ? .callout.bold() : .caption2.bold()) }
        }
        .frame(width: shoulder ? 76 : small ? 64 : mini ? 38 : 52, height: shoulder ? 34 : small ? 28 : mini ? 38 : 52)
        .background(Circle().fill(Color.white.opacity(pressed ? 0.45 : 0.18)).opacity(round ? 1 : 0))
        .background(Capsule().fill(Color.white.opacity(pressed ? 0.45 : 0.18)).opacity(round ? 0 : 1))
        .foregroundStyle(.white.opacity(0.85))
        .contentShape(Rectangle())
        .gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { _ in
                    if !pressed { pressed = true; model.touchButtons.insert(bit) }
                }
                .onEnded { _ in
                    pressed = false; model.touchButtons.remove(bit)
                }
        )
    }
}

/// Memory card manager: which card is in each slot, plus create / rename / delete.
/// Cards are plain folders, so they can also be copied in and out with the Files app.
struct MemoryCardsView: View {
    @ObservedObject var model: EmulatorModel
    @Environment(\.dismiss) private var dismiss
    @State private var renaming: String?
    @State private var newName = ""

    var body: some View {
        NavigationStack {
            List {
                Section {
                    ForEach(0..<2, id: \.self) { slot in
                        Picker("Slot \(slot + 1)", selection: Binding(
                            get: { model.slotCards[slot] },
                            set: { model.insert($0, slot: slot) })) {
                            Text("Empty").tag("")
                            ForEach(model.memoryCards, id: \.self) { Text($0).tag($0) }
                        }
                    }
                } header: { Text("Inserted") } footer: {
                    Text("Changes take effect right away; the game sees the card being swapped.")
                }
                Section {
                    ForEach(model.memoryCards, id: \.self) { card in
                        HStack {
                            Image(systemName: "sdcard")
                            Text(card)
                            Spacer()
                            if let slot = model.slotCards.firstIndex(of: card) {
                                Text("Slot \(slot + 1)").font(.caption).foregroundStyle(.secondary)
                            }
                        }
                        .swipeActions {
                            Button(role: .destructive) { model.deleteMemoryCard(card) } label: { Label("Delete", systemImage: "trash") }
                            Button { renaming = card; newName = card } label: { Label("Rename", systemImage: "pencil") }
                        }
                    }
                    Button { model.createMemoryCard() } label: { Label("New memory card", systemImage: "plus") }
                } header: { Text("All cards") } footer: {
                    Text("Each card is a folder in Files › On My iPhone › PS2 Mobile › memcards. Copy a folder to back up or share a card; drop one in to add it. Swipe a card to rename or delete it.")
                }
            }
            .navigationTitle("Memory Cards")
            .toolbar { Button("Done") { dismiss() } }
            .onAppear { model.refreshMemoryCards() }
            .alert("Rename card", isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
                TextField("Name", text: $newName)
                Button("Rename") { if let r = renaming { model.renameMemoryCard(r, to: newName) }; renaming = nil }
                Button("Cancel", role: .cancel) { renaming = nil }
            }
        }
    }
}
