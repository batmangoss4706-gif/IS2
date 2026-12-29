import CoreHaptics
import Foundation
import GameController

/// The motors of the console's controller. A controller that has some of its own does the shaking; for one
/// without (a Backbone, or none at all) the iPhone does it, which a thumb feels just as well.
final class Rumble {
    static let shared = Rumble()

    /// Everything here happens in this one place: the emulator's thread only leaves a note.
    private let queue = DispatchQueue(label: "ps2.rumble", qos: .userInteractive)
    private var motors: [Motor?] = [nil, nil]
    private var controllers: [GCController?] = [nil, nil]
    private var strength: Float = 1

    /// 0: off, up to 1.
    func set(strength: Double) { queue.async { self.strength = Float(strength); if strength <= 0 { self.motors.forEach { $0?.set(big: 0, small: false) } } } }

    /// Whose controller it is now; nil: nobody's, or the touch controls.
    func use(_ controller: GCController?, port: Int) {
        queue.async {
            guard self.controllers[port] !== controller else { return }
            self.controllers[port] = controller
            self.motors[port]?.set(big: 0, small: false)
            self.motors[port] = nil
        }
    }

    /// What the game wants. (`big`: 0-255.)
    func set(port: Int, big: Int, small: Bool) {
        queue.async {
            guard self.strength > 0 || big == 0 && !small else { return }
            if self.motors[port] == nil {
                guard big > 0 || small else { return }
                self.motors[port] = Motor(self.controllers[port], phone: port == 0, queue: self.queue)
            }
            self.motors[port]?.set(big: Float(big) / 255 * self.strength, small: small, strength: self.strength)
        }
    }

    /// One short knock, to show how strong it is.
    func knock() {
        set(port: 0, big: 200, small: true)
        queue.asyncAfter(deadline: .now() + 0.22) { self.motors[0]?.set(big: 0, small: false) }
    }

    private final class Motor {
        private var engine: CHHapticEngine?
        private var player: CHHapticAdvancedPatternPlayer?
        private var running = false

        init(_ controller: GCController?, phone: Bool, queue: DispatchQueue) {
            if let own = controller?.haptics?.createEngine(withLocality: .default) { engine = own }
            else if phone, CHHapticEngine.capabilitiesForHardware().supportsHaptics { engine = try? CHHapticEngine() }
            engine?.playsHapticsOnly = true                   // the game's sound isn't touched
            engine?.isAutoShutdownEnabled = true
            // After either of these the player is gone; the next shake makes a new one.
            engine?.stoppedHandler = { [weak self] _ in queue.async { self?.gone() } }
            engine?.resetHandler = { [weak self] in queue.async { self?.gone() } }
        }

        /// (Should a shake have begun just then, it ends here: nobody could stop it any more.)
        private func gone() {
            player = nil
            if running { running = false; engine?.stop() }
        }

        func set(big: Float, small: Bool, strength: Float = 1) {
            let force = min(1, max(big, small ? 0.45 * strength : 0))
            guard force > 0.02 else {
                if running { try? player?.stop(atTime: CHHapticTimeImmediate); running = false }
                return
            }
            guard let engine else { return }
            do {
                if player == nil {
                    // One long shake that starts over at its end; how strong and how sharp it is changes meanwhile.
                    let shake = CHHapticEvent(eventType: .hapticContinuous, parameters: [
                        CHHapticEventParameter(parameterID: .hapticIntensity, value: 1),
                        CHHapticEventParameter(parameterID: .hapticSharpness, value: 0.25),
                    ], relativeTime: 0, duration: 20)
                    let made = try engine.makeAdvancedPlayer(with: CHHapticPattern(events: [shake], parameters: []))
                    made.loopEnabled = true
                    player = made
                }
                if !running {
                    try engine.start()
                    try player?.start(atTime: CHHapticTimeImmediate)
                    running = true
                }
                try player?.sendParameters([
                    CHHapticDynamicParameter(parameterID: .hapticIntensityControl, value: force, relativeTime: 0),
                    CHHapticDynamicParameter(parameterID: .hapticSharpnessControl, value: small ? 0.45 : 0, relativeTime: 0),
                ], atTime: CHHapticTimeImmediate)
            } catch { player = nil; running = false }
        }
    }
}
