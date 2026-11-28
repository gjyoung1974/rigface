import SwiftUI

/// The spectrum scope and waterfall (RFScopeView draws and takes the touches).
struct ScopeView: UIViewRepresentable {
    let panel: RFPanel

    func makeUIView(context: Context) -> RFScopeView {
        let view = RFScopeView(panel: panel)
        panel.onScope = { [weak view] in view?.setNeedsDisplay() }
        return view
    }

    func updateUIView(_ view: RFScopeView, context: Context) {
        view.setNeedsDisplay()
    }
}
