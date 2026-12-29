import SwiftUI
import UIKit

/// The memory cards: which one is in each slot, and all there are. Cards are plain folders, so they can also be
/// copied in and out with the Files app.
struct MemoryCardsView: View {
    @ObservedObject var model: EmulatorModel
    @Environment(\.dismiss) private var dismiss
    @State private var renaming: String?
    @State private var newName = ""
    @State private var deleting: String?
    @State private var lost: [CardBackups.Backup] = []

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
                cards
                if !lost.isEmpty { gone }
            }
            .navigationTitle("Memory cards")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() } }
            .onAppear { model.refreshMemoryCards(); look() }
            .onChange(of: model.memoryCards) { _, _ in look() }
            .alert("Rename card", isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
                TextField("Name", text: $newName)
                Button("Rename") { if let r = renaming { model.renameMemoryCard(r, to: newName) }; renaming = nil }
                Button("Cancel", role: .cancel) { renaming = nil }
            }
            .confirmationDialog("Delete this card?", isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } }),
                                titleVisibility: .visible, presenting: deleting) { card in
                Button("Delete \(card)", role: .destructive) { model.deleteMemoryCard(card) }
                Button("Cancel", role: .cancel) {}
            } message: { _ in Text("Every save on it goes too. You can bring the card back from this page.") }
        }
        .tint(ThemeStore.accent)
    }

    private func look() { lost = CardBackups.lost(besides: model.memoryCards) }

    private var cards: some View {
        Section {
            ForEach(model.memoryCards, id: \.self) { card in
                NavigationLink { CardView(model: model, card: card) } label: {
                    HStack {
                        Image(systemName: "sdcard")
                        Text(card)
                        Spacer()
                        if let slot = model.slotCards.firstIndex(of: card) {
                            Text("Slot \(slot + 1)").font(.caption).foregroundStyle(.secondary)
                        }
                    }
                }
                .swipeActions {
                    Button { deleting = card } label: { Label("Delete", systemImage: "trash") }.tint(.red)
                    Button { renaming = card; newName = card } label: { Label("Rename", systemImage: "pencil") }
                }
            }
            Button { model.createMemoryCard() } label: { Label("New memory card", systemImage: "plus") }
        } header: { Text("All cards") } footer: {
            Text("Tap a card to see its saves. Swipe it to rename or delete it. In the Files app, cards are folders under IS2 > memcards.")
        }
    }

    private var gone: some View {
        Section("Deleted cards") {
            ForEach(lost) { backup in
                Button { _ = model.restore(backup); look() } label: {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(backup.card)
                            Text("As it was on \(backup.date.formatted(date: .abbreviated, time: .shortened))").font(.caption).foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 8)
                        Image(systemName: "arrow.uturn.backward").foregroundStyle(.secondary)
                    }
                    .contentShape(Rectangle())
                }
                .foregroundStyle(.primary)
            }
        }
    }
}

extension CardSaveInfo {
    /// (The same save can be on the card twice, for the two ways games reach it.)
    var key: String { folder + (locked ? " *" : "") }
}

/// What is on one card.
struct CardView: View {
    @ObservedObject var model: EmulatorModel
    let card: String
    @State private var saves: [CardSaveInfo] = []
    @State private var stills: [String: UIImage] = [:]
    @State private var looked = false
    @State private var chosen: CardSaveInfo?
    @State private var turning: [UIImage] = []
    @State private var deleting = false
    @State private var importing = false
    @State private var waiting: Import?
    @State private var note: String?
    @State private var sharing: Shared?
    @State private var backups: [CardBackups.Backup] = []
    @State private var goingBack: CardBackups.Backup?

    fileprivate struct Import { let file: URL, names: [String], replaced: Int }
    fileprivate struct Shared: Identifiable { let file: URL; var id: String { file.path } }

    private var path: String { model.memoryCardFolder.appendingPathComponent(card).path }
    private var others: [String] { model.memoryCards.filter { $0 != card } }

    var body: some View {
        list
            .overlay { if let save = chosen { close(save) } }
            .navigationTitle(card)
            .navigationBarTitleDisplayMode(.inline)
            .onAppear(perform: look)
            .sheet(item: $sharing) { ShareSheet(file: $0.file).presentationDetents([.medium, .large]) }
            .fileImporter(isPresented: $importing, allowedContentTypes: [.item]) { result in
                switch result {
                case .success(let url): read(url)
                case .failure(let error): note = "Couldn't open that file: \(error.localizedDescription)"
                }
            }
            .alert("Memory card", isPresented: Binding(get: { note != nil }, set: { if !$0 { note = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(note ?? "") }
            .modifier(Questions(waiting: $waiting, goingBack: $goingBack, add: { add($0) }, restore: { backup in
                if let trouble = model.restore(backup) { note = "Couldn't put it back: \(trouble)" }
                look()
            }))
    }

    /// The two things that are asked about before they happen.
    fileprivate struct Questions: ViewModifier {
        @Binding var waiting: Import?
        @Binding var goingBack: CardBackups.Backup?
        let add: (Import) -> Void
        let restore: (CardBackups.Backup) -> Void
        func body(content: Content) -> some View {
            content
                .confirmationDialog("Replace saves?", isPresented: Binding(get: { waiting != nil }, set: { if !$0 { waiting = nil } }),
                                    titleVisibility: .visible, presenting: waiting) { new in
                    Button("Replace", role: .destructive) { add(new) }
                    Button("Cancel", role: .cancel) {}
                } message: { new in
                    Text("\(new.replaced) of the \(new.names.count) saves in this file are on the card already. The ones on the card would be replaced.")
                }
                .confirmationDialog("Go back to this copy?", isPresented: Binding(get: { goingBack != nil }, set: { if !$0 { goingBack = nil } }),
                                    titleVisibility: .visible, presenting: goingBack) { backup in
                    Button("Go back") { restore(backup) }
                    Button("Cancel", role: .cancel) {}
                } message: { backup in
                    Text("Every save on the card will be as it was on \(backup.date.formatted(date: .abbreviated, time: .shortened)). The card as it is now is kept as a copy too.")
                }
        }
    }

    private var list: some View {
        List {
            Section {
                if saves.isEmpty {
                    Text(looked ? "This card is empty." : "Looking at the card").foregroundStyle(.secondary)
                }
                ForEach(saves, id: \.key) { save in
                    Button { open(save) } label: { row(save) }.foregroundStyle(.primary)
                }
            } footer: { if saves.contains(where: { $0.locked }) { Text("Saves with a lock belong to a game that handles the card itself. You can copy and share them, but only the game can change them.") } }
            Section {
                Button { importing = true } label: { Label("Add saves from a file", systemImage: "square.and.arrow.down") }
            } footer: { Text("A single save (.psu), or a whole PS2 memory card (.ps2) from another emulator.") }
            if !backups.isEmpty {
                Section {
                    ForEach(backups) { backup in
                        Button { goingBack = backup } label: {
                            Label(backup.date.formatted(date: .abbreviated, time: .shortened), systemImage: "clock.arrow.circlepath")
                        }
                    }
                } header: { Text("Earlier copies") } footer: { Text("IS2 copies the card whenever you start a game and something on it has changed. The last 8 are kept.") }
            }
        }
    }

    private func row(_ save: CardSaveInfo) -> some View {
        HStack(spacing: 14) {
            ZStack {
                if let still = stills[save.key] { Image(uiImage: still).resizable().scaledToFit() }
                else { Image(systemName: "doc").font(.title2).foregroundStyle(.secondary) }
            }
            .frame(width: 58, height: 58)
            VStack(alignment: .leading, spacing: 2) {
                Text(save.title).lineLimit(2)
                if !save.subtitle.isEmpty { Text(save.subtitle).font(.subheadline).foregroundStyle(.secondary).lineLimit(1) }
                Text(save.modified.formatted(date: .abbreviated, time: .shortened) + "  " + ByteCountFormatter.string(fromByteCount: save.bytes, countStyle: .file))
                    .font(.caption).foregroundStyle(.secondary)
            }
            Spacer(minLength: 0)
            if save.locked { Image(systemName: "lock.fill").font(.caption).foregroundStyle(.secondary) }
        }
        .contentShape(Rectangle())
    }

    // MARK: Doing things

    private func look() {
        backups = CardBackups.all(of: card)
        let path = self.path
        Task.detached(priority: .userInitiated) {
            let found = CardReader.saves(onCard: path)
            await MainActor.run { saves = found; looked = true }
            for save in found {
                guard let picture = CardReader.pictures(of: save, onCard: path, size: 174, count: 1).first else { continue }
                await MainActor.run { stills[save.key] = picture }
            }
        }
    }

    private func open(_ save: CardSaveInfo) {
        deleting = false
        turning = []
        MenuSounds.play(.pull)
        withAnimation(.spring(response: 0.35, dampingFraction: 0.8)) { chosen = save }
        let path = self.path
        Task.detached(priority: .userInitiated) {
            let round = CardReader.pictures(of: save, onCard: path, size: 420, count: 60)
            await MainActor.run { if chosen?.key == save.key { turning = round } }
        }
    }
    private func shut() {
        MenuSounds.play(.put)
        withAnimation(.easeOut(duration: 0.18)) { chosen = nil }
    }
    private func changed(_ card: String) { model.cardChanged(card); look() }

    private func copy(_ save: CardSaveInfo, to other: String) {
        CardBackups.make(of: other, in: model.memoryCardFolder)
        do {
            try CardReader.copy(save, fromCard: path, toCard: model.memoryCardFolder.appendingPathComponent(other).path)
            changed(other)
            shut()
            note = "\(save.title) is on \(other) now."
        } catch { note = "Couldn't copy it: \(error.localizedDescription)" }
    }

    private func share(_ save: CardSaveInfo) {
        guard let data = CardReader.file(of: save, onCard: path) else { note = "Couldn't read this save."; return }
        let file = FileManager.default.temporaryDirectory.appendingPathComponent(save.folder).appendingPathExtension("psu")
        do { try data.write(to: file, options: .atomic); sharing = Shared(file: file) } catch { note = "Couldn't write the file: \(error.localizedDescription)" }
    }

    private func delete(_ save: CardSaveInfo) {
        CardBackups.make(of: card, in: model.memoryCardFolder)
        if CardReader.delete(save, onCard: path) { stills[save.key] = nil } else { note = "Couldn't delete it." }
        withAnimation(.easeOut(duration: 0.18)) { chosen = nil }
        changed(card)
    }

    /// A file from the Files app: copied first, since the app may not keep it open.
    private func read(_ url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        let own = FileManager.default.temporaryDirectory.appendingPathComponent("saves-to-add")
        do {
            try? FileManager.default.removeItem(at: own)
            try FileManager.default.copyItem(at: url, to: own)
            let names = try CardReader.names(inFile: own.path)
            let here = Set(saves.filter { !$0.locked }.map { $0.folder })
            let new = Import(file: own, names: names, replaced: names.filter { here.contains($0) }.count)
            if new.replaced > 0 { waiting = new } else { add(new) }
        } catch { note = "Couldn't add \(url.lastPathComponent): \(error.localizedDescription)." }
    }
    private func add(_ new: Import) {
        CardBackups.make(of: card, in: model.memoryCardFolder)
        do {
            let count = try CardReader.add(fromFile: new.file.path, toCard: path).intValue
            note = count == 1 ? "Added 1 save." : "Added \(count) saves."
        } catch { note = "Couldn't add them: \(error.localizedDescription)." }
        try? FileManager.default.removeItem(at: new.file)
        changed(card)
    }

    // MARK: One save, up close

    private func close(_ save: CardSaveInfo) -> some View {
        ZStack {
            Color.black.opacity(0.72).ignoresSafeArea()
            GeometryReader { geo in
                ScrollView {
                    VStack(spacing: 14) {
                        Turning(pictures: turning, still: stills[save.key]).frame(width: 190, height: 190)
                        words(save)
                        choices(save)
                    }
                    .padding(22)
                    .frame(maxWidth: 340)
                    .background(Color(red: 0.105, green: 0.105, blue: 0.118), in: RoundedRectangle(cornerRadius: 24))
                    .overlay { RoundedRectangle(cornerRadius: 24).strokeBorder(ThemeStore.glow.opacity(0.45), lineWidth: 1) }
                    .shadow(color: ThemeStore.glow.opacity(0.3), radius: 24)
                    .onTapGesture {}
                    .padding(.vertical, 16)
                    .frame(maxWidth: .infinity, minHeight: geo.size.height)
                    .contentShape(Rectangle())
                    .onTapGesture { shut() }
                }
                .scrollBounceBehavior(.basedOnSize)
            }
        }
        .transition(.opacity)
        .environment(\.colorScheme, .dark)
    }

    private func words(_ save: CardSaveInfo) -> some View {
        let game = save.serial.isEmpty ? nil : model.library.first { $0.gameID == save.serial }?.name
        let about: [String] = [game ?? save.serial, save.modified.formatted(date: .abbreviated, time: .shortened)].filter { !$0.isEmpty }
        return VStack(spacing: 4) {
            Text(deleting ? "Delete this save?" : save.title).font(.title3.weight(.bold))
            if !deleting && !save.subtitle.isEmpty { Text(save.subtitle).font(.body) }
            Text(deleting ? "An earlier copy of the whole card stays on this page." : about.joined(separator: "\n")).font(.subheadline).foregroundStyle(.secondary)
        }
        .multilineTextAlignment(.center)
    }

    @ViewBuilder private func choices(_ save: CardSaveInfo) -> some View {
        if deleting {
            wide("Keep it", white: true) { deleting = false }
            wide("Delete", tint: .red) { delete(save) }
        } else {
            wide("Done", white: true) { shut() }
            if !others.isEmpty {
                Menu {
                    ForEach(others, id: \.self) { other in Button(other) { copy(save, to: other) } }
                } label: { label("Copy to another card", white: false, tint: .white) }
            }
            wide("Share as a file") { share(save) }
            if !save.locked { wide("Delete", tint: .red) { deleting = true; MenuSounds.play(.sad) } }
        }
    }

    private func label(_ title: String, white: Bool, tint: Color) -> some View {
        Text(title).font(.system(size: 17, weight: .semibold))
            .foregroundStyle(white ? Color.black : tint)
            .frame(maxWidth: .infinity).frame(height: 48)
            .background(white ? Color.white : Color.white.opacity(0.10), in: Capsule())
            .contentShape(Capsule())
    }
    private func wide(_ title: String, white: Bool = false, tint: Color = .white, action: @escaping () -> Void) -> some View {
        Button(action: action) { label(title, white: white, tint: tint) }.buttonStyle(.plain)
    }
}

/// A save's 3D icon, going round.
private struct Turning: View {
    let pictures: [UIImage]
    let still: UIImage?
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    var body: some View {
        if pictures.isEmpty {
            if let still { Image(uiImage: still).resizable().scaledToFit() } else { Image(systemName: "doc").font(.system(size: 60)).foregroundStyle(.secondary) }
        } else {
            TimelineView(.animation(minimumInterval: 1 / 30, paused: reduceMotion)) { line in
                let part = line.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 6) / 6
                Image(uiImage: pictures[reduceMotion ? 0 : min(pictures.count - 1, Int(part * Double(pictures.count)))]).resizable().scaledToFit()
            }
        }
    }
}
