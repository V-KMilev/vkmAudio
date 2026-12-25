#define VKM_LOG_CATEGORY "AUDIO"

#include "vkm_audio/decode.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "miniaudio.h"

#include "vkm_log/logger.h"

namespace Vkm::Audio {

namespace {

constexpr ma_uint64 DECODE_CHUNK_FRAMES = 16384;  ///< How many frames are decoded in one read.

static_assert(Clip::MAX_SAMPLE_RATE == ma_standard_sample_rate_max, "a clip takes every rate that miniaudio counts as a standard one");

std::string sizeOf(double samples) {
    constexpr const char* UNITS[] = {"KiB", "MiB", "GiB"};
    // A double, because a header may declare more samples than an integer count holds.
    double size = samples * sizeof(int16_t) / 1024.0;
    size_t unit = 0;
    for (; size >= 1024.0 && unit + 1 < std::size(UNITS); ++unit) size /= 1024.0;
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f %s", size, UNITS[unit]);
    return text;
}

Decoded decodeAll(
    ma_decoder& decoder,
    uint32_t channels,
    ma_uint64 maxSamples,
    const std::string& path,
    std::vector<int16_t>& samples
) {
    ma_uint64 declared = 0;
    const bool knows   = ma_decoder_get_length_in_pcm_frames(&decoder, &declared) == MA_SUCCESS;
    // Divided, because the product of a declared length may overflow.
    if (knows && declared > maxSamples / channels) {
        LOG_WARNING(
            "'%s' declares %s of samples, more than the %s its caller takes - not decoded",
            path.c_str(),
            sizeOf(static_cast<double>(declared) * channels).c_str(),
            sizeOf(static_cast<double>(maxSamples)).c_str()
        );
        return Decoded::TooLong;
    }
    const ma_uint64 declaredSamples = declared * channels;

    std::vector<int16_t> chunk(static_cast<size_t>(DECODE_CHUNK_FRAMES * channels));
    // Read until the decoder says the end. An mp3's length is an estimate until the file has been read, and a decoder may give none (MA_NOT_IMPLEMENTED).
    for (;;) {
        ma_uint64 framesRead = 0;
        const ma_result result =
            ma_decoder_read_pcm_frames(&decoder, chunk.data(), DECODE_CHUNK_FRAMES, &framesRead);
        if (framesRead * channels > maxSamples - samples.size()) {
            const double length    = static_cast<double>(declared) * channels;
            const std::string said = declared > 0 ? sizeOf(length) : "no length";
            LOG_WARNING(
                "'%s' decodes to more than the %s of samples its caller takes, though its header declares "
                "%s - not decoded",
                path.c_str(),
                sizeOf(static_cast<double>(maxSamples)).c_str(),
                said.c_str()
            );
            return Decoded::TooLong;
        }
        // The header's length is believed up to twice what the file has given, so a true one ends in a buffer of exactly its size.
        const ma_uint64 given = samples.size() + framesRead * channels;
        if (given > samples.capacity() && given <= declaredSamples) {
            samples.reserve(static_cast<size_t>(std::min(declaredSamples, 2 * given)));
        }
        samples.insert(
            samples.end(),
            chunk.begin(),
            chunk.begin() + static_cast<size_t>(framesRead * channels)
        );

        // miniaudio's decoders skip damaged parts and end with MA_AT_END.
        if (result == MA_AT_END) return Decoded::Whole;
        if (result != MA_SUCCESS) {
            LOG_WARNING(
                "'%s' fails as it decodes - %s; not decoded",
                path.c_str(),
                ma_result_description(result)
            );
            return Decoded::Unreadable;
        }
        // A read that succeeds but gives no frames would loop forever, and means the end.
        if (framesRead == 0) return Decoded::Whole;
    }
}

} // namespace

Decoded decodeFile(const std::filesystem::path& path, Clip& out, size_t maxBytes) {
    // The log is UTF-8.
    const auto spelled = path.u8string();
    const std::string named(spelled.begin(), spelled.end());

    // Zero channels and a zero rate ask for the file's own.
    ma_decoder_config config = ma_decoder_config_init(ma_format_s16, 0, 0);

    ma_decoder decoder;
#if defined(_WIN32)
    // A narrow path could open only names that the program's code page holds.
    const ma_result opened = ma_decoder_init_file_w(path.c_str(), &config, &decoder);
#else
    const ma_result opened = ma_decoder_init_file(path.c_str(), &config, &decoder);
#endif
    if (opened != MA_SUCCESS) {
        LOG_WARNING(
            "'%s' cannot be opened as a sound - %s; not decoded",
            named.c_str(),
            ma_result_description(opened)
        );
        return Decoded::Unreadable;
    }

    const uint32_t channels   = decoder.outputChannels;
    const uint32_t sampleRate = decoder.outputSampleRate;

    std::vector<int16_t> samples;
    const Decoded decoded = decodeAll(decoder, channels, maxBytes / sizeof(int16_t), named, samples);
    ma_decoder_uninit(&decoder);

    if (decoded != Decoded::Whole) return decoded;
    samples.shrink_to_fit();
    if (const std::string fault = Clip::make(sampleRate, channels, std::move(samples), out); !fault.empty()) {
        LOG_WARNING("'%s' cannot be played - %s; not decoded", named.c_str(), fault.c_str());
        return Decoded::Unplayable;
    }
    return Decoded::Whole;
}

} // namespace Vkm::Audio
