import Combine
import SwiftUI

/// What the meter and the status line show: read from the panel on every tick.
struct MeterState: Equatable {
    var live = false
    var tx = false
    var dbm = -140.0
    var sText = "S0"
    var sFraction = 0.0
    var po = 0.0
    var poText = ""
    var driving = false
    var drv = 0.0
    var drvPeak = 0.0
    var alcDb = 0.0
    var swrLocked = false
    var rit: String?
    var overflow = false
    var status = ""
    var clock = ""
}

/// Changes thirty times a second, so only the views that show it observe it.
final class Meters: ObservableObject {
    @Published var state = MeterState()
}

/// The operating logic (C++, behind RFPanel) as the views use it. The views
/// read the panel's properties directly; `objectWillChange` fires whenever the
/// panel says they changed.
final class PanelModel: ObservableObject {
    let panel: RFPanel
    let meters = Meters()
    private var timer: Timer?
    private let clock: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss 'UTC'"
        f.timeZone = TimeZone(identifier: "UTC")
        f.locale = Locale(identifier: "en_US_POSIX")
        return f
    }()

    init() {
        // `--demo`, for screenshots and UI tests: the simulated band at once
        panel = RFPanel(demo: ProcessInfo.processInfo.arguments.contains("--demo"))
        panel.onChange = { [weak self] in self?.objectWillChange.send() }
        panel.start()
        let t = Timer(timeInterval: 1.0 / 30.0, repeats: true) { [weak self] _ in self?.tick() }
        RunLoop.main.add(t, forMode: .common)      // keeps going while a slider is held
        timer = t
    }

    private func tick() {
        let slow = panel.tick()
        var s = meters.state
        s.live = panel.live
        s.tx = panel.tx
        s.swrLocked = panel.swrLocked
        s.rit = panel.ritText
        if s.live {
            s.dbm = panel.dbm
            s.sText = panel.sText
            s.sFraction = panel.sFraction
            s.po = panel.po
            s.poText = panel.poText
            s.driving = panel.driving
            s.drv = panel.drv
            s.drvPeak = panel.drvPeak
            s.alcDb = panel.alcDb
        }
        if slow || s.clock.isEmpty {
            s.overflow = panel.overflow
            s.status = panel.statusLine
            s.clock = clock.string(from: Date())
        }
        if s != meters.state {
            meters.state = s
        }
    }

    /// The app is leaving the screen: never keep transmitting unseen, and
    /// keep the settings (there may be no later chance).
    func enteredBackground() {
        panel.setTransmit(false, tune: false)
        panel.stopCw()
        panel.saveSettings()
    }
}
