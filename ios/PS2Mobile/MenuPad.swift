import Combine
import GameController
import SwiftUI
import UIKit

/// A real controller in the menu: turns its buttons and sticks into a few keys. Every press goes to whoever
/// is on the screen; the first one to `take` it has it.
final class MenuPad: ObservableObject {
    static let shared = MenuPad()

    enum Key: CaseIterable { case up, down, left, right, select, back, turn, star, tabLeft, tabRight }
    final class Press {
        let key: Key
        /// It came from holding the key down.
        let held: Bool
        private var taken = false
        var isTaken: Bool { taken }
        init(_ key: Key, held: Bool) { self.key = key; self.held = held }
        func take() -> Bool {
            if taken { return false }
            taken = true
            return true
        }
    }

    /// Straight from the controller; ContentView passes them on to `menu` when nothing lies over it.
    let presses = PassthroughSubject<Press, Never>()
    let menu = PassthroughSubject<Press, Never>()
    /// The same for a sheet that lies over it.
    let sheet = PassthroughSubject<Press, Never>()
    /// The same for the pause screen over a game.
    let pause = PassthroughSubject<Press, Never>()
    /// The same for a case that is looked at up close, and for lining up its pictures.
    let closeUp = PassthroughSubject<Press, Never>()
    /// The right stick, sideways: degrees to turn a box by, sixty times a second while it is pushed.
    let spin = PassthroughSubject<CGFloat, Never>()

    /// What the buttons look like on this controller (names of SF Symbols).
    struct Signs: Equatable {
        var select = "a.circle", back = "b.circle", turn = "x.circle", star = "y.circle", cross = "dpad"
        var tabLeft = "l1.rectangle.roundedbottom", tabRight = "r1.rectangle.roundedbottom", stick = "r.joystick"
    }
    @Published private(set) var signs = Signs()

    /// Off while a game has the controller.
    var awake = true { didSet { if !awake { quiet() } } }

    private var down: Set<Key> = []
    private var repeating: Timer?
    private var spinning: Timer?
    private var stick: CGFloat = 0

    func learn(_ pad: GCExtendedGamepad) {
        var s = Signs()
        s.select = pad.buttonA.sfSymbolsName ?? s.select
        s.back = pad.buttonB.sfSymbolsName ?? s.back
        s.turn = pad.buttonX.sfSymbolsName ?? s.turn
        s.star = pad.buttonY.sfSymbolsName ?? s.star
        s.tabLeft = pad.leftShoulder.sfSymbolsName ?? s.tabLeft
        s.tabRight = pad.rightShoulder.sfSymbolsName ?? s.tabRight
        s.stick = pad.rightThumbstick.sfSymbolsName ?? s.stick
        if s != signs { signs = s }
    }

    func update(_ pad: GCExtendedGamepad) {
        var now: Set<Key> = []
        if pad.buttonA.isPressed { now.insert(.select) }
        if pad.buttonB.isPressed { now.insert(.back) }
        if pad.buttonX.isPressed { now.insert(.turn) }
        if pad.buttonY.isPressed { now.insert(.star) }
        if pad.leftShoulder.isPressed { now.insert(.tabLeft) }
        if pad.rightShoulder.isPressed { now.insert(.tabRight) }
        if pad.dpad.up.isPressed { now.insert(.up) }
        if pad.dpad.down.isPressed { now.insert(.down) }
        if pad.dpad.left.isPressed { now.insert(.left) }
        if pad.dpad.right.isPressed { now.insert(.right) }
        if let pushed = direction(CGFloat(pad.leftThumbstick.xAxis.value), CGFloat(pad.leftThumbstick.yAxis.value)) { now.insert(pushed) }
        let fresh = now.subtracting(down)
        // (Kept up to date in a game too: a button still held when the menu comes back isn't a new press.)
        down = now
        stick = CGFloat(pad.rightThumbstick.xAxis.value)
        guard awake else { return }
        if !fresh.isEmpty || repeatedKey == nil { repeating?.invalidate(); repeating = nil }
        for key in Key.allCases where fresh.contains(key) { presses.send(Press(key, held: false)) }
        if let key = repeatedKey, repeating == nil { hold(key, wait: 0.38) }
        turnStick()
    }

    /// Every button let go: the controller is gone, or a game takes over.
    func quiet() {
        repeating?.invalidate(); repeating = nil
        spinning?.invalidate(); spinning = nil
    }
    func unplugged() { quiet(); down = []; stick = 0 }

    /// The stick as one of four keys. Once it counts as pushed it has to come back further to be let go.
    private func direction(_ x: CGFloat, _ y: CGFloat) -> Key? {
        let sideways = abs(x) >= abs(y), key: Key = sideways ? (x < 0 ? .left : .right) : (y < 0 ? .down : .up)
        return max(abs(x), abs(y)) > (down.contains(key) ? 0.4 : 0.6) ? key : nil
    }

    private var repeatedKey: Key? { [Key.left, .right, .up, .down].first { down.contains($0) } }

    /// Going on by itself while held, faster and faster.
    private func hold(_ key: Key, wait: TimeInterval) {
        repeating = Timer.scheduledTimer(withTimeInterval: wait, repeats: false) { [weak self] _ in
            guard let self, self.awake, self.down.contains(key) else { return }
            self.presses.send(Press(key, held: true))
            self.hold(key, wait: wait > 0.2 ? 0.17 : max(0.06, wait * 0.88))
        }
    }

    private func turnStick() {
        guard abs(stick) > 0.15 else { spinning?.invalidate(); spinning = nil; return }
        guard spinning == nil else { return }
        spinning = Timer.scheduledTimer(withTimeInterval: 1 / 60, repeats: true) { [weak self] timer in
            guard let self, self.awake, abs(self.stick) > 0.15 else { timer.invalidate(); self?.spinning = nil; return }
            let push = (abs(self.stick) - 0.15) / 0.85
            self.spin.send(self.stick.sign == .minus ? -push * push * 5.5 : push * push * 5.5)
        }
    }

    /// Something of iOS' own lies over the app: a file or photo picker, a question. What is behind it mustn't move.
    static var isCovered: Bool {
        let window = UIApplication.shared.connectedScenes.compactMap { ($0 as? UIWindowScene)?.keyWindow }.first
        guard let over = window?.rootViewController?.presentedViewController else { return false }
        return !over.isBeingDismissed
    }

    // MARK: Lists

    /// The list or page on top of everything, if it is longer than the screen.
    private static var page: UIScrollView? {
        let window = UIApplication.shared.connectedScenes.compactMap { ($0 as? UIWindowScene)?.keyWindow }.first
        var top = window?.rootViewController
        while let over = top?.presentedViewController, !over.isBeingDismissed { top = over }
        var best: UIScrollView?
        func look(_ view: UIView) {
            guard !view.isHidden, view.alpha > 0.01 else { return }
            if let page = view as? UIScrollView, page.contentSize.height > page.bounds.height,
               page.bounds.width * page.bounds.height > (best.map { $0.bounds.width * $0.bounds.height } ?? 0) { best = page }
            view.subviews.forEach(look)
        }
        if let view = top?.view { look(view) }
        return best
    }
    private static func move(_ page: UIScrollView, to y: CGFloat) -> Bool {
        let first = -page.adjustedContentInset.top
        let last = max(first, page.contentSize.height + page.adjustedContentInset.bottom - page.bounds.height)
        let goal = min(max(y, first), last)
        guard abs(goal - page.contentOffset.y) > 1 else { return false }
        page.setContentOffset(CGPoint(x: page.contentOffset.x, y: goal), animated: true)
        return true
    }
    /// False at the end of the page.
    @discardableResult static func scroll(by: CGFloat) -> Bool { page.map { move($0, to: $0.contentOffset.y + by) } ?? false }
    @discardableResult static func scroll(to y: CGFloat) -> Bool { page.map { move($0, to: y) } ?? false }
}

/// The glowing line round what the controller's select button would press.
struct PadRing<S: InsettableShape>: ViewModifier {
    let on: Bool
    let shape: S
    var gap: CGFloat = 4
    @Environment(\.themeVersion) private var themeVersion
    func body(content: Content) -> some View {
        let _ = themeVersion
        content
            .overlay {
                shape.inset(by: -gap).stroke(ThemeStore.paleGlow, lineWidth: 2.5)
                    .shadow(color: ThemeStore.glow, radius: 6)
                    .shadow(color: ThemeStore.glow.opacity(0.7), radius: 14)
                    .opacity(on ? 1 : 0)
                    .allowsHitTesting(false)
            }
            .scaleEffect(on ? 1.025 : 1)
            .animation(.easeOut(duration: 0.14), value: on)
    }
}

/// Which button does what, in one line.
struct PadHints: View {
    struct Hint: Identifiable { let signs: [String], text: String; var id: String { text } }
    let hints: [Hint]
    var body: some View {
        HStack(spacing: 16) {
            ForEach(hints) { hint in
                HStack(spacing: 5) {
                    ForEach(hint.signs, id: \.self) { Image(systemName: $0).font(.system(size: 16, weight: .medium)) }
                    Text(hint.text).font(.system(size: 13, weight: .medium))
                }
            }
        }
        .foregroundStyle(.white.opacity(0.82))
        .shadow(color: .black.opacity(0.8), radius: 3)
        .lineLimit(1)
        .fixedSize()
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

/// Drops in at the top for a moment when a controller comes or goes: a see-through bubble in the menu's colour.
struct ControllerBubble: View {
    let notice: EmulatorModel.ControllerNotice?
    @ObservedObject var theme = ThemeStore.shared
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        ZStack(alignment: .top) {
            if let notice {
                HStack(spacing: 11) {
                    Image(systemName: notice.on ? "gamecontroller.fill" : "gamecontroller")
                        .font(.system(size: 19, weight: .semibold))
                        .foregroundStyle(ThemeStore.paleGlow)
                        .shadow(color: ThemeStore.glow, radius: 7)
                    VStack(alignment: .leading, spacing: 1) {
                        Text(notice.name).font(.system(size: 15, weight: .semibold)).lineLimit(1)
                        Text(!notice.on ? "Disconnected" : notice.player.map { "Connected, player \($0)" } ?? "Connected").font(.system(size: 12, weight: .medium)).opacity(0.78)
                    }
                    .foregroundStyle(.white)
                    .shadow(color: .black.opacity(0.35), radius: 2)
                }
                .padding(.leading, 17).padding(.trailing, 22).padding(.vertical, 9)
                .background {
                    ZStack {
                        Capsule().fill(.ultraThinMaterial)
                        Capsule().fill(ThemeStore.badge.opacity(0.55))
                        Capsule().fill(LinearGradient(colors: [.white.opacity(0.20), .clear], startPoint: .top, endPoint: .center))
                    }
                    .environment(\.colorScheme, .dark)
                }
                .overlay { Capsule().strokeBorder(LinearGradient(colors: [ThemeStore.paleGlow.opacity(0.9), ThemeStore.glow.opacity(0.45)], startPoint: .top, endPoint: .bottom), lineWidth: 1) }
                .shadow(color: ThemeStore.glow.opacity(0.45), radius: 14)
                .shadow(color: .black.opacity(0.25), radius: 10, y: 5)
                .frame(maxWidth: 360)
                .id(notice.id)
                .transition(reduceMotion ? AnyTransition.opacity : AnyTransition.move(edge: .top).combined(with: .opacity).combined(with: .scale(scale: 0.8, anchor: .top)))
                .accessibilityElement(children: .combine)
            }
        }
        .padding(.top, 8)
        .animation(.spring(response: 0.42, dampingFraction: 0.74), value: notice)
        .allowsHitTesting(false)
        .onChange(of: notice) { _, new in
            if let new { UIAccessibility.post(notification: .announcement, argument: "\(new.name) \(new.on ? "connected" : "disconnected")") }
        }
    }
}
