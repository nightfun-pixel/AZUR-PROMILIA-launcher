#pragma once
// Streaming single-member gzip decoder backed by miniz tinfl. Used for official CDN YooAsset
// manifests that may be returned gzip-compressed without a Content-Encoding header.

#include <atomic>
#include <cstdint>
#include <string>

namespace blueward {

enum class GzipDecodeResult { Ok, Cancelled, Size, Invalid, Io };

// Decompresses a single gzip member from `source` to `destination` (created exclusively), verifying
// RFC 1952 header flags/FHCRC, trailer CRC32 and ISIZE, and rejecting trailing bytes.
// When `exactSize` is true, decoded length must equal `sizeLimit`; otherwise it must be <= `sizeLimit`.
GzipDecodeResult DecodeGzipFile(const std::wstring& source, const std::wstring& destination, std::uint64_t sizeLimit,
                                bool exactSize, const std::atomic<bool>& cancel, std::uint64_t* outSize = nullptr);

GzipDecodeResult DecodeGzipManifestFile(const std::wstring& source, const std::wstring& destination,
                                        std::uint64_t expectedSize, const std::atomic<bool>& cancel);

// True when `path` begins with the two-byte gzip magic header (0x1f 0x8b).
bool HasGzipMagic(const std::wstring& path);

}  // namespace blueward
