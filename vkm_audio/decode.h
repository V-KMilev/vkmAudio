#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

#include "vkm_audio/clip.h"

namespace Vkm::Audio {

inline constexpr std::array<std::string_view, 3> DECODABLE_EXTENSIONS = {".wav", ".mp3", ".flac"};  ///< The files decodeFile reads, by lowercased extension with its dot.

/// What decodeFile made of a file.
enum class Decoded : uint8_t {
    Whole,       ///< Every frame the file holds, in the clip.
    Unreadable,  ///< Not a file any decoder reads through: missing, of no kind DECODABLE_EXTENSIONS names, or failing as it decodes.
    TooLong,     ///< More samples than its caller takes, by its header's word or as it decoded.
    Unplayable,  ///< Decoded, but no sound a clip may hold (Clip::make), as one of no samples.
};

/**
 * @brief Decode a sound file whole into @p out, if its samples fit in @p maxBytes.
 *
 * 16-bit interleaved PCM at the file's own sample rate and channel layout, so nothing is resampled and the samples are the source material. Synchronous. Every answer but Whole is said in the log, with the file and why.
 *
 * @param path The file. How a narrow string is read on Windows is the standard library's choice, UTF-8 or the code page: give UTF-8 text as a path made from it as UTF-8, by std::filesystem::u8path in C++17 or from a std::u8string in C++20.
 * @param[out] out Made as Clip::make makes one; untouched unless the answer is Whole.
 * @param maxBytes The most its samples may take: a file whose header declares more is refused unread, and one that decodes past it is refused there, as a few bytes of a broken or hostile file can decode to gigabytes.
 * @return Whole, or why not.
 */
Decoded decodeFile(const std::filesystem::path& path, Clip& out, size_t maxBytes);

} // namespace Vkm::Audio
