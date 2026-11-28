#include "jni_util.h"

#include <deque>
#include <mutex>

#include <sys/eventfd.h>
#include <unistd.h>

#include <android/looper.h>

namespace rigface::android {

namespace {

JavaVM *vm = nullptr;
jclass platform_class = nullptr;
jclass string_class = nullptr;
jmethodID string_from_bytes = nullptr, string_get_bytes = nullptr;
jstring utf8 = nullptr;

struct Detach {
    ~Detach() { vm->DetachCurrentThread(); }
};

// ---- the main thread's queue: an eventfd in its looper wakes it

int wake_fd = -1;
std::mutex queue_lock;
std::deque<std::function<void()>> queue;

int on_wake(int fd, int, void *)
{
    uint64_t count;
    (void)!read(fd, &count, sizeof count);
    std::deque<std::function<void()>> run;
    {
        std::lock_guard<std::mutex> g(queue_lock);
        run.swap(queue);
    }
    for (std::function<void()> &fn : run)
        fn();
    return 1;                              // keep listening
}

}  // namespace

JNIEnv *env()
{
    JNIEnv *e = nullptr;
    if (vm->GetEnv(reinterpret_cast<void **>(&e), JNI_VERSION_1_6) == JNI_OK)
        return e;
    vm->AttachCurrentThread(&e, nullptr);
    thread_local Detach detach;
    (void)detach;
    return e;
}

jclass platform()
{
    return platform_class;
}

jmethodID platform_method(const char *name, const char *signature)
{
    return env()->GetStaticMethodID(platform_class, name, signature);
}

bool threw()
{
    JNIEnv *e = env();
    if (!e->ExceptionCheck())
        return false;
    e->ExceptionDescribe();
    e->ExceptionClear();
    return true;
}

std::string str(jstring s)
{
    if (!s)
        return "";
    JNIEnv *e = env();
    auto bytes = static_cast<jbyteArray>(e->CallObjectMethod(s, string_get_bytes, utf8));
    if (threw() || !bytes)
        return "";
    const jsize n = e->GetArrayLength(bytes);
    std::string out(size_t(n), '\0');
    e->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte *>(out.data()));
    e->DeleteLocalRef(bytes);
    return out;
}

jstring jstr(const std::string &s)
{
    // not NewStringUTF: that wants Java's own variant of UTF-8, and text from
    // a DX cluster can be anything
    JNIEnv *e = env();
    jbyteArray bytes = e->NewByteArray(jsize(s.size()));
    e->SetByteArrayRegion(bytes, 0, jsize(s.size()), reinterpret_cast<const jbyte *>(s.data()));
    auto out = static_cast<jstring>(e->NewObject(string_class, string_from_bytes, bytes, utf8));
    e->DeleteLocalRef(bytes);
    return out;
}

void init_main()
{
    if (wake_fd >= 0)
        return;
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    ALooper *looper = ALooper_forThread();
    ALooper_acquire(looper);
    ALooper_addFd(looper, wake_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_wake, nullptr);
}

void post_main(std::function<void()> fn)
{
    {
        std::lock_guard<std::mutex> g(queue_lock);
        queue.push_back(std::move(fn));
    }
    const uint64_t one = 1;
    (void)!write(wake_fd, &one, sizeof one);
}

}  // namespace rigface::android

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM *jvm, void *)
{
    using namespace rigface::android;
    vm = jvm;
    JNIEnv *e = nullptr;
    if (vm->GetEnv(reinterpret_cast<void **>(&e), JNI_VERSION_1_6) != JNI_OK)
        return JNI_ERR;
    // looked up here, on a thread that has the app's class loader
    jclass c = e->FindClass("io/github/rigface/Platform");
    jclass s = e->FindClass("java/lang/String");
    if (!c || !s)
        return JNI_ERR;
    platform_class = static_cast<jclass>(e->NewGlobalRef(c));
    string_class = static_cast<jclass>(e->NewGlobalRef(s));
    string_from_bytes = e->GetMethodID(s, "<init>", "([BLjava/lang/String;)V");
    string_get_bytes = e->GetMethodID(s, "getBytes", "(Ljava/lang/String;)[B");
    utf8 = static_cast<jstring>(e->NewGlobalRef(e->NewStringUTF("UTF-8")));
    return JNI_VERSION_1_6;
}
