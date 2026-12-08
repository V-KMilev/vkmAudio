// Clip, and the files decoded into one, which are written here byte by byte.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vkm_audio/clip.h"
#include "vkm_audio/decode.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace {

namespace fs = std::filesystem;

using Vkm::Audio::Clip;
using Vkm::Audio::Decoded;
using Vkm::Audio::decodeFile;

constexpr size_t PLENTY = size_t{64} << 20;  ///< A limit on a clip's samples, for files that decode to far less.

void writeBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream(path, std::ios::binary).write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size())
    );
}

void put(std::vector<uint8_t>& out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

std::vector<uint8_t> wav(uint32_t rate, uint16_t channels, const std::vector<int16_t>& samples) {
    const uint32_t data = static_cast<uint32_t>(samples.size() * 2);
    std::vector<uint8_t> out = {'R', 'I', 'F', 'F'};
    put(out, 36 + data, 4);
    for (const char c : std::string_view("WAVEfmt ")) out.push_back(static_cast<uint8_t>(c));
    put(out, 16, 4);
    put(out, 1, 2);
    put(out, channels, 2);
    put(out, rate, 4);
    put(out, rate * channels * 2u, 4);
    put(out, channels * 2u, 2);
    put(out, 16, 2);
    for (const char c : std::string_view("data")) out.push_back(static_cast<uint8_t>(c));
    put(out, data, 4);
    for (const int16_t s : samples) put(out, static_cast<uint16_t>(s), 2);
    return out;
}

std::vector<uint8_t> mp3(int frames) {
    std::vector<uint8_t> out;
    for (int f = 0; f < frames; ++f) {
        // Sync, MPEG-1, Layer III, no CRC, 32 kbps, 32 kHz, no padding, mono. All zeros after it are silence. A frame is 144 bytes.
        const uint8_t header[] = {0xFF, 0xFB, 0x18, 0xC0};
        out.insert(out.end(), header, header + 4);
        out.insert(out.end(), 140, 0);
    }
    return out;
}

std::vector<int16_t> triangle() {
    std::vector<int16_t> samples(600);
    for (int i = 0; i < 600; ++i) {
        const int step = i % 64;
        samples[i] = static_cast<int16_t>((step < 32 ? step : 63 - step) * 256 - 4096);
    }
    return samples;
}

const std::vector<uint8_t> FLAC_FILE = {
    0x66, 0x4C, 0x61, 0x43, 0x80, 0x00, 0x00, 0x22, 0x02, 0x40, 0x02, 0x40, 0x00, 0x00, 0x1E, 0x00,
    0x00, 0xA5, 0x01, 0xF4, 0x00, 0xF0, 0x00, 0x00, 0x02, 0x58, 0x97, 0xF2, 0xD0, 0x7A, 0x72, 0xFB,
    0x2F, 0x1D, 0x6D, 0xC6, 0x8E, 0x9E, 0x46, 0x48, 0xDB, 0x47, 0xFF, 0xF8, 0x24, 0x08, 0x00, 0xCA,
    0x47, 0x01, 0xF0, 0xF1, 0xF2, 0xF3, 0xE6, 0x28, 0xA9, 0xAF, 0xB0, 0x56, 0x23, 0xCE, 0x90, 0x01,
    0xFF, 0xC9, 0x24, 0x92, 0x49, 0x24, 0x92, 0x4E, 0x64, 0x92, 0x49, 0x24, 0xFF, 0xFF, 0xE4, 0xCF,
    0xFF, 0x24, 0x92, 0x49, 0x24, 0x92, 0x49, 0x39, 0x92, 0x49, 0x24, 0x93, 0xFF, 0xFF, 0x93, 0x3F,
    0xFC, 0x92, 0x49, 0x24, 0x92, 0x49, 0x24, 0xE6, 0x49, 0x24, 0x92, 0x4F, 0xFF, 0xFE, 0x4C, 0xFF,
    0xF2, 0x49, 0x24, 0x92, 0x49, 0x24, 0x93, 0x99, 0x24, 0x92, 0x49, 0x3F, 0xFF, 0xF9, 0x33, 0xFF,
    0xC9, 0x24, 0x92, 0x49, 0x24, 0x92, 0x4E, 0x64, 0x92, 0x49, 0x24, 0xFF, 0xFF, 0xE4, 0xCF, 0xFF,
    0x24, 0x92, 0x49, 0x24, 0x92, 0x49, 0x39, 0x92, 0x49, 0x24, 0x93, 0xFF, 0xFF, 0x93, 0x3F, 0xFC,
    0x92, 0x49, 0x24, 0x92, 0x49, 0x24, 0xE6, 0x49, 0x24, 0x92, 0x4F, 0xFF, 0xFE, 0x4C, 0xFF, 0xF2,
    0x49, 0x24, 0x92, 0x49, 0x24, 0x93, 0x99, 0x24, 0x92, 0x49, 0x3F, 0xFF, 0xF9, 0x33, 0xFF, 0xC9,
    0x24, 0x92, 0x49, 0x24, 0x92, 0x4E, 0x64, 0x92, 0x49, 0x24, 0xFF, 0xFF, 0xE0, 0x62, 0x00, 0xFF,
    0xF8, 0x64, 0x08, 0x01, 0x17, 0x93, 0x47, 0x01, 0xF0, 0xF1, 0xF2, 0xF3, 0xE6, 0x27, 0x3D, 0xB6,
    0xF4, 0x40, 0x6B, 0xE5, 0xB8, 0x01, 0xFF, 0x92, 0x49, 0x24, 0x92, 0x29, 0x80,
};  ///< triangle() as an encoder writes it: a STREAMINFO that declares its 600 frames, then two frames of audio.

std::vector<uint8_t> constantFlac(int frames) {
    // The STREAMINFO declares 2^36 - 1 samples, 128 GiB: frames of 32768 samples and of unknown size, 48 kHz, mono, 16 bits, no MD5.
    std::vector<uint8_t> out = {
        'f', 'L', 'a', 'C', 0x80, 0x00, 0x00, 0x22, 0x80, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x0B, 0xB8, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    out.insert(out.end(), 16, 0x00);
    // Every frame is the same: a header (32768 samples, the rate from STREAMINFO, mono, 16 bits, frame 0, CRC-8), one constant subframe of 1000, and a CRC-16.
    const uint8_t frame[] = {0xFF, 0xF8, 0xF0, 0x08, 0x00, 0x4E, 0x00, 0x03, 0xE8, 0x4F, 0x7A};
    for (int f = 0; f < frames; ++f) out.insert(out.end(), std::begin(frame), std::end(frame));
    return out;
}

std::vector<uint8_t> sampleFile(std::string_view extension) {
    if (extension == ".wav") return wav(22050, 2, {1, -2, 3, -4});
    if (extension == ".mp3") return mp3(10);
    if (extension == ".flac") return FLAC_FILE;
    return {};
}

} // namespace

TEST("a clip refuses samples, channels or a rate that no sound may have") {
    using Vkm::Audio::Clip;
    const auto refusal = [](uint32_t rate, uint32_t channels, size_t samples) {
        Clip clip;
        CHECK(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
        const Clip held = clip;
        const std::string fault = Clip::make(rate, channels, std::vector<int16_t>(samples, 0), clip);
        // A refusal leaves the clip as it was.
        if (!fault.empty()) {
            CHECK(&clip.samples() == &held.samples());
            CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
            CHECK(clip.channels() == 1u);
            CHECK(clip.sampleRate() == 100u);
        }
        return fault;
    };
    CHECK(refusal(44100, 2, 10) == "");
    CHECK(refusal(44100, 0, 10).find("0 channels") != std::string::npos);
    CHECK(refusal(44100, Clip::MAX_CHANNELS + 1, 10).find("9 channels") != std::string::npos);
    CHECK(refusal(44100, Clip::MAX_CHANNELS, 10).find("do not divide") != std::string::npos);
    CHECK(refusal(0, 2, 10).find("sample rate of 0") != std::string::npos);
    CHECK(refusal(Clip::MAX_SAMPLE_RATE + 1, 2, 10).find("sample rate of 384001") != std::string::npos);
    CHECK(refusal(Clip::MAX_SAMPLE_RATE, 2, 10) == "");
    CHECK(refusal(44100, 2, 11) == "11 samples do not divide into 2 channels");
    CHECK(refusal(44100, 2, 0) == "it holds no samples");

    Clip clip;
    REQUIRE(Clip::make(8000, 2, std::vector<int16_t>(12000, 0), clip) == "");
    CHECK(clip.sampleRate() == 8000u);
    CHECK(clip.channels() == 2u);
}

TEST("a clip's frames and duration follow from its samples, channels and rate") {
    Clip clip;
    CHECK(clip.frameCount() == 0u);
    CHECK(clip.duration() == 0.0f);
    REQUIRE(Clip::make(8000, 2, std::vector<int16_t>(12000, 0), clip) == "");
    CHECK(clip.sampleCount() == 12000u);
    CHECK(clip.frameCount() == 6000u);
    CHECK(clip.duration() == 0.75f);
}

TEST("a clip that was moved from is empty, and the one moved to holds it all") {
    Clip from;
    REQUIRE(Clip::make(8000, 2, std::vector<int16_t>(12000, 0), from) == "");
    Clip to(std::move(from));
    Clip assigned;
    assigned = std::move(to);
    for (const Clip* empty : {&from, &to}) {
        CHECK(empty->sampleRate() == 0u);
        CHECK(empty->channels() == 0u);
        CHECK(empty->sampleCount() == 0u);
        CHECK(empty->duration() == 0.0f);
    }
    CHECK(assigned.sampleRate() == 8000u);
    CHECK(assigned.channels() == 2u);
    CHECK(assigned.frameCount() == 6000u);
}

TEST("a wav decodes to its own samples, rate and channels") {
    std::vector<int16_t> samples;
    for (int i = 0; i < 3000; ++i) samples.push_back(static_cast<int16_t>((i * 977) % 65536 - 32768));
    const fs::path path = Vkm::Test::scratch() / "three.wav";
    writeBytes(path, wav(22050, 3, samples));

    Clip clip;
    REQUIRE(decodeFile(path, clip, PLENTY) == Decoded::Whole);
    CHECK(clip.sampleRate() == 22050u);
    CHECK(clip.channels() == 3u);
    CHECK(clip.frameCount() == 1000u);
    CHECK(clip.samples() == samples);
}

TEST("an mp3 and a flac decode to their full length") {
    // Longer than one of the decoder's reads.
    const fs::path mp3Path = Vkm::Test::scratch() / "silence.mp3";
    writeBytes(mp3Path, mp3(20));
    Clip silence;
    REQUIRE(decodeFile(mp3Path, silence, PLENTY) == Decoded::Whole);
    CHECK(silence.sampleRate() == 32000u);
    CHECK(silence.channels() == 1u);
    CHECK(silence.frameCount() == 20u * 1152u);
    bool quiet = true;
    for (const int16_t s : silence.samples()) quiet = quiet && s == 0;
    CHECK(quiet);

    const fs::path flacPath = Vkm::Test::scratch() / "triangle.flac";
    writeBytes(flacPath, FLAC_FILE);
    Clip clip;
    REQUIRE(decodeFile(flacPath, clip, PLENTY) == Decoded::Whole);
    CHECK(clip.sampleRate() == 8000u);
    CHECK(clip.channels() == 1u);
    CHECK(clip.samples() == triangle());
}

TEST("a file that no decoder can read leaves the clip as it was and is logged") {
    Clip clip;
    REQUIRE(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
    const Clip held = clip;

    CHECK(decodeFile(Vkm::Test::scratch() / "missing.wav", clip, PLENTY) == Decoded::Unreadable);
    const fs::path words = Vkm::Test::scratch() / "words.wav";
    Vkm::Test::writeText(words, "these are words, not a sound");
    CHECK(decodeFile(words, clip, PLENTY) == Decoded::Unreadable);
    CHECK(&clip.samples() == &held.samples());
    CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
    CHECK(clip.channels() == 1u);
    CHECK(clip.sampleRate() == 100u);
    CHECK(Vkm::Test::countInLog("missing.wav' cannot be opened as a sound") == 1);
    CHECK(Vkm::Test::countInLog("words.wav' cannot be opened as a sound") == 1);
}

TEST("a file with a Cyrillic name decodes and is logged under that name") {
    // The Cyrillic word for "sound", which no Western code page can hold.
    const std::string name = "\xD0\xB7\xD0\xB2\xD1\x83\xD0\xBA";
    const fs::path sound   = Vkm::Test::scratch() / Vkm::Test::utf8Path(name + ".wav");
    writeBytes(sound, wav(8000, 1, triangle()));
    Clip clip;
    REQUIRE(decodeFile(sound, clip, PLENTY) == Decoded::Whole);
    CHECK(clip.samples() == triangle());

    const fs::path words = Vkm::Test::scratch() / Vkm::Test::utf8Path(name + ".flac");
    Vkm::Test::writeText(words, "these are words, not a sound");
    CHECK(decodeFile(words, clip, PLENTY) == Decoded::Unreadable);
    CHECK(Vkm::Test::countInLog(name + ".flac' cannot be opened as a sound") == 1);
}

TEST("a file that holds no sound a clip may be leaves the clip as it was and logs why") {
    Clip clip;
    REQUIRE(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
    const Clip held = clip;

    const fs::path nothing = Vkm::Test::scratch() / "nothing.wav";
    writeBytes(nothing, wav(44100, 2, {}));
    CHECK(decodeFile(nothing, clip, PLENTY) == Decoded::Unplayable);
    const fs::path nine = Vkm::Test::scratch() / "nine.wav";
    writeBytes(nine, wav(8000, 9, std::vector<int16_t>(90, 0)));
    CHECK(decodeFile(nine, clip, PLENTY) == Decoded::Unplayable);
    CHECK(&clip.samples() == &held.samples());
    CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
    CHECK(clip.channels() == 1u);
    CHECK(clip.sampleRate() == 100u);
    CHECK(Vkm::Test::countInLog("nothing.wav' cannot be played - it holds no samples") == 1);
    CHECK(Vkm::Test::countInLog("nine.wav' cannot be played - 9 channels") == 1);
}

TEST("a file whose header declares more than the caller takes is refused and logged with both sizes") {
    // 2^36 - 1 declared frames, of which the file holds 600. The second file declares as many with eight channels.
    std::vector<uint8_t> absurd = FLAC_FILE;
    absurd[21] = static_cast<uint8_t>(absurd[21] | 0x0F);
    for (int i = 22; i < 26; ++i) absurd[i] = 0xFF;
    std::vector<uint8_t> wide = absurd;
    wide[20] = static_cast<uint8_t>(wide[20] | (7u << 1));

    Clip clip;
    REQUIRE(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
    const Clip held = clip;
    for (const auto& [name, bytes] : {std::pair{"absurd.flac", absurd}, std::pair{"wide.flac", wide}}) {
        const fs::path path = Vkm::Test::scratch() / name;
        writeBytes(path, bytes);
        CHECK(decodeFile(path, clip, PLENTY) == Decoded::TooLong);
    }
    CHECK(&clip.samples() == &held.samples());
    CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
    CHECK(clip.channels() == 1u);
    CHECK(clip.sampleRate() == 100u);
    CHECK(Vkm::Test::countInLog("absurd.flac' declares 128.0 GiB of samples, more than the 64.0 MiB") == 1);
    CHECK(Vkm::Test::countInLog("wide.flac' declares 1024.0 GiB of samples") == 1);
}

TEST("a file whose header declares far too much still decodes when the caller takes any length") {
    const fs::path path = Vkm::Test::scratch() / "absurd.flac";
    writeBytes(path, constantFlac(1800));

    Clip clip;
    REQUIRE(decodeFile(path, clip, std::numeric_limits<size_t>::max()) == Decoded::Whole);
    CHECK(clip.frameCount() == 1800u * 32768u);
    CHECK(clip.samples().front() == 1000);
    CHECK(clip.samples().back() == 1000);
}

TEST("a file that decodes to more than the caller takes is refused when its header gives no length or one too short") {
    // The first STREAMINFO says that the length is unknown, and the second declares 100 frames. Both files hold 600.
    const auto declaring = [](uint8_t frames) {
        std::vector<uint8_t> bytes = FLAC_FILE;
        bytes[22] = bytes[23] = bytes[24] = 0;
        bytes[25] = frames;
        return bytes;
    };

    Clip clip;
    REQUIRE(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
    const Clip held = clip;
    for (const auto& [name, frames] : {std::pair{"unsaid.flac", uint8_t{0}}, std::pair{"understated.flac", uint8_t{100}}}) {
        const fs::path path = Vkm::Test::scratch() / name;
        writeBytes(path, declaring(frames));
        CHECK(decodeFile(path, clip, 599 * sizeof(int16_t)) == Decoded::TooLong);
        Clip whole;
        REQUIRE(decodeFile(path, whole, 600 * sizeof(int16_t)) == Decoded::Whole);
        CHECK(whole.samples() == triangle());
    }
    CHECK(&clip.samples() == &held.samples());
    CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
    CHECK(clip.channels() == 1u);
    CHECK(clip.sampleRate() == 100u);
    CHECK(Vkm::Test::countInLog("unsaid.flac' decodes to more than the 1.2 KiB of samples") == 1);
    CHECK(Vkm::Test::countInLog("though its header declares no length") == 1);
    CHECK(Vkm::Test::countInLog("understated.flac' decodes to more than the 1.2 KiB of samples") == 1);
    CHECK(Vkm::Test::countInLog("though its header declares 0.2 KiB") == 1);
}

TEST("a clip holds no more memory than its samples, even when the file's header declares more") {
    // 100000 declared frames, of which the file holds 600.
    std::vector<uint8_t> overstated = FLAC_FILE;
    overstated[22] = 0x00;
    overstated[23] = 0x01;
    overstated[24] = 0x86;
    overstated[25] = 0xA0;
    const fs::path path = Vkm::Test::scratch() / "overstated.flac";
    writeBytes(path, overstated);

    Clip clip;
    REQUIRE(decodeFile(path, clip, PLENTY) == Decoded::Whole);
    CHECK(clip.samples() == triangle());
    CHECK(clip.samples().capacity() == 600u);
}

TEST("each of the DECODABLE_EXTENSIONS is lowercase and listed once, and a file of its kind decodes") {
    const auto& listed = Vkm::Audio::DECODABLE_EXTENSIONS;
    for (size_t i = 0; i < listed.size(); ++i) {
        const std::string_view extension = listed[i];
        CHECK(extension.size() > 1u);
        CHECK(extension.front() == '.');
        bool lower = true;
        for (const char c : extension.substr(1)) lower = lower && !(c >= 'A' && c <= 'Z') && c != '.';
        CHECK(lower);
        for (size_t j = i + 1; j < listed.size(); ++j) CHECK(listed[j] != extension);

        const std::vector<uint8_t> bytes = sampleFile(extension);
        CHECK(!bytes.empty());
        const fs::path path = Vkm::Test::scratch() / ("sample" + std::string(extension));
        writeBytes(path, bytes);
        Clip clip;
        CHECK(decodeFile(path, clip, PLENTY) == Decoded::Whole);
        CHECK(clip.frameCount() > 0u);
    }
}
