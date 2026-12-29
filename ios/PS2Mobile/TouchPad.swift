import SwiftUI
import UIKit

/// The on-screen controller. One multi-touch view handles every finger itself, so a press
/// reaches the game at once, several buttons work together, and a thumb can roll from one
/// button to the next without lifting.
struct TouchPad: UIViewRepresentable {
    let model: EmulatorModel
    /// Room to leave at the screen's edges (rounded corners, camera, home bar).
    let insets: EdgeInsets
    func makeUIView(context: Context) -> TouchPadView {
        let v = TouchPadView(frame: .zero)
        v.onButtons = { [weak model] in model?.touchButtons = $0 }
        v.onSticks = { [weak model] left, right in
            model?.touchStick = left
            model?.touchRightStick = right
        }
        v.onHome = { [weak model] in model?.goHome() }
        return v
    }
    func updateUIView(_ view: TouchPadView, context: Context) {
        let store = UserDefaults.standard
        view.alpha = CGFloat(store.object(forKey: "touchStrength") as? Double ?? 1)
        view.sizing = CGFloat(store.object(forKey: "touchSize") as? Double ?? 1)
        view.clicks = store.object(forKey: "touchClicks") as? Bool ?? true
        view.margins = UIEdgeInsets(top: insets.top, left: insets.leading, bottom: insets.bottom, right: insets.trailing)
    }
    static func dismantleUIView(_ view: TouchPadView, coordinator: ()) { view.releaseAll() }
}

/// The controls, all in one picture (PadGlass.png, 3 pixels a point). "rest" is the control
/// itself, "light" the extra light that is faded in over it while it is held.
private enum PadArt {
    static var image: CGImage? {
        let place = ThemeStore.place(of: "PadGlass.png")
        if let made, made.theme == place.theme { return made.image }
        if let file = place.file {
            guard let painted = UIImage(contentsOfFile: file.path)?.cgImage else { return plain }   // not ready yet
            made = (place.theme, painted)
            return painted
        }
        made = nil
        return plain
    }
    /// The painted picture of the theme in use. Only used on the main thread.
    private static var made: (theme: String, image: CGImage)?
    private static let plain = UIImage(named: "PadGlass.png")?.cgImage
    /// Room around every control for its glow, in points.
    static let margin: CGFloat = 16
    static let places: [String: CGRect] = [
        "rest.dpad": CGRect(x: 0, y: 0, width: 510, height: 510),
        "light.up": CGRect(x: 514, y: 0, width: 510, height: 510),
        "light.down": CGRect(x: 1028, y: 0, width: 510, height: 510),
        "light.left": CGRect(x: 1542, y: 0, width: 510, height: 510),
        "light.right": CGRect(x: 0, y: 514, width: 510, height: 510),
        "rest.well": CGRect(x: 514, y: 514, width: 444, height: 444),
        "light.well": CGRect(x: 962, y: 514, width: 444, height: 444),
        "rest.knob": CGRect(x: 1410, y: 514, width: 312, height: 312),
        "light.knob": CGRect(x: 1726, y: 514, width: 312, height: 312),
        "rest.triangle": CGRect(x: 2042, y: 514, width: 258, height: 258),
        "rest.circle": CGRect(x: 0, y: 1028, width: 258, height: 258),
        "rest.cross": CGRect(x: 262, y: 1028, width: 258, height: 258),
        "rest.square": CGRect(x: 524, y: 1028, width: 258, height: 258),
        "light.triangle": CGRect(x: 786, y: 1028, width: 258, height: 258),
        "light.circle": CGRect(x: 1048, y: 1028, width: 258, height: 258),
        "light.cross": CGRect(x: 1310, y: 1028, width: 258, height: 258),
        "light.square": CGRect(x: 1572, y: 1028, width: 258, height: 258),
        "rest.home": CGRect(x: 1834, y: 1028, width: 252, height: 252),
        "light.home": CGRect(x: 2090, y: 1028, width: 252, height: 252),
        "rest.l2": CGRect(x: 0, y: 1290, width: 318, height: 210),
        "rest.l1": CGRect(x: 322, y: 1290, width: 318, height: 210),
        "rest.r1": CGRect(x: 644, y: 1290, width: 318, height: 210),
        "rest.r2": CGRect(x: 966, y: 1290, width: 318, height: 210),
        "light.l2": CGRect(x: 1288, y: 1290, width: 318, height: 210),
        "light.l1": CGRect(x: 1610, y: 1290, width: 318, height: 210),
        "light.r1": CGRect(x: 1932, y: 1290, width: 318, height: 210),
        "light.r2": CGRect(x: 0, y: 1504, width: 318, height: 210),
        "rest.l3": CGRect(x: 322, y: 1504, width: 216, height: 168),
        "rest.select": CGRect(x: 542, y: 1504, width: 306, height: 168),
        "rest.start": CGRect(x: 852, y: 1504, width: 306, height: 168),
        "rest.r3": CGRect(x: 1162, y: 1504, width: 216, height: 168),
        "light.l3": CGRect(x: 1382, y: 1504, width: 216, height: 168),
        "light.select": CGRect(x: 1602, y: 1504, width: 306, height: 168),
        "light.start": CGRect(x: 1912, y: 1504, width: 306, height: 168),
        "light.r3": CGRect(x: 2222, y: 1504, width: 216, height: 168),
    ]
    /// A layer showing one part of the picture. Every layer shares the one picture.
    static func layer(_ name: String) -> CALayer {
        let layer = CALayer()
        guard let image, let r = places[name] else { return layer }
        let w = CGFloat(image.width), h = CGFloat(image.height)
        layer.contents = image
        layer.contentsRect = CGRect(x: r.minX / w, y: r.minY / h, width: r.width / w, height: r.height / h)
        layer.bounds = CGRect(x: 0, y: 0, width: r.width / 3, height: r.height / 3)
        return layer
    }
}

final class TouchPadView: UIView {
    var onButtons: ((PadButtons) -> Void)?
    /// Left and right stick, -1...1 with y up; nil while not touched.
    var onSticks: ((CGPoint?, CGPoint?) -> Void)?
    /// The logo button was tapped.
    var onHome: (() -> Void)?
    /// Its own bit, which the game never gets to see.
    private static let home = PadButtons(rawValue: 1 << 31)

    private enum Group: Int { case dpad, face, left, right, middle, home, leftStick, rightStick }

    /// One button: its light (the button itself never changes), where it is, and how far from its centre a finger still counts.
    private final class Key {
        let bit: PadButtons
        let group: Group
        let light: CALayer
        /// The button itself; the four directions share one.
        let glass: CALayer?
        var centre = CGPoint.zero
        var size = CGSize.zero
        init(_ bit: PadButtons, _ group: Group, _ name: String) {
            self.bit = bit; self.group = group
            light = PadArt.layer("light." + name)
            glass = group == .dpad ? nil : PadArt.layer("rest." + name)
        }
        /// Distance from the button's edge (0 or less: on it).
        func distance(to p: CGPoint) -> CGFloat {
            let dx = max(0, abs(p.x - centre.x) - size.width / 2), dy = max(0, abs(p.y - centre.y) - size.height / 2)
            return (dx * dx + dy * dy).squareRoot()
        }
    }
    private final class Stick {
        let well = PadArt.layer("rest.well"), wellLight = PadArt.layer("light.well")
        let knob = PadArt.layer("rest.knob"), knobLight = PadArt.layer("light.knob")
        var home = CGPoint.zero                         // the middle of the picture
        var origin = CGPoint.zero                       // centre while held: where the finger came down
        var value: CGPoint?
    }
    private struct Finger { var group: Group; var bits: PadButtons }

    var margins = UIEdgeInsets.zero { didSet { if margins != oldValue { setNeedsLayout() } } }

    /// How large the player wants the controls (1: as designed), and whether a press can be felt.
    var sizing: CGFloat = 1 { didSet { if sizing != oldValue { setNeedsLayout() } } }
    var clicks = true

    private var keys: [Key] = []
    private let leftStick = Stick(), rightStick = Stick()
    private var fingers: [ObjectIdentifier: Finger] = [:]
    private var pressed: PadButtons = []
    private var dpadCentre = CGPoint.zero
    private let click = UIImpactFeedbackGenerator(style: .light)

    private let dpad = PadArt.layer("rest.dpad")
    private var dpadRadius: CGFloat = 69, stickRadius: CGFloat = 58
    /// How far a finger moves for full tilt, and how far the knob is drawn to move then.
    private var reach: CGFloat = 46, travel: CGFloat = 22

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        let names: [(PadButtons, Group, String)] = [
            (.up, .dpad, "up"), (.down, .dpad, "down"), (.left, .dpad, "left"), (.right, .dpad, "right"),
            (.triangle, .face, "triangle"), (.circle, .face, "circle"), (.cross, .face, "cross"), (.square, .face, "square"),
            (.l2, .left, "l2"), (.l1, .left, "l1"), (.r1, .right, "r1"), (.r2, .right, "r2"),
            (.l3, .middle, "l3"), (.select, .middle, "select"), (.start, .middle, "start"), (.r3, .middle, "r3"),
            (Self.home, .home, "home")]
        keys = names.map { Key($0.0, $0.1, $0.2) }
        layer.addSublayer(dpad)
        for key in keys { if let glass = key.glass { layer.addSublayer(glass) } }
        for key in keys { key.light.opacity = 0; layer.addSublayer(key.light) }
        for stick in [leftStick, rightStick] {
            stick.wellLight.opacity = 0
            stick.knobLight.opacity = 0
            for part in [stick.well, stick.wellLight, stick.knob, stick.knobLight] { layer.addSublayer(part) }
        }
        click.prepare()
    }
    required init?(coder: NSCoder) { fatalError("not used") }

    // MARK: Layout

    override func layoutSubviews() {
        super.layoutSubviews()
        let w = bounds.width, h = bounds.height
        guard w > 0, h > 0 else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }
        // Sizes and places are those of an iPhone 16 (852 x 393 and 393 x 852 points), times k.
        let wide = w > h
        let k: CGFloat, xl: CGFloat, crossY: CGFloat, stickY: CGFloat
        let dpadScale: CGFloat, stickScale: CGFloat, faceScale: CGFloat, spread: CGFloat
        if wide {
            // One column on each side of the picture, clear of the camera.
            k = min(max(h / 393, 0.8), 1.35)
            let column = (w - h * 4 / 3) / 2, low = h - 393 * k
            func y(_ v: CGFloat) -> CGFloat { low + v * k }
            xl = max(column - 64 * k, margins.left > 0 ? 100 * k : 86 * k)
            crossY = y(108); stickY = y(284)
            place(Self.home, w - xl, y(365), 38 / 52 * k)
            dpadScale = 112 / 138 * k * sizing; stickScale = 106 / 116 * k * sizing; faceScale = 46 / 54 * k * sizing; spread = 37 * k * sizing
            let shoulder = 30 / 38 * k, middle = 20 / 24 * k
            for (bit, x) in [(PadButtons.l2, -44), (.l1, 22)] as [(PadButtons, CGFloat)] { place(bit, xl + x * k, y(28), shoulder) }
            for (bit, x) in [(PadButtons.r1, -22), (.r2, 44)] as [(PadButtons, CGFloat)] { place(bit, w - xl + x * k, y(28), shoulder) }
            place(.select, xl - 16 * k, y(201), middle); place(.l3, xl + 38 * k, y(201), middle)
            place(.start, w - xl + 16 * k, y(201), middle); place(.r3, w - xl - 38 * k, y(201), middle)
        } else {
            // Everything below the picture (which ends 3/4 of the width under the top bar).
            let top = margins.top + 44 + w * 3 / 4, room = h - top
            k = min(max(min(w / 393, room / 454), 0.75), 1.6)
            let low = h - 852 * k - max(0, room - 454 * k) / 2
            func y(_ v: CGFloat) -> CGFloat { low + v * k }
            xl = 94 * k
            crossY = y(548); stickY = y(706)
            place(Self.home, w / 2, y(796), 46 / 52 * k)
            dpadScale = k * sizing; stickScale = k * sizing; faceScale = k * sizing; spread = 44 * k * sizing
            place(.l2, 56 * k, y(438), k); place(.l1, 138 * k, y(438), k)
            place(.r1, w - 138 * k, y(438), k); place(.r2, w - 56 * k, y(438), k)
            place(.l3, w / 2 - 128 * k, y(796), k); place(.select, w / 2 - 65 * k, y(796), k)
            place(.start, w / 2 + 65 * k, y(796), k); place(.r3, w / 2 + 128 * k, y(796), k)
        }
        let xr = w - xl
        dpadCentre = CGPoint(x: xl, y: crossY)
        dpadRadius = 69 * dpadScale
        put(dpad, dpadCentre, dpadScale)
        for (bit, dx, dy) in [(PadButtons.up, 0, -1), (.down, 0, 1), (.left, -1, 0), (.right, 1, 0)] as [(PadButtons, CGFloat, CGFloat)] {
            guard let key = keys.first(where: { $0.bit == bit }) else { continue }
            put(key.light, dpadCentre, dpadScale)
            key.centre = CGPoint(x: xl + dx * 44 * dpadScale, y: crossY + dy * 44 * dpadScale)
            key.size = CGSize(width: 46 * dpadScale, height: 46 * dpadScale)
        }
        place(.triangle, xr, crossY - spread, faceScale); place(.cross, xr, crossY + spread, faceScale)
        place(.square, xr - spread, crossY, faceScale); place(.circle, xr + spread, crossY, faceScale)
        stickRadius = 58 * stickScale
        travel = 22 * stickScale
        for (stick, x) in [(leftStick, xl), (rightStick, xr)] {
            stick.home = CGPoint(x: x, y: stickY)
            put(stick.well, stick.home, stickScale); put(stick.wellLight, stick.home, stickScale)
            put(stick.knob, stick.home, stickScale); put(stick.knobLight, stick.home, stickScale)
            drawKnob(stick)
        }
    }

    private func put(_ part: CALayer, _ centre: CGPoint, _ scale: CGFloat) {
        part.position = centre
        part.setAffineTransform(CGAffineTransform(scaleX: scale, y: scale))
    }
    private func place(_ bit: PadButtons, _ x: CGFloat, _ y: CGFloat, _ scale: CGFloat) {
        guard let key = keys.first(where: { $0.bit == bit }) else { return }
        key.centre = CGPoint(x: x, y: y)
        let picture = key.light.bounds.size
        key.size = CGSize(width: (picture.width - 2 * PadArt.margin) * scale, height: (picture.height - 2 * PadArt.margin) * scale)
        put(key.light, key.centre, scale)
        if let glass = key.glass { put(glass, key.centre, scale) }
    }

    /// Light comes on at once and fades when the finger lifts.
    private func shine(_ part: CALayer, _ on: Bool) {
        CATransaction.begin()
        if on { CATransaction.setDisableActions(true) } else { CATransaction.setAnimationDuration(0.18) }
        part.opacity = on ? 1 : 0
        CATransaction.commit()
    }
    private func drawKnob(_ stick: Stick) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        let v = stick.value ?? .zero
        let p = CGPoint(x: stick.home.x + v.x * travel, y: stick.home.y - v.y * travel)
        stick.knob.position = p
        stick.knobLight.position = p
        CATransaction.commit()
    }

    // MARK: Touches

    private func distance(_ a: CGPoint, _ b: CGPoint) -> CGFloat { hypot(a.x - b.x, a.y - b.y) }

    /// Which control a new finger belongs to. The areas are larger than the pictures.
    private func group(at p: CGPoint) -> Group? {
        var best: Group?, bestDistance: CGFloat = .greatestFiniteMagnitude
        for key in keys {
            let limit: CGFloat = key.group == .home ? 4 : key.group == .middle ? 9 : 18
            let d = key.distance(to: p)
            if d <= limit, d < bestDistance { best = key.group; bestDistance = d }
        }
        if best == nil, distance(p, dpadCentre) < dpadRadius + 6 { best = .dpad }
        let left = max(0, distance(p, leftStick.home) - stickRadius), right = max(0, distance(p, rightStick.home) - stickRadius)
        if left <= 26, left < bestDistance { best = .leftStick; bestDistance = left }
        if right <= 26, right < bestDistance { best = .rightStick }
        return best
    }

    /// Buttons a finger of this group presses at `p`.
    private func bits(of group: Group, at p: CGPoint, before: PadButtons) -> PadButtons {
        if group == .dpad {
            // Eight directions, by angle; a small dead spot in the middle.
            let dx = p.x - dpadCentre.x, dy = p.y - dpadCentre.y
            let r = hypot(dx, dy)
            if r < 9 { return before }
            var b: PadButtons = []
            if dx > r * 0.42 { b.insert(.right) } else if dx < -r * 0.42 { b.insert(.left) }
            if dy > r * 0.42 { b.insert(.down) } else if dy < -r * 0.42 { b.insert(.up) }
            return b
        }
        // The nearest button of the group; between two face buttons, both.
        let near = keys.filter { $0.group == group }.sorted { $0.distance(to: p) < $1.distance(to: p) }
        guard let first = near.first else { return [] }
        if group == .home, first.distance(to: p) > 12 { return [] }    // slid off: not meant
        if first.distance(to: p) > 60 { return [] }                  // slid well away: let go
        var b = first.bit
        if group == .face, near.count > 1, near[1].distance(to: p) < 5 { b.insert(near[1].bit) }
        return b
    }

    private func moveStick(_ stick: Stick, to p: CGPoint) {
        var dx = p.x - stick.origin.x, dy = p.y - stick.origin.y
        let len = hypot(dx, dy)
        if len > reach {
            // Past the edge the centre follows, so turning back answers at once.
            let over = (len - reach) / len
            stick.origin.x += dx * over; stick.origin.y += dy * over
            dx = p.x - stick.origin.x; dy = p.y - stick.origin.y
        }
        let first = stick.value == nil
        stick.value = CGPoint(x: dx / reach, y: -dy / reach)
        drawKnob(stick)
        if first { shine(stick.wellLight, true); shine(stick.knobLight, true) }
    }
    private func releaseStick(_ stick: Stick) {
        guard stick.value != nil else { return }
        stick.value = nil
        drawKnob(stick)
        shine(stick.wellLight, false); shine(stick.knobLight, false)
    }

    /// Only the controls take touches; the rest of the screen stays free for the game screen.
    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool { group(at: point) != nil }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches {
            let p = t.location(in: self)
            guard let g = group(at: p) else { continue }
            var finger = Finger(group: g, bits: [])
            switch g {
            case .leftStick: leftStick.origin = p; moveStick(leftStick, to: p)
            case .rightStick: rightStick.origin = p; moveStick(rightStick, to: p)
            default: finger.bits = bits(of: g, at: p, before: [])
            }
            fingers[ObjectIdentifier(t)] = finger
        }
        update()
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        for t in touches {
            guard var finger = fingers[ObjectIdentifier(t)] else { continue }
            let p = t.location(in: self)
            switch finger.group {
            case .leftStick: moveStick(leftStick, to: p)
            case .rightStick: moveStick(rightStick, to: p)
            default: finger.bits = bits(of: finger.group, at: p, before: finger.bits)
            }
            fingers[ObjectIdentifier(t)] = finger
        }
        update()
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        // The home button works when the finger lifts while still on it.
        let goHome = touches.contains { fingers[ObjectIdentifier($0)]?.bits.contains(Self.home) == true }
        lift(touches)
        if goHome { onHome?() }
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { lift(touches) }

    private func lift(_ touches: Set<UITouch>) {
        for t in touches {
            guard let finger = fingers.removeValue(forKey: ObjectIdentifier(t)) else { continue }
            if finger.group == .leftStick { releaseStick(leftStick) }
            if finger.group == .rightStick { releaseStick(rightStick) }
        }
        update()
    }

    func releaseAll() {
        fingers.removeAll()
        releaseStick(leftStick)
        releaseStick(rightStick)
        update()
    }

    /// Tells the game first, then updates the pictures.
    private func update() {
        var now: PadButtons = []
        for finger in fingers.values { now.formUnion(finger.bits) }
        onSticks?(leftStick.value, rightStick.value)
        guard now != pressed else { return }
        onButtons?(now.subtracting(Self.home))
        if !now.subtracting(pressed).isEmpty { if clicks { click.impactOccurred(); click.prepare() } }
        for key in keys where now.contains(key.bit) != pressed.contains(key.bit) {
            shine(key.light, now.contains(key.bit))
        }
        pressed = now
    }
}
