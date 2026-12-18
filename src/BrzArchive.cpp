#include "LSP/BrzArchive.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <zstd.h>

namespace
{
constexpr uint8_t kBrzCompressionNone = 0;
constexpr uint8_t kBrzCompressionZstd = 1;
constexpr uint32_t kMaxIndexUncompressedSize = 64u * 1024u * 1024u;
constexpr uint32_t kMaxBlobUncompressedSize = static_cast<uint32_t>(BrzArchive::kMaxBlobUncompressedSize);
constexpr uint64_t kMaxTotalUncompressedSize = 4ull * 1024ull * 1024ull * 1024ull;
constexpr uint64_t kMaxZstdFramingOverhead = 65536ull;
constexpr int32_t kMaxFolders = 100000;
constexpr int32_t kMaxFiles = 100000;
constexpr int32_t kMaxBlobs = 100000;
constexpr int32_t kMaxFolderDepth = 256;
constexpr size_t kMaxPathLength = 4096;
constexpr size_t kMaxTotalPathBytes = 32u * 1024u * 1024u;
constexpr size_t kHashSize = 32;

class ByteReader
{
public:
    ByteReader(const uint8_t* data, size_t size)
        : data(data)
        , size(size)
    {
    }

    template<typename T>
    bool readLe(T& out)
    {
        if (pos + sizeof(T) > size)
            return false;
        std::memcpy(&out, data + pos, sizeof(T));
        pos += sizeof(T);
        return true;
    }

    bool readBytes(void* dst, size_t count)
    {
        if (count > size - pos)
            return false;
        if (count > 0)
            std::memcpy(dst, data + pos, count);
        pos += count;
        return true;
    }

    bool skip(size_t count)
    {
        if (count > size - pos)
            return false;
        pos += count;
        return true;
    }

    size_t remaining() const
    {
        return size - pos;
    }

private:
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
};

bool isValidEntryName(const std::string& name)
{
    if (name.empty() || name == "." || name == "..")
        return false;
    for (unsigned char c : name)
    {
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':')
            return false;
    }
    return true;
}

bool isValidCompressedSize(uint8_t algorithm, uint32_t uncompressedSize, uint32_t compressedSize)
{
    if (algorithm == kBrzCompressionNone)
        return compressedSize == uncompressedSize;
    if (algorithm == kBrzCompressionZstd)
    {
        const uint64_t u = static_cast<uint64_t>(uncompressedSize);
        const uint64_t bound = u + (u >> 8) + kMaxZstdFramingOverhead;
        return static_cast<uint64_t>(compressedSize) <= bound;
    }
    return false;
}

bool equalsIgnoreCaseAscii(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

std::optional<std::vector<uint8_t>> decompressBuffer(
    const uint8_t* src, size_t srcSize, uint8_t algorithm, uint32_t expectedUncompressedSize)
{
    if (algorithm == kBrzCompressionNone)
    {
        if (srcSize != expectedUncompressedSize)
            return std::nullopt;
        return std::vector<uint8_t>(src, src + srcSize);
    }

    if (algorithm == kBrzCompressionZstd)
    {
        const unsigned long long frameSize = ZSTD_getFrameContentSize(src, srcSize);
        if (frameSize == ZSTD_CONTENTSIZE_ERROR)
            return std::nullopt;
        if (frameSize != ZSTD_CONTENTSIZE_UNKNOWN && frameSize != expectedUncompressedSize)
            return std::nullopt;

        if (expectedUncompressedSize == 0)
        {
            uint8_t dummy = 0;
            const size_t rc = ZSTD_decompress(&dummy, 0, src, srcSize);
            if (ZSTD_isError(rc) || rc != 0)
                return std::nullopt;
            return std::vector<uint8_t>{};
        }

        // Stream high-ratio payloads so spoofed headers cannot trigger large upfront allocations.
        if (expectedUncompressedSize > std::max<size_t>(srcSize * 16, 65536))
        {
            struct DStreamDeleter
            {
                void operator()(ZSTD_DStream* s) const
                {
                    ZSTD_freeDStream(s);
                }
            };
            std::unique_ptr<ZSTD_DStream, DStreamDeleter> dstream(ZSTD_createDStream());
            if (!dstream || ZSTD_isError(ZSTD_initDStream(dstream.get())))
                return std::nullopt;

            std::vector<uint8_t> out;
            out.reserve(std::min<size_t>(expectedUncompressedSize, std::max<size_t>(srcSize * 4, 65536)));
            std::vector<uint8_t> chunk(65536);
            ZSTD_inBuffer input{src, srcSize, 0};
            size_t lastRc = 1;
            while (input.pos < input.size)
            {
                ZSTD_outBuffer output{chunk.data(), chunk.size(), 0};
                const size_t prevIn = input.pos;
                lastRc = ZSTD_decompressStream(dstream.get(), &output, &input);
                if (ZSTD_isError(lastRc))
                    return std::nullopt;
                if (output.pos > expectedUncompressedSize - out.size())
                    return std::nullopt;
                out.insert(out.end(), chunk.data(), chunk.data() + output.pos);
                if (input.pos == prevIn && output.pos == 0)
                    return std::nullopt;
            }
            while (lastRc != 0)
            {
                ZSTD_outBuffer output{chunk.data(), chunk.size(), 0};
                lastRc = ZSTD_decompressStream(dstream.get(), &output, &input);
                if (ZSTD_isError(lastRc))
                    return std::nullopt;
                if (output.pos > expectedUncompressedSize - out.size())
                    return std::nullopt;
                out.insert(out.end(), chunk.data(), chunk.data() + output.pos);
                if (output.pos == 0 && lastRc != 0)
                    return std::nullopt;
            }
            if (out.size() != expectedUncompressedSize)
                return std::nullopt;
            return out;
        }

        std::vector<uint8_t> out(expectedUncompressedSize);
        const size_t rc = ZSTD_decompress(out.data(), out.size(), src, srcSize);
        if (ZSTD_isError(rc) || rc != expectedUncompressedSize)
            return std::nullopt;
        return out;
    }

    return std::nullopt;
}
} // namespace

std::optional<BrzArchive> BrzArchive::open(const std::filesystem::path& archivePath)
{
    std::ifstream file(archivePath, std::ios::binary | std::ios::ate);
    if (!file)
        return std::nullopt;

    const std::streamoff endPos = file.tellg();
    if (endPos < 0)
        return std::nullopt;
    const uint64_t totalFileSize = static_cast<uint64_t>(endPos);

    constexpr uint64_t kHeaderSize = 4 + 1 + 4 + 4 + kHashSize;
    if (totalFileSize < kHeaderSize)
        return std::nullopt;

    file.seekg(0, std::ios::beg);
    uint8_t headerBuf[kHeaderSize];
    if (!file.read(reinterpret_cast<char*>(headerBuf), static_cast<std::streamsize>(kHeaderSize)))
        return std::nullopt;

    ByteReader header(headerBuf, kHeaderSize);
    char magic[4] = {};
    uint8_t indexCompression = 0;
    int32_t indexUncompressedSize = 0;
    int32_t indexCompressedSize = 0;
    if (!header.readBytes(magic, 4) || !header.readLe(indexCompression) || !header.readLe(indexUncompressedSize) ||
        !header.readLe(indexCompressedSize) || !header.skip(kHashSize))
        return std::nullopt;

    if (magic[0] != 'B' || magic[1] != 'R' || magic[2] != 'Z' || magic[3] != 0)
        return std::nullopt;
    if (indexCompression != kBrzCompressionNone && indexCompression != kBrzCompressionZstd)
        return std::nullopt;
    if (indexUncompressedSize < 0 || static_cast<uint32_t>(indexUncompressedSize) > kMaxIndexUncompressedSize)
        return std::nullopt;
    if (indexCompressedSize < 0 || static_cast<uint64_t>(indexCompressedSize) > totalFileSize - kHeaderSize)
        return std::nullopt;
    if (!isValidCompressedSize(indexCompression, static_cast<uint32_t>(indexUncompressedSize), static_cast<uint32_t>(indexCompressedSize)))
        return std::nullopt;

    std::vector<uint8_t> compressedIndex(static_cast<size_t>(indexCompressedSize));
    if (indexCompressedSize > 0 &&
        !file.read(reinterpret_cast<char*>(compressedIndex.data()), static_cast<std::streamsize>(indexCompressedSize)))
        return std::nullopt;

    const uint64_t blobStartOffset = kHeaderSize + static_cast<uint64_t>(indexCompressedSize);

    auto indexBytes = decompressBuffer(
        compressedIndex.data(), compressedIndex.size(), indexCompression, static_cast<uint32_t>(indexUncompressedSize));
    if (!indexBytes)
        return std::nullopt;

    ByteReader reader(indexBytes->data(), indexBytes->size());
    int32_t numFolders = 0;
    int32_t numFiles = 0;
    int32_t numBlobs = 0;
    if (!reader.readLe(numFolders) || !reader.readLe(numFiles) || !reader.readLe(numBlobs))
        return std::nullopt;
    if (numFolders < 0 || numFolders > kMaxFolders || numFiles < 0 || numFiles > kMaxFiles || numBlobs < 0 || numBlobs > kMaxBlobs)
        return std::nullopt;

    std::vector<int32_t> folderParents(static_cast<size_t>(numFolders), -1);
    for (int32_t i = 0; i < numFolders; ++i)
    {
        int32_t parentId = -1;
        if (!reader.readLe(parentId) || parentId < -1 || parentId >= numFolders)
            return std::nullopt;
        folderParents[static_cast<size_t>(i)] = parentId;
    }

    // Reject parent-chain cycles and excessive nesting depth using memoized depths.
    std::vector<int32_t> folderDepths(static_cast<size_t>(numFolders), 0);
    std::vector<int32_t> chain;
    for (int32_t start = 0; start < numFolders; ++start)
    {
        if (folderDepths[static_cast<size_t>(start)] > 0)
            continue;
        chain.clear();
        int32_t node = start;
        while (node != -1 && folderDepths[static_cast<size_t>(node)] == 0)
        {
            if (static_cast<int32_t>(chain.size()) >= kMaxFolderDepth)
                return std::nullopt;
            folderDepths[static_cast<size_t>(node)] = -1;
            chain.push_back(node);
            node = folderParents[static_cast<size_t>(node)];
        }
        if (node != -1 && folderDepths[static_cast<size_t>(node)] == -1)
            return std::nullopt;
        int32_t depth = (node != -1) ? folderDepths[static_cast<size_t>(node)] : 0;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        {
            if (++depth > kMaxFolderDepth)
                return std::nullopt;
            folderDepths[static_cast<size_t>(*it)] = depth;
        }
    }

    std::vector<uint16_t> folderNameLengths(static_cast<size_t>(numFolders));
    for (int32_t i = 0; i < numFolders; ++i)
    {
        uint16_t len = 0;
        if (!reader.readLe(len) || len < 1 || len > 1024)
            return std::nullopt;
        folderNameLengths[static_cast<size_t>(i)] = len;
    }

    std::vector<std::string> folderNames(static_cast<size_t>(numFolders));
    for (int32_t i = 0; i < numFolders; ++i)
    {
        std::string name(folderNameLengths[static_cast<size_t>(i)], '\0');
        if (!reader.readBytes(name.data(), name.size()) || !isValidEntryName(name))
            return std::nullopt;
        folderNames[static_cast<size_t>(i)] = std::move(name);
    }

    std::vector<int32_t> fileParents(static_cast<size_t>(numFiles), -1);
    for (int32_t i = 0; i < numFiles; ++i)
    {
        int32_t parentId = -1;
        if (!reader.readLe(parentId) || parentId < -1 || parentId >= numFolders)
            return std::nullopt;
        fileParents[static_cast<size_t>(i)] = parentId;
    }

    std::vector<int32_t> fileBlobIndices(static_cast<size_t>(numFiles), -1);
    for (int32_t i = 0; i < numFiles; ++i)
    {
        int32_t contentId = -1;
        if (!reader.readLe(contentId) || contentId < 0 || contentId >= numBlobs)
            return std::nullopt;
        fileBlobIndices[static_cast<size_t>(i)] = contentId;
    }

    std::vector<uint16_t> fileNameLengths(static_cast<size_t>(numFiles));
    for (int32_t i = 0; i < numFiles; ++i)
    {
        uint16_t len = 0;
        if (!reader.readLe(len) || len < 1 || len > 1024)
            return std::nullopt;
        fileNameLengths[static_cast<size_t>(i)] = len;
    }

    std::vector<std::string> fileNames(static_cast<size_t>(numFiles));
    for (int32_t i = 0; i < numFiles; ++i)
    {
        std::string name(fileNameLengths[static_cast<size_t>(i)], '\0');
        if (!reader.readBytes(name.data(), name.size()) || !isValidEntryName(name))
            return std::nullopt;
        fileNames[static_cast<size_t>(i)] = std::move(name);
    }

    std::vector<BrzBlobEntry> blobs(static_cast<size_t>(numBlobs));
    for (int32_t i = 0; i < numBlobs; ++i)
    {
        uint8_t comp = 0;
        if (!reader.readLe(comp) || (comp != kBrzCompressionNone && comp != kBrzCompressionZstd))
            return std::nullopt;
        blobs[static_cast<size_t>(i)].compression = comp;
    }

    uint64_t totalUncompressed = 0;
    for (int32_t i = 0; i < numBlobs; ++i)
    {
        int32_t sizeUncompressed = 0;
        if (!reader.readLe(sizeUncompressed) || sizeUncompressed < 0)
            return std::nullopt;
        const uint32_t uSize = static_cast<uint32_t>(sizeUncompressed);
        if (uSize > kMaxTotalUncompressedSize - totalUncompressed)
            return std::nullopt;
        totalUncompressed += uSize;
        blobs[static_cast<size_t>(i)].sizeUncompressed = uSize;
    }

    uint64_t currentOffset = blobStartOffset;
    for (int32_t i = 0; i < numBlobs; ++i)
    {
        int32_t sizeCompressed = 0;
        if (!reader.readLe(sizeCompressed) || sizeCompressed < 0)
            return std::nullopt;
        const uint32_t cSize = static_cast<uint32_t>(sizeCompressed);
        if (cSize > totalFileSize - currentOffset)
            return std::nullopt;
        if (!isValidCompressedSize(blobs[static_cast<size_t>(i)].compression, blobs[static_cast<size_t>(i)].sizeUncompressed, cSize))
            return std::nullopt;
        blobs[static_cast<size_t>(i)].sizeCompressed = cSize;
        blobs[static_cast<size_t>(i)].offset = currentOffset;
        currentOffset += cSize;
    }

    if (currentOffset != totalFileSize)
        return std::nullopt;

    // Skip trailing blob hashes (32 bytes each) and verify they fit in the index.
    if (!reader.skip(static_cast<size_t>(numBlobs) * kHashSize))
        return std::nullopt;

    // Precompute normalized relative folder paths within per-path and total budgets.
    std::vector<std::string> folderPaths(static_cast<size_t>(numFolders));
    std::vector<uint8_t> folderBuilt(static_cast<size_t>(numFolders), 0);
    size_t totalPathBytes = 0;
    for (int32_t i = 0; i < numFolders; ++i)
    {
        if (folderBuilt[static_cast<size_t>(i)])
            continue;
        chain.clear();
        int32_t cur = i;
        while (cur != -1 && !folderBuilt[static_cast<size_t>(cur)])
        {
            chain.push_back(cur);
            cur = folderParents[static_cast<size_t>(cur)];
        }
        std::string prefix = (cur != -1) ? folderPaths[static_cast<size_t>(cur)] : std::string{};
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        {
            const size_t idx = static_cast<size_t>(*it);
            const size_t addLen = (prefix.empty() ? 0 : 1) + folderNames[idx].size();
            if (addLen > kMaxPathLength - prefix.size())
                return std::nullopt;
            const size_t nextLen = prefix.size() + addLen;
            if (nextLen > kMaxTotalPathBytes - totalPathBytes)
                return std::nullopt;
            if (!prefix.empty())
                prefix += '/';
            prefix += folderNames[idx];
            folderPaths[idx] = prefix;
            totalPathBytes += nextLen;
            folderBuilt[idx] = 1;
        }
    }

    BrzArchive archive;
    archive.path = archivePath;
    archive.blobEntries = std::move(blobs);
    archive.fileEntries.reserve(static_cast<size_t>(numFiles));
    for (int32_t i = 0; i < numFiles; ++i)
    {
        BrzFileEntry entry;
        const int32_t parentId = fileParents[static_cast<size_t>(i)];
        const std::string& fileName = fileNames[static_cast<size_t>(i)];
        const size_t baseLen = (parentId != -1) ? folderPaths[static_cast<size_t>(parentId)].size() : 0;
        const size_t addLen = ((parentId != -1) ? 1 : 0) + fileName.size();
        if (addLen > kMaxPathLength - baseLen)
            return std::nullopt;
        const size_t entryLen = baseLen + addLen;
        if (entryLen > kMaxTotalPathBytes - totalPathBytes)
            return std::nullopt;
        totalPathBytes += entryLen;
        entry.path.reserve(entryLen);
        if (parentId != -1)
        {
            entry.path = folderPaths[static_cast<size_t>(parentId)];
            entry.path += '/';
        }
        entry.path += fileName;
        entry.blobIndex = static_cast<uint32_t>(fileBlobIndices[static_cast<size_t>(i)]);
        archive.fileEntries.push_back(std::move(entry));
    }

    return archive;
}

std::optional<std::string> BrzArchive::readFile(const std::string& relativePath, size_t maxBytes) const
{
    for (const BrzFileEntry& entry : fileEntries)
    {
        if (equalsIgnoreCaseAscii(entry.path, relativePath))
            return readEntry(entry, maxBytes);
    }
    return std::nullopt;
}

std::optional<std::string> BrzArchive::readEntry(const BrzFileEntry& entry, size_t maxBytes) const
{
    if (entry.blobIndex >= blobEntries.size())
        return std::nullopt;

    const BrzBlobEntry& blob = blobEntries[entry.blobIndex];
    const size_t limit = std::min<size_t>(maxBytes, kMaxBlobUncompressedSize);
    if (blob.sizeUncompressed > limit)
        return std::nullopt;

    std::ifstream file(path, std::ios::binary);
    if (!file)
        return std::nullopt;

    file.seekg(static_cast<std::streamoff>(blob.offset), std::ios::beg);
    if (!file)
        return std::nullopt;

    std::vector<uint8_t> compressed(blob.sizeCompressed);
    if (blob.sizeCompressed > 0 &&
        !file.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(blob.sizeCompressed)))
        return std::nullopt;

    auto uncompressed = decompressBuffer(compressed.data(), compressed.size(), blob.compression, blob.sizeUncompressed);
    if (!uncompressed)
        return std::nullopt;

    return std::string(reinterpret_cast<const char*>(uncompressed->data()), uncompressed->size());
}
