// A playback device that is opened, lost and found again. Where no PulseAudio server of a test's own can run, these tests are skipped, or fail if VKM_AUDIO_DEVICE_REQUIRED is 1.

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(__linux__)
    #include <csignal>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/prctl.h>
    #include <sys/resource.h>
    #include <sys/socket.h>
    #include <sys/un.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"

#include "vkm_audio/device.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "mixing.h"

// GCC and Clang each have their own way to say that ThreadSanitizer is built in.
#if defined(__SANITIZE_THREAD__)
    #define VKM_AUDIO_TEST_THREAD_SANITIZER
#elif defined(__has_feature)
    #if __has_feature(thread_sanitizer)
        #define VKM_AUDIO_TEST_THREAD_SANITIZER
    #endif
#endif

#if defined(__linux__)

namespace {

namespace fs = std::filesystem;

using Clock = std::chrono::steady_clock;

using Vkm::Audio::CLOSE_LIMIT;
using Vkm::Audio::REOPEN_INTERVAL;
using Vkm::Audio::UNPULLED_LIMIT;

constexpr std::chrono::milliseconds PAUSE{5};  ///< How long a test rests after each frame.

Vkm::Audio::Clip tone(float seconds) { return Mixing::tone(380.0f, seconds, 0.025f); }

class ShortFolder {
    public:
        ShortFolder() {
            std::string name = (fs::temp_directory_path() / "vkm_audio_XXXXXX").string();
            if (::mkdtemp(name.data()) == nullptr) {
                throw std::system_error(errno, std::generic_category(), name);
            }
            m_path = name;
        }
        ~ShortFolder() {
            std::error_code ec;
            fs::remove_all(m_path, ec);
        }

        ShortFolder(const ShortFolder& other) = delete;
        ShortFolder& operator=(const ShortFolder& other) = delete;

        ShortFolder(ShortFolder && other) = delete;
        ShortFolder& operator=(ShortFolder && other) = delete;

        const fs::path& path() const { return m_path; }

    private:
        fs::path m_path;  ///< In the system's temporary folder, because a socket's path may have at most 107 characters.
};

fs::path findOnPath(const std::string& name) {
    const char* path    = std::getenv("PATH");
    std::string folders = path ? path : "";
    for (size_t at = 0; at <= folders.size();) {
        const size_t end = std::min(folders.find(':', at), folders.size());
        const fs::path candidate = fs::path(folders.substr(at, end - at)) / name;
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        at = end + 1;
    }
    return {};
}

bool runToEnd(const fs::path& program, const std::vector<std::string>& args) {
    std::vector<char*> argv = {const_cast<char*>(program.c_str())};
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    const pid_t child = ::fork();
    if (child == 0) {
        ::execv(program.c_str(), argv.data());
        ::_exit(127);
    }
    int status = 0;
    const bool ended = child > 0 && ::waitpid(child, &status, 0) == child;
    return ended && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

sockaddr_un unixAddress(const fs::path& socket) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    socket.string().copy(address.sun_path, sizeof(address.sun_path) - 1);
    return address;
}

bool listens(const fs::path& socket) {
    // The socket's file appears before the server takes calls at it.
    const int caller = ::socket(AF_UNIX, SOCK_STREAM, 0);
    const sockaddr_un address = unixAddress(socket);
    const bool taken = ::connect(caller, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    ::close(caller);
    return taken;
}

enum class Output : uint8_t {
    Sink,  ///< One sink, which discards what it plays.
    None,  ///< No sink.
};

class Server {
    public:
        Server(fs::path program, fs::path socket)
            : m_program(std::move(program))
            , m_socket(std::move(socket))
        {
        }
        ~Server() { kill(); }

        Server(const Server& other) = delete;
        Server& operator=(const Server& other) = delete;

        Server(Server && other) = delete;
        Server& operator=(Server && other) = delete;

        bool start(Output output) {
            const fs::path logFile = Vkm::Test::scratch() / "server.log";
            const std::string socket   = "socket=" + m_socket.string();
            const std::string protocol = "module-native-protocol-unix " + socket + " auth-anonymous=1";
            const std::string log      = "--log-target=file:" + logFile.string();
            // Built before the fork, because in a process with threads the child may not allocate.
            std::vector<const char*> args = {
                "pulseaudio",
                "-n",
                "--daemonize=no",
                "--use-pid-file=no",
                "--system=no",
                "--exit-idle-time=-1",
                "--disable-shm=yes",
                log.c_str(),
            };
            if (output == Output::Sink) args.insert(args.end(), {"-L", "module-null-sink"});
            args.insert(args.end(), {"-L", protocol.c_str(), nullptr});
            m_pid = ::fork();
            if (m_pid == 0) {
                ::prctl(PR_SET_PDEATHSIG, SIGKILL);
                const int none = ::open("/dev/null", O_RDWR);
                ::dup2(none, STDIN_FILENO);
                ::dup2(none, STDOUT_FILENO);
                ::dup2(none, STDERR_FILENO);
                ::execv(m_program.c_str(), const_cast<char* const*>(args.data()));
                ::_exit(127);
            }
            bool ended = false;
            const auto up = [&] {
                ended = ::waitpid(m_pid, nullptr, WNOHANG) != 0;
                return ended || listens(m_socket);
            };
            WAIT_FOR(up());
            if (ended) m_pid = -1;
            return !ended;
        }

        void pause() { ::kill(m_pid, SIGSTOP); }

        void resume() { ::kill(m_pid, SIGCONT); }

        void kill() {
            if (m_pid <= 0) return;
            ::kill(m_pid, SIGKILL);
            ::waitpid(m_pid, nullptr, 0);
            m_pid = -1;
            std::error_code ec;
            fs::remove(m_socket, ec);
        }

    private:
        fs::path m_program;
        fs::path m_socket;
        pid_t    m_pid = -1;
};

int listenAt(const fs::path& socket) {
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    const sockaddr_un address = unixAddress(socket);
    const auto* named = reinterpret_cast<const sockaddr*>(&address);
    if (::bind(listener, named, sizeof(address)) == 0 && ::listen(listener, 4) == 0) return listener;
    ::close(listener);
    return -1;
}

class HangUp {
    public:
        explicit HangUp(const fs::path& socket)
            : m_socket(socket)
            , m_listener(listenAt(socket))
        {
            m_taker = std::thread([this] {
                while (m_listener >= 0 && !m_done) {
                    pollfd waiting{m_listener, POLLIN, 0};
                    if (::poll(&waiting, 1, 50) <= 0) continue;
                    const int call = ::accept(m_listener, nullptr, nullptr);
                    if (call < 0) continue;
                    ::close(call);
                    ++m_calls;
                }
            });
        }

        ~HangUp() {
            m_done = true;
            m_taker.join();
            if (m_listener >= 0) ::close(m_listener);
            std::error_code ec;
            fs::remove(m_socket, ec);
        }

        HangUp(const HangUp& other) = delete;
        HangUp& operator=(const HangUp& other) = delete;

        HangUp(HangUp && other) = delete;
        HangUp& operator=(HangUp && other) = delete;

        bool listening() const { return m_listener >= 0; }

        int calls() const { return m_calls; }

    private:
        fs::path          m_socket;
        int               m_listener = -1;
        std::atomic<bool> m_done{false};
        std::atomic<int>  m_calls{0};
        std::thread       m_taker;
};

class Silence {
    public:
        explicit Silence(const fs::path& socket)
            : m_socket(socket)
            , m_listener(listenAt(socket))
        {
        }

        ~Silence() {
            ::close(m_listener);
            std::error_code ec;
            fs::remove(m_socket, ec);
        }

        Silence(const Silence& other) = delete;
        Silence& operator=(const Silence& other) = delete;

        Silence(Silence && other) = delete;
        Silence& operator=(Silence && other) = delete;

        bool listening() const { return m_listener >= 0; }

        bool asked() const {
            // The connection is never accepted, so the caller waits in the backlog until the socket closes.
            pollfd waiting{m_listener, POLLIN, 0};
            return ::poll(&waiting, 1, 0) > 0;
        }

    private:
        fs::path m_socket;
        int      m_listener = -1;
};

void isolate(const fs::path& socket) {
    const fs::path runtime = Vkm::Test::scratch() / "runtime";
    fs::create_directories(runtime);
    fs::permissions(runtime, fs::perms::owner_all);
    // Only the server at this socket may answer. miniaudio could otherwise fall back to the user's own servers, or to ALSA, and open the machine's real output.
    ::setenv("HOME", Vkm::Test::scratch().c_str(), 1);
    ::setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
    ::setenv("PULSE_RUNTIME_PATH", (Vkm::Test::scratch() / "pulse").c_str(), 1);
    ::setenv("PULSE_SERVER", ("unix:" + socket.string()).c_str(), 1);
    // The user's own server has its name on the session bus.
    ::setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    ::setenv("ALSA_CONFIG_PATH", "/nonexistent", 1);
    ::setenv("JACK_NO_START_SERVER", "1", 1);
    ::setenv("JACK_DEFAULT_SERVER", "vkm_audio_test", 1);
}

std::ptrdiff_t threads() {
    return std::distance(fs::directory_iterator("/proc/self/task"), fs::directory_iterator());
}

bool sleeps(pid_t thread) {
    std::ifstream file("/proc/self/task/" + std::to_string(thread) + "/stat");
    const std::string stat(std::istreambuf_iterator<char>(file), {});
    // The state follows the name, which is in parentheses and may hold any character.
    const size_t name = stat.rfind(')');
    return name != std::string::npos && stat.compare(name, 3, ") S") == 0;
}

[[noreturn]] void missing(const std::string& reason) {
    Vkm::Test::missingDevice("VKM_AUDIO_DEVICE_REQUIRED", reason);
}

class Stage {
    public:
        Stage() : m_server(pulseaudio(), m_socket) { isolate(m_socket); }
        ~Stage() = default;

        Stage(const Stage& other) = delete;
        Stage& operator=(const Stage& other) = delete;

        Stage(Stage && other) = delete;
        Stage& operator=(Stage && other) = delete;

        void start(Output output = Output::Sink) {
            if (!m_server.start(output)) missing("pulseaudio here starts no server of a test's own");
        }

        Server& server() { return m_server; }

        const fs::path& socket() const { return m_socket; }

    private:
        static fs::path pulseaudio() {
            const fs::path program = findOnPath("pulseaudio");
            if (program.empty()) missing("no pulseaudio on the path to run a server of a test's own");
            return program;
        }

    private:
        ShortFolder m_folder;
        fs::path    m_socket = m_folder.path() / "native";
        Server      m_server;
};

Vkm::Audio::VoiceParams quiet(bool loop) {
    Vkm::Audio::VoiceParams params;
    params.spatial = false;
    params.volume  = 0.05f;
    params.loop    = loop;
    return params;
}

class Frames {
    public:
        explicit Frames(Vkm::Audio::Device& device, std::function<void()> each = [] {})
            : m_device(device)
            , m_each(std::move(each))
        {
        }

        ~Frames() = default;

        Frames(const Frames& other) = delete;
        Frames& operator=(const Frames& other) = delete;

        Frames(Frames && other) = delete;
        Frames& operator=(Frames && other) = delete;

        bool next() {
            const Clock::time_point before = Clock::now();
            m_device.update();
            m_each();
            const Clock::time_point after = Clock::now();
            std::this_thread::sleep_for(PAUSE);
            m_calls  += after - before;
            m_pauses += Clock::now() - after;
            // So that a wait can run frames: WAIT_FOR(frames.next() && ...).
            return true;
        }

        void run(std::chrono::milliseconds span) {
            const Clock::time_point end = Clock::now() + span;
            while (Clock::now() < end) next();
        }

        // A slow machine makes both longer, and a call that waits only the calls.
        bool prompt() const { return m_calls < m_pauses; }

    private:
        Vkm::Audio::Device&   m_device;
        std::function<void()> m_each;  ///< Called in each frame, after update().
        Clock::duration       m_calls{0};
        Clock::duration       m_pauses{0};
};

Vkm::Audio::VoiceId openPlaying(Vkm::Audio::Device& device) {
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId loop = device.play(tone(1.0f), quiet(true));
    Frames frames(device);
    WAIT_FOR(frames.next() && device.isPlaying());
    WAIT_FOR(frames.next() && device.voiceCursor(loop) > 0.0f);
    return loop;
}

} // namespace

#endif

TEST("a mixer with no device keeps its loops, tries again and plays them once a server comes") {
#if !defined(__linux__)
    Vkm::Test::skip("a server comes here under PulseAudio, which needs Linux");
#else
    Stage stage;
    Vkm::Audio::Device device;
    Frames frames(device);
    Vkm::Audio::VoiceId loop = 0;
    {
        // A socket that hangs up on each attempt and counts them.
        const HangUp hangUp(stage.socket());
        REQUIRE(hangUp.listening());
        const Clock::time_point opened = Clock::now();
        REQUIRE(device.open());
        const Vkm::Audio::VoiceId early = device.play(tone(1.0f), quiet(false));
        CHECK(early != 0u);
        loop = device.play(tone(1.0f), quiet(true));
        CHECK(loop != 0u);
        device.stopVoice(device.play(tone(1.0f), quiet(true)));

        // The one-shot is let go, the stopped loop is gone although no mix faded it out, and the other loop is kept.
        WAIT_FOR(frames.next() && hangUp.calls() == 3);
        CHECK(Clock::now() - opened >= 2 * REOPEN_INTERVAL);
        CHECK(!device.isPlaying());
        CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
        CHECK(!device.isVoiceActive(early));
        CHECK(device.voiceCount() == 1u);
        CHECK(device.isVoiceActive(loop));
        CHECK(device.voiceCursor(loop) == 0.0f);
        CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
    }

    stage.start();
    WAIT_FOR(frames.next() && device.isPlaying());
    CHECK(Vkm::Test::countInLog("Audio device open (PulseAudio") == 1);
    WAIT_FOR(frames.next() && device.voiceCursor(loop) > 0.0f);
    CHECK(device.play(tone(1.0f), quiet(false)) != 0u);
#endif
}

TEST("a sound asked for while the first device opens is heard once it has opened") {
#if !defined(__linux__)
    Vkm::Test::skip("a device opens here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId shot = device.play(tone(4.0f), quiet(false));
    REQUIRE(shot != 0u);
    Frames frames(device);
    WAIT_FOR(frames.next() && device.isPlaying());
    WAIT_FOR(frames.next() && device.voiceCursor(shot) > 0.0f);
    CHECK(device.isVoiceActive(shot));
#endif
}

TEST("open() and update() do not wait for a silent server, and the device plays once it answers") {
#if !defined(__linux__)
    Vkm::Test::skip("a server stops answering here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    stage.server().pause();

    // The server answers nothing until it goes on below, so a call that waited for it would never return.
    Vkm::Audio::Device device;
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId loop = device.play(tone(1.0f), quiet(true));
    const Vkm::Audio::VoiceId shot = device.play(tone(1.0f), quiet(false));
    CHECK(loop != 0u);
    CHECK(shot != 0u);
    // The log says so once, and the one-shot that waited is let go.
    Frames frames(device);
    const auto said = [] { return Vkm::Test::countInLog("opening one waits on its audio server"); };
    WAIT_FOR(frames.next() && said() > 0);
    frames.run(std::chrono::seconds(1));
    CHECK(said() == 1);
    CHECK(frames.prompt());
    CHECK(!device.isPlaying());
    CHECK(!device.isVoiceActive(shot));

    stage.server().resume();
    WAIT_FOR(frames.next() && device.isPlaying());
    WAIT_FOR(frames.next() && device.voiceCursor(loop) > 0.0f);
#endif
}

TEST("a lost device is opened again without the caller waiting, and the sounds play on") {
#if !defined(__linux__)
    Vkm::Test::skip("a device is lost here under a PulseAudio server of the test's own, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);
    CHECK(Vkm::Test::countInLog("Audio device open (PulseAudio") == 1);
    const Vkm::Audio::VoiceId shot = device.play(tone(2.0f), quiet(false));
    CHECK(shot != 0u);
    // Every frame also asks for a silent sound.
    const auto ask = [&device, clip = tone(0.02f)] {
        Vkm::Audio::VoiceParams once = quiet(false);
        once.volume = 0.0f;
        device.play(clip, once);
    };
    Frames frames(device, ask);
    WAIT_FOR(frames.next() && device.voiceCursor(shot) > 0.0f);

    // In the server's place comes a socket that keeps every new connection waiting. A one-shot asked for before the loss is noticed must never be heard.
    stage.server().kill();
    const Vkm::Audio::VoiceId unheard     = device.play(tone(1.0f), quiet(false));
    const Vkm::Audio::VoiceId unheardLoop = device.play(tone(1.0f), quiet(true));
    CHECK(unheard != 0u);
    CHECK(unheardLoop != 0u);
    {
        const Silence silence(stage.socket());
        REQUIRE(silence.listening());
        WAIT_FOR(frames.next() && silence.asked());
        // The attempt waits on the socket until the end of this block. These frames are timed apart from the many before them, which would hide a wait. They are too few for UNPULLED_LIMIT, so nothing is logged yet.
        Frames opening(device, ask);
        for (int i = 0; i < 20; ++i) opening.next();
        CHECK(opening.prompt());
        CHECK(Vkm::Test::countInLog("No audio device plays") == 0);
        CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
    }
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("No audio device plays") > 0);
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    CHECK(device.isVoiceActive(shot));
    CHECK(!device.isVoiceActive(unheard));
    CHECK(device.isVoiceActive(unheardLoop));
    const float frozen = device.voiceCursor(loop);

    // While the device is lost, a one-shot is refused, and a loop waits.
    CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
    const Vkm::Audio::VoiceId waiting = device.play(tone(1.0f), quiet(true));
    CHECK(waiting != 0u);

    // After the first failure, miniaudio's own lines are not logged as warnings.
    const int said = Vkm::Test::countInLog("miniaudio: ");
    frames.run(2 * REOPEN_INTERVAL + std::chrono::milliseconds(REOPEN_INTERVAL) / 4);
    CHECK(Vkm::Test::countInLog("miniaudio: ") == said);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);

    // On this server a new stream fills its buffer and then asks for nothing for two seconds.
    stage.start();
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("open again") > 0);
    // These frames ask for no silent sounds, which would pile up to the voice limit on a slow machine.
    Frames hearing(device);
    WAIT_FOR(hearing.next() && device.voiceCursor(loop) != frozen);
    WAIT_FOR(hearing.next() && device.voiceCursor(waiting) > 0.0f);
    WAIT_FOR(hearing.next() && device.voiceCursor(unheardLoop) > 0.0f);
    WAIT_FOR(hearing.next() && !device.isVoiceActive(shot));
    CHECK(device.isVoiceActive(loop));

    // A device has played since the last loss, so a new one is logged again.
    stage.server().kill();
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("No audio device plays") == 2);
    CHECK(Vkm::Test::countInLog("was lost") == 2);
    device.close();
#endif
}

TEST("a sound asked for as the server goes away is dropped and not played late") {
#if !defined(__linux__)
    Vkm::Test::skip("a server goes and comes back here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // The server restarts, and no frame runs to notice the loss.
    stage.server().kill();
    const Vkm::Audio::VoiceId unheard = device.play(tone(1.0f), quiet(false));
    CHECK(unheard != 0u);
    stage.start();
    std::this_thread::sleep_for(UNPULLED_LIMIT + std::chrono::seconds(1));
    CHECK(Vkm::Test::countInLog("was lost") == 0);
    const float frozen = device.voiceCursor(loop);

    // The frames now notice the loss, let the one-shot go, and only then open a device again.
    Frames frames(device);
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("open again") > 0);
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    // Each attempt makes a new backend, so none fails on a connection to the old server.
    CHECK(Vkm::Test::countInLog("No audio device plays") == 0);
    CHECK(!device.isVoiceActive(unheard));
    WAIT_FOR(frames.next() && device.voiceCursor(loop) != frozen);
    CHECK(device.isVoiceActive(loop));
#endif
}

TEST("close() waits at most CLOSE_LIMIT for a server that does not answer") {
#if !defined(__linux__)
    Vkm::Test::skip("a server stops answering here under PulseAudio, which needs Linux");
#else
    // The server is stopped but not gone, so the next call into it waits: the attempt to open again once the loss is noticed, or else the stop of the device. The server answers while close() waits, or is killed after it has returned.
    for (const bool seen : {true, false}) {
        for (const bool past : {false, true}) {
            const std::ptrdiff_t before = threads();
            Stage stage;
            stage.start();
            const int losses = Vkm::Test::countInLog("was lost");
            const int said   = Vkm::Test::countInLog("lets go");
            Vkm::Audio::Device device;
            openPlaying(device);

            stage.server().pause();
            Frames frames(device);
            if (seen) WAIT_FOR(frames.next() && Vkm::Test::countInLog("was lost") > losses);
            std::atomic<bool> closing{false};
            std::atomic<bool> answered{false};
            std::thread answering;
            if (!past) {
                answering = std::thread([&, closer = ::gettid()] {
                    WAIT_FOR(closing && sleeps(closer));
                    answered = true;
                    stage.server().resume();
                });
            }
            closing = true;
            const Clock::time_point start = Clock::now();
            device.close();
            const Clock::duration took = Clock::now() - start;
            if (past) {
                CHECK(took >= CLOSE_LIMIT);
            } else {
                CHECK(answered);
                answering.join();
            }
            const int lines = Vkm::Test::countInLog("[AUDIO]");
            CHECK(lines > 0);
            CHECK(Vkm::Test::countInLog("lets go") == said + (past ? 1 : 0));
            stage.server().kill();
            // What close() let go of ends once its server is gone, and logs nothing more.
            WAIT_FOR(threads() == before);
            CHECK(Vkm::Test::countInLog("[AUDIO]") == lines);
        }
    }
#endif
}

TEST("a voice's volume and occlusion may change in every frame while a device plays it") {
#if !defined(__linux__)
    Vkm::Test::skip("a device opens here under PulseAudio, which needs Linux");
#else
    // ThreadSanitizer fails this test when the two threads race.
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);
    Vkm::Audio::VoiceParams params = quiet(true);
    int frame = 0;
    Frames frames(device, [&] {
        params.occlusion = static_cast<float>(frame % 50) / 50.0f;
        params.volume    = 0.05f - 0.04f * params.occlusion;
        device.updateVoice(loop, params);
        ++frame;
    });
    WAIT_FOR(frames.next() && frame >= 100);
#endif
}

TEST("a device that opens but never plays is tried again, and each change is logged once") {
#if !defined(__linux__)
    Vkm::Test::skip("a sink is suspended here under PulseAudio, which needs Linux");
#else
    Stage stage;
    const fs::path control = findOnPath("pactl");
    if (control.empty()) missing("no pactl on the path to suspend a sink");
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // Each new device takes only what fills its stream at the start.
    REQUIRE(runToEnd(control, {"suspend-sink", "null", "1"}));
    // After the loss, only the first device that takes nothing more is logged.
    Frames frames(device);
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("No audio device plays") > 0);
    frames.run(2 * UNPULLED_LIMIT);
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
    CHECK(Vkm::Test::countInLog("open again") == 0);

    const int said = Vkm::Test::countInLog("miniaudio: ");
    stage.server().kill();
    // The attempt that was running gets no answer. The next one fails, and logs why.
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("miniaudio: ") > said);

    // The new server's sink is not suspended.
    stage.start();
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("open again") > 0);
    const float frozen = device.voiceCursor(loop);
    WAIT_FOR(frames.next() && device.voiceCursor(loop) != frozen);
    CHECK(Vkm::Test::countInLog("open again") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
#endif
}

TEST("a pause of seconds between two frames does not count as a lost device") {
#if !defined(__linux__)
    Vkm::Test::skip("a server is stopped here by a signal, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // For longer than UNPULLED_LIMIT, no frame runs and nothing is pulled, as when the whole process is stopped. Then the caller's thread wakes before the mixer's.
    stage.server().pause();
    std::this_thread::sleep_for(UNPULLED_LIMIT + std::chrono::seconds(1));
    device.update();
    stage.server().resume();

    const float resumed = device.voiceCursor(loop);
    Frames frames(device);
    WAIT_FOR(frames.next() && device.voiceCursor(loop) != resumed);
    CHECK(Vkm::Test::countInLog("was lost") == 0);
#endif
}

TEST("a device that pulls nothing is lost after UNPULLED_LIMIT, however slow the frames are") {
#if !defined(__linux__)
    Vkm::Test::skip("a server is stopped here by a signal, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    openPlaying(device);
    stage.server().pause();
    // Two such frames make the limit.
    int frames = 0;
    const auto slow = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(UNPULLED_LIMIT) / 2);
        device.update();
        ++frames;
        return true;
    };
    WAIT_FOR(slow() && Vkm::Test::countInLog("was lost") > 0);
    // The first counts only as long as the frame before it, and a pull may still have been on its way.
    CHECK(frames <= 1 + 2 + 1);
#endif
}

TEST("a server without an output is logged once, and each attempt on it leaves nothing open") {
#if !defined(__linux__)
    Vkm::Test::skip("a server with no sink runs here under PulseAudio, which needs Linux");
#else
    const auto openFiles = [] {
        return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator());
    };
    Stage stage;
    stage.start(Output::None);
    Vkm::Audio::Device device;
    REQUIRE(device.open());
    // An attempt holds some files while it runs. What is open between two attempts is the fewest in any frame of half an interval.
    auto fewest = openFiles();
    Frames frames(device, [&] { fewest = std::min(fewest, openFiles()); });
    const auto between = [&] {
        fewest = openFiles();
        frames.run(std::chrono::milliseconds(REOPEN_INTERVAL) / 2);
        return fewest;
    };
    WAIT_FOR(frames.next() && Vkm::Test::countInLog("No audio device plays") > 0);
    const auto first = between();
    frames.run(2 * REOPEN_INTERVAL);
    CHECK(between() == first);
    CHECK(Vkm::Test::countInLog("[WARNING] PulseAudio lists no output") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
    CHECK(!device.isPlaying());
#endif
}

TEST("a mixer carries on and logs it when no thread can start to open its device") {
#if !defined(__linux__)
    Vkm::Test::skip("a process's threads are held to none here by setrlimit, which needs Linux");
#elif defined(VKM_AUDIO_TEST_THREAD_SANITIZER)
    // The suite's log has a writer thread, so this test would fork a process that has threads.
    Vkm::Test::skip("ThreadSanitizer follows no thread started after a fork from a process with threads");
#else
    // No thread can start, so no device opens, and close() ends the mixer on the caller's thread. The server's address points to nothing, in case the limit does not hold.
    const auto ended = Vkm::Test::inChild([] {
        isolate(Vkm::Test::scratch() / "no_server");
        const rlimit none{0, 0};
        ::setrlimit(RLIMIT_NPROC, &none);
        Vkm::Audio::Device device;
        if (!device.open()) std::_Exit(1);
        for (int i = 0; i < 10; ++i) device.update();
        if (device.isPlaying()) std::_Exit(1);
        device.close();
        if (device.isOpen()) std::_Exit(1);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
    CHECK(Vkm::Test::countInLog("No audio device plays - no thread starts to open one") == 1);
    CHECK(Vkm::Test::countInLog("Audio mixer closed") == 1);
#endif
}

TEST("a render of a mixer that a device plays is refused, or stops the program with asserts on") {
#if !defined(__linux__)
    Vkm::Test::skip("a device opens here with no server to reach, which needs Linux");
#elif defined(VKM_AUDIO_TEST_THREAD_SANITIZER)
    // The suite's log has a writer thread, so this test would fork a process that has threads.
    Vkm::Test::skip("ThreadSanitizer follows no thread started after a fork from a process with threads");
#else
    // The server's address points to nothing, so no device pulls the mix yet.
    const auto ended = Vkm::Test::inChild([] {
        isolate(Vkm::Test::scratch() / "no_server");
        Vkm::Audio::Device device;
        if (!device.open()) std::_Exit(1);
        std::vector<float> frames(16 * 2);
        if (device.render(frames.data(), 16) != 0u) std::_Exit(1);
    });
    if (Vkm::Log::ASSERTS) {
        CHECK(ended == Vkm::Test::Ended::Stopped);
    } else {
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::countInLog("render() on a mixer a device pulls") == 1);
    }
#endif
}
