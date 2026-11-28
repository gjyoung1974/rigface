// What the Android files share: the way to Kotlin and to the main thread.
#pragma once

#include <functional>
#include <string>

#include <jni.h>

namespace rigface::android {

/// This thread's JNI environment; a thread of ours is attached on first use
/// and detached when it ends.
JNIEnv *env();

/// io.github.rigface.Platform: what only the Android framework can tell or
/// do (sound devices, permissions, USB, HTTPS). Its methods are static, and
/// may be called from any thread.
jclass platform();
jmethodID platform_method(const char *name, const char *signature);
/// True (and the exception cleared and logged) if the last call threw.
bool threw();

std::string str(jstring s);
/// Any bytes: what is not UTF-8 becomes U+FFFD.
jstring jstr(const std::string &s);

/// Call once, on the main thread, before post_main().
void init_main();
/// Run fn on the main thread, soon; callable from any thread.
void post_main(std::function<void()> fn);

}  // namespace rigface::android
