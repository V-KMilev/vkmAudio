// A playback device opened, lost and found again, mostly under a PulseAudio server of the test's own, each such test skipped where none runs, or failed where VKM_AUDIO_DEVICE_REQUIRED is 1.

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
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

// Defined where ThreadSanitizer is built in, as GCC and Clang each say it.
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
        fs::path m_path;  ///< Under the system's temporary folder: a socket's path is at most 107 characters, and the test's own folder may run longer.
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

enum class Output : uint8_t {
    Sink,  ///< One sink, which plays to nothing.
    None,  ///< None at all.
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
            // Made before the fork: the child of a process with threads may not allocate.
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
            for (int i = 0; i < 500; ++i) {
                if (fs::exists(m_socket)) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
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
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    socket.string().copy(address.sun_path, sizeof(address.sun_path) - 1);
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
        Silence(const fs::path& socket, std::chrono::milliseconds hold)
            : m_socket(socket)
            , m_listener(listenAt(socket))
        {
            m_holder = std::thread([this, hold] {
                // Never accepted: the caller's connection waits in the backlog until the socket closes.
                pollfd waiting{m_listener, POLLIN, 0};
                if (::poll(&waiting, 1, 15000) > 0) m_asked = true;
                if (m_asked) std::this_thread::sleep_for(hold);
                ::close(m_listener);
            });
        }

        ~Silence() {
            m_holder.join();
            std::error_code ec;
            fs::remove(m_socket, ec);
        }

        Silence(const Silence& other) = delete;
        Silence& operator=(const Silence& other) = delete;

        Silence(Silence && other) = delete;
        Silence& operator=(Silence && other) = delete;

        bool listening() const { return m_listener >= 0; }

        bool asked() const { return m_asked; }

    private:
        fs::path          m_socket;
        int               m_listener = -1;
        std::atomic<bool> m_asked{false};
        std::thread       m_holder;
};

void isolate(const fs::path& socket) {
    const fs::path runtime = Vkm::Test::scratch() / "runtime";
    fs::create_directories(runtime);
    fs::permissions(runtime, fs::perms::owner_all);
    // Nothing but the server at the socket answers: a fallback - ALSA, or a JACK or PipeWire server of the user's - would open the machine's own output.
    ::setenv("HOME", Vkm::Test::scratch().c_str(), 1);
    ::setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
    ::setenv("PULSE_RUNTIME_PATH", (Vkm::Test::scratch() / "pulse").c_str(), 1);
    ::setenv("PULSE_SERVER", ("unix:" + socket.string()).c_str(), 1);
    // No session bus: the user's own server holds its name there.
    ::setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    ::setenv("ALSA_CONFIG_PATH", "/nonexistent", 1);
    ::setenv("JACK_NO_START_SERVER", "1", 1);
    ::setenv("JACK_DEFAULT_SERVER", "vkm_audio_test", 1);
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

template <typename Done, typename Each>
bool frames(
    Vkm::Audio::Device& device,
    std::chrono::milliseconds span,
    const Done& done,
    const Each& each,
    Clock::duration& longest
) {
    const Clock::time_point end = Clock::now() + span;
    while (Clock::now() < end && !done()) {
        const Clock::time_point before = Clock::now();
        device.update();
        each();
        longest = std::max(longest, Clock::now() - before);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
}

template <typename Done>
bool frames(Vkm::Audio::Device& device, std::chrono::milliseconds span, const Done& done) {
    Clock::duration longest{0};
    return frames(device, span, done, [] {}, longest);
}

constexpr std::chrono::milliseconds PROMPT_FRAME{1000};  ///< The longest a frame of a test here may take: under the half of UNPULLED_LIMIT and more the tests hold a server's answer back, so a frame that waited on one shows, with room for a slow frame under a sanitizer on a busy machine.

bool never() { return false; }

Vkm::Audio::VoiceId openPlaying(Vkm::Audio::Device& device) {
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId loop = device.play(tone(1.0f), quiet(true));
    const auto heard = [&] { return device.isPlaying() && device.voiceCursor(loop) > 0.0f; };
    REQUIRE(frames(device, std::chrono::seconds(8), heard));
    return loop;
}

} // namespace

#endif

TEST("with no server at open the mixer stays open and silent, a loop kept and a one-shot let go once none is found, tries again every REOPEN_INTERVAL, and plays once a server comes") {
#if !defined(__linux__)
    Vkm::Test::skip("a server comes here under PulseAudio, which needs Linux");
#else
    Stage stage;
    Vkm::Audio::Device device;
    Vkm::Audio::VoiceId loop = 0;
    {
        // Where the server would be, a socket that hangs up on each attempt, counting them.
        const HangUp hangUp(stage.socket());
        REQUIRE(hangUp.listening());
        REQUIRE(device.open());
        const Vkm::Audio::VoiceId early = device.play(tone(1.0f), quiet(false));
        CHECK(early != 0u);
        loop = device.play(tone(1.0f), quiet(true));
        CHECK(loop != 0u);
        device.stopVoice(device.play(tone(1.0f), quiet(true)));

        // No device plays: said once over three attempts REOPEN_INTERVAL apart, the frames ending short of a fourth; the one-shot let go, the stopped loop gone with no mix to ramp it out, the other kept.
        frames(device, 2 * REOPEN_INTERVAL + std::chrono::milliseconds(REOPEN_INTERVAL) / 4, never);
        CHECK(!device.isPlaying());
        CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
        CHECK(hangUp.calls() == 3);
        CHECK(!device.isVoiceActive(early));
        CHECK(device.voiceCount() == 1u);
        CHECK(device.isVoiceActive(loop));
        CHECK(device.voiceCursor(loop) == 0.0f);
        CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
    }

    stage.start();
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.isPlaying(); }));
    CHECK(Vkm::Test::countInLog("Audio device open (PulseAudio") == 1);
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.voiceCursor(loop) > 0.0f; }));
    CHECK(device.play(tone(1.0f), quiet(false)) != 0u);
#endif
}

TEST("a one-shot asked for as the first device opens plays once it does") {
#if !defined(__linux__)
    Vkm::Test::skip("a device opens here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId shot = device.play(tone(4.0f), quiet(false));
    REQUIRE(shot != 0u);
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.isPlaying(); }));
    CHECK(device.isVoiceActive(shot));
    CHECK(device.voiceCursor(shot) > 0.0f);
#endif
}

TEST("open and every frame return at once though the server answers nothing, said once, and the device plays once it answers") {
#if !defined(__linux__)
    Vkm::Test::skip("a server stops answering here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    stage.server().pause();

    // open() and the first plays, then every frame, timed: the longest any took.
    Vkm::Audio::Device device;
    const Clock::time_point before = Clock::now();
    REQUIRE(device.open());
    const Vkm::Audio::VoiceId loop = device.play(tone(1.0f), quiet(true));
    const Vkm::Audio::VoiceId shot = device.play(tone(1.0f), quiet(false));
    Clock::duration longest = Clock::now() - before;
    CHECK(loop != 0u);
    CHECK(shot != 0u);
    frames(device, UNPULLED_LIMIT + PROMPT_FRAME, never, [] {}, longest);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(longest).count() < PROMPT_FRAME.count());
    CHECK(!device.isPlaying());
    // UNPULLED_LIMIT unanswered: said once, and the one-shot that waited let go.
    CHECK(Vkm::Test::countInLog("opening one waits on its audio server") == 1);
    CHECK(!device.isVoiceActive(shot));

    stage.server().resume();
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.isPlaying(); }));
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.voiceCursor(loop) > 0.0f; }));
#endif
}

TEST("a device that is lost is opened again off the caller's thread, the caller never waiting, and a sound plays on to its end across it, one never heard is let go") {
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
    // Every frame also asks for a silent blip, timed with it: the longest any frame's calls took.
    Clock::duration longest{0};
    const auto blip = [&device, clip = tone(0.02f)] {
        Vkm::Audio::VoiceParams once = quiet(false);
        once.volume = 0.0f;
        device.play(clip, once);
    };
    const auto run = [&](std::chrono::milliseconds span, auto&& until) {
        return frames(device, span, until, blip, longest);
    };
    REQUIRE(run(std::chrono::seconds(8), [&] { return device.voiceCursor(shot) > 0.0f; }));

    // Lost: the server gone, and where it was, a socket that keeps a device opened on it waiting. A one-shot asked for before the loss is seen is never heard.
    stage.server().kill();
    const Vkm::Audio::VoiceId unheard     = device.play(tone(1.0f), quiet(false));
    const Vkm::Audio::VoiceId unheardLoop = device.play(tone(1.0f), quiet(true));
    CHECK(unheard != 0u);
    CHECK(unheardLoop != 0u);
    {
        // Held back half of UNPULLED_LIMIT, so the reopen is answered before anything is said of it.
        const std::chrono::milliseconds hold = std::chrono::milliseconds(UNPULLED_LIMIT) / 2;
        const Silence silence(stage.socket(), hold);
        REQUIRE(silence.listening());
        CHECK(run(std::chrono::seconds(8), [&] { return silence.asked(); }));
        // The reopen waits on the socket: nothing is said of it yet, and a one-shot is refused, the device having played.
        run(hold * 2 / 3, never);
        CHECK(Vkm::Test::countInLog("No audio device plays") == 0);
        CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
        run(hold / 2, never);
    }
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(longest).count() < PROMPT_FRAME.count());
    CHECK(device.isVoiceActive(shot));
    CHECK(!device.isVoiceActive(unheard));
    CHECK(device.isVoiceActive(unheardLoop));
    const float frozen = device.voiceCursor(loop);

    // While it is lost, a one-shot is refused and a loop kept, to play once a device opens.
    CHECK(device.play(tone(1.0f), quiet(false)) == 0u);
    const Vkm::Audio::VoiceId waiting = device.play(tone(1.0f), quiet(true));
    CHECK(waiting != 0u);

    // Tried every REOPEN_INTERVAL while none opens, and said once: miniaudio's own lines past the first failure are not warnings.
    const int said = Vkm::Test::countInLog("miniaudio: ");
    run(2 * REOPEN_INTERVAL + std::chrono::milliseconds(REOPEN_INTERVAL) / 4, never);
    CHECK(Vkm::Test::countInLog("miniaudio: ") == said);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);

    // Back: the device opens again within an attempt or two, and the sounds carry on; a new stream on this server goes quiet for two seconds after its start's fill.
    stage.start();
    CHECK(run(std::chrono::seconds(8), [&] { return Vkm::Test::countInLog("open again") > 0; }));
    CHECK(run(std::chrono::seconds(8), [&] { return device.voiceCursor(loop) != frozen; }));
    CHECK(run(std::chrono::seconds(8), [&] { return !device.isVoiceActive(shot); }));
    CHECK(device.isVoiceActive(loop));
    CHECK(device.voiceCursor(waiting) > 0.0f);
    CHECK(device.voiceCursor(unheardLoop) > 0.0f);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(longest).count() < PROMPT_FRAME.count());

    // Lost again: said again, a device having played since.
    stage.server().kill();
    CHECK(run(std::chrono::seconds(8), [] { return Vkm::Test::countInLog("No audio device plays") == 2; }));
    CHECK(Vkm::Test::countInLog("was lost") == 2);
    device.close();
#endif
}

TEST("a one-shot asked for as the server goes is not played late, even where a server is back before a frame sees the loss") {
#if !defined(__linux__)
    Vkm::Test::skip("a server goes and comes back here under PulseAudio, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // Gone and back at once, a restart, and no frame runs meanwhile: nothing sees the loss but a frame.
    stage.server().kill();
    const Vkm::Audio::VoiceId unheard = device.play(tone(1.0f), quiet(false));
    CHECK(unheard != 0u);
    stage.start();
    std::this_thread::sleep_for(UNPULLED_LIMIT + PROMPT_FRAME);
    CHECK(Vkm::Test::countInLog("was lost") == 0);
    const float frozen = device.voiceCursor(loop);

    // The frames see it, let the one-shot go, and only then open a device again, its stream quiet for two seconds after its start's fill.
    REQUIRE(frames(device, std::chrono::seconds(12), [] { return Vkm::Test::countInLog("open again") > 0; }));
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    // At the first attempt: the backend comes up afresh, so none fails on a connection to the server gone.
    CHECK(Vkm::Test::countInLog("No audio device plays") == 0);
    CHECK(!device.isVoiceActive(unheard));
    CHECK(frames(device, std::chrono::seconds(8), [&] { return device.voiceCursor(loop) != frozen; }));
    CHECK(device.isVoiceActive(loop));
#endif
}

TEST("close waits CLOSE_LIMIT at most on a device whose server stopped answering, seen lost or not, and says once that it let go") {
#if !defined(__linux__)
    Vkm::Test::skip("a server stops answering here under PulseAudio, which needs Linux");
#else
    using std::chrono::milliseconds;
    // Stopped, not gone: the next call into the server waits for an answer, the reopen once the loss is seen, or else the device's stop. One answers inside CLOSE_LIMIT; one is ended past it, as a hung server is, and what was let go of fails as it ends.
    for (const bool seen : {true, false}) {
        for (const milliseconds answer : {milliseconds(CLOSE_LIMIT) / 4, milliseconds(2 * CLOSE_LIMIT)}) {
            Stage stage;
            stage.start();
            const int losses = Vkm::Test::countInLog("was lost");
            const int said   = Vkm::Test::countInLog("lets go");
            Vkm::Audio::Device device;
            openPlaying(device);

            stage.server().pause();
            const auto lost = [losses] { return Vkm::Test::countInLog("was lost") > losses; };
            if (seen) REQUIRE(frames(device, std::chrono::seconds(8), lost));
            frames(device, milliseconds(300), never);
            const bool past = answer > CLOSE_LIMIT;
            std::thread answering([&stage, answer, past] {
                std::this_thread::sleep_for(answer);
                if (past) {
                    stage.server().kill();
                } else {
                    stage.server().resume();
                }
            });
            const Clock::time_point before = Clock::now();
            device.close();
            const milliseconds took = std::chrono::duration_cast<milliseconds>(Clock::now() - before);
            const int lines = Vkm::Test::countInLog("[AUDIO]");
            CHECK(lines > 0);
            answering.join();
            CHECK(Vkm::Test::countInLog("lets go") == said + (past ? 1 : 0));
            // Past the limit, close lets go at it; answered inside it, once answered, which the answering thread may start a little before close's clock does.
            CHECK(took.count() >= (past ? milliseconds(CLOSE_LIMIT) : answer - answer / 5).count());
            CHECK(took.count() < (past ? CLOSE_LIMIT + PROMPT_FRAME : milliseconds(CLOSE_LIMIT)).count());
            // What was let go of writes no line after close(), as it ends.
            std::this_thread::sleep_for(milliseconds(500));
            CHECK(Vkm::Test::countInLog("[AUDIO]") == lines);
        }
    }
#endif
}

TEST("a device that opens but never plays is tried again and said once, and said open again once one plays") {
#if !defined(__linux__)
    Vkm::Test::skip("a sink is suspended here under PulseAudio, which needs Linux");
#else
    Stage stage;
    const fs::path control = findOnPath("pactl");
    if (control.empty()) missing("no pactl on the path to suspend a sink");
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // The sink suspended: the device takes no more of the mix, and every one opened on it no more than its start's fill.
    REQUIRE(runToEnd(control, {"suspend-sink", "null", "1"}));
    // Over the loss and three attempts after it, each UNPULLED_LIMIT on.
    frames(device, 4 * UNPULLED_LIMIT, never);
    CHECK(Vkm::Test::countInLog("was lost") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
    CHECK(Vkm::Test::countInLog("open again") == 0);

    // The server gone too: the first attempt that fails says why.
    const int said = Vkm::Test::countInLog("miniaudio: ");
    stage.server().kill();
    // The attempt then running ends unanswered, and the next fails.
    frames(device, 2 * UNPULLED_LIMIT, never);
    CHECK(Vkm::Test::countInLog("miniaudio: ") > said);

    // A server back, its sink not suspended: the device plays again, and is said open again once.
    stage.start();
    CHECK(frames(device, std::chrono::seconds(8), [] { return Vkm::Test::countInLog("open again") > 0; }));
    const float frozen = device.voiceCursor(loop);
    CHECK(frames(device, std::chrono::seconds(4), [&] { return device.voiceCursor(loop) != frozen; }));
    CHECK(Vkm::Test::countInLog("open again") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
#endif
}

TEST("a frame after the caller stopped for seconds, as at a breakpoint, counts as a short one, and its device, pulling nothing meanwhile, is not lost") {
#if !defined(__linux__)
    Vkm::Test::skip("a server is stopped here by a signal, which needs Linux");
#else
    Stage stage;
    stage.start();
    Vkm::Audio::Device device;
    const Vkm::Audio::VoiceId loop = openPlaying(device);

    // No frame for longer than UNPULLED_LIMIT, and nothing pulled over them, as when a process stops whole and its caller's thread wakes before the mixer's: a frame, then the server back.
    stage.server().pause();
    std::this_thread::sleep_for(UNPULLED_LIMIT + PROMPT_FRAME);
    device.update();
    stage.server().resume();

    const float resumed = device.voiceCursor(loop);
    CHECK(frames(device, std::chrono::seconds(4), [&] { return device.voiceCursor(loop) != resumed; }));
    CHECK(Vkm::Test::countInLog("was lost") == 0);
#endif
}

TEST("a server with no output is said to list none, once, and each attempt on it keeps nothing open") {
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
    // Between the first two attempts, then between the third and the fourth.
    frames(device, std::chrono::milliseconds(REOPEN_INTERVAL) / 2, never);
    const auto first = openFiles();
    frames(device, 2 * REOPEN_INTERVAL, never);
    CHECK(openFiles() == first);
    CHECK(Vkm::Test::countInLog("[WARNING] PulseAudio lists no output") == 1);
    CHECK(Vkm::Test::countInLog("No audio device plays") == 1);
    CHECK(!device.isPlaying());
#endif
}

TEST("a thread that cannot start to open a device is an attempt that failed, said, and open, update and close carry on") {
#if !defined(__linux__)
    Vkm::Test::skip("a process's threads are held to none here by setrlimit, which needs Linux");
#elif defined(VKM_AUDIO_TEST_THREAD_SANITIZER)
    // The suite's log keeps its writer thread, so the test's fork is of a process with threads.
    Vkm::Test::skip("ThreadSanitizer follows no thread started after a fork from a process with threads");
#else
    // No thread at all may start: open() and update() go on, and close() ends what there is on the caller's thread. Pointed at no server, should the limit not hold.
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

TEST("a render of a mixer a device pulls is refused and said, or stops the program where asserts run") {
#if !defined(__linux__)
    Vkm::Test::skip("a device opens here with no server to reach, which needs Linux");
#elif defined(VKM_AUDIO_TEST_THREAD_SANITIZER)
    // The suite's log keeps its writer thread, so the test's fork is of a process with threads.
    Vkm::Test::skip("ThreadSanitizer follows no thread started after a fork from a process with threads");
#else
    // Pointed at no server: no device pulls the mix yet, and render() is refused all the same.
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
