import Foundation
import UIKit

/// Gets box covers and disc labels from addresses the player typed into Settings. The app comes without any: with
/// the boxes empty, nothing is ever looked up. The address has ${serial} (or ${title}) where the
/// game's ID (or name) belongs, the way other emulators do it.
enum CoverFinder {
    static let key = "coverAddress", discKey = "discAddress"
    static let biggest = 12_000_000

    enum Found { case picture(Data), missing, failed(String) }

    private static let session: URLSession = {
        let settings = URLSessionConfiguration.ephemeral
        settings.timeoutIntervalForRequest = 20
        settings.timeoutIntervalForResource = 60
        settings.httpShouldSetCookies = false
        return URLSession(configuration: settings)
    }()

    static func address(disc: Bool) -> String {
        (UserDefaults.standard.string(forKey: disc ? discKey : key) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// What's wrong with an address, or nil if it can be used.
    static func problem(with address: String) -> String? {
        let text = address.trimmingCharacters(in: .whitespacesAndNewlines)
        if text.isEmpty { return "Paste an address first." }
        if !text.lowercased().hasPrefix("https://") { return "The address has to start with https://" }
        if !text.contains("${serial}") && !text.contains("${title}") {
            return "The address needs ${serial} in the place where the game's ID goes."
        }
        guard let test = link(text, serial: "ABCD-12345", title: "Test"), test.host?.isEmpty == false else { return "That address doesn't work. Check it for typing mistakes." }
        return nil
    }

    /// The address for one game; nil if the game lacks what the address asks for.
    static func link(_ address: String, serial: String, title: String) -> URL? {
        if address.contains("${serial}") && serial.isEmpty { return nil }
        var safe = CharacterSet.alphanumerics
        safe.insert(charactersIn: "-_.")
        func part(_ s: String) -> String { s.addingPercentEncoding(withAllowedCharacters: safe) ?? "" }
        let text = address.trimmingCharacters(in: .whitespacesAndNewlines)
            .replacingOccurrences(of: "${serial}", with: part(serial))
            .replacingOccurrences(of: "${title}", with: part(title))
        guard let url = URL(string: text), url.scheme?.lowercased() == "https" else { return nil }
        return url
    }

    /// Asks for one game's picture. Only the game's ID or name leaves the phone.
    static func find(_ address: String, serial: String, title: String) async -> Found {
        guard let url = link(address, serial: serial, title: title) else { return .missing }
        do {
            let (data, response) = try await session.data(from: url)
            let code = (response as? HTTPURLResponse)?.statusCode ?? 0
            if code == 404 || code == 410 { return .missing }
            guard code == 200 else { return .failed("the site answered with error \(code)") }
            guard data.count <= biggest else { return .failed("the picture is too large") }
            return .picture(data)
        } catch {
            return .failed(error.localizedDescription)
        }
    }
}
