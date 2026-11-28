import SwiftUI

/// Segmented S-meter. While transmitting it shows power out, or for a transmit
/// signal made here (HPSDR) the drive and ALC bars.
struct MeterView: View {
    @EnvironmentObject private var meters: Meters
    let poMax: Double = 0                  // watts at full scale; 0: a % scale

    private static let segments = 48
    private static let cyan = Color(red: 0.45, green: 0.85, blue: 1.0)
    private static let red = Color(red: 1.0, green: 0.25, blue: 0.2)
    private static let amber = Color(red: 1.0, green: 0.72, blue: 0.2)
    private static let green = Color(red: 0.35, green: 0.9, blue: 0.5)
    private static let pale = Color(red: 0.85, green: 0.9, blue: 0.96)

    var body: some View {
        let s = meters.state
        Canvas { ctx, size in
            if s.tx && s.driving {
                drive(ctx, size, s)
            } else {
                meter(ctx, size, s)
            }
        }
        .frame(width: 330, height: 72)
    }

    private func label(_ ctx: GraphicsContext, _ text: String, _ x: CGFloat, _ y: CGFloat, _ colour: Color,
                       size: CGFloat = 10, anchor: UnitPoint = .bottom) {
        ctx.draw(Text(text).font(.system(size: size, weight: .semibold, design: .monospaced)).foregroundStyle(colour),
                 at: CGPoint(x: x, y: y), anchor: anchor)
    }

    private func bar(_ ctx: GraphicsContext, x0: CGFloat, y: CGFloat, span: CGFloat, height: CGFloat, fraction: Double,
                     colour: (Double) -> Color) {
        let sw = span / CGFloat(Self.segments)
        for i in 0..<Self.segments {
            let pos = (Double(i) + 0.5) / Double(Self.segments)
            let c = colour(pos)
            ctx.fill(Path(CGRect(x: x0 + CGFloat(i) * sw, y: y, width: sw - 1.5, height: height)),
                     with: .color(pos <= fraction ? c : c.opacity(0.2)))
        }
    }

    /// The S-meter, or PO while transmitting.
    private func meter(_ ctx: GraphicsContext, _ size: CGSize, _ s: MeterState) {
        let x0: CGFloat = 26, x1 = size.width - 8, span = x1 - x0
        let barY = size.height * 0.42, barH = size.height * 0.22
        let split: Double
        let fraction: Double
        if s.tx {
            fraction = max(0, min(1, s.po))
            split = 2
            label(ctx, "PO", 2, barY + barH, Color(red: 0.95, green: 0.4, blue: 0.35), anchor: .bottomLeading)
            for pct in [0, 25, 50, 75, 100] {
                label(ctx, pct == 100 ? "100%" : "\(pct)", x0 + span * CGFloat(pct) / 100, barY - 4,
                      Color(red: 0.95, green: 0.4, blue: 0.35), anchor: pct == 100 ? .bottomTrailing : .bottom)
            }
        } else {
            fraction = s.sFraction
            split = 0.6
            label(ctx, "S", 6, barY + barH, Self.pale, anchor: .bottomLeading)
            for unit in [1, 3, 5, 7, 9] {
                label(ctx, "\(unit)", x0 + span * 0.6 * CGFloat(unit) / 9, barY - 4, Self.pale)
            }
            for over in [20, 40, 60] {
                label(ctx, "+\(over)", x0 + span * (0.6 + 0.4 * CGFloat(over) / 60), barY - 4, Self.red,
                      anchor: over == 60 ? .bottomTrailing : .bottom)
            }
        }
        bar(ctx, x0: x0, y: barY, span: span, height: barH, fraction: fraction) { pos in
            pos > split || s.tx ? Self.red : Self.cyan
        }
        // the scale line under the bar
        let lineY = barY + barH + 3.5
        var white = Path()
        white.move(to: CGPoint(x: x0, y: lineY))
        white.addLine(to: CGPoint(x: x0 + span * CGFloat(min(split, 1)), y: lineY))
        ctx.stroke(white, with: .color(Self.pale), lineWidth: 1.5)
        if split < 1 {
            var over = Path()
            over.move(to: CGPoint(x: x0 + span * CGFloat(split), y: lineY))
            over.addLine(to: CGPoint(x: x1, y: lineY))
            ctx.stroke(over, with: .color(Self.red), lineWidth: 1.5)
        }
        if s.tx {
            label(ctx, s.poText, x1, size.height - 2, Color(red: 0.8, green: 0.86, blue: 0.93), size: 12,
                  anchor: .bottomTrailing)
        } else {
            label(ctx, s.sText, x0, size.height - 2, Color(red: 0.8, green: 0.86, blue: 0.93), size: 12,
                  anchor: .bottomLeading)
            label(ctx, "\(Int(s.dbm.rounded())) dBm", x1, size.height - 2, Color(red: 0.5, green: 0.56, blue: 0.63),
                  size: 12, anchor: .bottomTrailing)
        }
    }

    /// DRV above, ALC below: amber from 80 % drive, red from 95 %; ALC red from 6 dB.
    private func drive(_ ctx: GraphicsContext, _ size: CGSize, _ s: MeterState) {
        let x0: CGFloat = 30, x1 = size.width - 8, span = x1 - x0
        let barH = max(8, size.height * 0.15)
        let y1 = size.height * 0.06, y2 = size.height * 0.44
        bar(ctx, x0: x0, y: y1, span: span, height: barH, fraction: max(0, min(1, s.drv))) { pos in
            pos > 0.95 ? Self.red : pos > 0.8 ? Self.amber : Self.cyan
        }
        if s.drvPeak > 0.005 {             // the held peak: a bright tick
            let peakX = x0 + span * CGFloat(min(1, s.drvPeak))
            ctx.fill(Path(CGRect(x: peakX - 1, y: y1 - 1, width: 2, height: barH + 2)),
                     with: .color(.white))
        }
        bar(ctx, x0: x0, y: y2, span: span, height: barH, fraction: max(0, min(1, s.alcDb / 20))) { pos in
            pos > 0.3 ? Self.red : pos > 0.15 ? Self.amber : Self.green
        }
        let caption = Color(red: 0.95, green: 0.4, blue: 0.35)
        label(ctx, "DRV", 1, y1 + barH, caption, anchor: .bottomLeading)
        label(ctx, "ALC", 1, y2 + barH, caption, anchor: .bottomLeading)
        let heavy = s.alcDb > 6, hot = s.drvPeak > 0.95
        let text = "DRV \(Int((s.drvPeak * 100).rounded()))%  ALC \(Int(s.alcDb.rounded())) dB"
            + (heavy ? "  MIC HOT" : hot ? "  FULL DRIVE" : "")
        label(ctx, text, 1, size.height - 1, heavy || hot ? Color(red: 1.0, green: 0.45, blue: 0.35)
                                                           : Color(red: 0.8, green: 0.86, blue: 0.93),
              size: 11, anchor: .bottomLeading)
    }
}
