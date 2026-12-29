import Charts
import SwiftUI

/// When what was played, by day: for the profile and a game's history.
struct PlayLog: Codable {
    /// "2026-12-29", then the game's id: seconds.
    var days: [String: [String: Double]] = [:]
    /// By the game's id.
    var sessions: [String: Int] = [:]
    var longest: [String: Double] = [:]
    var first: [String: Date] = [:]
    /// What it costs the phone, by the game's id. (Optional: the first log had none.)
    var cost: [String: Cost]?

    struct Cost: Codable {
        var seconds = 0.0                   // looked at
        var full = 0.0, warm = 0.0, hot = 0.0
        var battery = 0.0, unplugged = 0.0  // share of the battery used (0-1), and in how many seconds
        /// Percent of the battery an hour, once there is enough to tell.
        var anHour: Int? { unplugged >= 600 && battery > 0 ? Int((battery / unplugged * 360_000).rounded()) : nil }
    }
    mutating func note(_ new: Cost, for game: UUID) {
        guard new.seconds > 0 else { return }
        var all = cost ?? [:], c = all[game.uuidString] ?? Cost()
        c.seconds += new.seconds; c.full += new.full; c.warm += new.warm; c.hot += new.hot
        c.battery += new.battery; c.unplugged += new.unplugged
        all[game.uuidString] = c
        cost = all
    }

    struct Day: Identifiable { let date: Date, hours: Double; var id: Date { date } }

    private static let names: DateFormatter = {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd"
        return f
    }()

    /// Playing went on for this long, up to now. `new`: it began just then.
    mutating func add(_ seconds: Double, to game: UUID, at now: Date, session: Double) {
        guard seconds > 0 else { return }
        let id = game.uuidString
        // What lies before midnight counts for the day before.
        let today = Calendar.current.startOfDay(for: now), late = min(seconds, max(0, now.timeIntervalSince(today)))
        days[Self.names.string(from: now), default: [:]][id, default: 0] += late
        if seconds > late { days[Self.names.string(from: today.addingTimeInterval(-60)), default: [:]][id, default: 0] += seconds - late }
        longest[id] = max(longest[id] ?? 0, session)
        if first[id] == nil { first[id] = now.addingTimeInterval(-seconds) }
    }
    mutating func begin(_ game: UUID) { sessions[game.uuidString, default: 0] += 1 }

    /// Hours a day, the last `count` days, today at the end.
    func last(_ count: Int, game: UUID? = nil) -> [Day] {
        let calendar = Calendar.current, today = calendar.startOfDay(for: Date())
        return (0..<count).reversed().compactMap { back in
            guard let date = calendar.date(byAdding: .day, value: -back, to: today) else { return nil }
            let played = days[Self.names.string(from: date)] ?? [:]
            let seconds = game.map { played[$0.uuidString] ?? 0 } ?? played.values.reduce(0, +)
            return Day(date: date, hours: seconds / 3600)
        }
    }

    /// Days in a row up to today (or yesterday, if today is still to come), and the most there ever were.
    var streak: (now: Int, best: Int) {
        let calendar = Calendar.current
        let played = Set(days.filter { $0.value.values.reduce(0, +) >= 60 }.compactMap { Self.names.date(from: $0.key) }.map { calendar.startOfDay(for: $0) })
        func back(from day: Date) -> Int {
            var n = 0, date = day
            while played.contains(date), let before = calendar.date(byAdding: .day, value: -1, to: date) { n += 1; date = calendar.startOfDay(for: before) }
            return n
        }
        let today = calendar.startOfDay(for: Date())
        let yesterday = calendar.date(byAdding: .day, value: -1, to: today) ?? today
        let best = played.map { back(from: $0) }.max() ?? 0
        return (played.contains(today) ? back(from: today) : back(from: yesterday), best)
    }
}

/// Hours a day as bars.
struct PlayBars: View {
    let days: [PlayLog.Day]
    var body: some View {
        Chart(days) { day in
            BarMark(x: .value("Day", day.date, unit: .day), y: .value("Hours", day.hours))
                .foregroundStyle(ThemeStore.accent)
                .cornerRadius(3)
        }
        .chartYAxis { AxisMarks(position: .leading, values: .automatic(desiredCount: 3)) }
        .chartXAxis {
            AxisMarks(values: .stride(by: .day, count: days.count > 10 ? 7 : 1)) { _ in
                AxisValueLabel(format: days.count > 10 ? Date.FormatStyle().day().month(.abbreviated) : Date.FormatStyle().weekday(.narrow), centered: days.count <= 10)
            }
        }
        .frame(height: 130)
        .padding(.vertical, 6)
        .accessibilityLabel("Hours played each day")
    }
}

/// Everything there is to know about how a game was played.
struct HistoryView: View {
    @ObservedObject var model: EmulatorModel
    let game: EmulatorModel.Game
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        let log = model.log, id = game.id.uuidString, total = game.secondsPlayed ?? 0
        let days = log.days.filter { ($0.value[id] ?? 0) >= 60 }.count
        NavigationStack {
            Form {
                Section("The last 30 days") { PlayBars(days: log.last(30, game: game.id)) }
                phone
                Section {
                    LabeledContent("Time played", value: EmulatorModel.timeText(total))
                    if let sessions = log.sessions[id], sessions > 0 {
                        LabeledContent("Times played", value: "\(sessions)")
                    }
                    if days > 0 { LabeledContent("Days played", value: "\(days)") }
                    if let longest = log.longest[id], longest >= 60 { LabeledContent("Longest without a break", value: EmulatorModel.timeText(longest)) }
                    if let first = log.first[id] { LabeledContent("Played since", value: first.formatted(date: .abbreviated, time: .omitted)) }
                    if let last = game.lastPlayed { LabeledContent("Last played", value: last.formatted(date: .abbreviated, time: .shortened)) }
                    if let done = game.finished { LabeledContent("Finished", value: done.formatted(date: .abbreviated, time: .omitted)) }
                    if let place = game.place, !place.isEmpty { LabeledContent("Where you were", value: place) }
                } footer: { if log.first[id] == nil && total > 0 { Text("IS2 only started counting days with this version. The time in total is older.") } }
            }
            .navigationTitle(game.name)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { Button("Done") { dismiss() } }
        }
        .tint(ThemeStore.accent)
    }

    /// What the game asks of this iPhone.
    @ViewBuilder private var phone: some View {
        if let cost = model.log.cost?[game.id.uuidString], cost.seconds >= 60 {
            Section {
                LabeledContent("At full speed", value: share(cost.full, of: cost.seconds))
                LabeledContent("Battery", value: cost.anHour.map { "about \($0)% an hour" } ?? "Not enough played yet")
                LabeledContent("Warm", value: share(cost.warm, of: cost.seconds))
                LabeledContent("Hot", value: share(cost.hot, of: cost.seconds))
            } header: { Text("On this iPhone") } footer: { Text("The battery is only counted while the iPhone isn't charging. Hot is when iOS starts to slow it down.") }
        }
    }
    private func share(_ part: Double, of all: Double) -> String { "\(Int((part / max(all, 1) * 100).rounded()))% of the time" }
}
