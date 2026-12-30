import UIKit
import UniformTypeIdentifiers

/// The window of the Files app, opened by hand. SwiftUI's `fileImporter` works once in an app's view tree: with the one for
/// games on the outermost view, those further in (covers, discs, manuals) never came up.
@MainActor final class FilePicker: NSObject, UIDocumentPickerDelegate {
    static let shared = FilePicker()
    private var window: UIDocumentPickerViewController?
    private var done: (@MainActor (URL) -> Void)?

    /// Lets the player choose one file. `copy`: the app gets one of its own (for small files; it also fetches it from iCloud).
    /// `trouble` is called if the window can't be opened.
    func choose(_ types: [UTType], copy: Bool, trouble: @escaping @MainActor (String) -> Void, done: @escaping @MainActor (URL) -> Void) {
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: types, asCopy: copy)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        picker.shouldShowFileExtensions = true
        picker.overrideUserInterfaceStyle = .dark
        window = picker
        self.done = done
        open(picker, tries: 12, seen: 0, trouble: trouble)
    }

    /// What it was chosen from (a menu, a question) may still be closing: nothing can be opened over that, or it takes the
    /// window along. So it is looked at until it has been there for a moment (`seen`).
    private func open(_ picker: UIDocumentPickerViewController, tries: Int, seen: Int, trouble: @escaping @MainActor (String) -> Void) {
        guard window === picker else { return }                         // another one has been asked for since
        let there = picker.presentingViewController != nil
        if there && seen >= 3 { return }
        guard tries > 0 else {
            window = nil; done = nil
            CrashLogAppend("[files] the window for choosing a file didn't open\n")
            trouble("The Files window didn't open. Close the app completely, open it again and try once more.")
            return
        }
        if !there, let top = Self.top, !top.isBeingPresented { top.present(picker, animated: true) }
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 250_000_000)
            self.open(picker, tries: there ? tries : tries - 1, seen: there ? seen + 1 : 0, trouble: trouble)
        }
    }

    /// What lies on top, or nil while something is on its way out.
    private static var top: UIViewController? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        let scene = scenes.first { $0.activationState == .foregroundActive } ?? scenes.first
        var top = (scene?.keyWindow ?? scene?.windows.first)?.rootViewController
        while let over = top?.presentedViewController {
            if over.isBeingDismissed { return nil }
            top = over
        }
        return top?.viewIfLoaded?.window == nil ? nil : top
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        guard controller === window else { return }
        let then = done
        window = nil; done = nil
        guard let url = urls.first, let then else { return }
        // (Once it has closed: a question that comes up over a closing window is lost.)
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 450_000_000)
            then(url)
        }
    }

    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        guard controller === window else { return }
        window = nil; done = nil
    }
}
