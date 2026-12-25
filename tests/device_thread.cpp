// The thread that a device and its backend live on. miniaudio's device is stood in for, so these tests need no output and no audio server.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#if defined(__linux__)
    #include <fstream>
    #include <iterator>
    #include <string>

    #include <unistd.h>
#endif

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>

    #include <combaseapi.h>
#endif

#include <miniaudio.h>

#include "vkm_audio/device.h"

#include "vkm_test/check.h"

namespace {

int threadNumber() {
    // A std::thread::id would not tell a new thread from one that has ended, whose id it may get.
    static std::atomic<int> s_last{0};
    thread_local const int t_own = ++s_last;
    return t_own;
}

struct Life {
    const ma_context*  backend = nullptr;
    int                maker   = 0;     ///< The thread's number.
    std::optional<int> releaser;
    bool               inCom   = true;  ///< On Windows, whether the releasing thread had entered COM.
};

struct StandIn {
    bool on = false;  ///< Set by a test. The suite's other tests are not affected, because each runs in a process of its own.

    std::mutex              lock;  ///< For all that follows.
    std::condition_variable answer;
    bool                    answers = true;   ///< While false, opening a device and stopping an open one wait, as on a server that has stopped answering.
    bool                    opens   = true;   ///< Whether a device can be opened.
    bool                    plugged = false;  ///< Whether the open device has its output.
    int                     waiting = 0;      ///< How many calls wait for an answer.
    int                     started = 0;      ///< How many devices were started.
    int                     logs    = 0;      ///< How many logs the library has made and not released.
    std::vector<Life>       lives;
};

StandIn g_miniaudio;

void waitForAnswer(std::unique_lock<std::mutex>& lock) {
    ++g_miniaudio.waiting;
    g_miniaudio.answer.wait(lock, [] { return g_miniaudio.answers; });
    --g_miniaudio.waiting;
}

bool waits() {
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    return g_miniaudio.waiting > 0;
}

void setAnswers(bool answers) {
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    g_miniaudio.answers = answers;
    g_miniaudio.answer.notify_all();
}

#if defined(__linux__)
using ThreadId = pid_t;

ThreadId ownThread() { return ::gettid(); }

bool sleeps(ThreadId thread) {
    std::ifstream file("/proc/self/task/" + std::to_string(thread) + "/stat");
    const std::string stat(std::istreambuf_iterator<char>(file), {});
    // The state follows the name, which is in parentheses and may hold any character.
    const size_t name = stat.rfind(')');
    return name != std::string::npos && stat.compare(name, 3, ") S") == 0;
}
#else
using ThreadId = int;

ThreadId ownThread() { return 0; }

// Windows tells no thread's state, so there close() may be answered before it waits.
bool sleeps(ThreadId) { return true; }
#endif

bool enteredCom() {
#if defined(_WIN32)
    APTTYPE          apartment{};
    APTTYPEQUALIFIER qualifier{};
    // A thread that never entered COM may still be told of an apartment, the one that another thread made.
    return CoGetApartmentType(&apartment, &qualifier) == S_OK && qualifier != APTTYPEQUALIFIER_IMPLICIT_MTA;
#else
    return true;
#endif
}

} // namespace

// The linker gives the library's calls of these functions to the __wrap_ ones, and calls of the __real_ ones to miniaudio (CMakeLists.txt).
extern "C" {

ma_result       __real_ma_context_init(const ma_backend backends[], ma_uint32 count, const ma_context_config* config, ma_context* backend);
ma_result       __real_ma_context_uninit(ma_context* backend);
ma_result       __real_ma_context_enumerate_devices(ma_context* backend, ma_enum_devices_callback_proc found, void* userData);
ma_result       __real_ma_device_init(ma_context* backend, const ma_device_config* config, ma_device* device);
void            __real_ma_device_uninit(ma_device* device);
ma_result       __real_ma_device_start(ma_device* device);
ma_result       __real_ma_device_stop(ma_device* device);
ma_device_state __real_ma_device_get_state(const ma_device* device);
ma_result       __real_ma_log_init(const ma_allocation_callbacks* allocation, ma_log* log);
void            __real_ma_log_uninit(ma_log* log);

ma_result __wrap_ma_context_init(const ma_backend backends[], ma_uint32 count, const ma_context_config* config, ma_context* backend) {
#if !defined(_WIN32)
    // On Windows the backend is the real one, which needs no output and enters COM.
    const bool real = !g_miniaudio.on;
#else
    const bool real = true;
#endif
    const ma_result result = real ? __real_ma_context_init(backends, count, config, backend) : MA_SUCCESS;
    if (!g_miniaudio.on || result != MA_SUCCESS) return result;
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    g_miniaudio.lives.push_back(Life{backend, threadNumber(), std::nullopt});
    return result;
}

ma_result __wrap_ma_context_uninit(ma_context* backend) {
    if (g_miniaudio.on) {
        const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
        // Two backends may have had the same address, one after the other.
        for (Life& life : g_miniaudio.lives) {
            if (life.backend != backend || life.releaser) continue;
            life.releaser = threadNumber();
            life.inCom    = enteredCom();
        }
#if !defined(_WIN32)
        return MA_SUCCESS;
#endif
    }
    return __real_ma_context_uninit(backend);
}

ma_result __wrap_ma_context_enumerate_devices(ma_context* backend, ma_enum_devices_callback_proc found, void* userData) {
    if (!g_miniaudio.on) return __real_ma_context_enumerate_devices(backend, found, userData);
    const ma_device_info output{};
    found(backend, ma_device_type_playback, &output, userData);
    return MA_SUCCESS;
}

ma_result __wrap_ma_device_init(ma_context* backend, const ma_device_config* config, ma_device* device) {
    if (!g_miniaudio.on) return __real_ma_device_init(backend, config, device);
    std::unique_lock<std::mutex> lock(g_miniaudio.lock);
    waitForAnswer(lock);
    g_miniaudio.plugged = g_miniaudio.opens;
    return g_miniaudio.opens ? MA_SUCCESS : MA_ERROR;
}

void __wrap_ma_device_uninit(ma_device* device) {
    if (!g_miniaudio.on) __real_ma_device_uninit(device);
}

ma_result __wrap_ma_device_start(ma_device* device) {
    if (!g_miniaudio.on) return __real_ma_device_start(device);
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    ++g_miniaudio.started;
    return MA_SUCCESS;
}

ma_result __wrap_ma_device_stop(ma_device* device) {
    if (!g_miniaudio.on) return __real_ma_device_stop(device);
    std::unique_lock<std::mutex> lock(g_miniaudio.lock);
    if (g_miniaudio.plugged) waitForAnswer(lock);
    return MA_SUCCESS;
}

ma_device_state __wrap_ma_device_get_state(const ma_device* device) {
    if (!g_miniaudio.on) return __real_ma_device_get_state(device);
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    return g_miniaudio.plugged ? ma_device_state_started : ma_device_state_stopped;
}

ma_result __wrap_ma_log_init(const ma_allocation_callbacks* allocation, ma_log* log) {
    const ma_result result = __real_ma_log_init(allocation, log);
    if (!g_miniaudio.on || result != MA_SUCCESS) return result;
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    ++g_miniaudio.logs;
    return result;
}

void __wrap_ma_log_uninit(ma_log* log) {
    if (g_miniaudio.on) {
        const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
        --g_miniaudio.logs;
    }
    __real_ma_log_uninit(log);
}

} // extern "C"

namespace {

template <typename Fact>
bool seen(Vkm::Audio::Device& device, const Fact& fact) {
    device.update();
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    return fact();
}

bool allReleased() {
    const auto released = [](const Life& life) { return life.releaser.has_value(); };
    return std::all_of(g_miniaudio.lives.begin(), g_miniaudio.lives.end(), released);
}

void checkLives(size_t count) {
    const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
    CHECK(g_miniaudio.lives.size() == count);
    CHECK(allReleased());
    CHECK(g_miniaudio.logs == 0);
    for (const Life& life : g_miniaudio.lives) {
        CHECK(life.releaser.value_or(0) == life.maker);
        CHECK(life.inCom);
        CHECK(life.maker != threadNumber());
    }
}

} // namespace

TEST("a thread that makes a backend also releases it, when no device opens, one is lost or the mixer closes") {
    g_miniaudio.on    = true;
    g_miniaudio.opens = false;
    Vkm::Audio::Device device;
    REQUIRE(device.open());
    WAIT_FOR(seen(device, [] { return g_miniaudio.lives.size() == 1 && allReleased(); }));
    {
        const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
        g_miniaudio.opens = true;
    }
    WAIT_FOR(seen(device, [] { return g_miniaudio.started == 1; }));
    {
        const std::lock_guard<std::mutex> lock(g_miniaudio.lock);
        g_miniaudio.plugged = false;
    }
    WAIT_FOR(seen(device, [] { return g_miniaudio.started == 2; }));
    device.close();
    checkLives(3);
}

TEST("a thread that makes a backend also releases it, and the log, when close() has to wait for it or lets go of it") {
    g_miniaudio.on = true;
    size_t count = 0;
    // close() waits for the attempt that is running, or for the stop of a device that was started.
    for (const bool opening : {true, false}) {
        for (const bool past : {true, false}) {
            Vkm::Audio::Device device;
            if (opening) setAnswers(false);
            const int started = g_miniaudio.started;
            REQUIRE(device.open());
            ++count;
            if (opening) {
                WAIT_FOR(seen(device, [] { return g_miniaudio.waiting > 0; }));
            } else {
                WAIT_FOR(seen(device, [started] { return g_miniaudio.started > started; }));
            }
            setAnswers(false);

            std::atomic<bool> closing{false};
            std::thread answering;
            if (!past) {
                answering = std::thread([&closing, closer = ownThread()] {
                    WAIT_FOR(closing && waits() && sleeps(closer));
                    setAnswers(true);
                });
            }
            closing = true;
            device.close();
            if (answering.joinable()) answering.join();
            setAnswers(true);
            // What close() let go of ends once the server answers, its log too.
            WAIT_FOR(seen(device, [] { return allReleased() && g_miniaudio.logs == 0; }));
            checkLives(count);
        }
    }
}
