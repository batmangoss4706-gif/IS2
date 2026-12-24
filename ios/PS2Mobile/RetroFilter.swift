import SwiftUI
import UIKit

/// The retro looks of the picture. The numbers are the shader's (DisplayShader.h).
enum RetroLook: Int, CaseIterable, Identifiable {
    case off = 0, television = 1, crt = 7, arcade = 2, tape = 3, sixteenBit = 4, pocket = 5, blackAndWhite = 6

    static let key = "retroLook", amountKey = "retroAmount"
    var id: Int { rawValue }

    var name: String {
        switch self {
        case .off: return "Off"
        case .television: return "Old TV"
        case .crt: return "CRT TV"
        case .arcade: return "Arcade"
        case .tape: return "Video tape"
        case .sixteenBit: return "16-bit"
        case .pocket: return "Pocket"
        case .blackAndWhite: return "Black and white"
        }
    }

    var about: String {
        switch self {
        case .off: return "The game's own picture."
        case .television: return "Curved glass, soft lines and a warm glow, like the TV games were first played on."
        case .crt: return "A color tube up close: bold scan lines, red, green and blue stripes, deep curved glass and glow."
        case .arcade: return "Sharp dark lines and strong colors, almost flat."
        case .tape: return "Smeared colors, a little noise and an unsteady bottom edge."
        case .sixteenBit: return "Big pixels and few colors, mixed with dots."
        case .pocket: return "Four shades of green on a small screen. Small text gets hard to read."
        case .blackAndWhite: return "An early TV: no color, soft, with faint noise."
        }
    }

    /// Example pictures: one strip, a tile for each look in the order of the numbers.
    private static let tiles: [UIImage] = {
        guard let url = Bundle.main.url(forResource: "RetroLooks", withExtension: "jpg"),
              let strip = UIImage(contentsOfFile: url.path)?.cgImage else { return [] }
        let width = strip.width / allCases.count
        return (0..<allCases.count).compactMap { number in
            strip.cropping(to: CGRect(x: number * width, y: 0, width: width, height: strip.height)).map { UIImage(cgImage: $0) }
        }
    }()
    var example: UIImage? { Self.tiles.indices.contains(rawValue) ? Self.tiles[rawValue] : nil }
}

/// Settings: choose a look from examples, and how strong it is.
struct RetroSection: View {
    @AppStorage(RetroLook.key) private var chosen = 0
    @AppStorage(RetroLook.amountKey) private var amount = 1.0

    private var look: RetroLook { RetroLook(rawValue: chosen) ?? .off }

    var body: some View {
        Section {
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: 12) {
                    ForEach(RetroLook.allCases) { tile($0) }
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 4)
            }
            .listRowInsets(EdgeInsets(top: 8, leading: 0, bottom: 8, trailing: 0))
            if look != .off {
                Picker("Strength", selection: $amount) {
                    Text("Light").tag(0.4)
                    Text("Medium").tag(0.7)
                    Text("Full").tag(1.0)
                }
                .pickerStyle(.segmented)
            }
        } header: { Text("Retro filter") } footer: { Text(look.about) }
    }

    private func tile(_ item: RetroLook) -> some View {
        let on = item == look
        return Button { chosen = item.rawValue } label: {
            VStack(spacing: 6) {
                Group {
                    if let picture = item.example { Image(uiImage: picture).resizable().aspectRatio(contentMode: .fill) } else { Color.black }
                }
                .frame(width: 120, height: 90)
                .clipShape(RoundedRectangle(cornerRadius: 8))
                .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(on ? Color(red: 0.62, green: 0.38, blue: 1) : .white.opacity(0.12), lineWidth: on ? 3 : 1) }
                Text(item.name).font(.footnote.weight(on ? .semibold : .regular)).foregroundStyle(on ? .primary : .secondary)
            }
        }
        .buttonStyle(.plain)
        .accessibilityLabel(item.name)
        .accessibilityHint(item.about)
        .accessibilityAddTraits(on ? .isSelected : [])
    }
}
