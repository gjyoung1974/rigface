// `rigface`: the front panel.
#include "app.h"

int main(int argc, char **argv)
{
    if (const std::optional<int> status = rigface::audio_devices_child(argc, argv))
        return *status;
    return rigface::run_app(argc, argv);
}
