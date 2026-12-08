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

constexpr ma_uint64 DECODE_CHUNK_FRAMES = 16384;  ///< Frames pulled per read. Big enough that a three-minute track is a few hundred reads, small enough that the last (partial) one wastes nothing worth naming.

constexpr ma_uint64 MAX_RESERVE_SAMPLES = 10 * 60 * 48000 * 2;  ///< The most a header's length reserves before the file bears it out: ten minutes of stereo at 48 kHz. A broken or hostile header may declare anything up to what its caller takes, which may be more than the machine holds.

constexpr ma_uint64 RESERVE_GROWTH = 4;  ///< Past MAX_RESERVE_SAMPLES, how many times what a file has decoded its header's length may reserve. So a true length to about RESERVE_GROWTH times MAX_RESERVE_SAMPLES is reserved whole at the second reserve, a longer one in steps of RESERVE_GROWTH times what has decoded, and a false one holds at most the larger of MAX_RESERVE_SAMPLES and RESERVE_GROWTH times what its file does.

std::string sizeOf(double samples) {
    constexpr const char* UNITS[] = {"KiB", "MiB", "GiB"};
    // In a double, as a header may declare more samples than a count holds.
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
    // Divided, not multiplied: a header may declare a length no product of it fits.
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
    // Driven by short reads rather than by the declared length: an mp3's frame count is an estimate until it has been walked, and a decoder is allowed to answer MA_NOT_IMPLEMENTED for the question entirely.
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
        // Room for the header's length, as far as the file bears it out (RESERVE_GROWTH): grown into by doubling, a long file is copied at each step and held twice over by the last.
        const ma_uint64 wanted = samples.size() + framesRead * channels;
        if (knows && wanted > samples.capacity() && wanted <= declaredSamples) {
            const ma_uint64 borne = std::max(MAX_RESERVE_SAMPLES, RESERVE_GROWTH * samples.size());
            samples.reserve(static_cast<size_t>(std::min(declaredSamples, borne)));
        }
        samples.insert(
            samples.end(),
            chunk.begin(),
            chunk.begin() + static_cast<size_t>(framesRead * channels)
        );

        // miniaudio's decoders skip what is damaged and end with MA_AT_END: anything else is a read they refused.
        if (result == MA_AT_END) return Decoded::Whole;
        if (result != MA_SUCCESS) {
            LOG_WARNING(
                "'%s' fails as it decodes - %s; not decoded",
                path.c_str(),
                ma_result_description(result)
            );
            return Decoded::Unreadable;
        }
        // A successful read of nothing would spin forever; treat it as the end, which is what it is for every decoder that reports one.
        if (framesRead == 0) return Decoded::Whole;
    }
}

} // namespace

Decoded decodeFile(const std::filesystem::path& path, Clip& out, size_t maxBytes) {
    // UTF-8, as the log is written.
    const auto spelled = path.u8string();
    const std::string named(spelled.begin(), spelled.end());

    // Format is pinned to s16 - that is what a clip holds - while channels and rate stay at 0, which asks the decoder for the file's own.
    ma_decoder_config config = ma_decoder_config_init(ma_format_s16, 0, 0);

    ma_decoder decoder;
#if defined(_WIN32)
    // Wide, as Windows spells every path: a narrow one opens only what the program's code page holds.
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
    // The reserve on the header's word, or the decoding's growth, can leave room spare.
    samples.shrink_to_fit();
    if (const std::string fault = Clip::make(sampleRate, channels, std::move(samples), out); !fault.empty()) {
        LOG_WARNING("'%s' cannot be played - %s; not decoded", named.c_str(), fault.c_str());
        return Decoded::Unplayable;
    }
    return Decoded::Whole;
}

} // namespace Vkm::Audio
