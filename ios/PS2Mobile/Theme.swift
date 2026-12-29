import SwiftUI
import UIKit

/// Colours for the console and controller on the shelf, their lights, the wall behind the TV
/// and the buttons on the screen.
struct ConsoleTheme: Identifiable, Equatable {
    enum Finish: Int, CaseIterable { case plain, satin, metal, pearl, clear }
    let id: String, name: String
    let shell: UInt32, finish: Finish
    let light: UInt32, left: UInt32, right: UInt32
    /// Signs on pale buttons are printed in this colour instead of lit.
    var ink: UInt32? = nil

    static let original = ConsoleTheme(id: "original", name: "IS Violet", shell: 0x26262F, finish: .plain,
                                       light: 0x7A35FF, left: 0xC23CFF, right: 0x2E8CFF)
    static let all: [ConsoleTheme] = [
        original,
        ConsoleTheme(id: "blackout", name: "Blackout", shell: 0x17181B, finish: .plain, light: 0x2F6BFF, left: 0x2A4DFF, right: 0x1FB6FF),
        ConsoleTheme(id: "fresh-powder", name: "Fresh Powder", shell: 0xF6F7F8, finish: .plain, light: 0x37A6FF, left: 0x5AB4FF, right: 0xA9DCFF, ink: 0x2B4A66),
        ConsoleTheme(id: "redline", name: "Redline", shell: 0xD0101C, finish: .plain, light: 0xFF3B30, left: 0xFF2A2A, right: 0xFF7A2E),
        ConsoleTheme(id: "lemon-ice", name: "Lemon Ice", shell: 0xF3DC62, finish: .plain, light: 0xFFB300, left: 0xFFC02E, right: 0xFF8A3C, ink: 0x5A4300),
        ConsoleTheme(id: "deep-orbit", name: "Deep Orbit", shell: 0x17307E, finish: .plain, light: 0x4C8DFF, left: 0x3357FF, right: 0x5AA8FF),
        ConsoleTheme(id: "chrome", name: "Chrome", shell: 0xE4E8EE, finish: .metal, light: 0x6EC2FF, left: 0x9DB8E8, right: 0xBFE0F5, ink: 0x25303C),
        ConsoleTheme(id: "riptide", name: "Riptide", shell: 0x0B55D6, finish: .clear, light: 0x28B4FF, left: 0x1470FF, right: 0x20E0FF),
        ConsoleTheme(id: "smoked-jade", name: "Smoked Jade", shell: 0x35383D, finish: .clear, light: 0x4FE3B4, left: 0x2FAE93, right: 0x9BE8C9),
        ConsoleTheme(id: "arcade-blue", name: "Arcade Blue", shell: 0x1552C4, finish: .plain, light: 0xFFC02A, left: 0x2F7CFF, right: 0xFFB52E),
        ConsoleTheme(id: "gunmetal", name: "Gunmetal", shell: 0x9AA0AA, finish: .metal, light: 0x6F9BFF, left: 0x6E86FF, right: 0x9FD0FF, ink: 0x1E2C55),
        ConsoleTheme(id: "lagoon", name: "Lagoon", shell: 0x5FC3E0, finish: .metal, light: 0x2FE6F0, left: 0x18BFD8, right: 0x6CF2E0, ink: 0x063F4C),
        ConsoleTheme(id: "blossom", name: "Blossom", shell: 0xEFAFD0, finish: .pearl, light: 0xFF78B8, left: 0xFF8FC6, right: 0xFFC4DE, ink: 0x7A2350),
        ConsoleTheme(id: "after-dark", name: "After Dark", shell: 0x16245C, finish: .plain, light: 0x6A86FF, left: 0x2B3BC8, right: 0x6D5BFF),
        ConsoleTheme(id: "smoke", name: "Smoke", shell: 0x1E2028, finish: .clear, light: 0xB9C8FF, left: 0x5B6BB8, right: 0x9DB2F2),
        ConsoleTheme(id: "brushed-steel", name: "Brushed Steel", shell: 0xA6ACB6, finish: .satin, light: 0x3F9BFF, left: 0x3C7DFF, right: 0x54C8FF, ink: 0x17304F),
        ConsoleTheme(id: "porcelain", name: "Porcelain", shell: 0xF1EDE4, finish: .plain, light: 0x3E6BFF, left: 0x4A66FF, right: 0x8FA8FF, ink: 0x2B3358),
        ConsoleTheme(id: "moonstone", name: "Moonstone", shell: 0xF6EEF0, finish: .pearl, light: 0xE79BFF, left: 0xFFA6D8, right: 0x9FE4FF, ink: 0x5A3A66),
        ConsoleTheme(id: "lilac", name: "Lilac", shell: 0xB286D6, finish: .pearl, light: 0x9A3BFF, left: 0xB45CFF, right: 0xFF8FE0, ink: 0x44206A),
        ConsoleTheme(id: "bullion", name: "Bullion", shell: 0xE0A72E, finish: .metal, light: 0xFFB62E, left: 0xFF9A1F, right: 0xFFD978, ink: 0x4A3000),
        ConsoleTheme(id: "carbon", name: "Carbon", shell: 0x2C2D31, finish: .satin, light: 0x3BEB7C, left: 0x1FBF6A, right: 0x7BEFA0),
        ConsoleTheme(id: "mint-glow", name: "Mint Glow", shell: 0xF5F3EE, finish: .satin, light: 0x23CC66, left: 0x37D67E, right: 0xA8F0C0, ink: 0x1D4A30),
        ConsoleTheme(id: "bubblegum", name: "Bubblegum", shell: 0xEE6A9F, finish: .plain, light: 0xFF2F86, left: 0xFF4FA8, right: 0xFF9A8F, ink: 0x6E0F3E),
        ConsoleTheme(id: "frost", name: "Frost", shell: 0xCFD3D9, finish: .satin, light: 0x33D6E8, left: 0x2FB8D8, right: 0xA6EEF2, ink: 0x12424C),
        ConsoleTheme(id: "ember", name: "Ember", shell: 0xA31A16, finish: .satin, light: 0xFF5A24, left: 0xD8281C, right: 0xFF8C3A),
    ]

    /// One in the player's own colours. Everything else follows from the two; the id says what they are.
    static func own(shell: UInt32, light: UInt32, finish: Finish) -> ConsoleTheme {
        var hue: CGFloat = 0, strength: CGFloat = 0, bright: CGFloat = 0
        UIColor(red: CGFloat(light >> 16 & 255) / 255, green: CGFloat(light >> 8 & 255) / 255, blue: CGFloat(light & 255) / 255, alpha: 1)
            .getHue(&hue, saturation: &strength, brightness: &bright, alpha: nil)
        func like(_ turn: CGFloat, _ b: CGFloat) -> UInt32 {
            UIColor(hue: (hue + turn + 1).truncatingRemainder(dividingBy: 1), saturation: strength, brightness: b, alpha: 1).hex
        }
        let r = Double(shell >> 16 & 255), g = Double(shell >> 8 & 255), b = Double(shell & 255)
        let pale = (0.299 * r + 0.587 * g + 0.114 * b) / 255 > 0.55 && finish != .clear
        return ConsoleTheme(id: String(format: "own-%06X-%06X-%d", shell, light, finish.rawValue), name: "Your own", shell: shell, finish: finish,
                            light: light, left: like(-0.05, max(0.7, bright)), right: like(0.07, max(0.85, bright)), ink: pale ? like(0, 0.32) : nil)
    }
    var isOwn: Bool { id.hasPrefix("own-") }
    static func named(_ id: String) -> ConsoleTheme? {
        if let known = all.first(where: { $0.id == id }) { return known }
        let parts = id.split(separator: "-")
        guard parts.count == 4, parts[0] == "own", let shell = UInt32(parts[1], radix: 16), let light = UInt32(parts[2], radix: 16),
              let number = Int(parts[3]), let finish = Finish(rawValue: number) else { return nil }
        return own(shell: shell, light: light, finish: finish)
    }

    var surface: String { Self.name(of: finish) }
    static func name(of finish: Finish) -> String {
        switch finish {
        case .plain: return "Matte"
        case .satin: return "Satin"
        case .metal: return "Metal"
        case .pearl: return "Pearl"
        case .clear: return "See-through"
        }
    }

    var look: ThemeLook {
        let share: (Float, Float, Float)
        switch finish {
        case .plain: share = (1, 0, 0)
        case .satin: share = (0.62, 0.42, 0)
        case .metal: share = (0.22, 0.95, 0)
        case .pearl: share = (0.78, 0.30, 0)
        case .clear: share = (0.18, 0.20, 1)
        }
        return ThemeLook(shell: shell, light: light, wallLeft: left, wallRight: right, ink: ink ?? 0,
                         plain: share.0, metal: share.1, clear: share.2, pale: ink != nil)
    }
}

extension UIColor {
    /// 0xRRGGBB
    var hex: UInt32 {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0
        getRed(&r, green: &g, blue: &b, alpha: nil)
        func part(_ v: CGFloat) -> UInt32 { UInt32(max(0, min(255, (v * 255).rounded()))) }
        return part(r) << 16 | part(g) << 8 | part(b)
    }
}

extension Color {
    init(hex: UInt32) {
        self.init(red: Double(hex >> 16 & 255) / 255, green: Double(hex >> 8 & 255) / 255, blue: Double(hex & 255) / 255)
    }
}

private struct ThemeVersionKey: EnvironmentKey { static let defaultValue = 0 }
extension EnvironmentValues {
    /// Changes when the theme's pictures do. Views that show one read it, so that they look again.
    var themeVersion: Int {
        get { self[ThemeVersionKey.self] }
        set { self[ThemeVersionKey.self] = newValue }
    }
}

/// The chosen theme. Its pictures are painted once, in the background, and kept as files; until
/// one is ready the app shows its original.
final class ThemeStore: ObservableObject {
    static let shared = ThemeStore()
    private static let key = "consoleTheme", edition = "2"

    @Published private(set) var current: ConsoleTheme
    /// Goes up when pictures have changed: whoever shows one looks again.
    @Published private(set) var version = 0
    @Published private(set) var painting = false

    private let queue = DispatchQueue(label: "ps2.theme", qos: .userInitiated)
    private static let lock = NSLock()
    private static var _folder: URL?
    private static var _name = "original"

    private init() {
        let id = UserDefaults.standard.string(forKey: Self.key) ?? ""
        current = ConsoleTheme.named(id) ?? .original
        paint()
    }

    /// The colours for the app's own lines and buttons.
    static var glow: Color { let t = shared.current; return t == .original ? Color(red: 0.60, green: 0.36, blue: 1) : Color(hex: t.light) }
    static var paleGlow: Color {
        let t = shared.current
        if t == .original { return Color(red: 0.79, green: 0.64, blue: 1) }
        func up(_ shift: UInt32) -> Double { let v = Double(t.light >> shift & 255) / 255; return v + (1 - v) * 0.45 }
        return Color(red: up(16), green: up(8), blue: up(0))
    }
    /// The TV without a picture.
    static var idle: Color {
        let t = shared.current
        if t == .original { return Color(red: 0.16, green: 0.12, blue: 0.34) }
        func down(_ shift: UInt32) -> Double { Double(t.left >> shift & 255) / 255 * 0.30 + 0.03 }
        return Color(red: down(16), green: down(8), blue: down(0))
    }
    /// Behind white words: the light, dark enough to read them on.
    static var badge: Color {
        let v = shared.current.light
        func down(_ shift: UInt32) -> Double { Double(v >> shift & 255) / 255 * 0.62 }
        return Color(red: down(16), green: down(8), blue: down(0))
    }
    /// Switches, links and the like.
    static var accent: Color { shared.current == .original ? Color(red: 1.0, green: 0.353, blue: 0.271) : glow }

    func choose(_ theme: ConsoleTheme) {
        guard theme != current else { return }
        current = theme
        UserDefaults.standard.set(theme.id, forKey: Self.key)
        paint()
    }

    /// Where to look for a picture first, and a word that tells the themes' pictures apart. For any thread.
    static func place(of name: String) -> (file: URL?, theme: String) {
        lock.lock(); defer { lock.unlock() }
        guard let folder = _folder else { return (nil, _name) }
        return (folder.appendingPathComponent(name), _name)
    }

    /// Every picture with something of the theme in it, those that are seen first at the front.
    private static func names(wide: Bool) -> [String] {
        let tall = ["SceneLiving.jpg", "OutLiving.jpg", "SceneStudio.jpg", "OutStudio.jpg"]
        let broad = ["SceneLivingWide.jpg", "OutLivingWide.jpg", "SceneStudioWide.jpg", "OutStudioWide.jpg"]
        return (wide ? broad + tall : tall + broad) + ["ShelfClose.jpg", "PadGlass.png", "SceneConsole.jpg", "SceneConsoleLit.jpg", "SceneConsoleWide.jpg", "SceneConsoleWideLit.jpg",
                "ShelfRow.jpg", "ShelfRowWide.jpg", "GameSpine.png", "GameBox.png", "BoxInside.png"]
    }

    private func paint() {
        let theme = current, files = FileManager.default
        let root = files.urls(for: .cachesDirectory, in: .userDomainMask)[0].appendingPathComponent("themes", isDirectory: true)
        let folder = root.appendingPathComponent("\(theme.id)-\(Self.edition)", isDirectory: true)
        Self.lock.lock()
        Self._folder = theme == .original ? nil : folder
        Self._name = theme.id
        Self.lock.unlock()
        version += 1
        guard theme != .original else { painting = false; return }
        let bounds = UIScreen.main.bounds, look = theme.look
        let missing = Self.names(wide: bounds.width > bounds.height).filter { !files.fileExists(atPath: folder.appendingPathComponent($0).path) }
        painting = !missing.isEmpty
        guard painting else { return }
        queue.async { [weak self] in
            // Only the theme in use is kept.
            for old in (try? files.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)) ?? [] where old.lastPathComponent != folder.lastPathComponent {
                try? files.removeItem(at: old)
            }
            try? files.createDirectory(at: folder, withIntermediateDirectories: true)
            for name in missing {
                guard Self.place(of: name).theme == theme.id else { return }      // another one was chosen meanwhile
                autoreleasepool {
                    if let data = ThemePainter.picture(name, look: look) { try? data.write(to: folder.appendingPathComponent(name), options: .atomic) }
                }
                DispatchQueue.main.async { if self?.current == theme { self?.version += 1 } }
            }
            DispatchQueue.main.async {
                guard self?.current == theme else { return }
                self?.painting = false
                GameArt.warmUp(["SceneConsole.jpg", "SceneConsoleLit.jpg", "ShelfClose.jpg", "GameSpine.png"])
            }
        }
    }
}

// MARK: - Choosing one

struct ThemeScreen: View {
    @ObservedObject var store = ThemeStore.shared
    private let columns = [GridItem(.adaptive(minimum: 104, maximum: 170), spacing: 12)]

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                preview
                NavigationLink { OwnThemeView() } label: {
                    HStack(spacing: 12) {
                        Image(systemName: "paintpalette").font(.title3)
                        VStack(alignment: .leading, spacing: 2) {
                            Text("Make your own").font(.body.weight(.semibold))
                            Text("Any color for the console and for its lights").font(.footnote).foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 8)
                        if store.current.isOwn {
                            Circle().fill(Color(hex: store.current.shell)).frame(width: 24, height: 24)
                                .overlay { Circle().strokeBorder(Color(hex: store.current.light), lineWidth: 3) }
                        }
                        Image(systemName: "chevron.right").font(.footnote.weight(.semibold)).foregroundStyle(.secondary)
                    }
                    .padding(14)
                    .background(Color.white.opacity(0.07), in: RoundedRectangle(cornerRadius: 14))
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                LazyVGrid(columns: columns, spacing: 16) {
                    ForEach(ConsoleTheme.all) { tile($0) }
                }
                Text("Console, controller, lights and the buttons on the screen change together.")
                    .font(.footnote).foregroundStyle(.secondary)
            }
            .padding(.horizontal, 16)
            .padding(.bottom, 96)
        }
        .background(Color(red: 0.071, green: 0.071, blue: 0.078).ignoresSafeArea())
        .navigationTitle("Console color")
        .navigationBarTitleDisplayMode(.inline)
    }

    /// The room as it looks now.
    private var preview: some View {
        VStack(alignment: .leading, spacing: 10) {
            GeometryReader { geo in
                // The part of the wide room with the console, the TV and the controller.
                let part = CGRect(x: 700, y: 60, width: 830, height: 560)
                let k = max(geo.size.width / part.width, geo.size.height / part.height)
                if let room = GameArt.bundled("SceneLivingWide.jpg") {
                    Image(uiImage: room).resizable()
                        .frame(width: SceneInfo.wide.width * k, height: SceneInfo.wide.height * k)
                        .offset(x: geo.size.width / 2 - part.midX * k, y: geo.size.height / 2 - part.midY * k)
                        .frame(width: geo.size.width, height: geo.size.height, alignment: .topLeading)
                }
            }
            .frame(height: 230)
            .background(Color.black)
            .clipShape(RoundedRectangle(cornerRadius: 16))
            .overlay(alignment: .topTrailing) { if store.painting { ProgressView().tint(.white).padding(12) } }
            .accessibilityHidden(true)
            HStack(alignment: .firstTextBaseline) {
                Text(store.current.name).font(.title3.weight(.semibold))
                Spacer()
                Text(store.current.surface).font(.footnote).foregroundStyle(.secondary)
            }
        }
        .padding(.top, 8)
    }

    private func tile(_ theme: ConsoleTheme) -> some View {
        let on = theme == store.current
        return Button { store.choose(theme) } label: {
            VStack(spacing: 6) {
                Group {
                    if let picture = Self.tiles[theme.id] { Image(uiImage: picture).resizable() } else { Color(hex: theme.shell) }
                }
                .aspectRatio(4 / 3, contentMode: .fit)
                .clipShape(RoundedRectangle(cornerRadius: 10))
                .overlay { RoundedRectangle(cornerRadius: 10).strokeBorder(on ? Color(hex: theme.light) : Color.white.opacity(0.12), lineWidth: on ? 3 : 1) }
                Text(theme.name).font(.footnote.weight(on ? .semibold : .regular)).lineLimit(1).minimumScaleFactor(0.75)
                Text(theme.surface).font(.caption2).foregroundStyle(.secondary).lineLimit(1).minimumScaleFactor(0.7)
            }
        }
        .buttonStyle(.plain)
        .accessibilityLabel(theme.name)
        .accessibilityAddTraits(on ? .isSelected : [])
    }

    /// Small pictures of all themes: tiles in one picture, five in a row, in the order of the list.
    private static let tiles: [String: UIImage] = {
        guard let path = Bundle.main.path(forResource: "ThemeTiles", ofType: "jpg"), let sheet = UIImage(contentsOfFile: path)?.cgImage else { return [:] }
        let rows = (ConsoleTheme.all.count + 4) / 5, w = sheet.width / 5, h = sheet.height / rows
        var out: [String: UIImage] = [:]
        for (i, theme) in ConsoleTheme.all.enumerated() {
            if let part = sheet.cropping(to: CGRect(x: i % 5 * w, y: i / 5 * h, width: w, height: h)) { out[theme.id] = UIImage(cgImage: part) }
        }
        return out
    }()
}

/// The player's own colours.
struct OwnThemeView: View {
    @ObservedObject var store = ThemeStore.shared
    @State private var shell = Color(hex: 0x26262F)
    @State private var light = Color(hex: 0x7A35FF)
    @State private var finish = ConsoleTheme.Finish.plain
    @State private var ready = false

    private var made: ConsoleTheme { .own(shell: UIColor(shell).hex, light: UIColor(light).hex, finish: finish) }

    var body: some View {
        Form {
            Section {
                ColorPicker("Console and controller", selection: $shell, supportsOpacity: false)
                Picker("Surface", selection: $finish) {
                    ForEach(ConsoleTheme.Finish.allCases, id: \.self) { Text(ConsoleTheme.name(of: $0)).tag($0) }
                }
                ColorPicker("Lights", selection: $light, supportsOpacity: false)
            } footer: { Text("The room's light, the buttons on the screen and the glow in the menus follow the lights.") }
            Section {
                Button { store.choose(made) } label: {
                    HStack {
                        Text(made == store.current ? "This is what you have" : "Paint it")
                        Spacer()
                        if store.painting { ProgressView() }
                    }
                }
                .disabled(made == store.current)
            } footer: { Text("Painting every picture takes a few seconds. You can go on meanwhile.") }
        }
        .navigationTitle("Your own color")
        .navigationBarTitleDisplayMode(.inline)
        .safeAreaInset(edge: .bottom) { Color.clear.frame(height: 76) }
        .onAppear {
            guard !ready else { return }
            ready = true
            shell = Color(hex: store.current.shell); light = Color(hex: store.current.light); finish = store.current.finish
        }
    }
}
