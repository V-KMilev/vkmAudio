#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

#include "vkm_audio/clip.h"

namespace Vkm::Audio {

inline constexpr std::array<std::string_view, 3> DECODABLE_EXTENSIONS = {".wav", ".mp3", ".flac"};  ///< What decodeFile() reads, lowercase and with the dot.

/// How decodeFile() ended.
enum class Decoded : uint8_t {
    Whole,       ///< The clip holds every frame of the file.
    Unreadable,  ///< The file is missing, is of no kind in DECODABLE_EXTENSIONS, or failed while it was decoded.
    TooLong,     ///< The file holds more samples than the caller takes.
    Unplayable,  ///< The file was decoded, but a clip may not hold the result (Clip::make).
};

/**
 * @brief Decode a whole sound file into @p out, if its samples fit in @p maxBytes.
 *
 * The result is 16-bit interleaved PCM at the file's own sample rate and channel count. The call returns when it is done. Every result but Whole is logged with the file and the reason.
 *
 * @param path The file. On Windows, a path made from a narrow string may be read by the code page. Make one from UTF-8 text with std::filesystem::u8path in C++17, or from a std::u8string in C++20.
 * @param[out] out The clip. It is untouched unless the result is Whole.
 * @param maxBytes The most bytes the samples may take. A few bytes of a broken or hostile file can decode to gigabytes.
 * @return Whole, or why the file was not decoded.
 */
Decoded decodeFile(const std::filesystem::path& path, Clip& out, size_t maxBytes);

} // namespace Vkm::Audio
