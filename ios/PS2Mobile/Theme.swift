import SwiftUI
import UIKit

/// The colours the PS2 was sold in, for the console and controller on the shelf, their lights,
/// the wall behind the TV and the buttons on the screen. (Names and model numbers of the
/// hardware; the console in the app stays its own design.)
struct ConsoleTheme: Identifiable, Equatable {
    enum Finish { case plain, satin, metal, pearl, clear }
    let id: String, name: String, model: String
    let shell: UInt32, finish: Finish
    let light: UInt32, left: UInt32, right: UInt32
    /// Signs on pale buttons are printed in this colour instead of lit.
    var ink: UInt32? = nil

    static let original = ConsoleTheme(id: "original", name: "IS Violet", model: "The app's own", shell: 0x26262F, finish: .plain,
                                       light: 0x7A35FF, left: 0xC23CFF, right: 0x2E8CFF)
    static let all: [ConsoleTheme] = [
        original,
        ConsoleTheme(id: "black", name: "Black", model: "SCPH-10000", shell: 0x17181B, finish: .plain, light: 0x2F6BFF, left: 0x2A4DFF, right: 0x1FB6FF),
        ConsoleTheme(id: "snow-white", name: "Snow White", model: "SCPH-30000 RSW", shell: 0xF6F7F8, finish: .plain, light: 0x37A6FF, left: 0x5AB4FF, right: 0xA9DCFF, ink: 0x2B4A66),
        ConsoleTheme(id: "super-red", name: "Super Red", model: "SCPH-30000 RSR", shell: 0xD0101C, finish: .plain, light: 0xFF3B30, left: 0xFF2A2A, right: 0xFF7A2E),
        ConsoleTheme(id: "light-yellow", name: "Light Yellow", model: "SCPH-30000 RLY", shell: 0xF3DC62, finish: .plain, light: 0xFFB300, left: 0xFFC02E, right: 0xFF8A3C, ink: 0x5A4300),
        ConsoleTheme(id: "astral-blue", name: "Astral Blue", model: "SCPH-30000 RAB", shell: 0x17307E, finish: .plain, light: 0x4C8DFF, left: 0x3357FF, right: 0x5AA8FF),
        ConsoleTheme(id: "metallic-silver", name: "Metallic Silver", model: "SCPH-30000 RMS", shell: 0xE4E8EE, finish: .metal, light: 0x6EC2FF, left: 0x9DB8E8, right: 0xBFE0F5, ink: 0x25303C),
        ConsoleTheme(id: "ocean-blue", name: "Ocean Blue", model: "SCPH-37000 L", shell: 0x0B55D6, finish: .clear, light: 0x28B4FF, left: 0x1470FF, right: 0x20E0FF),
        ConsoleTheme(id: "zen-black", name: "Zen Black", model: "SCPH-37000 B", shell: 0x35383D, finish: .clear, light: 0x4FE3B4, left: 0x2FAE93, right: 0x9BE8C9),
        ConsoleTheme(id: "toys-blue", name: "Toys Blue", model: "SCPH-39000 TB", shell: 0x1552C4, finish: .plain, light: 0xFFC02A, left: 0x2F7CFF, right: 0xFFB52E),
        ConsoleTheme(id: "silver", name: "Silver", model: "SCPH-39000 S", shell: 0x9AA0AA, finish: .metal, light: 0x6F9BFF, left: 0x6E86FF, right: 0x9FD0FF, ink: 0x1E2C55),
        ConsoleTheme(id: "aqua-blue", name: "Aqua Blue", model: "SCPH-39000 AQ", shell: 0x5FC3E0, finish: .metal, light: 0x2FE6F0, left: 0x18BFD8, right: 0x6CF2E0, ink: 0x063F4C),
        ConsoleTheme(id: "sakura", name: "Sakura", model: "SCPH-39000 SA", shell: 0xEFAFD0, finish: .pearl, light: 0xFF78B8, left: 0xFF8FC6, right: 0xFFC4DE, ink: 0x7A2350),
        ConsoleTheme(id: "midnight-blue", name: "Midnight Blue", model: "SCPH-50000 MB", shell: 0x16245C, finish: .plain, light: 0x6A86FF, left: 0x2B3BC8, right: 0x6D5BFF),
        ConsoleTheme(id: "midnight-black", name: "Midnight Black", model: "SCPH-50000 NB", shell: 0x1E2028, finish: .clear, light: 0xB9C8FF, left: 0x5B6BB8, right: 0x9DB2F2),
        ConsoleTheme(id: "satin-silver", name: "Satin Silver", model: "SCPH-50000 TSS", shell: 0xA6ACB6, finish: .satin, light: 0x3F9BFF, left: 0x3C7DFF, right: 0x54C8FF, ink: 0x17304F),
        ConsoleTheme(id: "ceramic-white", name: "Ceramic White", model: "SCPH-50000 CW", shell: 0xF1EDE4, finish: .plain, light: 0x3E6BFF, left: 0x4A66FF, right: 0x8FA8FF, ink: 0x2B3358),
        ConsoleTheme(id: "pearl-white", name: "Pearl White", model: "SCPH-50000 PW", shell: 0xF6EEF0, finish: .pearl, light: 0xE79BFF, left: 0xFFA6D8, right: 0x9FE4FF, ink: 0x5A3A66),
        ConsoleTheme(id: "sakura-purple", name: "Sakura Purple", model: "SCPH-50000 SA", shell: 0xB286D6, finish: .pearl, light: 0x9A3BFF, left: 0xB45CFF, right: 0xFF8FE0, ink: 0x44206A),
        ConsoleTheme(id: "gold", name: "Gold", model: "SCPH-55000 GU", shell: 0xE0A72E, finish: .metal, light: 0xFFB62E, left: 0xFF9A1F, right: 0xFFD978, ink: 0x4A3000),
        ConsoleTheme(id: "charcoal-black", name: "Charcoal Black", model: "SCPH-70000 CB", shell: 0x2C2D31, finish: .satin, light: 0x3BEB7C, left: 0x1FBF6A, right: 0x7BEFA0),
        ConsoleTheme(id: "ceramic-white-slim", name: "Ceramic White Slim", model: "SCPH-70000 CW", shell: 0xF5F3EE, finish: .satin, light: 0x23CC66, left: 0x37D67E, right: 0xA8F0C0, ink: 0x1D4A30),
        ConsoleTheme(id: "pink", name: "Pink", model: "SCPH-77000 PK", shell: 0xEE6A9F, finish: .plain, light: 0xFF2F86, left: 0xFF4FA8, right: 0xFF9A8F, ink: 0x6E0F3E),
        ConsoleTheme(id: "satin-silver-slim", name: "Satin Silver Slim", model: "SCPH-90000 SS", shell: 0xCFD3D9, finish: .satin, light: 0x33D6E8, left: 0x2FB8D8, right: 0xA6EEF2, ink: 0x12424C),
        ConsoleTheme(id: "cinnabar-red", name: "Cinnabar Red", model: "SCPH-90000 CR", shell: 0xA31A16, finish: .satin, light: 0xFF5A24, left: 0xD8281C, right: 0xFF8C3A),
    ]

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
    private static let key = "consoleTheme", edition = "1"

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
        current = ConsoleTheme.all.first { $0.id == id } ?? .original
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
        let tall = ["SceneLiving.jpg", "SceneStudio.jpg"], broad = ["SceneLivingWide.jpg", "SceneStudioWide.jpg"]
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
                LazyVGrid(columns: columns, spacing: 16) {
                    ForEach(ConsoleTheme.all) { tile($0) }
                }
                Text("Console, controller, lights and the buttons on the screen change together. The colors are the ones the PS2 was sold in.")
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
                Text(store.current.model).font(.footnote.monospaced()).foregroundStyle(.secondary)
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
                Text(theme.model).font(.system(size: 10, design: .monospaced)).foregroundStyle(.secondary).lineLimit(1).minimumScaleFactor(0.7)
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
