import SwiftUI

@main
struct RigfaceApp: App {
    @StateObject private var model = PanelModel()
    @Environment(\.scenePhase) private var phase

    var body: some Scene {
        WindowGroup {
            PanelView()
                .environmentObject(model)
                .environmentObject(model.meters)
                .preferredColorScheme(.dark)
                .statusBarHidden()
                .persistentSystemOverlays(.hidden)
        }
        .onChange(of: phase) { _, now in
            if now == .background {
                model.enteredBackground()
            }
        }
    }
}
