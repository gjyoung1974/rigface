// `rigface`: the front panel.
#include "app.h"

#ifdef _WIN32
#include <cstdio>

#include <io.h>
#include <windows.h>
#include <mmsystem.h>
#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
    // Built as a window program, so that no console opens behind the panel;
    // started from a console all the same, --help and errors belong there
    // (unless they were sent somewhere already: `rigface --help > file`).
    const bool console = AttachConsole(ATTACH_PARENT_PROCESS);
    for (FILE *f : {stdout, stderr})
        if (console && (_fileno(f) < 0 || _get_osfhandle(_fileno(f)) < 0))
            std::freopen("CONOUT$", "w", f);
    // The sidetone and the key are timed in steps of a millisecond or two;
    // Windows wakes sleepers every 15.6 ms unless asked for better.
    timeBeginPeriod(1);
#endif
    if (const std::optional<int> status = rigface::audio_devices_child(argc, argv))
        return *status;
    return rigface::run_app(argc, argv);
}
