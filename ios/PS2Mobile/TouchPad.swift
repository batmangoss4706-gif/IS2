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
        return v
    }
    func updateUIView(_ view: TouchPadView, context: Context) {
        view.margins = UIEdgeInsets(top: insets.top, left: insets.leading, bottom: insets.bottom, right: insets.trailing)
    }
    static func dismantleUIView(_ view: TouchPadView, coordinator: ()) { view.releaseAll() }
}

final class TouchPadView: UIView {
    var onButtons: ((PadButtons) -> Void)?
    /// Left and right stick, -1...1 with y up; nil while not touched.
    var onSticks: ((CGPoint?, CGPoint?) -> Void)?

    private enum Group: Int { case dpad, face, left, right, middle, leftStick, rightStick }

    /// One button: its picture, where it is, and how far from its centre a finger still counts.
    private final class Key {
        let bit: PadButtons
        let group: Group
        let view = UIView()
        var centre = CGPoint.zero
        var size = CGSize.zero
        init(_ bit: PadButtons, _ group: Group) { self.bit = bit; self.group = group }
        /// Distance from the button's edge (0 or less: on it).
        func distance(to p: CGPoint) -> CGFloat {
            let dx = max(0, abs(p.x - centre.x) - size.width / 2), dy = max(0, abs(p.y - centre.y) - size.height / 2)
            return (dx * dx + dy * dy).squareRoot()
        }
    }
    private final class Stick {
        let ring = UIView(), knob = UIView()
        var home = CGPoint.zero                         // where the ring rests
        var origin = CGPoint.zero                       // centre while held: where the finger came down
        var value: CGPoint?
    }
    private struct Finger { var group: Group; var bits: PadButtons }

    var margins = UIEdgeInsets.zero { didSet { if margins != oldValue { setNeedsLayout() } } }

    private var keys: [Key] = []
    private let leftStick = Stick(), rightStick = Stick()
    private var fingers: [ObjectIdentifier: Finger] = [:]
    private var pressed: PadButtons = []
    private var dpadCentre = CGPoint.zero
    private let click = UIImpactFeedbackGenerator(style: .light)

    private let ringRadius: CGFloat = 56, reach: CGFloat = 46
    private let restAlpha: CGFloat = 0.18, pressedAlpha: CGFloat = 0.55

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        addKey(.up, .dpad, symbol: "arrowtriangle.up.fill")
        addKey(.down, .dpad, symbol: "arrowtriangle.down.fill")
        addKey(.left, .dpad, symbol: "arrowtriangle.left.fill")
        addKey(.right, .dpad, symbol: "arrowtriangle.right.fill")
        addKey(.triangle, .face, symbol: "triangle")
        addKey(.circle, .face, symbol: "circle")
        addKey(.cross, .face, symbol: "xmark")
        addKey(.square, .face, symbol: "square")
        addKey(.l2, .left, text: "L2")
        addKey(.l1, .left, text: "L1")
        addKey(.r1, .right, text: "R1")
        addKey(.r2, .right, text: "R2")
        addKey(.l3, .middle, text: "L3")
        addKey(.select, .middle, text: "SELECT")
        addKey(.start, .middle, text: "START")
        addKey(.r3, .middle, text: "R3")
        for (stick, name) in [(leftStick, "L"), (rightStick, "R")] {
            stick.ring.frame = CGRect(x: 0, y: 0, width: ringRadius * 2, height: ringRadius * 2)
            stick.ring.layer.cornerRadius = ringRadius
            stick.ring.layer.borderWidth = 2
            stick.ring.layer.borderColor = UIColor.white.withAlphaComponent(0.30).cgColor
            stick.ring.backgroundColor = UIColor.white.withAlphaComponent(0.08)
            stick.knob.frame = CGRect(x: 0, y: 0, width: 56, height: 56)
            stick.knob.layer.cornerRadius = 28
            stick.knob.backgroundColor = UIColor.white.withAlphaComponent(0.30)
            let label = UILabel(frame: stick.knob.bounds)
            label.text = name
            label.textAlignment = .center
            label.font = .systemFont(ofSize: 15, weight: .bold)
            label.textColor = UIColor.white.withAlphaComponent(0.7)
            stick.knob.addSubview(label)
            addSubview(stick.ring)
            addSubview(stick.knob)
        }
        click.prepare()
    }
    required init?(coder: NSCoder) { fatalError("not used") }

    private func addKey(_ bit: PadButtons, _ group: Group, symbol: String? = nil, text: String? = nil) {
        let key = Key(bit, group)
        key.view.backgroundColor = UIColor.white.withAlphaComponent(restAlpha)
        let sign: UIView
        if let symbol {
            let config = UIImage.SymbolConfiguration(pointSize: group == .dpad ? 16 : 21, weight: .bold)
            let image = UIImageView(image: UIImage(systemName: symbol, withConfiguration: config))
            image.tintColor = UIColor.white.withAlphaComponent(0.85)
            image.contentMode = .center
            sign = image
        } else {
            let label = UILabel()
            label.text = text
            label.textAlignment = .center
            label.font = .systemFont(ofSize: group == .middle ? 11 : 16, weight: .bold)
            label.textColor = UIColor.white.withAlphaComponent(0.85)
            sign = label
        }
        sign.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        key.view.addSubview(sign)
        addSubview(key.view)
        keys.append(key)
    }

    // MARK: Layout

    override func layoutSubviews() {
        super.layoutSubviews()
        let w = bounds.width, h = bounds.height
        guard w > 0, h > 0 else { return }
        let inset = margins
        let wide = w > h
        // The two columns the thumbs live in.
        let xl = wide ? inset.left + 82 : 100, xr = wide ? w - inset.right - 82 : w - 100
        let shoulderY: CGFloat, crossY: CGFloat, stickY: CGFloat, middleY: CGFloat
        if wide {
            shoulderY = max(30, inset.top + 26)
            stickY = h - inset.bottom - ringRadius - 6
            crossY = (shoulderY + 22 + stickY - ringRadius) / 2
            middleY = h - inset.bottom - 16
        } else {
            middleY = h - inset.bottom - 26
            stickY = middleY - 36 - ringRadius
            crossY = stickY - ringRadius - 88
            shoulderY = crossY - 108
        }
        dpadCentre = CGPoint(x: xl, y: crossY)
        let face = CGPoint(x: xr, y: crossY)
        let arm: CGFloat = 42, spread: CGFloat = 46
        for key in keys {
            switch key.bit {
            case .up: place(key, xl, crossY - arm, 46, 46)
            case .down: place(key, xl, crossY + arm, 46, 46)
            case .left: place(key, xl - arm, crossY, 46, 46)
            case .right: place(key, xl + arm, crossY, 46, 46)
            case .triangle: place(key, face.x, face.y - spread, 56, 56)
            case .cross: place(key, face.x, face.y + spread, 56, 56)
            case .square: place(key, face.x - spread, face.y, 56, 56)
            case .circle: place(key, face.x + spread, face.y, 56, 56)
            case .l2: place(key, xl - 40, shoulderY, 74, 44)
            case .l1: place(key, xl + 40, shoulderY, 74, 44)
            case .r1: place(key, xr - 40, shoulderY, 74, 44)
            case .r2: place(key, xr + 40, shoulderY, 74, 44)
            case .l3: place(key, w / 2 - 116, middleY, 44, 28)
            case .select: place(key, w / 2 - 46, middleY, 72, 28)
            case .start: place(key, w / 2 + 46, middleY, 72, 28)
            case .r3: place(key, w / 2 + 116, middleY, 44, 28)
            default: break
            }
        }
        leftStick.home = CGPoint(x: xl, y: stickY)
        rightStick.home = CGPoint(x: xr, y: stickY)
        for stick in [leftStick, rightStick] where stick.value == nil {
            stick.ring.center = stick.home
            stick.knob.center = stick.home
        }
    }

    private func place(_ key: Key, _ x: CGFloat, _ y: CGFloat, _ width: CGFloat, _ height: CGFloat) {
        key.centre = CGPoint(x: x, y: y)
        key.size = CGSize(width: width, height: height)
        key.view.frame = CGRect(x: x - width / 2, y: y - height / 2, width: width, height: height)
        key.view.layer.cornerRadius = key.group == .dpad ? 12 : min(width, height) / 2
        key.view.subviews.first?.frame = key.view.bounds
    }

    // MARK: Touches

    private func distance(_ a: CGPoint, _ b: CGPoint) -> CGFloat { hypot(a.x - b.x, a.y - b.y) }

    /// Which control a new finger belongs to. The areas are larger than the pictures.
    private func group(at p: CGPoint) -> Group? {
        var best: Group?, bestDistance: CGFloat = .greatestFiniteMagnitude
        for key in keys {
            let limit: CGFloat = key.group == .middle ? 9 : 18
            let d = key.distance(to: p)
            if d <= limit, d < bestDistance { best = key.group; bestDistance = d }
        }
        if best == nil, distance(p, dpadCentre) < 70 { best = .dpad }
        let left = max(0, distance(p, leftStick.home) - ringRadius), right = max(0, distance(p, rightStick.home) - ringRadius)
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
        if first.distance(to: p) > 60 { return [] }                  // slid well away: let go
        var b = first.bit
        if group == .face, near.count > 1, near[1].distance(to: p) < 5 { b.insert(near[1].bit) }
        return b
    }

    private func moveStick(_ stick: Stick, to p: CGPoint) {
        var dx = p.x - stick.origin.x, dy = p.y - stick.origin.y
        let len = hypot(dx, dy)
        if len > reach {
            // Past the edge the ring follows, so turning back answers at once.
            let over = (len - reach) / len
            stick.origin.x += dx * over; stick.origin.y += dy * over
            dx = p.x - stick.origin.x; dy = p.y - stick.origin.y
        }
        stick.value = CGPoint(x: dx / reach, y: -dy / reach)
        stick.ring.center = stick.origin
        stick.knob.center = CGPoint(x: stick.origin.x + dx, y: stick.origin.y + dy)
        stick.knob.backgroundColor = UIColor.white.withAlphaComponent(0.55)
    }
    private func releaseStick(_ stick: Stick) {
        stick.value = nil
        stick.ring.center = stick.home
        stick.knob.center = stick.home
        stick.knob.backgroundColor = UIColor.white.withAlphaComponent(0.30)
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
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { lift(touches) }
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
        onButtons?(now)
        if !now.subtracting(pressed).isEmpty { click.impactOccurred(); click.prepare() }
        for key in keys where now.contains(key.bit) != pressed.contains(key.bit) {
            key.view.backgroundColor = UIColor.white.withAlphaComponent(now.contains(key.bit) ? pressedAlpha : restAlpha)
        }
        pressed = now
    }
}
