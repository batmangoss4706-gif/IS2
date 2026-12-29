import SwiftUI
import UIKit

/// The Trophies tab: the player's account, the games on the shelf with how far each is, and the games
/// played elsewhere.
struct TrophiesScreen: View {
    @ObservedObject var model: EmulatorModel
    @ObservedObject var trophies: TrophyStore
    @State private var asking = false

    /// Games the player has something in that aren't on the shelf.
    private var elsewhere: [TrophyCount] {
        let here = Set(model.library.compactMap { trophies.list(for: $0)?.id })
        return trophies.games.filter { !here.contains($0.id) && !$0.title.isEmpty }
    }
    private var total: Int { trophies.games.reduce(0) { $0 + $1.unlocked } }

    var body: some View {
        NavigationStack {
            Form {
                if let player = trophies.player { account(player) } else { TrophySignIn(trophies: trophies) }
                if trophies.player != nil {
                    Section {
                        ForEach(model.library) { game in
                            NavigationLink { TrophyList(trophies: trophies, game: game) } label: { shelfRow(game) }
                        }
                        if model.library.isEmpty { Text("Games you add show up here.").foregroundStyle(.secondary) }
                    } header: { Text("On your shelf") } footer: {
                        if let trouble = trophies.trouble { Text(trouble) }
                    }
                    if !elsewhere.isEmpty {
                        Section("Other games") {
                            ForEach(elsewhere) { count in
                                NavigationLink { TrophyElsewhere(trophies: trophies, count: count) } label: {
                                    TrophyGameRow(title: count.title, picture: count.picture, unlocked: count.unlocked, total: count.total)
                                }
                            }
                        }
                    }
                }
            }
            .scrollContentBackground(.hidden)
            .background(surface.ignoresSafeArea())
            .navigationTitle("Trophies")
            .refreshable { trophies.refresh(shelf: model.library, everything: true) }
            .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
            .confirmationDialog("Sign out of RetroAchievements?", isPresented: $asking, titleVisibility: .visible) {
                Button("Sign out", role: .destructive) { trophies.signOut() }
            } message: { Text("What you unlocked stays in your account.") }
        }
        .tint(ThemeStore.accent)
        .onAppear { trophies.refresh(shelf: model.library) }
        .onChange(of: trophies.player?.name) { _, name in if name != nil { trophies.refresh(shelf: model.library) } }
    }

    private func account(_ player: TrophyPlayer) -> some View {
        Section {
            HStack(spacing: 14) {
                TrophyPicture(address: player.picture, size: 52)
                VStack(alignment: .leading, spacing: 3) {
                    Text(player.shownName.isEmpty ? player.name : player.shownName).font(.headline)
                    Text("\(total) unlocked, \(player.points + player.casualPoints) points").font(.subheadline).foregroundStyle(.secondary)
                }
                Spacer(minLength: 0)
                if trophies.busy { ProgressView() }
                Menu {
                    Button { trophies.refresh(shelf: model.library, everything: true) } label: { Label("Refresh", systemImage: "arrow.clockwise") }
                    Button(role: .destructive) { asking = true } label: { Label("Sign out", systemImage: "rectangle.portrait.and.arrow.right") }
                } label: { Image(systemName: "ellipsis.circle").font(.title3).frame(width: 36, height: 36) }
                .accessibilityLabel("Account")
            }
        }
    }

    @ViewBuilder private func shelfRow(_ game: EmulatorModel.Game) -> some View {
        let list = trophies.list(for: game)
        let count = trophies.count(for: game)
        TrophyGameRow(title: game.name, picture: list?.picture ?? "", cover: GameArt.small(GameArt.coverName(game.id)) ?? GameArt.small(GameArt.shotName(game.id)),
                      unlocked: count?.unlocked ?? 0, total: count?.total ?? 0,
                      note: trophies.hasNone(game) || list != nil ? "No achievements for this version" : "Not looked up yet")
    }
}

/// A game with its bar.
private struct TrophyGameRow: View {
    let title: String
    let picture: String
    var cover: UIImage?
    let unlocked: Int
    let total: Int
    var note = ""

    var body: some View {
        HStack(spacing: 14) {
            Group {
                if picture.isEmpty, let cover {
                    Image(uiImage: cover).resizable().scaledToFill().frame(width: 44, height: 44).clipShape(RoundedRectangle(cornerRadius: 7))
                } else { TrophyPicture(address: picture, size: 44) }
            }
            VStack(alignment: .leading, spacing: 6) {
                Text(title).lineLimit(1)
                if total > 0 {
                    HStack(spacing: 10) {
                        TrophyBar(unlocked: unlocked, total: total)
                        Text("\(unlocked) of \(total)").font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                    }
                } else { Text(note).font(.caption).foregroundStyle(.secondary) }
            }
        }
        .padding(.vertical, 2)
        .accessibilityElement(children: .combine)
    }
}

private struct TrophyBar: View {
    let unlocked: Int
    let total: Int
    var body: some View {
        GeometryReader { g in
            ZStack(alignment: .leading) {
                Capsule().fill(.white.opacity(0.14))
                if unlocked > 0 { Capsule().fill(ThemeStore.accent).frame(width: max(5, g.size.width * CGFloat(unlocked) / CGFloat(max(1, total)))) }
            }
        }
        .frame(height: 5)
        .accessibilityHidden(true)
    }
}

/// A game's or an achievement's picture from the site.
struct TrophyPicture: View {
    let address: String
    let size: CGFloat
    var dim = false
    @State private var image: UIImage?

    var body: some View {
        ZStack {
            if let image = image ?? TrophyPictures.known(address) { Image(uiImage: image).resizable().scaledToFill() } else {
                Color.white.opacity(0.08)
                Image(systemName: "trophy").font(.system(size: size * 0.38)).foregroundStyle(.secondary)
            }
        }
        .frame(width: size, height: size)
        .clipShape(RoundedRectangle(cornerRadius: size * 0.16))
        .opacity(dim ? 0.6 : 1)
        .task(id: address) {
            image = nil
            if !address.isEmpty { image = await TrophyPictures.load(address) }
        }
        .accessibilityHidden(true)
    }
}

/// Signing in, as sections of a form.
struct TrophySignIn: View {
    @ObservedObject var trophies: TrophyStore
    @State private var name = ""
    @State private var password = ""
    @FocusState private var typing: Field?
    private enum Field { case name, password }

    private var ready: Bool { !name.trimmingCharacters(in: .whitespaces).isEmpty && !password.isEmpty && !trophies.signingIn }

    var body: some View {
        Section {
            TextField("User name", text: $name)
                .textContentType(.username).textInputAutocapitalization(.never).autocorrectionDisabled()
                .focused($typing, equals: .name).submitLabel(.next).onSubmit { typing = .password }
            SecureField("Password", text: $password)
                .textContentType(.password)
                .focused($typing, equals: .password).submitLabel(.go).onSubmit(go)
            Button(action: go) {
                HStack { Text("Sign in"); if trophies.signingIn { Spacer(); ProgressView() } }
            }
            .disabled(!ready)
        } header: { Text("RetroAchievements") } footer: {
            VStack(alignment: .leading, spacing: 10) {
                if let trouble = trophies.signInTrouble { Text(trouble).foregroundStyle(.red) }
                Text("Achievements for PS2 games come from RetroAchievements, a free site where players make them. Sign in with your account there.")
                Text("Your password only goes to that site and isn't kept. While you play, your profile there shows which game it is.")
            }
        }
        Section { Link("Make a free account", destination: URL(string: "https://retroachievements.org")!) }
    }

    private func go() {
        guard ready else { return }
        typing = nil
        trophies.signIn(name: name, password: password)
        password = ""
    }
}

/// One game's achievements, from the shelf or over the game.
struct TrophySheet: View {
    @ObservedObject var trophies: TrophyStore
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            TrophyList(trophies: trophies, game: game, inTab: false)
                .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
        }
        .tint(ThemeStore.accent)
    }
}

struct TrophyList: View {
    @ObservedObject var trophies: TrophyStore
    let game: EmulatorModel.Game
    var inTab = true
    @State private var looking = true
    @State private var trouble: String?

    var body: some View {
        Form {
            if trophies.player == nil { TrophySignIn(trophies: trophies) }
            else if let list = trophies.list(for: game), !list.trophies.isEmpty {
                TrophySections(list: list, trouble: trouble)
            } else if looking {
                Section { HStack(spacing: 12) { ProgressView(); Text("Looking them up").foregroundStyle(.secondary) } }
            } else {
                Section {
                    Text(trouble ?? "RetroAchievements has none for this version of the game.")
                } footer: {
                    if trouble == nil { Text("Sets are made for the original discs. Versions from other countries and modded games are often missing.") }
                }
            }
        }
        .scrollContentBackground(.hidden)
        .background(surface.ignoresSafeArea())
        .navigationTitle(game.name)
        .navigationBarTitleDisplayMode(.inline)
        .safeAreaInset(edge: .bottom) { Color.clear.frame(height: inTab ? 76 : 0) }
        .onAppear(perform: look)
        .onChange(of: trophies.player?.name) { _, name in if name != nil { look() } }
    }

    private func look() {
        guard trophies.player != nil else { return }
        looking = true
        trophies.look(at: game) { why in
            looking = false
            trouble = why == "no connection" ? "No connection to RetroAchievements." : why
        }
    }
}

/// The same for a game that isn't on this phone.
private struct TrophyElsewhere: View {
    @ObservedObject var trophies: TrophyStore
    let count: TrophyCount
    @State private var list: TrophyGame?
    @State private var trouble: String?

    var body: some View {
        Form {
            if let list { TrophySections(list: list, trouble: nil) }
            else if let trouble { Section { Text(trouble) } }
            else { Section { HStack(spacing: 12) { ProgressView(); Text("Looking them up").foregroundStyle(.secondary) } } }
        }
        .scrollContentBackground(.hidden)
        .background(surface.ignoresSafeArea())
        .navigationTitle(count.title)
        .navigationBarTitleDisplayMode(.inline)
        .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
        .onAppear {
            guard list == nil else { return }
            trophies.look(at: count.id) { found, why in
                list = found
                trouble = found != nil ? nil : why == "no connection" ? "No connection to RetroAchievements." : why ?? "RetroAchievements has none for this game."
            }
        }
    }
}

/// The head, what is unlocked and what is still to get.
private struct TrophySections: View {
    let list: TrophyGame
    let trouble: String?
    /// The order of those that are left.
    private enum Order: String, CaseIterable, Identifiable {
        case site = "As on the site", close = "Closest first", easy = "Most common first", points = "Most points first", missable = "Can be missed first"
        var id: String { rawValue }
        func sorted(_ all: [Trophy]) -> [Trophy] {
            switch self {
            case .site: return all
            case .close: return all.sorted { $0.percent > $1.percent }
            case .easy: return all.sorted { $0.rarity > $1.rarity }
            case .points: return all.sorted { $0.points > $1.points }
            case .missable: return all.filter { $0.kind == 1 } + all.filter { $0.kind != 1 }
            }
        }
    }
    @AppStorage("trophyOrder") private var order = Order.site

    var body: some View {
        let got = list.trophies.filter(\.unlocked).sorted { $0.when > $1.when }
        let left = order.sorted(list.trophies.filter { !$0.unlocked })
        Section {
            HStack(spacing: 14) {
                TrophyPicture(address: list.picture, size: 60)
                VStack(alignment: .leading, spacing: 7) {
                    Text("\(got.count) of \(list.trophies.count) unlocked").font(.headline)
                    TrophyBar(unlocked: got.count, total: list.trophies.count)
                    Text("\(list.pointsUnlocked) of \(list.points) points").font(.caption).foregroundStyle(.secondary)
                }
            }
            .padding(.vertical, 4)
        } footer: { if let trouble { Text(trouble) } }
        if !got.isEmpty { Section("Unlocked") { ForEach(got) { TrophyRow(trophy: $0) } } }
        if !left.isEmpty {
            Section("Still to get") {
                Picker("Order", selection: $order) { ForEach(Order.allCases) { Text($0.rawValue).tag($0) } }
                ForEach(left) { TrophyRow(trophy: $0) }
            }
        }
    }
}

private struct TrophyRow: View {
    let trophy: Trophy

    private var notes: String {
        var parts = [trophy.points == 1 ? "1 point" : "\(trophy.points) points"]
        if let date = trophy.date, trophy.unlocked { parts.append(date.formatted(date: .abbreviated, time: .omitted)) }
        else if trophy.rarity > 0 { parts.append("\(trophy.rarity.formatted(.number.precision(.fractionLength(0...1))))% of players") }
        if !trophy.unlocked && trophy.kind == 1 { parts.append("can be missed") }
        if trophy.kind == 3 { parts.append("finishes the game") }
        return parts.joined(separator: ", ")
    }

    var body: some View {
        HStack(alignment: .top, spacing: 14) {
            TrophyPicture(address: trophy.unlocked ? trophy.picture : trophy.lockedPicture, size: 48, dim: !trophy.unlocked)
            VStack(alignment: .leading, spacing: 3) {
                Text(trophy.title).font(.body.weight(.semibold))
                Text(trophy.details).font(.subheadline).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                if !trophy.progress.isEmpty {
                    HStack(spacing: 10) {
                        TrophyBar(unlocked: Int(trophy.percent.rounded()), total: 100)
                        Text(trophy.progress).font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                    }
                    .padding(.top, 3)
                }
                Text(notes).font(.caption).foregroundStyle(.tertiary).padding(.top, 1)
            }
        }
        .padding(.vertical, 3)
        .accessibilityElement(children: .combine)
    }
}

/// On a game pulled off the shelf: how far it is, and the way to its list.
struct TrophyLine: View {
    @ObservedObject var trophies: TrophyStore
    let game: EmulatorModel.Game
    let height: CGFloat
    let open: () -> Void

    var body: some View {
        Button(action: open) {
            HStack(spacing: 10) {
                Image(systemName: "trophy").font(.system(size: 16, weight: .semibold))
                Text("Achievements").font(.system(size: 16, weight: .semibold))
                Spacer(minLength: 8)
                if let count = trophies.count(for: game) {
                    Text("\(count.unlocked) of \(count.total)").font(.system(size: 15).monospacedDigit()).opacity(0.7)
                }
                Image(systemName: "chevron.right").font(.system(size: 13, weight: .semibold)).opacity(0.5)
            }
            .padding(.horizontal, 18)
            .frame(maxWidth: .infinity)
            .frame(height: height)
            .contentShape(Capsule())
            .modifier(Glass(shape: Capsule()))
        }
        .buttonStyle(.plain)
    }
}

/// What pops up over a running game.
struct TrophyBanners: View {
    @ObservedObject var trophies: TrophyStore
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        VStack(spacing: 8) {
            if let banner = trophies.banner {
                card(banner).id(banner.id).transition(reduceMotion ? AnyTransition.opacity : AnyTransition.move(edge: .top).combined(with: .opacity))
            } else if let counting = trophies.counting {
                HStack(spacing: 8) {
                    TrophyPicture(address: counting.lockedPicture, size: 24)
                    Text(counting.progress).font(.footnote.weight(.semibold).monospacedDigit())
                }
                .padding(.horizontal, 12).padding(.vertical, 6)
                .background(.black.opacity(0.75), in: Capsule())
                .transition(.opacity)
            }
            Spacer(minLength: 0)
        }
        .foregroundStyle(.white)
        .padding(.horizontal, 16)
        .animation(.spring(response: 0.4, dampingFraction: 0.85), value: trophies.banner)
        .animation(.easeOut(duration: 0.2), value: trophies.counting)
        .allowsHitTesting(false)
        .onChange(of: trophies.banner) { _, banner in
            if banner?.isUnlock == true { UINotificationFeedbackGenerator().notificationOccurred(.success) }
        }
    }

    private func card(_ banner: TrophyStore.Banner) -> some View {
        HStack(spacing: 12) {
            TrophyPicture(address: banner.picture, size: banner.isUnlock ? 52 : 38)
            VStack(alignment: .leading, spacing: 2) {
                Text(banner.heading).font(.caption.weight(.semibold)).foregroundStyle(banner.isUnlock ? ThemeStore.accent : .white.opacity(0.7))
                Text(banner.title).font(.subheadline.weight(.bold)).lineLimit(1)
                if !banner.text.isEmpty { Text(banner.text).font(.caption).foregroundStyle(.white.opacity(0.75)).lineLimit(2) }
            }
            if banner.points > 0 {
                Spacer(minLength: 6)
                Text("\(banner.points)").font(.headline.monospacedDigit())
            }
        }
        .padding(.vertical, 9).padding(.leading, 10).padding(.trailing, 16)
        .background(Color(red: 0.07, green: 0.07, blue: 0.08).opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
        .overlay(RoundedRectangle(cornerRadius: 16).strokeBorder(banner.isUnlock ? ThemeStore.accent.opacity(0.8) : .white.opacity(0.14), lineWidth: 1))
        .frame(maxWidth: 420)
        .accessibilityElement(children: .combine)
    }
}
