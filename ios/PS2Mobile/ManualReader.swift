import SwiftUI
import UIKit

/// The manual in the player's hands: which page is open, and what the buttons do with it.
final class ManualReading: ObservableObject {
    let book: ManualBook
    /// The first page that can be seen (0: the front).
    @Published fileprivate(set) var leaf = 0
    @Published fileprivate(set) var zoomed = false
    fileprivate weak var pages: ManualPages?

    init(_ book: ManualBook) { self.book = book }

    func flip(_ by: Int) { pages?.flip(by) }
    func go(to leaf: Int) { pages?.go(to: leaf) }
    func toggleZoom() { pages?.toggleZoom(at: nil) }
    func move(x: CGFloat, y: CGFloat) { pages?.move(x: x, y: y) }
}

/// Pages that curl like paper. `frame` is where the open booklet lies in the view: one page, or two side by side.
struct ManualPagesView: UIViewControllerRepresentable {
    let reading: ManualReading
    let two: Bool
    let frame: CGRect
    func makeUIViewController(context: Context) -> ManualPages { ManualPages(reading, two: two, frame: frame) }
    func updateUIViewController(_ pages: ManualPages, context: Context) { pages.lay(frame) }
}

final class ManualPages: UIViewController, UIPageViewControllerDataSource, UIPageViewControllerDelegate, UIScrollViewDelegate {
    private let reading: ManualReading
    private let two: Bool
    private var frame: CGRect
    private let scroll = UIScrollView(), sheet = UIView()
    private let pager: UIPageViewController
    private var flipping = false
    /// The place of the page on the left (or the only one). With two side by side place 0 is empty: the front lies on the right.
    private var place = 0

    private var book: ManualBook { reading.book }
    private var first: Int { two ? 1 : 0 }
    private var places: Int { two ? (book.count + 2) / 2 * 2 : book.count }
    private var step: Int { two ? 2 : 1 }

    init(_ reading: ManualReading, two: Bool, frame: CGRect) {
        self.reading = reading; self.two = two; self.frame = frame
        let spine: UIPageViewController.SpineLocation = two ? .mid : .min
        pager = UIPageViewController(transitionStyle: .pageCurl, navigationOrientation: .horizontal, options: [.spineLocation: NSNumber(value: spine.rawValue)])
        super.init(nibName: nil, bundle: nil)
        pager.isDoubleSided = two
        place = self.start(for: reading.leaf)
        reading.pages = self
    }
    required init?(coder: NSCoder) { fatalError("not used") }

    /// Where the page on the left is when `leaf` can be seen.
    private func start(for leaf: Int) -> Int {
        let at = min(max(leaf, 0), book.count - 1) + first
        return two ? at / 2 * 2 : at
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .clear
        scroll.backgroundColor = .clear
        scroll.delegate = self
        scroll.minimumZoomScale = 1
        scroll.maximumZoomScale = 5
        scroll.showsVerticalScrollIndicator = false
        scroll.showsHorizontalScrollIndicator = false
        scroll.contentInsetAdjustmentBehavior = .never
        scroll.isScrollEnabled = false
        view.addSubview(scroll)
        scroll.addSubview(sheet)
        addChild(pager)
        sheet.addSubview(pager.view)
        pager.didMove(toParent: self)
        pager.view.backgroundColor = .clear
        pager.view.layer.shadowColor = UIColor.black.cgColor
        pager.view.layer.shadowOpacity = 0.55
        pager.view.layer.shadowRadius = 16
        pager.view.layer.shadowOffset = CGSize(width: 0, height: 10)
        pager.dataSource = self
        pager.delegate = self
        // Its own taps only count at the very edge; these count on the whole page.
        for one in pager.gestureRecognizers where one is UITapGestureRecognizer { one.isEnabled = false }
        let tap = UITapGestureRecognizer(target: self, action: #selector(tapped(_:)))
        view.addGestureRecognizer(tap)
        let twice = UITapGestureRecognizer(target: self, action: #selector(tappedTwice(_:)))
        twice.numberOfTapsRequired = 2
        view.addGestureRecognizer(twice)
        show(false, forward: true)
        for i in 1...3 { book.load(reading.leaf + i, width: pixels) }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        guard scroll.zoomScale == 1 else { return }
        scroll.frame = view.bounds
        sheet.frame = view.bounds
        scroll.contentSize = view.bounds.size
        pager.view.frame = frame
    }
    func lay(_ frame: CGRect) {
        guard frame != self.frame else { return }
        self.frame = frame
        if scroll.zoomScale != 1 { scroll.setZoomScale(1, animated: false) }
        view.setNeedsLayout()
    }

    /// Sharp enough to zoom in, but no more than a phone's memory likes.
    private var pixels: CGFloat {
        let wide = (two ? frame.width / 2 : frame.width) * (view.window?.screen.scale ?? 3)
        return min(1900, max(900, wide * 1.7))
    }

    // MARK: Pages

    private func page(_ place: Int) -> ManualPage? {
        guard place >= 0, place < places else { return nil }
        return ManualPage(book, place: place, leaf: place - first, width: pixels, left: two && place % 2 == 0, two: two)
    }

    /// Opens the booklet at `place`.
    private func show(_ animated: Bool, forward: Bool) {
        let open = (0..<step).compactMap { page(place + $0) }
        guard open.count == step else { return }
        flipping = animated
        pager.setViewControllers(open, direction: forward ? .forward : .reverse, animated: animated) { [weak self] _ in
            DispatchQueue.main.async { self?.flipping = false }
        }
        tell()
    }

    private func tell() {
        let leaf = max(0, place - first)
        for i in [leaf, leaf + 1, leaf + 2, leaf + 3, leaf - 1, leaf - 2] { book.load(i, width: pixels) }
        // (Not while SwiftUI is still putting this on the screen.)
        DispatchQueue.main.async { [reading] in if reading.leaf != leaf { reading.leaf = leaf } }
    }

    func flip(_ by: Int) {
        guard !flipping, scroll.zoomScale < 1.01 else { return }
        let to = place + by * step
        guard to >= 0, to + step <= places else { MenuSounds.play(.end); return }
        place = to
        MenuSounds.play(.page)
        show(true, forward: by > 0)
    }

    func go(to leaf: Int) {
        let to = start(for: leaf)
        guard to != place, !flipping else { return }
        let forward = to > place
        place = to
        show(false, forward: forward)
    }

    func pageViewController(_ pager: UIPageViewController, viewControllerBefore now: UIViewController) -> UIViewController? { (now as? ManualPage).flatMap { page($0.place - 1) } }
    func pageViewController(_ pager: UIPageViewController, viewControllerAfter now: UIViewController) -> UIViewController? { (now as? ManualPage).flatMap { page($0.place + 1) } }
    func pageViewController(_ pager: UIPageViewController, willTransitionTo next: [UIViewController]) { flipping = true; MenuSounds.play(.page) }
    func pageViewController(_ pager: UIPageViewController, didFinishAnimating finished: Bool, previousViewControllers: [UIViewController], transitionCompleted: Bool) {
        flipping = false
        guard transitionCompleted, let now = pager.viewControllers?.first as? ManualPage else { return }
        place = now.place
        tell()
    }

    // MARK: Fingers

    @objc private func tapped(_ tap: UITapGestureRecognizer) {
        guard scroll.zoomScale < 1.01 else { return }
        let p = tap.location(in: sheet)
        guard frame.insetBy(dx: -24, dy: -10).contains(p) else { return }
        flip(p.x < frame.midX ? -1 : 1)
    }
    @objc private func tappedTwice(_ tap: UITapGestureRecognizer) { if scroll.zoomScale > 1.01 { toggleZoom(at: nil) } }

    func toggleZoom(at point: CGPoint?) {
        if scroll.zoomScale > 1.01 { scroll.setZoomScale(1, animated: true); return }
        let size = CGSize(width: view.bounds.width / 2.2, height: view.bounds.height / 2.2)
        let middle = point ?? CGPoint(x: two ? frame.minX + frame.width / 4 : frame.midX, y: frame.minY + size.height / 2)
        scroll.zoom(to: CGRect(x: middle.x - size.width / 2, y: middle.y - size.height / 2, width: size.width, height: size.height), animated: true)
    }

    func move(x: CGFloat, y: CGFloat) {
        guard scroll.zoomScale > 1.01 else { return }
        let most = CGPoint(x: max(0, scroll.contentSize.width - scroll.bounds.width), y: max(0, scroll.contentSize.height - scroll.bounds.height))
        let to = CGPoint(x: min(max(0, scroll.contentOffset.x + x), most.x), y: min(max(0, scroll.contentOffset.y + y), most.y))
        scroll.setContentOffset(to, animated: true)
    }

    func viewForZooming(in scrollView: UIScrollView) -> UIView? { sheet }
    func scrollViewDidZoom(_ scrollView: UIScrollView) { zoomChanged() }
    func scrollViewDidEndZooming(_ scrollView: UIScrollView, with view: UIView?, atScale scale: CGFloat) { zoomChanged() }
    /// While it is larger than the screen a finger moves it instead of turning the page.
    private func zoomChanged() {
        let large = scroll.zoomScale > 1.01
        scroll.isScrollEnabled = large
        for one in pager.gestureRecognizers where !(one is UITapGestureRecognizer) { one.isEnabled = !large }
        guard reading.zoomed != large else { return }
        DispatchQueue.main.async { [reading] in reading.zoomed = large }
    }
}

/// One page of paper.
private final class ManualPage: UIViewController {
    let place: Int
    private let book: ManualBook, leaf: Int, width: CGFloat, left: Bool, two: Bool
    private let picture = UIImageView(), fold = CAGradientLayer()
    private var wait: UIActivityIndicatorView?

    init(_ book: ManualBook, place: Int, leaf: Int, width: CGFloat, left: Bool, two: Bool) {
        self.book = book; self.place = place; self.leaf = leaf; self.width = width; self.left = left; self.two = two
        super.init(nibName: nil, bundle: nil)
    }
    required init?(coder: NSCoder) { fatalError("not used") }

    override func viewDidLoad() {
        super.viewDidLoad()
        // Beside the front and behind the last page there is no paper.
        guard leaf >= 0, leaf < book.count else { view.backgroundColor = .clear; view.isOpaque = false; return }
        view.backgroundColor = UIColor(white: 0.96, alpha: 1)
        view.isAccessibilityElement = true
        view.accessibilityLabel = "Page \(leaf + 1) of \(book.count)"
        picture.contentMode = .scaleToFill
        picture.frame = view.bounds
        picture.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(picture)
        // The paper bends down to the fold.
        fold.colors = [UIColor.black.withAlphaComponent(0.34).cgColor, UIColor.black.withAlphaComponent(0.10).cgColor, UIColor.black.withAlphaComponent(0).cgColor]
        fold.locations = [0, 0.045, 0.16]
        fold.startPoint = CGPoint(x: left ? 1 : 0, y: 0.5)
        fold.endPoint = CGPoint(x: left ? 0 : 1, y: 0.5)
        fold.opacity = leaf == 0 || leaf == book.count - 1 ? 0.45 : 1
        view.layer.addSublayer(fold)
        if let image = book.ready(leaf) { picture.image = image; return }
        let wait = UIActivityIndicatorView(style: .medium)
        wait.color = .darkGray
        wait.startAnimating()
        view.addSubview(wait)
        self.wait = wait
        book.load(leaf, width: width) { [weak self] image in
            self?.picture.image = image
            self?.wait?.removeFromSuperview()
            self?.wait = nil
        }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        fold.frame = view.bounds
        CATransaction.commit()
        wait?.center = CGPoint(x: view.bounds.midX, y: view.bounds.midY)
    }
}
