// Moonvibe Wrapped: the year's streams on one page, from the history kept on this Mac.
// The sidebar offers it in December, and in January for the year that just ended.

import AppKit
import SwiftUI

// MARK: - Figures

/// A year of streams, summed up.
struct MVYearRecap: Equatable {
    /// Less than this in the year doesn't make a recap.
    static let minimumDuration: Double = 3600

    struct App: Equatable, Identifiable {
        let name: String
        /// The PC it last streamed from, whose poster it gets.
        let computerId: String
        let seconds: Double
        var id: String { name }
    }

    struct Weekday: Equatable, Identifiable {
        /// 1 for Sunday, as Calendar counts.
        let id: Int
        let seconds: Double
    }

    let year: Int
    let seconds: Double
    let streams: Int
    /// Days with at least one stream, and the most of them in a row.
    let days: Int
    let daysInARow: Int
    let firstDay: Date
    let lastDay: Date
    /// The most streamed first, without the ones barely opened.
    let apps: [App]
    /// The seven days, from the first of the week.
    let weekdays: [Weekday]
    /// The hour of the day with the most streaming, 0 to 23.
    let favoriteHour: Int
    let longest: MVStreamRecord
    /// The flawless stream that came closest to its target frame rate.
    let smoothest: MVStreamRecord?
    let flawless: Int

    /// The year a recap is about on a date: the current one in December, the last one in
    /// January, none the rest of the year.
    static func season(on date: Date, calendar: Calendar) -> Int? {
        let year = calendar.component(.year, from: date)
        switch calendar.component(.month, from: date) {
        case 12: return year
        case 1: return year - 1
        default: return nil
        }
    }

    /// Nil out of season, or without enough streams in the year.
    init?(records: [MVStreamRecord], now: Date = Date(), calendar: Calendar = .current) {
        guard let year = Self.season(on: now, calendar: calendar) else { return nil }
        let records = records
            .filter { calendar.component(.year, from: $0.start) == year }
            .sorted { $0.start < $1.start }
        let seconds = records.reduce(0) { $0 + $1.durationSecs }
        guard seconds >= Self.minimumDuration, let first = records.first, let last = records.last,
              let longest = records.max(by: { $0.durationSecs < $1.durationSecs }) else { return nil }

        self.year = year
        self.seconds = seconds
        self.longest = longest
        streams = records.count
        firstDay = first.start
        lastDay = last.start

        let days = Set(records.map { calendar.startOfDay(for: $0.start) }).sorted()
        self.days = days.count
        var run = 1
        var longestRun = 1
        for (day, next) in zip(days, days.dropFirst()) {
            run = calendar.dateComponents([.day], from: day, to: next).day == 1 ? run + 1 : 1
            longestRun = max(longestRun, run)
        }
        daysInARow = longestRun

        apps = Dictionary(grouping: records, by: \.app).map { name, streams in
            App(name: name, computerId: streams.last?.computerId ?? "", seconds: streams.reduce(0) { $0 + $1.durationSecs })
        }
        .filter { $0.seconds >= seconds / 100 }
        .sorted { ($0.seconds, $1.name) > ($1.seconds, $0.name) }

        // A stream counts for each hour it went through, past midnight included
        var byWeekday: [Int: Double] = [:]
        var byHour: [Int: Double] = [:]
        for record in records {
            var time = record.start
            while time < record.end {
                let next = min(calendar.dateInterval(of: .hour, for: time)?.end ?? record.end, record.end)
                byWeekday[calendar.component(.weekday, from: time), default: 0] += next.timeIntervalSince(time)
                byHour[calendar.component(.hour, from: time), default: 0] += next.timeIntervalSince(time)
                time = next
            }
        }
        weekdays = (0..<7).map { offset in
            let weekday = (calendar.firstWeekday - 1 + offset) % 7 + 1
            return Weekday(id: weekday, seconds: byWeekday[weekday] ?? 0)
        }
        favoriteHour = (0..<24).max { (byHour[$0] ?? 0) < (byHour[$1] ?? 0) } ?? 0

        let flawless = records.filter { $0.currentVerdict == .great }
        self.flawless = flawless.count
        // A short stream has little time to go wrong
        smoothest = flawless.filter { $0.durationSecs >= 600 }.max {
            $0.renderedFps / Double(max($0.targetFps, 1)) < $1.renderedFps / Double(max($1.targetFps, 1))
        }
    }

    var favoriteWeekday: Weekday? { weekdays.max { $0.seconds < $1.seconds } }
}

private extension MVStreamRecord {
    /// The verdict by today's rules: earlier versions were more lenient.
    var currentVerdict: MVStreamSummary.Verdict {
        let report = MVStreamReport(computerId: computerId, app: app, address: "", durationSecs: durationSecs,
                                    width: width, height: height, targetFps: targetFps, codec: codec,
                                    receivedFps: receivedFps, renderedFps: renderedFps,
                                    networkDropPercent: networkDropPercent, jitterDropPercent: jitterDropPercent,
                                    rttMs: rttMs, rttVarianceMs: rttVarianceMs, decodeMs: decodeMs, audioCuts: audioCuts)
        let wifi = wifiBand.flatMap(MVWiFi.Band.init).map { MVWiFi(band: $0, channel: 0, widthMHz: nil, rssi: wifiRssi ?? 0) }
        return MVStreamSummary(report: report, link: MVLink(wired: link == "ethernet", wifi: wifi),
                               route: route, localRoute: routeKind == "local").verdict
    }
}

// MARK: - Posters

/// What a recap needs to draw an app's poster.
struct MVRecapPoster: Identifiable {
    let app: MVApp
    let settings: MVAppSettings
    let image: MVPosterImage?
    var id: String { app.name }

    var glow: Color { image?.glow ?? settings.color?.color ?? mvAccent }
}

extension MVModel {
    /// The posters of a recap's three most streamed apps, in Home's style. One that has left
    /// its PC since gets a drawn poster.
    func posters(for recap: MVYearRecap, style: MVTileStyle) -> [MVRecapPoster] {
        recap.apps.prefix(3).map { top in
            guard let computer = computers.first(where: { $0.id == top.computerId }),
                  let app = computer.apps.first(where: { $0.name == top.name }) else {
                return MVRecapPoster(app: MVApp(id: 0, name: top.name), settings: MVAppSettings(), image: nil)
            }
            return MVRecapPoster(app: app, settings: settings(of: app, on: computer),
                                 image: poster(of: app, on: computer, style: style.posters ? style : .covers))
        }
    }
}

// MARK: - Views

private func mvHours(_ seconds: Double) -> String {
    let units: Set<Duration.UnitsFormatStyle.Unit> = seconds < 3600 ? [.minutes] : [.hours, .minutes]
    return Duration.seconds(Int(seconds.rounded())).formatted(.units(allowed: units, width: .narrow))
}

struct MVRecapSheet: View {
    let recap: MVYearRecap
    let posters: [MVRecapPoster]
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(spacing: 0) {
            MVRecapHero(recap: recap, posters: posters)
            VStack(alignment: .leading, spacing: 22) {
                HStack(alignment: .top, spacing: 32) {
                    MVRecapApps(apps: Array(recap.apps.prefix(4)))
                    MVRecapWeek(weekdays: recap.weekdays, favorite: recap.favoriteWeekday, hour: recap.favoriteHour)
                }
                Divider()
                MVRecapRecords(recap: recap)
            }
            .padding(24)
            HStack {
                Text("Calculé sur ce Mac, à partir de ton historique de streams.")
                    .font(.system(size: 11))
                    .foregroundStyle(.secondary)
                Spacer()
                Button("Fermer") { dismiss() }
                    .keyboardShortcut(.cancelAction)
            }
            .padding(.horizontal, 24)
            .padding(.bottom, 18)
        }
        .frame(width: 680)
    }
}

/// The year's total under a night sky, lit by the most streamed app's poster.
private struct MVRecapHero: View {
    let recap: MVYearRecap
    let posters: [MVRecapPoster]

    private var period: String {
        let style = Date.FormatStyle.dateTime.day().month(.wide)
        return String(localized: "Du \(recap.firstDay.formatted(style)) au \(recap.lastDay.formatted(style))")
    }

    var body: some View {
        HStack(spacing: 24) {
            VStack(alignment: .leading, spacing: 4) {
                Text("Ton année de stream \(String(recap.year))")
                    .font(.system(size: 17, weight: .semibold))
                Text(mvHours(recap.seconds))
                    .font(.system(size: 54, weight: .bold, design: .rounded))
                    .lineLimit(1)
                    .minimumScaleFactor(0.6)
                Text(period)
                    .font(.system(size: 13))
                    .foregroundStyle(.white.opacity(0.8))
                HStack(spacing: 24) {
                    MVRecapCount(label: "Streams", value: recap.streams)
                    MVRecapCount(label: "Jours de stream", value: recap.days)
                    MVRecapCount(label: "Jours d'affilée", value: recap.daysInARow)
                }
                .padding(.top, 12)
            }
            Spacer(minLength: 0)
            MVRecapPosterFan(posters: posters)
        }
        .foregroundStyle(.white)
        .padding(.horizontal, 28)
        .padding(.vertical, 24)
        .background {
            ZStack {
                LinearGradient(colors: [Color(hex: 0x2A2F5E), Color(hex: 0x12142A)], startPoint: .top, endPoint: .bottom)
                RadialGradient(colors: [(posters.first?.glow ?? mvAccent).opacity(0.45), .clear],
                               center: UnitPoint(x: 0.82, y: 0.5), startRadius: 0, endRadius: 300)
            }
        }
    }
}

private struct MVRecapCount: View {
    let label: LocalizedStringKey
    let value: Int

    var body: some View {
        VStack(alignment: .leading, spacing: 1) {
            Text(value, format: .number).font(.system(size: 20, weight: .semibold))
            Text(label)
                .font(.system(size: 11))
                .foregroundStyle(.white.opacity(0.8))
        }
        .accessibilityElement(children: .combine)
    }
}

/// The three most streamed apps, the first one in front.
private struct MVRecapPosterFan: View {
    let posters: [MVRecapPoster]

    var body: some View {
        ZStack {
            ForEach(Array(posters.enumerated().reversed()), id: \.element.id) { rank, poster in
                MVPoster(app: poster.app, settings: poster.settings, poster: poster.image)
                    .frame(width: rank == 0 ? 126 : 102)
                    .shadow(color: .black.opacity(0.4), radius: 10, y: 4)
                    .rotationEffect(.degrees([0, -8, 8][rank]))
                    .offset(x: [0, -66, 66][rank], y: rank == 0 ? 0 : 8)
            }
        }
        .frame(width: 250)
        // The list below names them
        .accessibilityHidden(true)
    }
}

private struct MVRecapApps: View {
    let apps: [MVYearRecap.App]

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Le plus streamé").font(.system(size: 13, weight: .semibold))
            ForEach(apps) { app in
                VStack(alignment: .leading, spacing: 4) {
                    HStack {
                        Text(app.name).lineLimit(1)
                        Spacer()
                        Text(mvHours(app.seconds)).foregroundStyle(.secondary).monospacedDigit()
                    }
                    .font(.system(size: 12))
                    MVRecapBar(share: app.seconds / max(apps.first?.seconds ?? 1, 1), axis: .horizontal)
                        .frame(height: 6)
                }
                .accessibilityElement(children: .combine)
            }
        }
        .frame(maxWidth: .infinity, alignment: .topLeading)
    }
}

private struct MVRecapWeek: View {
    let weekdays: [MVYearRecap.Weekday]
    let favorite: MVYearRecap.Weekday?
    let hour: Int

    private func name(_ weekday: MVYearRecap.Weekday) -> String {
        Calendar.current.standaloneWeekdaySymbols[weekday.id - 1]
    }

    private var hourText: String {
        let date = Calendar.current.date(bySettingHour: hour, minute: 0, second: 0, of: Date()) ?? Date()
        return date.formatted(.dateTime.hour())
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            if let favorite {
                Text("Surtout le \(name(favorite)), vers \(hourText)").font(.system(size: 13, weight: .semibold))
            }
            HStack(alignment: .bottom, spacing: 8) {
                ForEach(weekdays) { weekday in
                    VStack(spacing: 4) {
                        // Only the longest day carries its figure; the others show it on hover
                        Text(weekday.id == favorite?.id ? mvHours(weekday.seconds) : " ")
                            .font(.system(size: 11).monospacedDigit())
                            .foregroundStyle(.secondary)
                            .fixedSize()
                            .frame(width: 24)
                        MVRecapBar(share: weekday.seconds / max(favorite?.seconds ?? 1, 1), axis: .vertical)
                            .frame(width: 22, height: 84)
                        Text(Calendar.current.veryShortStandaloneWeekdaySymbols[weekday.id - 1])
                            .font(.system(size: 11))
                            .foregroundStyle(.secondary)
                    }
                    .frame(maxWidth: .infinity)
                    .contentShape(Rectangle())
                    .help("\(name(weekday)) : \(mvHours(weekday.seconds))")
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel("\(name(weekday)) : \(mvHours(weekday.seconds))")
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .topLeading)
    }
}

/// A bar that grows to its share when the recap opens.
private struct MVRecapBar: View {
    private static let fill = Color(light: NSColor(srgbRed: 0x4F / 255, green: 0x5B / 255, blue: 0xD5 / 255, alpha: 1),
                                    dark: NSColor(srgbRed: 0x7C / 255, green: 0x87 / 255, blue: 0xEA / 255, alpha: 1))

    /// 0 to 1.
    let share: Double
    let axis: Axis
    @State private var grown = false
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        GeometryReader { geometry in
            let length = (axis == .horizontal ? geometry.size.width : geometry.size.height) * (grown || reduceMotion ? share : 0)
            UnevenRoundedRectangle(cornerRadii: axis == .horizontal ? .init(bottomTrailing: 3, topTrailing: 3)
                                                                    : .init(topLeading: 4, topTrailing: 4),
                                   style: .continuous)
                .fill(Self.fill)
                .frame(width: axis == .horizontal ? length : nil, height: axis == .vertical ? length : nil)
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: axis == .horizontal ? .leading : .bottom)
        }
        .onAppear {
            withAnimation(.smooth(duration: 0.6)) { grown = true }
        }
        .accessibilityHidden(true)
    }
}

private struct MVRecapRecords: View {
    let recap: MVYearRecap

    private func detail(_ record: MVStreamRecord) -> String {
        "\(record.app) · \(record.start.formatted(.dateTime.day().month(.abbreviated)))"
    }

    var body: some View {
        HStack(alignment: .top, spacing: 20) {
            MVRecapRecord(label: "Session la plus longue", value: mvHours(recap.longest.durationSecs),
                          detail: detail(recap.longest))
            if let smoothest = recap.smoothest {
                MVRecapRecord(label: "Stream le plus fluide",
                              value: String(localized: "\(Int(smoothest.renderedFps.rounded())) images/s"),
                              detail: detail(smoothest))
            }
            MVRecapRecord(label: "Streams impeccables",
                          value: (Double(recap.flawless) / Double(recap.streams)).formatted(.percent.precision(.fractionLength(0))),
                          detail: String(localized: "\(recap.flawless) sur \(recap.streams)"))
        }
    }
}

private struct MVRecapRecord: View {
    let label: LocalizedStringKey
    let value: String
    let detail: String

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(.system(size: 11))
                .foregroundStyle(.secondary)
            Text(value).font(.system(size: 20, weight: .semibold))
            Text(detail)
                .font(.system(size: 11))
                .foregroundStyle(.secondary)
                .lineLimit(1)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityElement(children: .combine)
    }
}
