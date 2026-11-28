// For the Objective-C++ side only: the C++ objects behind an RFPanel.
#import "RFPanel.h"

#include <vector>

#include "core.h"
#include "scope_model.h"

namespace rigface {

/// The operating logic with the scope's data: what RFScopeView draws.
class IOSPanel : public PanelCore {
public:
    IOSPanel(const Args &args, Post post) : PanelCore(args, std::move(post)) {}

    ScopeModel scope;
    TxScopeModel txscope;
    std::vector<ScopeSpot> flags;          // spot_list, as the scope draws it
    std::vector<PlanSegment> plan;
    __weak RFPanel *owner = nil;

protected:
    void show() override;
    void show_caps() override;
    void show_spots() override;
    void show_cw_keys() override;
    void show_status() override;
    void transverters_changed() override;
    void on_spectrum(const std::vector<float> &power) override;
    void on_tx_spectrum(const std::vector<float> &power, int rate) override;
    void snap_floor() override { scope.snap_floor(); }
};

}  // namespace rigface

@interface RFPanel ()
@property (nonatomic, readonly) rigface::IOSPanel *core;
- (void)changed;
- (void)scopeChanged;
@end
