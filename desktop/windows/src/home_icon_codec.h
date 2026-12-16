#pragma once

#include "byte_utils.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace voicestick {

inline constexpr std::size_t kHomeIconBlobSize = 50192;

std::uint32_t HomeIconCrc32(const std::uint8_t* data, std::size_t size);

std::optional<ByteVector> BuildHomeIconBlobFromIco(const std::wstring& path,
                                                   std::string* error);

}  // namespace voicestick
