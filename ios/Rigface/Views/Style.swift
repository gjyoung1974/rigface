import SwiftUI

/// The panel's colours: those of the desktop's style.css.
extension Color {
    init(hex: UInt32, alpha: Double = 1) {
        self.init(.sRGB, red: Double((hex >> 16) & 0xff) / 255, green: Double((hex >> 8) & 0xff) / 255,
                  blue: Double(hex & 0xff) / 255, opacity: alpha)
    }

    static let panel = Color(hex: 0x1b1d21)
    static let screen = Color(hex: 0x04060a)
    static let caption = Color(hex: 0x77818e)
    static let dim = Color(hex: 0x8f99a6)
    static let text = Color(hex: 0xdfe6ee)
}

enum KeyKind {
    case normal, transmit, tune, transverter
}

/// A front panel key: one line, or a small caption over a value (the FUNC keys).
struct Key: View {
    var cap: String?
    let label: String
    var on = false
    var kind = KeyKind.normal
    var enabled = true
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            VStack(spacing: 1) {
                if let cap {
                    Text(cap)
                        .font(.system(size: 9, weight: .bold))
                        .kerning(1)
                        .foregroundStyle(on ? Color(hex: 0xcfe2fa) : Color(hex: 0x8d98a6))
                }
                Text(label)
                    .font(.system(size: kind == .transmit || kind == .tune ? 15 : cap == nil ? 14 : 13, weight: .bold))
                    .foregroundStyle(on ? .white : kind == .transverter ? Color(hex: 0xffc36a) : Color.text)
            }
            .lineLimit(1)
            .minimumScaleFactor(0.6)
            .padding(.horizontal, 4)
            .frame(maxWidth: .infinity, minHeight: kind == .transmit || kind == .tune ? 48 : 40)
            .background(LinearGradient(colors: colors, startPoint: .top, endPoint: .bottom))
            .clipShape(RoundedRectangle(cornerRadius: 5))
            .overlay(RoundedRectangle(cornerRadius: 5).stroke(Color(hex: 0x0b0c0f), lineWidth: 1))
        }
        .buttonStyle(KeyPressStyle())
        .disabled(!enabled)
        .opacity(enabled ? 1 : 0.4)
    }

    private var colors: [Color] {
        guard on else { return [Color(hex: 0x3b4049), Color(hex: 0x2a2e35)] }
        switch kind {
        case .transmit: return [Color(hex: 0xf04040), Color(hex: 0xb01818)]
        case .tune: return [Color(hex: 0xf0a020), Color(hex: 0xb87008)]
        default: return [Color(hex: 0x3b8be6), Color(hex: 0x1d5fb0)]
        }
    }
}

private struct KeyPressStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label.brightness(configuration.isPressed ? -0.12 : 0)
    }
}

/// A row of keys behind its caption ("BAND", "MODE"...).
struct KeyRow<Content: View>: View {
    let caption: String
    @ViewBuilder var content: Content

    var body: some View {
        HStack(spacing: 4) {
            RowCaption(caption)
            content
        }
    }
}

struct RowCaption: View {
    let text: String
    init(_ text: String) { self.text = text }

    var body: some View {
        Text(text)
            .font(.system(size: 10, weight: .heavy))
            .kerning(1)
            .foregroundStyle(Color.caption)
            .frame(width: 46, alignment: .leading)
    }
}

enum BadgeKind {
    case plain, rx, tx, mode, warn, off
}

/// A status badge along the top of the screen.
struct Badge: View {
    let text: String
    var kind = BadgeKind.plain

    init(_ text: String, _ kind: BadgeKind = .plain) {
        self.text = text
        self.kind = kind
    }

    var body: some View {
        Text(text)
            .font(.system(size: 12, weight: .bold))
            .lineLimit(1)
            .foregroundStyle(fore)
            .padding(.horizontal, 9)
            .padding(.vertical, 2)
            .background(back)
            .clipShape(RoundedRectangle(cornerRadius: 3))
    }

    private var back: Color {
        switch kind {
        case .plain: return Color(hex: 0x18202b)
        case .rx: return Color(hex: 0x0e7a3a)
        case .tx: return Color(hex: 0xd21f1f)
        case .mode: return Color(hex: 0x1f5fbf)
        case .warn: return Color(hex: 0xc27500)
        case .off: return Color(hex: 0x10141b)
        }
    }

    private var fore: Color {
        switch kind {
        case .plain: return Color(hex: 0x9fb6d4)
        case .off: return Color(hex: 0x3d4756)
        default: return .white
        }
    }
}
