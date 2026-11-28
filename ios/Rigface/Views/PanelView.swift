import SwiftUI

/// The whole front panel: the bezel, the screen (badges, frequency, meter,
/// scope) and the keys under it.
struct PanelView: View {
    @EnvironmentObject private var model: PanelModel
    @State private var radioSheet = false
    @State private var keypad = false
    @FocusState private var focused: Bool

    private var panel: RFPanel { model.panel }

    var body: some View {
        GeometryReader { geo in
            let wide = geo.size.width >= 900
            VStack(spacing: 8) {
                Bezel(radio: { radioSheet = true })
                SwrBanner()
                screen
                    .frame(minHeight: 260)
                    .layoutPriority(1)
                if wide {
                    HStack(alignment: .top, spacing: 14) {
                        VStack(spacing: 6) { bandRow; modeRow; funcRow }
                        VStack(spacing: 6) { scopeRow; cwRows; knobs; transmitRow }
                            .frame(width: min(430, geo.size.width * 0.36))
                    }
                } else {
                    ScrollView {
                        VStack(spacing: 6) { bandRow; modeRow; funcRow; scopeRow; cwRows; knobs; transmitRow }
                    }
                    // a height of its own: the screen above has the layout
                    // priority and would otherwise leave the keys none
                    .frame(height: min(430, geo.size.height * 0.4))
                }
            }
            .padding(10)
        }
        .background(Color.panel.ignoresSafeArea())
        .sheet(isPresented: $radioSheet) {
            RadioSheet().environmentObject(model)
        }
        // a hardware keyboard: digits and Return type a frequency, the arrows
        // tune, F1..F8 send the CW memories (as on the desktop)
        .focusable()
        .focused($focused)
        .focusEffectDisabled()
        .onAppear {
            focused = true
            // `--radio`, for screenshots: the RADIO sheet at once
            if ProcessInfo.processInfo.arguments.contains("--radio") {
                radioSheet = true
            }
        }
        .onKeyPress { press in
            guard !radioSheet, let name = Self.keyName(press) else { return .ignored }
            return panel.press(name) ? .handled : .ignored
        }
    }

    private static func keyName(_ press: KeyPress) -> String? {
        switch press.key {
        case .return: return "Return"
        case .escape: return "Escape"
        case .delete: return "BackSpace"
        case .leftArrow: return "Left"
        case .rightArrow: return "Right"
        case .upArrow: return "Up"
        case .downArrow: return "Down"
        default: break
        }
        guard let scalar = press.characters.unicodeScalars.first, press.characters.unicodeScalars.count == 1 else {
            return nil
        }
        // UIKit's F1..F12: U+F704...
        if (0xF704...0xF70B).contains(scalar.value) {
            return "F\(scalar.value - 0xF703)"
        }
        if ("0"..."9").contains(press.characters) || press.characters == "." {
            return press.characters
        }
        return nil
    }

    // ---- the screen

    private var screen: some View {
        VStack(spacing: 4) {
            Badges()
            HStack(alignment: .center, spacing: 10) {
                VStack(alignment: .leading, spacing: 3) {
                    Text(panel.vfoB ? "VFO B" : "VFO A")
                        .font(.system(size: 12, weight: .heavy))
                        .foregroundStyle(Color(hex: 0x7fb4ff))
                    Text(panel.otherVfo)
                        .font(.system(size: 12, weight: .semibold, design: .monospaced))
                        .foregroundStyle(panel.split ? Color(hex: 0xff9a8a) : Color(hex: 0x5d6b7d))
                        .lineLimit(1)
                        .minimumScaleFactor(0.7)
                    if let xvtr = panel.transverterText {
                        Text(xvtr)
                            .font(.system(size: 11, weight: .semibold, design: .monospaced))
                            .foregroundStyle(Color(hex: 0xffc36a))
                            .lineLimit(1)
                            .minimumScaleFactor(0.7)
                    }
                    Button { keypad = true } label: {
                        Label("FREQ", systemImage: "circle.grid.3x3.fill")
                            .font(.system(size: 11, weight: .bold))
                            .foregroundStyle(Color(hex: 0x9fb6d4))
                            .padding(.horizontal, 8)
                            .padding(.vertical, 4)
                            .background(Color(hex: 0x18202b))
                            .clipShape(RoundedRectangle(cornerRadius: 4))
                    }
                    .buttonStyle(.plain)
                    .popover(isPresented: $keypad) {
                        Keypad(press: { _ = panel.press($0) }, done: { keypad = false })
                            .presentationCompactAdaptation(.popover)
                    }
                }
                .frame(width: 150, alignment: .leading)
                FrequencyView(hz: panel.readout, entry: panel.entry, tx: panel.tx) { panel.tune(by: $0) }
                    .frame(minWidth: 200, maxWidth: .infinity)
                MeterView()
            }
            .frame(height: 76)
            .padding(.horizontal, 8)
            ScopeView(panel: panel)
                .clipShape(RoundedRectangle(cornerRadius: 3))
        }
        .padding(6)
        .background(Color.screen)
        .clipShape(RoundedRectangle(cornerRadius: 8))
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(Color(hex: 0x0b0c0f), lineWidth: 2))
    }

    // ---- the keys

    private var bandRow: some View {
        KeyRow(caption: "BAND") {
            ForEach(panel.bands, id: \.name) { band in
                Key(label: band.name, on: band.name == panel.band, kind: band.transverter ? .transverter : .normal,
                    enabled: band.usable) { panel.selectBand(band.name) }
            }
        }
    }

    private var modeRow: some View {
        KeyRow(caption: "MODE") {
            ForEach(panel.modes, id: \.self) { mode in
                Key(label: mode, on: mode == panel.modeName) { panel.selectMode(mode) }
            }
            Spacer().frame(width: 10)
            Key(label: "A/B") { panel.swapVfo() }
            Key(label: "A=B") { panel.copyVfo() }
            Key(label: "SPLIT", on: panel.split) { panel.toggleSplit() }
        }
    }

    private var funcRow: some View {
        KeyRow(caption: "FUNC") {
            Key(cap: "FILTER", label: panel.filterText) { panel.cycleFilter() }
            Key(cap: "AGC", label: panel.agc) { panel.cycleAgc() }
            Key(cap: "NB", label: panel.nb > 0 ? "NB\(panel.nb)" : "OFF", on: panel.nb > 0) { panel.cycleNb() }
            Key(cap: "NR", label: panel.nr > 0 ? "NR\(panel.nr)" : "OFF", on: panel.nr > 0) { panel.cycleNr() }
            Key(cap: "ANF", label: panel.anf ? "ON" : "OFF", on: panel.anfLive, enabled: panel.anfUsable) {
                panel.toggleAnf()
            }
            Key(cap: "APF", label: panel.apfText, on: panel.apfLive, enabled: panel.cw) { panel.cycleApf() }
            Key(cap: "STEP", label: panel.stepText) { panel.cycleStep() }
            Key(cap: "SPAN", label: panel.spanText, enabled: panel.canSpan) { panel.cycleSpan() }
        }
    }

    private var scopeRow: some View {
        KeyRow(caption: "SCOPE") {
            Key(cap: "PEAK", label: panel.peak ? "HOLD" : "OFF", on: panel.peak) { panel.togglePeak() }
            Key(cap: "AVG", label: panel.avgName) { panel.cycleAvg() }
            Key(cap: "FLOOR", label: panel.floorAuto ? "AUTO" : "FIXED", on: panel.floorAuto) { panel.toggleFloor() }
            Key(cap: "PITCH", label: "\(panel.pitch) Hz", enabled: panel.cw) { panel.cyclePitch() }
            Key(cap: "SPOT", label: panel.spotText, enabled: panel.cw) { panel.zeroBeat() }
        }
    }

    @ViewBuilder private var cwRows: some View {
        if panel.cwMemories {
            KeyRow(caption: "CW") {
                ForEach(0..<4, id: \.self) { memoryKey($0) }
            }
            KeyRow(caption: "") {
                ForEach(4..<8, id: \.self) { memoryKey($0) }
            }
            KeyRow(caption: "") {
                Key(cap: "SPEED", label: "\(panel.wpm) WPM") { panel.cycleWpm() }
                Key(label: "STOP", enabled: panel.cwMemoryOn >= 0) { panel.stopCw() }
            }
        }
    }

    private func memoryKey(_ n: Int) -> some View {
        Key(cap: "F\(n + 1)", label: panel.cwMemoryLabel(n), on: panel.cwMemoryOn == n) { panel.sendCwMemory(n) }
    }

    private var knobs: some View {
        VStack(spacing: 2) {
            Knob(caption: "AF", value: panel.af) { panel.setKnob("af", value: $0) }
            if panel.hasRfGain {
                Knob(caption: "RF", value: panel.rfGain) { panel.setKnob("rf_gain", value: $0) }
            }
            if panel.hasDrive {
                Knob(caption: "PWR", value: panel.power) { panel.setKnob("power", value: $0) }
            }
        }
    }

    private var transmitRow: some View {
        HStack(spacing: 6) {
            Key(label: "TUNE", on: panel.txKey == 2, kind: .tune) {
                panel.setTransmit(panel.txKey != 2, tune: true)
            }
            Key(label: "TRANSMIT", on: panel.txKey == 1, kind: .transmit) {
                panel.setTransmit(panel.txKey != 1, tune: false)
            }
        }
    }
}

/// AF / RF / PWR: 0..100.
private struct Knob: View {
    let caption: String
    let value: Int
    let set: (Int) -> Void

    var body: some View {
        HStack(spacing: 6) {
            RowCaption(caption)
            Slider(value: Binding(get: { Double(value) }, set: { set(Int($0.rounded())) }), in: 0...100)
                .tint(Color(hex: 0x3b8be6))
            Text("\(value)")
                .font(.system(size: 13, weight: .bold, design: .monospaced))
                .foregroundStyle(Color.text)
                .frame(width: 34, alignment: .trailing)
        }
    }
}

/// The strip along the top: the name, what the radio is doing, the RADIO key.
private struct Bezel: View {
    @EnvironmentObject private var meters: Meters
    let radio: () -> Void

    var body: some View {
        HStack(spacing: 12) {
            Text("RIGFACE")
                .font(.system(size: 15, weight: .black))
                .kerning(3)
                .foregroundStyle(Color(hex: 0xc9d3df))
            Text(meters.state.status)
                .font(.system(size: 12))
                .foregroundStyle(Color.dim)
                .lineLimit(1)
                .frame(maxWidth: .infinity, alignment: .leading)
            Key(label: "RADIO", action: radio)
                .frame(width: 96)
        }
    }
}

/// The SWR trip: transmit is locked out until it is reset.
private struct SwrBanner: View {
    @EnvironmentObject private var model: PanelModel
    @EnvironmentObject private var meters: Meters

    var body: some View {
        if meters.state.swrLocked {
            HStack {
                Text("HIGH SWR: transmit is locked. Check the antenna, then reset.")
                    .font(.system(size: 13, weight: .bold))
                    .foregroundStyle(.white)
                Spacer()
                Key(label: "RESET") { model.panel.resetSwr() }
                    .frame(width: 96)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 4)
            .background(Color(hex: 0xb01818))
            .clipShape(RoundedRectangle(cornerRadius: 5))
        }
    }
}

/// The badges along the top of the screen.
private struct Badges: View {
    @EnvironmentObject private var model: PanelModel
    @EnvironmentObject private var meters: Meters

    var body: some View {
        let p = model.panel
        let m = meters.state
        HStack(spacing: 5) {
            Badge(p.tx ? "TX" : "RX", p.tx ? .tx : .rx)
            Badge(p.modeName, .mode)
            if p.transverterText != nil {
                Badge("XVTR", .warn)
            }
            Badge(p.filterText)
            Badge("AGC \(p.agc)")
            if !p.gainText.isEmpty {
                Badge(p.gainText)
            }
            if p.split {
                Badge("SPLIT", .warn)
            }
            if let rit = m.rit {
                Badge(rit, .warn)
            }
            Badge(p.nb > 0 ? "NB\(p.nb)" : "NB", p.nb > 0 ? .plain : .off)
            Badge(p.nr > 0 ? "NR\(p.nr)" : "NR", p.nr > 0 ? .plain : .off)
            Badge("ANF", p.anfLive ? .plain : .off)
            if p.cw {
                Badge("APF", p.apfLive ? .plain : .off)
            }
            if m.overflow {
                Badge("OVF", .tx)
            }
            Spacer(minLength: 4)
            Text(m.clock)
                .font(.system(size: 12, weight: .semibold, design: .monospaced))
                .foregroundStyle(Color(hex: 0x8fa3bb))
                .lineLimit(1)
        }
        .padding(.horizontal, 4)
        .frame(height: 24)
        .clipped()
    }
}
