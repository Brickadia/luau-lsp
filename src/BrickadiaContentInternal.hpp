#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Luau/Ast.h"

namespace BrickadiaContentInternal
{

// Runtime Content.<Kind>.Get accepts base kinds whose definitions are registered under specialized define-stage kinds.
const std::unordered_map<std::string, std::vector<std::string>>& definitionKindSubtypes();

std::string toLowerCopy(std::string_view text);
bool startsWithCI(std::string_view text, std::string_view prefix);
bool containsCI(std::string_view text, std::string_view needle);
bool endsWithCI(std::string_view text, std::string_view suffix);
std::vector<std::string_view> splitLinesView(std::string_view text);

std::string pathToUtf8(const std::filesystem::path& path);
std::filesystem::path pathFromUtf8(std::string_view utf8);
bool isValidPackageId(std::string_view id);
bool isValidLuauFieldIdentifier(std::string_view name);
bool isUncOrDevicePath(const std::filesystem::path& path);
bool isRegularNonSymlinkFile(const std::filesystem::path& path);
bool isNonSymlinkDirectory(const std::filesystem::path& path);
bool isSafeLocalPathChain(const std::filesystem::path& path, const std::filesystem::path& trustedPrefix = {});
std::optional<std::string> readFileBounded(const std::filesystem::path& path, size_t maxBytes);

bool isBrzExtension(const std::filesystem::path& path);
std::optional<std::filesystem::path> findLooseManifestPath(const std::filesystem::path& packageDir);
bool isPackageRootDir(const std::filesystem::path& dir);
bool isArchiveDefineLuauPath(std::string_view archiveRelPath);
bool isDefineLuauPath(const std::filesystem::path& path);
bool isPathUnderDirectory(const std::string& normalizedFile, const std::string& normalizedDir);
std::filesystem::path findEnclosingPackageRoot(const std::filesystem::path& startDir, bool fallbackToDefineParent = false,
    bool requireManifestOnly = false, const std::filesystem::path& stopAtDir = {});

std::optional<std::pair<std::string, std::string>> matchContentCall(const Luau::AstExprCall* call);

} // namespace BrickadiaContentInternal
