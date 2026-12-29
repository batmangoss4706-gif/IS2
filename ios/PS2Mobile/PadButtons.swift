import GameController

/// DualShock 2 button bits. Must match ps2::PadButton in core/include/ps2core/system.h.
struct PadButtons: OptionSet {
    let rawValue: UInt32
    init(rawValue: UInt32) { self.rawValue = rawValue }
    static let select   = PadButtons(rawValue: 1 << 0)
    static let l3       = PadButtons(rawValue: 1 << 1)
    static let r3       = PadButtons(rawValue: 1 << 2)
    static let start    = PadButtons(rawValue: 1 << 3)
    static let up       = PadButtons(rawValue: 1 << 4)
    static let right    = PadButtons(rawValue: 1 << 5)
    static let down     = PadButtons(rawValue: 1 << 6)
    static let left     = PadButtons(rawValue: 1 << 7)
    static let l2       = PadButtons(rawValue: 1 << 8)
    static let r2       = PadButtons(rawValue: 1 << 9)
    static let l1       = PadButtons(rawValue: 1 << 10)
    static let r1       = PadButtons(rawValue: 1 << 11)
    static let triangle = PadButtons(rawValue: 1 << 12)
    static let circle   = PadButtons(rawValue: 1 << 13)
    static let cross    = PadButtons(rawValue: 1 << 14)
    static let square   = PadButtons(rawValue: 1 << 15)

    /// Maps a connected controller (DualShock 4, DualSense, Xbox, Backbone...) onto PS2 buttons.
    init(gamepad p: GCExtendedGamepad) {
        var b: PadButtons = []
        // The sticks go to the game as sticks only. (Pressing the D-pad along with the left one
        // made Midnight Club 3 change the song at every turn of the wheel.)
        if p.dpad.up.isPressed { b.insert(.up) }
        if p.dpad.down.isPressed { b.insert(.down) }
        if p.dpad.left.isPressed { b.insert(.left) }
        if p.dpad.right.isPressed { b.insert(.right) }
        if p.buttonA.isPressed { b.insert(.cross) }
        if p.buttonB.isPressed { b.insert(.circle) }
        if p.buttonX.isPressed { b.insert(.square) }
        if p.buttonY.isPressed { b.insert(.triangle) }
        if p.leftShoulder.isPressed { b.insert(.l1) }
        if p.rightShoulder.isPressed { b.insert(.r1) }
        if p.leftTrigger.isPressed { b.insert(.l2) }
        if p.rightTrigger.isPressed { b.insert(.r2) }
        if p.buttonMenu.isPressed { b.insert(.start) }
        if p.buttonOptions?.isPressed == true { b.insert(.select) }
        if p.leftThumbstickButton?.isPressed == true { b.insert(.l3) }
        if p.rightThumbstickButton?.isPressed == true { b.insert(.r3) }
        self = b
    }

    /// How hard each of them is pressed, by its bit: 1-255, or 0 when it isn't. (Triggers tell; most other
    /// buttons only know all or nothing.)
    static func pressures(of p: GCExtendedGamepad) -> [UInt8] {
        var all = [UInt8](repeating: 0, count: 16)
        func note(_ bit: Int, _ button: GCControllerButtonInput?) {
            guard let button, button.isPressed else { return }
            all[bit] = UInt8(max(1, min(255, button.value * 255)))
        }
        note(4, p.dpad.up); note(5, p.dpad.right); note(6, p.dpad.down); note(7, p.dpad.left)
        note(8, p.leftTrigger); note(9, p.rightTrigger); note(10, p.leftShoulder); note(11, p.rightShoulder)
        note(12, p.buttonY); note(13, p.buttonB); note(14, p.buttonA); note(15, p.buttonX)
        return all
    }
}
