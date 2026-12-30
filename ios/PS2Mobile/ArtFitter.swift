import SwiftUI
import UIKit

/// Lines a picture up with what it is printed on: the disc's edge and hole, or the box's paper and its folds.
/// It starts with what the app found by itself.
struct ArtFitter: View {
    @ObservedObject var model: EmulatorModel
    let fitting: EmulatorModel.Fitting
    let size: CGSize
    let insets: EdgeInsets
    @State private var placement: ArtPlacement
    @State private var kind: ArtKind
    @State private var working = false
    // While fingers are on it: how it was, what they have done by now, and how much of that was before `was`.
    private struct Touch { var moved = CGSize.zero, grown: CGFloat = 1, turned: CGFloat = 0 }
    @State private var was: ArtPlacement?
    @State private var touch = Touch()
    @State private var before = Touch()

    init(model: EmulatorModel, fitting: EmulatorModel.Fitting, size: CGSize, insets: EdgeInsets) {
        self.model = model; self.fitting = fitting; self.size = size; self.insets = insets
        _placement = State(initialValue: fitting.draft.placement)
        _kind = State(initialValue: fitting.draft.kind)
    }

    private var picture: UIImage { fitting.draft.picture }
    private var wide: Bool { size.width > size.height }

    /// The print on the screen.
    private var sheet: CGRect {
        let top = insets.top + 66, bottom = insets.bottom + (wide ? (kind == .sleeve ? 112 : 66) : 150)
        let side = max(insets.leading, insets.trailing) + (wide ? 60 : 22)
        let w = min(size.width - side * 2, (size.height - top - bottom) / kind.shape), h = w * kind.shape
        return CGRect(x: (size.width - w) / 2, y: top + (size.height - top - bottom - h) / 2, width: w, height: h)
    }

    var body: some View {
        let f = sheet
        ZStack(alignment: .topLeading) {
            Color(white: 0.07)
            image(f)
            shade(f)
            lines(f)
            Color.clear.contentShape(Rectangle()).gesture(fingers(f))
                .accessibilityElement()
                .accessibilityLabel("The picture and the lines it has to fit")
                .accessibilityAdjustableAction { placement = placement.scaled(by: $0 == .increment ? 1.02 : 1 / 1.02) }
            if kind == .sleeve { folds(f) }
            buttons
        }
        .frame(width: size.width, height: size.height)
        .clipped()
        .coordinateSpace(name: "fitter")
        .foregroundStyle(.white)
        .environment(\.colorScheme, .dark)
        .onReceive(MenuPad.shared.closeUp) { pressed($0) }
    }

    // MARK: What is shown

    private func image(_ f: CGRect) -> some View {
        let w = placement.width * f.width
        return Image(uiImage: picture).resizable()
            .frame(width: w, height: w * placement.high * picture.size.height / max(picture.size.width, 1))
            .rotationEffect(.degrees(Double(placement.angle)))
            .position(x: f.midX + placement.x * f.width, y: f.midY + placement.y * f.width)
            .accessibilityHidden(true)
    }

    private func outline(_ f: CGRect) -> Path {
        kind == .disc ? Path(ellipseIn: f) : Path(f)
    }
    private func ring(_ f: CGRect, _ part: CGFloat) -> CGRect { f.insetBy(dx: f.width * (1 - part) / 2, dy: f.width * (1 - part) / 2) }

    /// Dark where nothing is printed.
    private func shade(_ f: CGRect) -> some View {
        var path = Path(CGRect(origin: .zero, size: size))
        path.addPath(outline(f))
        return ZStack {
            path.fill(Color.black.opacity(0.62), style: FillStyle(eoFill: true))
            if kind == .disc {
                if placement.hub {
                    Path(ellipseIn: ring(f, ShelfInfo.discHub)).fill(Color(white: 0.70))
                    Path(ellipseIn: ring(f, 0.279)).fill(Color(white: 0.30))
                }
                Path(ellipseIn: ring(f, ShelfInfo.discHole)).fill(Color.black.opacity(0.75))
            }
        }
        .allowsHitTesting(false)
    }

    private func lines(_ f: CGRect) -> some View {
        var more = Path()
        if kind == .disc {
            more.addEllipse(in: ring(f, ShelfInfo.discHole))
            // A cross through the hole: the middle is easier to see with it.
            for d in [f.width * 0.09, -f.width * 0.09] {
                more.move(to: CGPoint(x: f.midX, y: f.midY)); more.addLine(to: CGPoint(x: f.midX + d, y: f.midY))
                more.move(to: CGPoint(x: f.midX, y: f.midY)); more.addLine(to: CGPoint(x: f.midX, y: f.midY + d))
            }
        } else if kind == .sleeve {
            for part in [placement.from, placement.to] {
                more.move(to: CGPoint(x: f.minX + part * f.width, y: f.minY)); more.addLine(to: CGPoint(x: f.minX + part * f.width, y: f.maxY))
            }
        }
        return ZStack {
            outline(f).stroke(Color.black.opacity(0.5), lineWidth: 4)
            more.stroke(Color.black.opacity(0.5), lineWidth: 3)
            outline(f).stroke(ThemeStore.paleGlow, lineWidth: 1.6)
            more.stroke(ThemeStore.paleGlow, lineWidth: 1.2)
        }
        .shadow(color: ThemeStore.glow, radius: 5)
        .allowsHitTesting(false)
    }

    /// Under the paper: the names of its parts, and a handle for each fold.
    private func folds(_ f: CGRect) -> some View {
        ZStack(alignment: .topLeading) {
            name(f, "Back", placement.from / 2)
            name(f, "Front", (placement.to + 1) / 2)
            handle(f, "Fold between back and spine", placement.from, apart: -13) { placement.from = min(max($0, 0.38), placement.to - 0.03) }
            handle(f, "Fold between spine and front", placement.to, apart: 13) { placement.to = max(min($0, 0.62), placement.from + 0.03) }
        }
    }

    private func name(_ f: CGRect, _ text: String, _ at: CGFloat) -> some View {
        Text(text).font(.system(size: 13, weight: .semibold)).foregroundStyle(.white.opacity(0.75))
            .position(x: f.minX + at * f.width, y: f.maxY + 26)
            .allowsHitTesting(false)
    }

    private func handle(_ f: CGRect, _ label: String, _ at: CGFloat, apart: CGFloat, _ set: @escaping (CGFloat) -> Void) -> some View {
        Circle().fill(ThemeStore.paleGlow).frame(width: 18, height: 18)
            .overlay { Circle().stroke(Color.black.opacity(0.5), lineWidth: 1) }
            .shadow(color: ThemeStore.glow, radius: 6)
            .frame(width: 30, height: 48).contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 1, coordinateSpace: .named("fitter"))
                .onChanged { set((($0.location.x - apart) - f.minX) / f.width) })
            .accessibilityElement()
            .accessibilityLabel(label)
            .accessibilityAdjustableAction { set(at + ($0 == .increment ? 0.002 : -0.002)) }
            .position(x: f.minX + at * f.width + apart, y: f.maxY + 26)
    }

    // MARK: Buttons

    private var title: String {
        switch kind {
        case .disc: return "Line up the disc"
        case .front: return "Line up the cover"
        case .sleeve: return "Line up the sleeve"
        }
    }
    private var advice: String {
        switch kind {
        case .disc: return "Drag, pinch and turn the picture until the disc's edge and hole are on the lines."
        case .front: return "Drag and pinch the picture. What is inside the lines is on the front. If it shows the back and the spine too, tap Whole wrap."
        case .sleeve: return "Fill the frame with the paper. Slide the two dots onto the folds beside the spine."
        }
    }

    private var buttons: some View {
        VStack(spacing: 0) {
            HStack {
                Button { cancel() } label: { Text("Cancel").frame(minWidth: 70, minHeight: 44, alignment: .leading).contentShape(Rectangle()) }
                Text(title).font(.system(size: 17, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.7).frame(maxWidth: .infinity)
                Button { use() } label: {
                    Text("Use").fontWeight(.bold).opacity(working ? 0 : 1).overlay { if working { ProgressView() } }
                        .frame(minWidth: 70, minHeight: 44, alignment: .trailing).contentShape(Rectangle())
                }
                .disabled(working)
            }
            .font(.system(size: 17))
            .padding(.top, insets.top + 8)
            Spacer(minLength: 0)
            if !wide {
                Text(advice).font(.system(size: 13)).foregroundStyle(.white.opacity(0.7)).multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.bottom, 14)
            }
            HStack(spacing: 10) {
                small("Automatic", "wand.and.stars") { automatic() }
                small("Turn", "rotate.right") { placement = placement.turned(by: 90) }
                if kind == .disc { small(placement.hub ? "Printed middle" : "Clear middle", "circle.circle") { placement.hub.toggle() } }
                else { small(kind == .sleeve ? "Front only" : "Whole wrap", kind == .sleeve ? "rectangle.portrait" : "rectangle.split.2x1") { other() } }
            }
            .disabled(working)
            .padding(.bottom, insets.bottom + (wide ? 8 : 18))
        }
        .buttonStyle(.plain)
        .padding(.leading, max(insets.leading, 18))
        .padding(.trailing, max(insets.trailing, 18))
    }

    private func small(_ title: String, _ symbol: String, _ act: @escaping () -> Void) -> some View {
        Button(action: act) {
            Label(title, systemImage: symbol)
                .font(.system(size: 14, weight: .semibold)).lineLimit(1).minimumScaleFactor(0.7)
                .padding(.horizontal, 8)
                .frame(maxWidth: 190).frame(height: 44)
                .contentShape(Capsule())
                .modifier(Glass(shape: Capsule()))
        }
    }

    private func cancel() { MenuSounds.play(.put); model.fitting = nil }

    /// A box's picture is only its front, or goes all the way round: for when the app has taken it for the wrong one.
    private func other() {
        guard !working, kind != .disc else { return }
        kind = kind == .sleeve ? .front : .sleeve
        automatic()
    }

    private func automatic() {
        guard !working else { return }
        working = true
        let picture = self.picture, kind = self.kind
        Task {
            let found = await Task.detached(priority: .userInitiated) { ArtPlacement.automatic(picture, for: kind) }.value
            withAnimation(.easeOut(duration: 0.25)) { placement = found }
            working = false
        }
    }

    private func use() {
        guard !working else { return }
        working = true
        var draft = fitting.draft
        draft.placement = placement
        draft.kind = kind
        let id = fitting.game.id
        Task { [draft] in
            let saved = await Task.detached(priority: .userInitiated) { GameArt.save(draft, for: id) }.value
            if saved { model.artChanged(); MenuSounds.play(.pull) } else { model.alertMessage = "Couldn't use that picture." }
            model.fitting = nil
        }
    }

    // MARK: Fingers and controller

    private func fingers(_ f: CGRect) -> some Gesture {
        DragGesture(minimumDistance: 1)
            .onChanged { begin(); touch.moved = $0.translation; apply(f) }
            .onEnded { _ in touch.moved = .zero; was = nil }
            .simultaneously(with: MagnifyGesture(minimumScaleDelta: 0.002)
                .onChanged { begin(); touch.grown = $0.magnification; apply(f) }
                .onEnded { _ in touch.grown = 1; was = nil })
            .simultaneously(with: RotateGesture(minimumAngleDelta: .degrees(2))
                .onChanged { begin(); touch.turned = CGFloat($0.rotation.degrees); apply(f) }
                .onEnded { _ in touch.turned = 0; was = nil })
    }
    /// (When one of the movements ends, the others go on from what there is then: their own counting doesn't start again.)
    private func begin() { if was == nil { was = placement; before = touch } }
    private func apply(_ f: CGRect) {
        guard let was, !working else { return }
        var p = was.scaled(by: touch.grown / max(before.grown, 0.01)).turned(by: touch.turned - before.turned)
        p.x += (touch.moved.width - before.moved.width) / f.width
        p.y += (touch.moved.height - before.moved.height) / f.width
        placement = p
    }

    private func pressed(_ press: MenuPad.Press) {
        let first = !press.held
        guard !working else { return }
        switch press.key {
        case .select: if first, press.take() { use() }
        case .back: if first, press.take() { cancel() }
        case .turn: if first, press.take() { automatic() }
        case .star: if first, press.take() { if kind == .disc { placement.hub.toggle() } else { other() } }
        case .left: if press.take() { placement.x -= 0.002 }
        case .right: if press.take() { placement.x += 0.002 }
        case .up: if press.take() { placement.y -= 0.002 }
        case .down: if press.take() { placement.y += 0.002 }
        case .tabLeft: if press.take() { placement = placement.scaled(by: 1 / 1.005) }
        case .tabRight: if press.take() { placement = placement.scaled(by: 1.005) }
        }
    }
}
