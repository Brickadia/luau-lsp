#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct BrzFileEntry
{
    std::string path;
    uint32_t blobIndex = 0;
};

struct BrzBlobEntry
{
    uint8_t compression = 0;
    uint32_t sizeUncompressed = 0;
    uint32_t sizeCompressed = 0;
    uint64_t offset = 0;
};

class BrzArchive
{
public:
    static constexpr size_t kMaxBlobUncompressedSize = 64u * 1024u * 1024u;

    static std::optional<BrzArchive> open(const std::filesystem::path& path);

    const std::filesystem::path& archivePath() const
    {
        return path;
    }

    const std::vector<BrzFileEntry>& files() const
    {
        return fileEntries;
    }

    std::optional<std::string> readFile(const std::string& relativePath, size_t maxBytes = kMaxBlobUncompressedSize) const;
    std::optional<std::string> readEntry(const BrzFileEntry& entry, size_t maxBytes = kMaxBlobUncompressedSize) const;

private:
    std::filesystem::path path;
    std::vector<BrzFileEntry> fileEntries;
    std::vector<BrzBlobEntry> blobEntries;
};
