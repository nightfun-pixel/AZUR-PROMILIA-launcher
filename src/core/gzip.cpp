#include "core/gzip.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

namespace blueward {

namespace {

class GzipReader {
public:
    ~GzipReader() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }
    GzipReader() = default;
    GzipReader(const GzipReader&) = delete;
    GzipReader& operator=(const GzipReader&) = delete;

    bool Open(const std::wstring& path) {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle_, &size) || size.QuadPart < 0) return false;
        remaining_ = static_cast<std::uint64_t>(size.QuadPart);
        return true;
    }
    std::uint64_t Remaining() const { return remaining_; }
    bool ReadExact(void* data, std::size_t size) {
        if (size > remaining_) return false;
        std::size_t got = 0;
        if (!ReadChunk(data, size, got)) return false;
        return got == size;
    }
    bool ReadChunk(void* data, std::size_t wanted, std::size_t& got) {
        got = 0;
        const std::uint64_t limit = (std::min)(static_cast<std::uint64_t>(wanted), remaining_);
        auto* out = static_cast<unsigned char*>(data);
        while (got < limit) {
            DWORD n = 0;
            const DWORD ask = static_cast<DWORD>((std::min)(static_cast<std::uint64_t>(limit - got), 1ull << 20));
            if (!ReadFile(handle_, out + got, ask, &n, nullptr) || n == 0) return false;
            got += n;
            remaining_ -= n;
        }
        return true;
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::uint64_t remaining_ = 0;
};

}  // namespace

bool HasGzipMagic(const std::wstring& path) {
    unsigned char magic[2] = {};
    DWORD magicRead = 0;
    HANDLE probe = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool gzipMagic = probe != INVALID_HANDLE_VALUE &&
                           ReadFile(probe, magic, sizeof magic, &magicRead, nullptr) && magicRead == sizeof magic &&
                           magic[0] == 0x1f && magic[1] == 0x8b;
    if (probe != INVALID_HANDLE_VALUE) CloseHandle(probe);
    return gzipMagic;
}

GzipDecodeResult DecodeGzipFile(const std::wstring& source, const std::wstring& destination, std::uint64_t sizeLimit,
                                bool exactSize, const std::atomic<bool>& cancel, std::uint64_t* outSize) {
    if (outSize) *outSize = 0;
    GzipReader reader;
    if (!reader.Open(source)) return GzipDecodeResult::Io;
    std::uint32_t headerCrc = MZ_CRC32_INIT;
    auto readHeader = [&](void* data, std::size_t size) {
        if (!reader.ReadExact(data, size)) return false;
        headerCrc = static_cast<std::uint32_t>(
            mz_crc32(headerCrc, static_cast<const mz_uint8*>(data), size));
        return true;
    };
    unsigned char header[10];
    if (!readHeader(header, sizeof header)) return GzipDecodeResult::Invalid;
    if (header[0] != 0x1f || header[1] != 0x8b || header[2] != 8 || (header[3] & 0xE0) != 0)
        return GzipDecodeResult::Invalid;
    const unsigned char flags = header[3];
    if ((flags & 0x04) != 0) {  // FEXTRA
        unsigned char lengthBytes[2];
        if (!readHeader(lengthBytes, 2)) return GzipDecodeResult::Invalid;
        std::size_t extra = static_cast<std::size_t>(lengthBytes[0]) | (static_cast<std::size_t>(lengthBytes[1]) << 8);
        unsigned char buffer[4096];
        while (extra > 0) {
            const std::size_t chunk = (std::min)(extra, sizeof buffer);
            if (!readHeader(buffer, chunk)) return GzipDecodeResult::Invalid;
            extra -= chunk;
        }
    }
    for (const unsigned char fieldFlag : {static_cast<unsigned char>(0x08), static_cast<unsigned char>(0x10)}) {  // FNAME, FCOMMENT
        if ((flags & fieldFlag) == 0) continue;
        for (;;) {
            unsigned char byte = 0;
            if (!readHeader(&byte, 1)) return GzipDecodeResult::Invalid;
            if (byte == 0) break;
        }
    }
    if ((flags & 0x02) != 0) {  // FHCRC
        unsigned char stored[2];
        if (!reader.ReadExact(stored, 2)) return GzipDecodeResult::Invalid;
        const std::uint32_t expected = headerCrc & 0xFFFFu;
        const std::uint32_t actual = static_cast<std::uint32_t>(stored[0]) | (static_cast<std::uint32_t>(stored[1]) << 8);
        if (expected != actual) return GzipDecodeResult::Invalid;
    }

    HANDLE out = CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return GzipDecodeResult::Io;
    auto cleanup = [&] {
        CloseHandle(out);
        out = INVALID_HANDLE_VALUE;
    };

    std::array<mz_uint8, TINFL_LZ_DICT_SIZE> dictionary{};
    tinfl_decompressor decompressor;
    tinfl_init(&decompressor);
    std::vector<unsigned char> input(64u << 10);
    std::size_t pos = 0, end = 0, dictOffset = 0;
    std::uint64_t total = 0;
    std::uint32_t crc = MZ_CRC32_INIT;
    tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
    for (;;) {
        if (cancel.load()) {
            cleanup();
            return GzipDecodeResult::Cancelled;
        }
        if (pos == end) {
            std::size_t got = 0;
            if (reader.Remaining() > 0) {
                if (!reader.ReadChunk(input.data(), input.size(), got)) {
                    cleanup();
                    return GzipDecodeResult::Io;
                }
            }
            pos = 0;
            end = got;
        }
        if (end == 0 && status != TINFL_STATUS_HAS_MORE_OUTPUT) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
        std::size_t inBytes = end - pos;
        std::size_t outBytes = TINFL_LZ_DICT_SIZE - dictOffset;
        const mz_uint32 inflateFlags = reader.Remaining() > 0 ? TINFL_FLAG_HAS_MORE_INPUT : 0;
        const std::size_t offeredInput = inBytes;
        status = tinfl_decompress(&decompressor, input.data() + pos, &inBytes, dictionary.data(),
                                  dictionary.data() + dictOffset, &outBytes, inflateFlags);
        pos += inBytes;
        if (outBytes > 0) {
            if (total > sizeLimit || outBytes > sizeLimit - total) {
                cleanup();
                return GzipDecodeResult::Size;
            }
            DWORD written = 0;
            if (!WriteFile(out, dictionary.data() + dictOffset, static_cast<DWORD>(outBytes), &written, nullptr) ||
                written != outBytes) {
                cleanup();
                return GzipDecodeResult::Io;
            }
            crc = static_cast<std::uint32_t>(
                mz_crc32(crc, dictionary.data() + dictOffset, outBytes));
            total += outBytes;
            dictOffset = (dictOffset + outBytes) & (TINFL_LZ_DICT_SIZE - 1);
        }
        if (status == TINFL_STATUS_DONE) break;
        if (status < 0) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
        if (status == TINFL_STATUS_NEEDS_MORE_INPUT) {
            if (pos == end && reader.Remaining() == 0) {
                cleanup();
                return GzipDecodeResult::Invalid;
            }
            if (inBytes == 0 && outBytes == 0 && offeredInput > 0) {
                cleanup();
                return GzipDecodeResult::Invalid;
            }
            continue;
        }
        if (status == TINFL_STATUS_HAS_MORE_OUTPUT) continue;
        cleanup();
        return GzipDecodeResult::Invalid;
    }

    unsigned char trailer[8];
    std::size_t trailerGot = 0;
    const std::size_t buffered = end - pos;
    if (buffered > 0) {
        const std::size_t take = (std::min)(buffered, sizeof trailer);
        std::memcpy(trailer, input.data() + pos, take);
        pos += take;
        trailerGot = take;
    }
    if (trailerGot < sizeof trailer) {
        if (!reader.ReadExact(trailer + trailerGot, sizeof trailer - trailerGot)) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
    }
    if (pos != end || reader.Remaining() != 0) {  // trailing data after the single member
        cleanup();
        return GzipDecodeResult::Invalid;
    }
    const auto readLe32 = [](const unsigned char* bytes) {
        return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
    };
    if (readLe32(trailer) != crc ||
        total > 0xFFFFFFFFull || readLe32(trailer + 4) != static_cast<std::uint32_t>(total)) {
        cleanup();
        return GzipDecodeResult::Invalid;
    }
    if (exactSize && total != sizeLimit) {
        cleanup();
        return GzipDecodeResult::Size;
    }
    if (!FlushFileBuffers(out)) {
        cleanup();
        return GzipDecodeResult::Io;
    }
    cleanup();
    if (outSize) *outSize = total;
    return GzipDecodeResult::Ok;
}

GzipDecodeResult DecodeGzipManifestFile(const std::wstring& source, const std::wstring& destination,
                                        std::uint64_t expectedSize, const std::atomic<bool>& cancel) {
    return DecodeGzipFile(source, destination, expectedSize, true, cancel, nullptr);
}

}  // namespace blueward
