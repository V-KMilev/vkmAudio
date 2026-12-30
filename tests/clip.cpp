// Clip, and the files decoded into one, which are written here byte by byte.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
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

// The Cyrillic word for "sound", which no Western code page can hold.
const std::string CYRILLIC = "\xD0\xB7\xD0\xB2\xD1\x83\xD0\xBA";

// Decodes a file into a clip that holds a sound, which a refusal must leave as it was. A file with no bytes is not written.
Decoded refused(const std::string& name, const std::vector<uint8_t>& bytes, size_t limit) {
    std::printf("  %s\n", name.c_str());
    const fs::path path = Vkm::Test::scratch() / Vkm::Test::utf8Path(name);
    if (!bytes.empty()) writeBytes(path, bytes);

    Clip clip;
    REQUIRE(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
    const Decoded result = decodeFile(path, clip, limit);
    CHECK(clip.samples() == std::vector<int16_t>{7, 8, 9});
    CHECK(clip.channels() == 1u);
    CHECK(clip.sampleRate() == 100u);
    return result;
}

} // namespace

TEST("a clip refuses samples, channels or a rate that no sound may have") {
    using Vkm::Audio::Clip;
    const auto refusal = [](uint32_t rate, uint32_t channels, size_t samples) {
        Clip clip;
        CHECK(Clip::make(100, 1, std::vector<int16_t>{7, 8, 9}, clip) == "");
        const Clip held = clip;
        const std::string fault = Clip::make(rate, channels, std::vector<int16_t>(samples, 0), clip);
        Clip unheard;
        CHECK(Clip::makeUnheard(rate, channels, samples, unheard) == fault);
        // A refusal leaves the clip as it was.
        if (!fault.empty()) {
            CHECK(unheard.frameCount() == 0u);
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
}

TEST("a clip tells its length with its samples or without them") {
    Clip whole;
    Clip unheard;
    REQUIRE(Clip::make(8000, 2, std::vector<int16_t>(12000, 0), whole) == "");
    REQUIRE(Clip::makeUnheard(8000, 2, 12000, unheard) == "");
    for (const Clip* clip : {&whole, &unheard}) {
        CHECK(clip->sampleRate() == 8000u);
        CHECK(clip->channels() == 2u);
        CHECK(clip->frameCount() == 6000u);
        CHECK(clip->duration() == 0.75f);
    }
    CHECK(whole.sampleCount() == 12000u);
    CHECK(unheard.sampleCount() == 0u);
    CHECK(unheard.samples().empty());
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

TEST("a file of every kind that is said to decode gives its own samples, rate and channels") {
    std::vector<int16_t> noise;
    for (int i = 0; i < 3000; ++i) noise.push_back(static_cast<int16_t>((i * 977) % 65536 - 32768));
    const struct {
        std::string          name;
        std::vector<uint8_t> bytes;
        uint32_t             rate;
        uint32_t             channels;
        std::vector<int16_t> samples;
    } files[] = {
        {"three.wav", wav(22050, 3, noise), 22050, 3, noise},
        {CYRILLIC + ".wav", wav(8000, 1, triangle()), 8000, 1, triangle()},
        // Longer than one of the decoder's reads.
        {"silence.mp3", mp3(20), 32000, 1, std::vector<int16_t>(20 * 1152, 0)},
        {"triangle.flac", FLAC_FILE, 8000, 1, triangle()},
    };
    std::set<std::string> decoded;
    for (const auto& file : files) {
        std::printf("  %s\n", file.name.c_str());
        const fs::path path = Vkm::Test::scratch() / Vkm::Test::utf8Path(file.name);
        writeBytes(path, file.bytes);
        Clip clip;
        CHECK(decodeFile(path, clip, PLENTY) == Decoded::Whole);
        CHECK(clip.sampleRate() == file.rate);
        CHECK(clip.channels() == file.channels);
        CHECK(clip.samples() == file.samples);
        decoded.insert(path.extension().string());
    }
    const auto& listed = Vkm::Audio::DECODABLE_EXTENSIONS;
    CHECK(decoded == std::set<std::string>(listed.begin(), listed.end()));
}

TEST("a file that holds no sound is refused, and the log names it and says why") {
    const std::string text = "these are words, not a sound";
    const std::vector<uint8_t> words(text.begin(), text.end());
    const struct {
        std::string          name;
        std::vector<uint8_t> bytes;
        Decoded              result;
        std::string          fault;
    } files[] = {
        {"missing.wav", {}, Decoded::Unreadable, "cannot be opened as a sound"},
        {"words.wav", words, Decoded::Unreadable, "cannot be opened as a sound"},
        {CYRILLIC + ".flac", words, Decoded::Unreadable, "cannot be opened as a sound"},
        {"nothing.wav", wav(44100, 2, {}), Decoded::Unplayable, "cannot be played - it holds no samples"},
        {"nine.wav", wav(8000, 9, std::vector<int16_t>(90, 0)), Decoded::Unplayable, "cannot be played - 9 channels"},
    };
    for (const auto& file : files) {
        CHECK(refused(file.name, file.bytes, PLENTY) == file.result);
        CHECK(Vkm::Test::countInLog(file.name + "' " + file.fault) == 1);
    }
}

TEST("a file with more samples than the caller takes is refused, whatever its header declares") {
    // The header's count of frames, of which the file holds 600. Zero says that the length is unknown.
    const auto declaring = [](uint64_t frames, uint32_t channels) {
        std::vector<uint8_t> bytes = FLAC_FILE;
        bytes[20] = static_cast<uint8_t>(bytes[20] | ((channels - 1) << 1));
        bytes[21] = static_cast<uint8_t>((bytes[21] & 0xF0) | (frames >> 32));
        for (int i = 0; i < 4; ++i) bytes[22 + i] = static_cast<uint8_t>(frames >> (8 * (3 - i)));
        return bytes;
    };
    const uint64_t most = (uint64_t{1} << 36) - 1;
    const size_t   held = 600 * sizeof(int16_t);
    const struct {
        std::string          name;
        std::vector<uint8_t> bytes;
        size_t               limit;
        std::string          fault;
    } files[] = {
        {"absurd.flac", declaring(most, 1), PLENTY, "declares 128.0 GiB of samples, more than the 64.0 MiB its caller takes"},
        {"wide.flac", declaring(most, 8), PLENTY, "declares 1024.0 GiB of samples, more than the 64.0 MiB its caller takes"},
        {"unsaid.flac", declaring(0, 1), held - 2, "decodes to more than the 1.2 KiB of samples its caller takes, though its header declares no length"},
        {"understated.flac", declaring(100, 1), held - 2, "decodes to more than the 1.2 KiB of samples its caller takes, though its header declares 0.2 KiB"},
    };
    for (const auto& file : files) {
        CHECK(refused(file.name, file.bytes, file.limit) == Decoded::TooLong);
        CHECK(Vkm::Test::countInLog(file.name + "' " + file.fault) == 1);
        if (file.limit == PLENTY) continue;
        // The caller's limit is exactly enough.
        Clip whole;
        CHECK(decodeFile(Vkm::Test::scratch() / file.name, whole, held) == Decoded::Whole);
        CHECK(whole.samples() == triangle());
    }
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
