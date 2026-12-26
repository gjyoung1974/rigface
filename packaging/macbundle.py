#!/usr/bin/env python3
"""Make Rigface.app self-contained (called by build-macapp.sh).

Copies into the bundle the GStreamer plugins and GIO module rigface uses and
every non-system library they and the program need, rewrites each one's
library paths to point inside the bundle, adds the data files GTK reads, and
signs every binary. Prints the oldest macOS the result runs on.

    macbundle.py Rigface.app [codesign identity, default "-" = ad hoc]
"""
import glob
import os
import re
import shutil
import subprocess
import sys

# What rigface's pipelines and device lists use; the Mac's own plugins are
# never loaded, so a missing one here is a missing element at run time.
GST_PLUGINS = ["coreelements", "app", "audioconvert", "audioresample", "audiofx", "autodetect",
               "osxaudio", "udp"]
SCHEMAS = ["org.gtk.gtk4.Settings.*.xml", "org.gnome.desktop.interface.gschema.xml",
           "org.gnome.desktop.enums.xml"]
LIBS = "@executable_path/../Frameworks/"


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def die(why):
    sys.exit("macbundle: " + why)


def is_system(path):
    return path.startswith(("/usr/lib/", "/System/"))


def needed(path):
    """The libraries a Mach-O file names, without its own name."""
    own = run("otool", "-D", path).splitlines()[1:]
    names = [l.strip().split(" (compatibility")[0] for l in run("otool", "-L", path).splitlines()[1:]]
    return [n for n in names if n not in own]


def load_commands(path):
    """(rpaths, minimum macOS as a tuple) of a Mach-O file."""
    text = run("otool", "-l", path)
    rpaths = re.findall(r"cmd LC_RPATH\n\s*cmdsize \d+\n\s*path (.+?) \(offset", text)
    minos = [tuple(int(x) for x in m.split(".")) for m in re.findall(r"\n\s*minos (\S+)", text)]
    minos += [tuple(int(x) for x in m.split("."))
              for m in re.findall(r"cmd LC_VERSION_MIN_MACOSX\n\s*cmdsize \d+\n\s*version (\S+)", text)]
    return rpaths, max(minos, default=(0,))


def resolve(name, user, prefix):
    """The file a library name stands for, as seen from the file `user`."""
    here = os.path.dirname(user)
    if name.startswith("@rpath/"):
        places = load_commands(user)[0] + [here, prefix + "/lib"]
        tries = [os.path.join(p.replace("@loader_path", here).replace("@executable_path", here),
                              name[7:]) for p in places]
    elif name.startswith(("@loader_path/", "@executable_path/")):
        tries = [os.path.join(here, name.split("/", 1)[1])]
    else:
        tries = [name]
    for t in tries:
        if os.path.exists(t):
            return os.path.realpath(t)
    die(f"{user} needs {name}, which was not found")


def main():
    app = sys.argv[1].rstrip("/")
    identity = sys.argv[2] if len(sys.argv) > 2 else "-"
    prefix = run("brew", "--prefix").strip() if shutil.which("brew") else "/opt/homebrew"
    macos, res, fw = app + "/Contents/MacOS", app + "/Contents/Resources", app + "/Contents/Frameworks"
    for d in (fw, res + "/lib/gstreamer-1.0", res + "/lib/gio/modules", res + "/lib/gdk-pixbuf-2.0",
              res + "/share/glib-2.0/schemas", res + "/share/icons", res + "/etc", res + "/licenses"):
        os.makedirs(d, exist_ok=True)

    # bundled file -> the file it was copied from (whose directory @loader_path means)
    origin = {macos + "/rigface": os.path.realpath("build/rigface"),
              macos + "/rigface-sim": os.path.realpath("build/rigface-sim")}

    def take(src, dest_dir):
        if not os.path.exists(src):
            return False
        dest = os.path.join(dest_dir, os.path.basename(src))
        shutil.copyfile(src, dest)
        os.chmod(dest, 0o755)
        origin[dest] = os.path.realpath(src)
        return True

    plugins = run("pkg-config", "--variable=pluginsdir", "gstreamer-1.0").strip()
    for p in GST_PLUGINS:
        if not take(f"{plugins}/libgst{p}.dylib", res + "/lib/gstreamer-1.0"):
            die(f"GStreamer plugin {p} is not installed (brew install gstreamer)")
    # GIO: only the TLS backend, for the POTA spots feed over HTTPS; the
    # directory also keeps GIO from loading modules installed on the Mac.
    if not any(take(f"{prefix}/lib/gio/modules/libgiognutls{ext}", res + "/lib/gio/modules")
               for ext in (".so", ".dylib")):
        print("warning: no GIO TLS module (brew install glib-networking): "
              "no POTA spots in this app", file=sys.stderr)

    # --- every library those need, into Contents/Frameworks under the name asked for
    names = {}                              # real file -> name in Frameworks
    change = {}                             # bundled file -> [(name as written, new name)]
    queue = list(origin)
    while queue:
        f = queue.pop()
        change[f] = []
        for name in needed(f):
            if is_system(name):
                continue
            real = resolve(name, origin[f], prefix)
            if real not in names:
                base = os.path.basename(name)
                if base in names.values():
                    die(f"two different libraries are called {base}")
                names[real] = base
                dest = os.path.join(fw, base)
                shutil.copyfile(real, dest)
                os.chmod(dest, 0o755)
                origin[dest] = real
                queue.append(dest)
            change[f].append((name, LIBS + names[real]))

    newest = (0,)
    for f, changes in change.items():
        rpaths, minos = load_commands(f)
        newest = max(newest, minos)
        args = []
        if f.startswith(fw + "/"):
            args += ["-id", LIBS + os.path.basename(f)]
        for old, new in changes:
            args += ["-change", old, new]
        for r in dict.fromkeys(rpaths):     # no path of the build machine stays behind
            args += ["-delete_rpath", r]
        if args:
            subprocess.run(["install_name_tool", *args, f], check=True, capture_output=True)
        left = [n for n in needed(f) if not is_system(n) and not n.startswith(LIBS)]
        if left:
            die(f"{f} still refers to {left}")

    # --- what GTK and GLib read at run time
    for pattern in SCHEMAS:
        for s in glob.glob(f"{prefix}/share/glib-2.0/schemas/{pattern}"):
            shutil.copy(s, res + "/share/glib-2.0/schemas/")
    run("glib-compile-schemas", res + "/share/glib-2.0/schemas")
    # no image loaders besides gdk-pixbuf's built-in ones: GTK draws its own SVG
    open(res + "/lib/gdk-pixbuf-2.0/loaders.cache", "w").close()
    adwaita = os.path.realpath(prefix + "/share/icons/Adwaita")
    if os.path.isdir(adwaita + "/symbolic"):   # the symbolic set GTK's widgets use
        os.makedirs(res + "/share/icons/Adwaita", exist_ok=True)
        shutil.copy(adwaita + "/index.theme", res + "/share/icons/Adwaita/")
        shutil.copytree(adwaita + "/symbolic", res + "/share/icons/Adwaita/symbolic",
                        symlinks=False, dirs_exist_ok=True)
    if os.path.exists(prefix + "/share/icons/hicolor/index.theme"):
        os.makedirs(res + "/share/icons/hicolor", exist_ok=True)
        shutil.copy(prefix + "/share/icons/hicolor/index.theme", res + "/share/icons/hicolor/")
    # certificate authorities for HTTPS: the TLS library's own path is the build machine's
    for ca in (prefix + "/etc/ca-certificates/cert.pem", "/etc/ssl/cert.pem"):
        if os.path.exists(ca):
            shutil.copyfile(ca, res + "/etc/cert.pem")
            break

    # --- the licences of what was copied (mostly LGPL), from each Homebrew keg
    for real in sorted(origin.values()):
        m = re.match(r"(.*/Cellar/([^/]+)/[^/]+)/", real)
        if not m:
            continue
        for lic in glob.glob(m.group(1) + "/COPYING*") + glob.glob(m.group(1) + "/LICEN[SC]E*"):
            if os.path.isfile(lic):
                os.makedirs(f"{res}/licenses/{m.group(2)}", exist_ok=True)
                shutil.copy(lic, f"{res}/licenses/{m.group(2)}/")

    # --- sign: changing the paths voided each signature, and arm64 runs nothing unsigned
    sign = ["codesign", "--force", "-s", identity]
    if identity != "-":
        sign += ["--timestamp", "--options", "runtime"]
    for f in sorted(change):
        if f != macos + "/rigface":         # the main program is signed with the bundle
            subprocess.run([*sign, f], check=True, capture_output=True)

    print(f"{len(names)} libraries, {len(GST_PLUGINS)} GStreamer plugins", file=sys.stderr)
    # Homebrew builds for a major version of macOS, whatever point release its
    # own machines ran: the major version is what the app needs.
    print(f"{newest[0]}.0")


if __name__ == "__main__":
    main()
