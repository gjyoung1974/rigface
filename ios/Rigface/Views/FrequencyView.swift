import SwiftUI

/// The big frequency readout. Tap the top or bottom half of a digit to step
/// it up or down; drag up or down on a digit to spin it.
struct FrequencyView: View {
    let hz: Int64
    let entry: String?                     // a frequency being typed
    let tx: Bool
    let tune: (Int64) -> Void              // by so many Hz

    var body: some View {
        GeometryReader { geo in
            // at least 8 digits (10 MHz), more above 99.999.999 Hz (transverters)
            let digits = Array(String(max(0, min(99_999_999_999, hz))).leftPadded(to: 8))
            let nd = digits.count
            let ndots = (nd - 1) / 3
            let size = min(geo.size.height * 0.9,
                           (geo.size.width - 8) / (0.64 * CGFloat(nd) + 0.30 * CGFloat(ndots) + 0.08))
            let lead = digits.firstIndex { $0 != "0" } ?? nd - 1
            let colour = tx ? Color(red: 1.0, green: 0.45, blue: 0.4) : Color(red: 0.96, green: 0.98, blue: 1.0)
            HStack(spacing: 0) {
                Spacer(minLength: 0)
                if let entry {
                    Text(entry + "_")
                        .font(.system(size: size, weight: .bold, design: .monospaced))
                        .foregroundStyle(Color(red: 1.0, green: 0.75, blue: 0.1))
                        .lineLimit(1)
                        .minimumScaleFactor(0.3)
                } else {
                    ForEach(0..<nd, id: \.self) { i in
                        let place = Int64(pow(10.0, Double(nd - 1 - i)))
                        Digit(char: i >= lead || i == nd - 1 ? digits[i] : " ", size: size,
                              // the last three digits are a little dimmer, as on a rig
                              colour: colour.opacity(i < nd - 3 ? 1.0 : 0.72), place: place, tune: tune)
                        if i < nd - 1 && (nd - 1 - i) % 3 == 0 {
                            Text(i >= lead ? "." : " ")
                                .font(.system(size: size, weight: .bold, design: .monospaced))
                                .foregroundStyle(colour.opacity(0.9))
                                .frame(width: 0.30 * size)
                        }
                    }
                }
            }
            .frame(width: geo.size.width, height: geo.size.height, alignment: .trailing)
        }
    }
}

private struct Digit: View {
    let char: Character
    let size: CGFloat
    let colour: Color
    let place: Int64
    let tune: (Int64) -> Void
    @State private var spun = 0            // steps already taken in this drag

    var body: some View {
        Text(String(char))
            .font(.system(size: size, weight: .bold, design: .monospaced))
            .foregroundStyle(colour)
            .frame(width: 0.64 * size, height: size * 1.05)
            .contentShape(Rectangle())
            .onTapGesture(coordinateSpace: .local) { at in
                tune(at.y < size * 0.52 ? place : -place)
            }
            .gesture(DragGesture(minimumDistance: 10)
                .onChanged { drag in
                    // a step for every 16 points, upwards for up
                    let steps = Int((-drag.translation.height / 16).rounded(.towardZero))
                    if steps != spun {
                        tune(Int64(steps - spun) * place)
                        spun = steps
                    }
                }
                .onEnded { _ in spun = 0 })
    }
}

private extension String {
    func leftPadded(to n: Int) -> String {
        count >= n ? self : String(repeating: "0", count: n - count) + self
    }
}

/// A number pad for typing a frequency: 7.1 or 14074 (MHz or kHz), then ENTER.
struct Keypad: View {
    let press: (String) -> Void
    let done: () -> Void

    private let rows = [["7", "8", "9"], ["4", "5", "6"], ["1", "2", "3"], [".", "0", "BackSpace"]]

    var body: some View {
        VStack(spacing: 6) {
            Text("7.1 or 14074: MHz or kHz")
                .font(.system(size: 11))
                .foregroundStyle(Color.dim)
            ForEach(rows, id: \.self) { row in
                HStack(spacing: 6) {
                    ForEach(row, id: \.self) { key in
                        Key(label: key == "BackSpace" ? "⌫" : key) { press(key) }
                            .frame(width: 64)
                    }
                }
            }
            HStack(spacing: 6) {
                Key(label: "CANCEL") {
                    press("Escape")
                    done()
                }
                Key(label: "ENTER", on: true) {
                    press("Return")
                    done()
                }
            }
        }
        .padding(12)
        .background(Color(hex: 0x23262b))
    }
}
