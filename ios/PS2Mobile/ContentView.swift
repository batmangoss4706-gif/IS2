import Combine
import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct ContentView: View {
    @StateObject private var model = EmulatorModel()
    @Environment(\.scenePhase) private var scenePhase
    @State private var showImporter = false
    @State private var showLog = false
    @State private var showControls = true
    @State private var showBar = true
    @State private var showCards = false
    @AppStorage("showStats") private var showStats = true
    @AppStorage("vuThread") private var vuThread = true
    @AppStorage("eeCycleRate") private var eeCycleRate = 2.0
    @AppStorage("autoSkip") private var autoSkip = true
    @AppStorage("coolWhenHot") private var coolWhenHot = true
    @AppStorage("eeFast") private var eeBlocks = true
    @AppStorage("originalDiscSpeed") private var originalDiscSpeed = false
    @AppStorage("ownPadDriver") private var ownPadDriver = false
    @AppStorage("vuLag") private var vuLag = true
    @AppStorage("gpuRenderer") private var gpuRenderer = true
    @AppStorage("gpuRaster") private var gpuRaster = true
    @AppStorage("smoothPicture") private var smoothPicture = true
    @AppStorage(RetroLook.key) private var retroLook = 0
    @AppStorage(RetroLook.amountKey) private var retroAmount = 1.0

    var body: some View {
        Group {
            if model.inGame { gameScreen.preferredColorScheme(.dark) } else {
                MenuView(model: model, showImporter: $showImporter, showCards: $showCards)
            }
        }
        .overlay(alignment: .top) { ControllerBubble(notice: model.controllerNotice) }
        .onReceive(MenuPad.shared.presses) { pressed($0) }
        .overlay { if let job = model.unpacking { unpackingView(job) } }
        .overlay {
            if model.makingReport {
                HStack(spacing: 12) { ProgressView(); Text("Making the report").font(.subheadline) }
                    .padding(20).background(.regularMaterial, in: RoundedRectangle(cornerRadius: 16)).environment(\.colorScheme, .dark)
            }
        }
        .sheet(item: $model.report) { ShareSheet(file: $0.file).presentationDetents([.medium, .large]) }
        .sheet(item: $model.showingMods) { ModsView(model: model, game: $0).preferredColorScheme(.dark) }
        .sheet(item: $model.showingStates, onDismiss: { model.closeStates() }) { StatesView(model: model, game: $0).preferredColorScheme(.dark) }
        .sheet(item: $model.showingTrophies, onDismiss: { model.goOnAfterSheet() }) { TrophySheet(trophies: model.trophies, game: $0).preferredColorScheme(.dark) }
        .sheet(isPresented: $showCards) { MemoryCardsView(model: model).preferredColorScheme(.dark) }
        .onChange(of: scenePhase) { _, phase in
            if phase == .background { model.wentToBackground() }
            if phase == .active { model.cameBack() }
        }
        .fileImporter(isPresented: $showImporter, allowedContentTypes: [.item], allowsMultipleSelection: true) { result in
            switch result {
            case .success(let urls): model.importFiles(urls)
            case .failure(let error): model.alertMessage = "Couldn't open that file:\n\(error.localizedDescription)"
            }
        }
        .alert("IS2", isPresented: Binding(
            get: { model.alertMessage != nil },
            set: { if !$0 { model.alertMessage = nil } })
        ) {
            if model.alertOffersReport { Button("Make a report") { model.alertOffersReport = false; model.makeReport() } }
            else { Button("Copy details") { UIPasteboard.general.string = model.reportText } }
            Button("OK", role: .cancel) { model.alertOffersReport = false }
        } message: {
            Text(model.alertMessage ?? "")
        }
        .alert(model.askingToContinue?.title ?? "", isPresented: Binding(
            get: { model.askingToContinue != nil },
            set: { if !$0 { model.askingToContinue = nil } }), presenting: model.askingToContinue
        ) { game in
            Button("Continue") { model.continuePaused() }
            Button("Start over", role: .destructive) { model.play(game) }
            Button("Cancel", role: .cancel) {}
        } message: { _ in
            Text("This game is paused. Continue where you left off, or start it over? Starting over loses anything you haven't saved in the game.")
        }
        .onAppear { model.setVuThread(vuThread); model.setEeCycleRate(eeCycleRate); model.setAutoSkip(autoSkip); model.setCoolWhenHot(coolWhenHot); model.setGpuRenderer(gpuRenderer); model.setGpuRaster(gpuRaster); model.setSmoothPicture(smoothPicture); model.setEeBlocks(eeBlocks); model.setVuLag(vuLag); model.setOriginalDiscSpeed(originalDiscSpeed); model.setOwnPadDriver(ownPadDriver); model.setRetroFilter(retroLook, amount: retroAmount) }
        .onChange(of: retroLook) { _, look in model.setRetroFilter(look, amount: retroAmount) }
        .onChange(of: retroAmount) { _, amount in model.setRetroFilter(retroLook, amount: amount) }
    }

    /// The controller outside a game: first for what lies over the menu, otherwise for the menu.
    private func pressed(_ press: MenuPad.Press) {
        guard !model.inGame else { return }
        let first = !press.held, yes = first && press.key == .select, no = first && press.key == .back
        if model.askingToContinue != nil {
            if yes { model.askingToContinue = nil; MenuSounds.play(.start); model.continuePaused() }
            if no { model.askingToContinue = nil }
        } else if model.alertMessage != nil {
            if yes || no { model.alertMessage = nil; model.alertOffersReport = false }
        } else if model.unpacking != nil || model.makingReport || model.report != nil || showImporter {
            return
        } else if showCards || model.showingMods != nil || model.showingStates != nil || model.showingTrophies != nil {
            switch press.key {
            case .up, .down:
                if MenuPad.scroll(by: press.key == .up ? -190 : 190) { MenuSounds.play(.move) } else if first { MenuSounds.play(.end) }
            case .back:
                guard first, !model.stateBusy else { return }
                MenuSounds.play(.put)
                showCards = false
                model.showingMods = nil; model.showingStates = nil; model.showingTrophies = nil
            default: break
            }
        } else {
            MenuPad.shared.menu.send(press)
        }
    }

    /// Shown over the menu while a compressed game is unpacked.
    private func unpackingView(_ job: EmulatorModel.Unpacking) -> some View {
        ZStack {
            Color.black.opacity(0.6).ignoresSafeArea()
            VStack(spacing: 14) {
                Text(job.title).font(.headline)
                Text(job.name).font(.subheadline).lineLimit(2).multilineTextAlignment(.center).foregroundStyle(.secondary)
                if job.total > 0 {
                    ProgressView(value: min(1, Double(job.done) / Double(job.total)))
                    Text("\(Double(job.done) / 1_000_000_000, specifier: "%.1f") of \(Double(job.total) / 1_000_000_000, specifier: "%.1f") GB")
                        .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                } else {
                    ProgressView()
                    Text("\(Double(job.done) / 1_000_000_000, specifier: "%.1f") GB").font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                }
                Text("Keep the app open. This is only done once.").font(.caption).foregroundStyle(.secondary)
                Button("Stop", role: .cancel) { model.stopUnpacking() }.buttonStyle(.bordered)
            }
            .padding(24)
            .frame(maxWidth: 340)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 18))
            .padding(24)
        }
        .environment(\.colorScheme, .dark)
    }

    /// The picture always gets the whole screen. The bar, the log and the touch controls lie on
    /// top of it, so nothing that appears or disappears can change its size.
    private var gameScreen: some View {
        GeometryReader { geo in
            let wide = geo.size.width > geo.size.height
            ZStack {
                if wide || !showControls {
                    Color.black
                } else {
                    // Behind the controls: nearly black, a little blue at the top.
                    LinearGradient(colors: [Color(red: 0.073, green: 0.096, blue: 0.133), Color(red: 0.026, green: 0.034, blue: 0.047)],
                                   startPoint: .top, endPoint: .bottom).ignoresSafeArea()
                }
                screen
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: wide ? .center : .top)
                    .padding(.top, wide ? 0 : geo.safeAreaInsets.top + 44)
                    .ignoresSafeArea()
                Color.clear
                    .contentShape(Rectangle())
                    .onTapGesture { showBar.toggle() }
                if showControls { TouchPad(model: model, insets: geo.safeAreaInsets).ignoresSafeArea() }
                VStack(spacing: 0) {
                    if showBar {
                        ScrollView(.horizontal, showsIndicators: false) { topBar.padding(.horizontal, 12) }
                            .frame(height: 44)
                            .background(.black.opacity(0.75))
                    }
                    Spacer(minLength: 0)
                    if showLog { logView.background(.black.opacity(0.75)).padding(.horizontal, 8) }
                }
                TrophyBanners(trophies: model.trophies).padding(.top, showBar ? 52 : 10)
            }
        }
        .background(Color.black.ignoresSafeArea())
        .persistentSystemOverlays(.hidden)
        .statusBarHidden()
        .defersSystemGestures(on: .all)
        // The bar goes away by itself; a tap on the picture brings it back.
        .task(id: showBar) {
            guard showBar else { return }
            try? await Task.sleep(nanoseconds: 8_000_000_000)
            if !Task.isCancelled && !showLog && !showCards { showBar = false }
        }
        // A real controller takes over from the touch controls (the Touch button brings them back).
        .onAppear { showControls = model.controllerName == nil }
        .onChange(of: model.controllerName) { _, name in showControls = name == nil }
    }

    private var topBar: some View {
        HStack(spacing: 14) {
            Button { model.goHome() } label: { Label("Menu", systemImage: "house") }
            if model.canSaveStates {
                Button { model.openStates() } label: { Label("Save states", systemImage: "clock.arrow.circlepath") }
                Button { model.openTrophies() } label: { Label("Achievements", systemImage: "trophy") }
            }
            Button { showLog.toggle() } label: { Label("Log", systemImage: "text.alignleft") }
            Button { UIPasteboard.general.string = model.reportText } label: {
                Label("Copy log", systemImage: "doc.on.doc")
            }
            // The logs and the console's memory as it is now, ready to send.
            Button { model.makeReport() } label: { Label("Report a problem", systemImage: "square.and.arrow.up") }
            Button { showControls.toggle() } label: {
                Label("Touch", systemImage: showControls ? "hand.tap.fill" : "hand.tap")
            }
            // How the picture looks: old TV, arcade, video tape and so on.
            Menu {
                Picker("Retro filter", selection: $retroLook) {
                    ForEach(RetroLook.allCases) { Text($0.name).tag($0.rawValue) }
                }
            } label: {
                Label("Retro filter", systemImage: retroLook == 0 ? "tv" : "tv.fill")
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
            if let name = model.controllerName {
                Text(name).font(.caption).foregroundStyle(.green).lineLimit(1)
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
                .overlay(alignment: .top) { if showStats { statsBadge } }
        } else {
            VStack(spacing: 14) {
                ISMark().fill(ThemeStore.paleGlow).frame(width: 46, height: 50)
                    .shadow(color: ThemeStore.glow, radius: 12)
                Text("Starting").font(.subheadline).foregroundStyle(.secondary)
            }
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
                    Text("Each card is a folder in Files › On My iPhone › IS2 › memcards. Copy a folder to back up or share a card; drop one in to add it. Swipe a card to rename or delete it.")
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

/// A game's save states: save as many as wanted, go back to any of them.
struct StatesView: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss
    @State private var chosen: EmulatorModel.SavedState?

    var body: some View {
        let current = model.isCurrent(game)
        NavigationStack {
            List {
                if current {
                    Section {
                        Button { model.saveState(game) } label: { Label("Save this moment", systemImage: "plus") }
                    }
                }
                Section {
                    ForEach(model.states) { state in
                        Button { chosen = state } label: { row(state) }
                            .foregroundStyle(.primary)
                            .swipeActions {
                                Button(role: .destructive) { model.deleteState(state, of: game) } label: { Label("Delete", systemImage: "trash") }
                            }
                    }
                } footer: {
                    Text((model.states.isEmpty ? (current ? "" : "No save states yet. Make one from the bar at the top of the screen while you play.\n\n") : "Tap one to go back to it.\n\n")
                         + "Keep saving in the game too: an update of the app can make save states unusable. Your memory cards aren't part of a save state and stay as they are.")
                }
            }
            .disabled(model.stateBusy)
            .overlay { if model.stateBusy { ProgressView().controlSize(.large) } }
            .navigationTitle("Save states")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() }.disabled(model.stateBusy) }
            .interactiveDismissDisabled(model.stateBusy)
            .onAppear { model.refreshStates(game) }
            .confirmationDialog("Go back to this moment?", isPresented: Binding(get: { chosen != nil }, set: { if !$0 { chosen = nil } }),
                                titleVisibility: .visible, presenting: chosen) { state in
                Button("Load") { model.loadState(state, of: game) }
                if current { Button("Save over it", role: .destructive) { model.saveState(game, over: state) } }
                Button("Delete", role: .destructive) { model.deleteState(state, of: game) }
                Button("Cancel", role: .cancel) {}
            } message: { _ in
                if current { Text("Loading loses what you did since you last saved.") }
            }
            .alert("Save states", isPresented: Binding(get: { model.stateNote != nil }, set: { if !$0 { model.stateNote = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(model.stateNote ?? "") }
        }
    }

    private func row(_ state: EmulatorModel.SavedState) -> some View {
        HStack(spacing: 14) {
            ZStack {
                Color.white.opacity(0.08)
                if let picture = UIImage(contentsOfFile: state.picture.path(percentEncoded: false)) {
                    Image(uiImage: picture).resizable().scaledToFill()
                } else {
                    Image(systemName: "photo").foregroundStyle(.secondary)      // it was dark at that moment
                }
            }
            .frame(width: 112, height: 84)
            .clipShape(RoundedRectangle(cornerRadius: 8))
            VStack(alignment: .leading, spacing: 3) {
                Text(state.date.formatted(date: .abbreviated, time: .shortened))
                Text(ByteCountFormatter.string(fromByteCount: state.size, countStyle: .file)).font(.caption).foregroundStyle(.secondary)
            }
            Spacer(minLength: 0)
        }
        .contentShape(Rectangle())
    }
}

/// A game's mods: codes to switch on and off, and patches to add.
struct ModsView: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss
    @State private var files: [EmulatorModel.CodeFile] = []
    @State private var choosing = false
    @State private var note: String?

    var body: some View {
        NavigationStack {
            List {
                Section {
                    Button { choosing = true } label: { Label("Add a mod", systemImage: "plus") }
                } footer: {
                    Text("A patch (xdelta, PPF or IPS) makes a new game next to this one; your own copy stays as it is. Codes (.pnach files) change this game while it runs. A mod that comes as a whole disc image is added like any other game.")
                }
                ForEach(files) { file in
                    Section {
                        ForEach(file.groups) { group in
                            Toggle(isOn: Binding(
                                get: { model.usesCodes(game, file: file.name, group: group.name) },
                                set: { model.setCodes(game, file: file.name, group: group.name, on: $0) })) {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(group.name.isEmpty ? "Codes" : group.name)
                                    if !group.about.isEmpty { Text(group.about).font(.caption).foregroundStyle(.secondary) }
                                }
                            }
                        }
                        Button("Remove this file", role: .destructive) { model.removeCodes(game, file: file.name); refresh() }
                    } header: { Text(file.name) }
                }
                if !files.isEmpty {
                    Section {} footer: { Text("Changes count from the next time the game is started.") }
                }
            }
            .navigationTitle("Mods for \(game.name)")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() } }
            .onAppear(perform: refresh)
            .fileImporter(isPresented: $choosing, allowedContentTypes: [.item]) { result in
                switch result {
                case .success(let url):
                    note = model.addMod(url, to: game)
                    refresh()
                    if note == nil && model.unpacking != nil { dismiss() }     // the work shows over the menu
                case .failure(let error): note = "Couldn't open that file: \(error.localizedDescription)"
                }
            }
            .alert("Mods", isPresented: Binding(get: { note != nil }, set: { if !$0 { note = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(note ?? "") }
        }
    }

    private func refresh() { files = model.codeFiles(for: game) }
}

/// iOS's own sheet for sending a file.
private struct ShareSheet: UIViewControllerRepresentable {
    let file: URL
    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: [file], applicationActivities: nil)
    }
    func updateUIViewController(_ controller: UIActivityViewController, context: Context) {}
}
