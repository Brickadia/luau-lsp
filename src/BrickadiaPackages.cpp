#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>

#include "LSP/BoundedJson.hpp"
#include "LSP/BrzArchive.hpp"
#include "LSP/Utils.hpp"
#include "Luau/Parser.h"

using namespace BrickadiaContentInternal;

namespace
{

constexpr size_t kMaxBundleJsonBytes = 1u * 1024u * 1024u;
constexpr size_t kMaxContentIndexJsonBytes = 32u * 1024u * 1024u;
constexpr size_t kMaxAssetRedirectsIniBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxDefineFileBytes = 4u * 1024u * 1024u;
constexpr size_t kMaxArchiveScanBytes = 64u * 1024u * 1024u;
constexpr size_t kMaxSearchDirsPerIndex = 16;
constexpr size_t kMaxDependenciesPerPackage = 128;
constexpr size_t kMaxPackages = 256;
constexpr int kMaxDefineWalkDepth = 32;
constexpr size_t kMaxDefineFilesPerPackage = 2000;

std::string canonicalPackageKey(const std::filesystem::path& path, const std::filesystem::path& trustedPrefix = {})
{
    if (!isSafeLocalPathChain(path, trustedPrefix))
        return BrickadiaContentIndex::normalizePathKey(path);
    std::error_code ec;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
    return BrickadiaContentIndex::normalizePathKey(ec ? path : canonical);
}

const std::unordered_map<std::string, std::vector<std::string>> kAssetClassSubclasses = {
    {"MaterialInterface", {"Material", "MaterialInstance", "MaterialInstanceConstant", "MaterialInstanceDynamic"}},
    {"SoundBase", {"SoundWave", "SoundCue", "MetaSoundSource"}},
    {"CameraShakeBase", {"LegacyCameraShake"}},
    {"AnimInstance", {"BRWeaponAnimInstance"}},
    {"BrickAsset", {"BasicBrick", "ProceduralBrick", "ProceduralGateBrick"}},
};

std::optional<std::string> extractIniQuotedField(std::string_view line, std::string_view key)
{
    std::string pattern;
    pattern.reserve(key.size() + 2);
    pattern.append(key);
    pattern.append("=\"");

    size_t searchFrom = 0;
    while (searchFrom < line.size())
    {
        const size_t pos = line.find(pattern, searchFrom);
        if (pos == std::string_view::npos)
            return std::nullopt;

        if (pos == 0 || line[pos - 1] == '(' || line[pos - 1] == ',' || line[pos - 1] == ' ' || line[pos - 1] == '\t')
        {
            const size_t start = pos + pattern.size();
            const size_t end = line.find('"', start);
            if (end == std::string_view::npos)
                return std::nullopt;
            return std::string(line.substr(start, end - start));
        }
        searchFrom = pos + 1;
    }

    return std::nullopt;
}

std::optional<std::string_view> getTableKeyString(const Luau::AstExprTable::Item& item)
{
    if (item.key)
    {
        if (auto keyStr = item.key->as<Luau::AstExprConstantString>())
            return std::string_view(keyStr->value.data, keyStr->value.size);
    }
    return std::nullopt;
}

BrickadiaContentIndex::WireMode parseWireMode(std::string_view value)
{
    if (value == "input")
        return BrickadiaContentIndex::WireMode::Input;
    if (value == "output")
        return BrickadiaContentIndex::WireMode::Output;
    return BrickadiaContentIndex::WireMode::None;
}

std::optional<BrickadiaContentIndex::DefMethod> parseDefMethod(std::string_view value)
{
    if (value == "Define")
        return BrickadiaContentIndex::DefMethod::Define;
    if (value == "Derive")
        return BrickadiaContentIndex::DefMethod::Derive;
    if (value == "Copy")
        return BrickadiaContentIndex::DefMethod::Copy;
    return std::nullopt;
}

void extractFieldsFromList(const Luau::AstExprTable* fieldsTable, std::vector<BrickadiaContentIndex::ExtractedFieldSpec>& outFields)
{
    for (const auto& fieldItem : fieldsTable->items)
    {
        if (fieldItem.kind != Luau::AstExprTable::Item::Kind::List || !fieldItem.value)
            continue;

        auto specTable = fieldItem.value->as<Luau::AstExprTable>();
        if (!specTable)
            continue;

        BrickadiaContentIndex::ExtractedFieldSpec field;

        for (const auto& optItem : specTable->items)
        {
            auto optKey = getTableKeyString(optItem);
            if (!optKey || !optItem.value)
                continue;

            auto str = optItem.value->as<Luau::AstExprConstantString>();
            if (!str)
                continue;

            const std::string_view val(str->value.data, str->value.size);
            if (*optKey == "name")
                field.name.assign(val);
            else if (*optKey == "type")
                field.type.assign(val);
            else if (*optKey == "wire")
                field.wire = parseWireMode(val);
        }

        if (field.name.empty())
            continue;

        if (field.type.empty())
            field.isOverride = true;

        outFields.push_back(std::move(field));
    }
}

struct ContentCallExtractor : Luau::AstVisitor
{
    std::vector<BrickadiaContentIndex::ExtractedDefinition> extracted;

    bool visit(Luau::AstExprCall* call) override
    {
        auto match = matchContentCall(call);
        if (!match)
            return true;

        const auto& [kind, methodName] = *match;
        auto method = parseDefMethod(methodName);
        if (!method)
            return true;

        Luau::AstExpr* idArg = nullptr;
        Luau::AstExpr* sourceArg = nullptr;
        Luau::AstExpr* tableArg = nullptr;

        if (*method == BrickadiaContentIndex::DefMethod::Define)
        {
            if (call->args.size < 1)
                return true;
            idArg = call->args.data[0];
            if (call->args.size >= 2)
                tableArg = call->args.data[1];
        }
        else
        {
            if (call->args.size < 2)
                return true;
            sourceArg = call->args.data[0];
            idArg = call->args.data[1];
            if (call->args.size >= 3)
                tableArg = call->args.data[2];
        }

        auto str = idArg->as<Luau::AstExprConstantString>();
        if (!str || str->value.size == 0)
            return true;

        BrickadiaContentIndex::ExtractedDefinition def;
        def.kind = kind;
        def.id.assign(str->value.data, str->value.size);
        def.location = str->location;
        def.method = *method;

        if (sourceArg)
        {
            if (auto srcStr = sourceArg->as<Luau::AstExprConstantString>())
                def.sourceId.assign(srcStr->value.data, srcStr->value.size);
        }

        if (tableArg)
        {
            if (auto table = tableArg->as<Luau::AstExprTable>())
            {
                for (const auto& item : table->items)
                {
                    auto itemKey = getTableKeyString(item);
                    if (!itemKey || !item.value)
                        continue;

                    if (*itemKey == "fields")
                    {
                        if (auto fieldsTable = item.value->as<Luau::AstExprTable>())
                            extractFieldsFromList(fieldsTable, def.fields);
                    }
                    else if (*itemKey == "abstract")
                    {
                        if (auto boolVal = item.value->as<Luau::AstExprConstantBool>())
                            def.isAbstract = boolVal->value;
                    }
                }
            }
        }

        extracted.push_back(std::move(def));
        return true;
    }
};

} // namespace

std::vector<BrickadiaContentIndex::ExtractedDefinition> BrickadiaContentIndex::extractDefinitionsFromSource(const std::string& source)
{
    if (source.find("Content.") == std::string::npos)
        return {};

    const bool hasCall = source.find(".Define") != std::string::npos || source.find(".Derive") != std::string::npos
        || source.find(".Copy") != std::string::npos;
    if (!hasCall)
        return {};

    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseOptions options;
    Luau::ParseResult parsed = Luau::Parser::parse(source.data(), source.size(), names, allocator, options);
    if (!parsed.root)
        return {};

    ContentCallExtractor extractor;
    parsed.root->visit(&extractor);
    return std::move(extractor.extracted);
}

bool BrickadiaContentIndex::updateDocument(const Uri& uri, const std::string& source)
{
    if (uri.scheme != "file")
        return false;

    const std::string fsPath = uri.fsPath();
    const std::filesystem::path nativePath = pathFromUtf8(fsPath);
    const std::string key = normalizePathKey(nativePath);
    filePathsByKey[key] = fsPath;

    auto defs = extractDefinitionsFromSource(source);
    const bool isDefine = isDefineLuauPath(nativePath);
    bool overlayChanged = false;

    if (isDefine)
    {
        static const std::vector<ExtractedDefinition> kEmptyDefs;
        const std::vector<ExtractedDefinition>* prevDefs = &kEmptyDefs;

        if (auto it = inMemoryFileDefinitions.find(key); it != inMemoryFileDefinitions.end())
        {
            prevDefs = &it->second;
        }
        else
        {
            for (const auto& [pkgKey, cache] : packageDiskCaches)
            {
                if (cache.isArchive || !isPathUnderDirectory(key, pkgKey))
                    continue;
                if (auto diskIt = cache.fileDefinitions.find(key); diskIt != cache.fileDefinitions.end())
                {
                    prevDefs = &diskIt->second;
                    break;
                }
            }
        }

        overlayChanged = !overlayDefinitionsEqual(*prevDefs, defs);
    }

    inMemoryFileDefinitions[key] = std::move(defs);

    return overlayChanged;
}

bool BrickadiaContentIndex::closeDocument(const Uri& uri)
{
    if (uri.scheme != "file")
        return false;

    const std::filesystem::path fsPath = pathFromUtf8(uri.fsPath());
    const std::string key = normalizePathKey(fsPath);

    std::vector<ExtractedDefinition> previousInMemory;
    if (auto it = inMemoryFileDefinitions.find(key); it != inMemoryFileDefinitions.end())
    {
        previousInMemory = std::move(it->second);
        inMemoryFileDefinitions.erase(it);
    }

    if (!isDefineLuauPath(fsPath))
        return false;

    std::vector<ExtractedDefinition> diskDefs;
    bool reloadedFromDisk = false;
    bool readAttempted = false;
    for (auto& [pkgKey, cache] : packageDiskCaches)
    {
        if (cache.isArchive || !isPathUnderDirectory(key, pkgKey))
            continue;

        if (!readAttempted)
        {
            readAttempted = true;
            if (auto content = readFileBounded(fsPath, kMaxDefineFileBytes))
            {
                filePathsByKey[key] = pathToUtf8(fsPath);
                diskDefs = extractDefinitionsFromSource(*content);
                reloadedFromDisk = true;
            }
        }

        if (reloadedFromDisk)
            cache.fileDefinitions[key] = diskDefs;
        else
            cache.fileDefinitions.erase(key);
    }

    static const std::vector<ExtractedDefinition> kEmptyDefs;
    return !overlayDefinitionsEqual(previousInMemory, reloadedFromDisk ? diskDefs : kEmptyDefs);
}

bool BrickadiaContentIndex::onDidChangeWatchedFile(const lsp::FileEvent& change)
{
    if (change.uri.scheme != "file")
        return false;

    const std::filesystem::path fsPath = pathFromUtf8(change.uri.fsPath());
    const std::string filename = pathToUtf8(fsPath.filename());

    if (filename == "BrickadiaContentIndex.json")
    {
        jsonIndexCache.erase(normalizePathKey(fsPath));
        return true;
    }

    if (filename == "DefaultAssetRedirects.ini")
    {
        assetRedirectsIniCache.loaded = false;
        assetRedirectsIniCache.searched = false;
        return false;
    }

    if (toLowerCopy(filename) == "bundle.json")
    {
        manifestCache.clear();
        return true;
    }

    if (isBrzExtension(fsPath))
    {
        const std::string brzKey = normalizePathKey(fsPath);
        manifestCache.erase(brzKey);
        packageDiskCaches.erase(brzKey);
        return true;
    }

    const std::string key = normalizePathKey(fsPath);
    if (inMemoryFileDefinitions.find(key) != inMemoryFileDefinitions.end())
        return false;

    const bool isDefine = isDefineLuauPath(fsPath);
    bool overlayChanged = false;
    bool matchedPackage = false;
    static const std::vector<ExtractedDefinition> kEmptyDefs;

    for (auto& [pkgKey, cache] : packageDiskCaches)
    {
        if (cache.isArchive)
            continue;

        const bool pathInsidePkg = isPathUnderDirectory(key, pkgKey) || key == pkgKey;
        const bool pkgInsideDeletedPath = change.type == lsp::FileChangeType::Deleted && isPathUnderDirectory(pkgKey, key);
        if (!pathInsidePkg && !pkgInsideDeletedPath)
            continue;

        matchedPackage = true;

        if (change.type == lsp::FileChangeType::Deleted)
        {
            for (auto fileIt = cache.fileDefinitions.begin(); fileIt != cache.fileDefinitions.end();)
            {
                if (fileIt->first == key || isPathUnderDirectory(fileIt->first, key))
                {
                    if (!overlayDefinitionsEqual(fileIt->second, kEmptyDefs))
                        overlayChanged = true;
                    fileIt = cache.fileDefinitions.erase(fileIt);
                }
                else
                {
                    ++fileIt;
                }
            }
        }
        else if (isDefine)
        {
            auto existingIt = cache.fileDefinitions.find(key);
            const std::vector<ExtractedDefinition>& oldDefs = existingIt != cache.fileDefinitions.end() ? existingIt->second : kEmptyDefs;
            if (auto content = readFileBounded(fsPath, kMaxDefineFileBytes))
            {
                filePathsByKey[key] = pathToUtf8(fsPath);
                auto newDefs = extractDefinitionsFromSource(*content);
                if (!overlayDefinitionsEqual(oldDefs, newDefs))
                    overlayChanged = true;
                cache.fileDefinitions[key] = std::move(newDefs);
            }
        }
    }

    if (!matchedPackage && isDefine)
        return true;

    return overlayChanged;
}

void BrickadiaContentIndex::loadJsonIndexFile(const std::filesystem::path& jsonPath)
{
    const std::string key = normalizePathKey(jsonPath);
    if (!isRegularNonSymlinkFile(jsonPath))
    {
        jsonIndexCache.erase(key);
        return;
    }

    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(jsonPath, ec);
    if (auto it = jsonIndexCache.find(key); it != jsonIndexCache.end() && it->second.exists && !ec && it->second.mtime == mtime)
        return;

    JsonIndexFile entry;
    entry.exists = true;
    entry.mtime = mtime;

    auto contents = readFileBounded(jsonPath, kMaxContentIndexJsonBytes);
    if (!contents)
    {
        jsonIndexCache[key] = std::move(entry);
        return;
    }

    nlohmann::json doc = parseJsonBounded(*contents);
    if (doc.is_discarded() || !doc.is_object())
    {
        jsonIndexCache[key] = std::move(entry);
        return;
    }

    auto readMap = [](const nlohmann::json& obj, std::unordered_map<std::string, std::vector<std::string>>& out)
    {
        if (!obj.is_object())
            return;
        for (auto it = obj.begin(); it != obj.end(); ++it)
        {
            if (!it.value().is_array())
                continue;
            auto& list = out[it.key()];
            for (const auto& item : it.value())
            {
                if (item.is_string())
                    list.push_back(item.get<std::string>());
            }
        }
    };

    if (doc.contains("assets"))
        readMap(doc["assets"], entry.assets);
    if (doc.contains("packageSearchDirs") && doc["packageSearchDirs"].is_array())
    {
        const std::filesystem::path rootPath =
            (!workspaceRoot.path.empty() && workspaceRoot.scheme == "file") ? pathFromUtf8(workspaceRoot.fsPath()) : std::filesystem::path{};

        for (const auto& item : doc["packageSearchDirs"])
        {
            if (entry.packageSearchDirs.size() >= kMaxSearchDirsPerIndex)
                break;
            if (!item.is_string())
                continue;

            const std::string raw = item.get<std::string>();
            if (raw.empty())
                continue;

            std::filesystem::path dirPath = pathFromUtf8(raw);
            if (isUncOrDevicePath(dirPath))
                continue;
            if (dirPath.is_relative())
                dirPath = jsonPath.parent_path() / dirPath;
            dirPath = dirPath.lexically_normal();
            // Reject UNC paths and any symlink/junction segment before ever probing or canonicalizing.
            if (!isSafeLocalPathChain(dirPath, rootPath))
                continue;

            entry.packageSearchDirs.push_back(std::move(dirPath));
        }
    }

    if (doc.contains("fieldSchemas") && doc["fieldSchemas"].is_object())
    {
        for (auto it = doc["fieldSchemas"].begin(); it != doc["fieldSchemas"].end(); ++it)
        {
            if (!it.value().is_object())
                continue;

            const auto& obj = it.value();
            ExtractedDefinition def;
            def.id = it.key();
            if (obj.contains("kind") && obj["kind"].is_string())
                def.kind = obj["kind"].get<std::string>();
            if (obj.contains("abstract") && obj["abstract"].is_boolean())
                def.isAbstract = obj["abstract"].get<bool>();
            if (obj.contains("parent") && obj["parent"].is_string())
            {
                def.method = DefMethod::Derive;
                def.sourceId = obj["parent"].get<std::string>();
            }
            else
            {
                def.method = DefMethod::Define;
            }

            if (obj.contains("fields") && obj["fields"].is_array())
            {
                for (const auto& fObj : obj["fields"])
                {
                    if (!fObj.is_object())
                        continue;

                    ExtractedFieldSpec f;
                    if (fObj.contains("name") && fObj["name"].is_string())
                        f.name = fObj["name"].get<std::string>();
                    if (fObj.contains("type") && fObj["type"].is_string())
                        f.type = fObj["type"].get<std::string>();
                    if (fObj.contains("refType") && fObj["refType"].is_string())
                        f.refType = fObj["refType"].get<std::string>();
                    if (fObj.contains("wire") && fObj["wire"].is_string())
                        f.wire = parseWireMode(fObj["wire"].get<std::string>());
                    if (!f.name.empty())
                        def.fields.push_back(std::move(f));
                }
            }

            entry.fieldSchemas[def.id] = std::move(def);
        }
    }

    jsonIndexCache[key] = std::move(entry);
}

void BrickadiaContentIndex::loadAssetRedirectsIni(const std::filesystem::path& startDir)
{
    std::error_code ec;
    std::filesystem::path iniPath;

    if (!assetRedirectsIniCache.path.empty())
    {
        iniPath = pathFromUtf8(assetRedirectsIniCache.path);
        if (!isRegularNonSymlinkFile(iniPath))
        {
            assetRedirectsIniCache = AssetRedirectsIniCache{};
            iniPath.clear();
        }
    }

    if (iniPath.empty() && !assetRedirectsIniCache.searched)
    {
        assetRedirectsIniCache.searched = true;
        std::filesystem::path dir = startDir;
        for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
        {
            const std::filesystem::path configDir = dir / "Config";
            const std::filesystem::path candidate = configDir / "DefaultAssetRedirects.ini";
            if (isNonSymlinkDirectory(configDir) && isRegularNonSymlinkFile(candidate))
            {
                iniPath = candidate;
                assetRedirectsIniCache.path = pathToUtf8(iniPath);
                break;
            }
            std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = std::move(parent);
        }
    }

    if (iniPath.empty())
        return;

    const auto mtime = std::filesystem::last_write_time(iniPath, ec);
    if (assetRedirectsIniCache.loaded && !ec && assetRedirectsIniCache.mtime == mtime)
        return;

    assetRedirectsIniCache.assets.clear();
    assetRedirectsIniCache.assetPaths.clear();
    assetRedirectsIniCache.mtime = mtime;
    assetRedirectsIniCache.loaded = true;

    auto contents = readFileBounded(iniPath, kMaxAssetRedirectsIniBytes);
    if (!contents)
        return;

    bool inSection = false;
    for (std::string_view sv : splitLinesView(*contents))
    {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
            sv.remove_prefix(1);

        if (sv.empty() || sv.front() == ';')
            continue;

        if (sv.front() == '[')
        {
            inSection = (sv == "[/Script/Brickadia.BRAssetRedirectSettings]");
            continue;
        }

        if (!inSection)
            continue;

        if (sv.rfind("+Redirects=(", 0) != 0 && sv.rfind("Redirects=(", 0) != 0)
            continue;

        auto id = extractIniQuotedField(sv, "Id");
        auto assetClass = extractIniQuotedField(sv, "Class");
        if (!id || !assetClass || id->empty() || assetClass->empty())
            continue;

        assetRedirectsIniCache.assets[*assetClass].push_back(*id);
        if (auto assetPath = extractIniQuotedField(sv, "Asset"))
            assetRedirectsIniCache.assetPaths[*id] = *assetPath;
    }
}

void BrickadiaContentIndex::refreshExternalIndices(const Uri& documentUri)
{
    for (const std::string& defPath : configuredDefinitionsPaths)
    {
        std::filesystem::path dir = pathFromUtf8(defPath).parent_path();
        if (!dir.empty())
            loadJsonIndexFile(dir / "BrickadiaContentIndex.json");
    }

    if (!workspaceTrusted)
        return;

    auto scanAncestorTypesDir = [this](std::filesystem::path dir)
    {
        for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
        {
            const std::filesystem::path typesDir = dir / ".types";
            const std::filesystem::path candidate = typesDir / "BrickadiaContentIndex.json";
            if (isNonSymlinkDirectory(typesDir) && isRegularNonSymlinkFile(candidate))
            {
                loadJsonIndexFile(candidate);
                break;
            }
            std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = std::move(parent);
        }
    };

    if (documentUri.scheme == "file")
        scanAncestorTypesDir(pathFromUtf8(documentUri.fsPath()).parent_path());
    if (!workspaceRoot.path.empty())
        scanAncestorTypesDir(pathFromUtf8(workspaceRoot.fsPath()));

    if (!workspaceRoot.path.empty())
        loadAssetRedirectsIni(pathFromUtf8(workspaceRoot.fsPath()));
    else if (documentUri.scheme == "file")
        loadAssetRedirectsIni(pathFromUtf8(documentUri.fsPath()).parent_path());
}

std::optional<BrickadiaContentIndex::PackageManifest> BrickadiaContentIndex::readPackageManifest(const std::filesystem::path& packagePath)
{
    if (isUncOrDevicePath(packagePath))
        return std::nullopt;

    const bool isArchive = isBrzExtension(packagePath) && isRegularNonSymlinkFile(packagePath);

    std::filesystem::path cacheTarget;
    if (isArchive)
    {
        cacheTarget = packagePath;
    }
    else
    {
        auto manifestPath = findLooseManifestPath(packagePath);
        if (!manifestPath)
            return std::nullopt;
        cacheTarget = std::move(*manifestPath);
    }

    std::error_code ec;
    const std::string key = normalizePathKey(cacheTarget);
    const auto mtime = std::filesystem::last_write_time(cacheTarget, ec);
    if (auto it = manifestCache.find(key); it != manifestCache.end() && !ec && it->second.mtime == mtime)
        return it->second.manifest;

    auto cacheNegative = [&]() -> std::optional<PackageManifest>
    {
        if (!ec)
            manifestCache[key] = ManifestCacheEntry{mtime, std::nullopt};
        return std::nullopt;
    };

    std::optional<std::string> contents;
    if (isArchive)
    {
        auto archive = BrzArchive::open(packagePath);
        if (!archive)
            return cacheNegative();
        contents = archive->readFile("bundle.json", kMaxBundleJsonBytes);
        if (!contents)
            contents = archive->readFile("Meta/Bundle.json", kMaxBundleJsonBytes);
    }
    else
    {
        contents = readFileBounded(cacheTarget, kMaxBundleJsonBytes);
    }

    if (!contents)
        return cacheNegative();

    nlohmann::json doc = parseJsonBounded(*contents);
    if (doc.is_discarded() || !doc.is_object())
        return cacheNegative();

    PackageManifest manifest;
    manifest.mtime = mtime;
    if (doc.contains("modId") && doc["modId"].is_string())
        manifest.id = doc["modId"].get<std::string>();
    else
        manifest.id = isArchive ? pathToUtf8(packagePath.stem()) : pathToUtf8(packagePath.filename());

    if (!isValidPackageId(manifest.id))
        return cacheNegative();

    if (doc.contains("dependencies") && doc["dependencies"].is_array())
    {
        std::unordered_set<std::string> seenDeps;
        for (const auto& dep : doc["dependencies"])
        {
            if (manifest.dependencies.size() >= kMaxDependenciesPerPackage)
                break;

            std::string depId;
            if (dep.is_string())
            {
                depId = dep.get<std::string>();
            }
            else if (dep.is_object() && dep.contains("modId") && dep["modId"].is_string())
            {
                if (!dep.contains("type") || !dep["type"].is_string() || dep["type"].get<std::string>() != "Blocked")
                    depId = dep["modId"].get<std::string>();
            }

            if (isValidPackageId(depId) && seenDeps.insert(depId).second)
                manifest.dependencies.push_back(std::move(depId));
        }
    }

    manifestCache[key] = ManifestCacheEntry{mtime, manifest};
    return manifest;
}

std::optional<std::filesystem::path> BrickadiaContentIndex::findPackageInDirs(
    const std::vector<std::filesystem::path>& searchDirs, const std::string& depId)
{
    if (!isValidPackageId(depId))
        return std::nullopt;

    const std::filesystem::path rootPath =
        (!workspaceRoot.path.empty() && workspaceRoot.scheme == "file") ? pathFromUtf8(workspaceRoot.fsPath()) : std::filesystem::path{};

    for (const std::filesystem::path& packagesDir : searchDirs)
    {
        if (packagesDir.empty() || !isSafeLocalPathChain(packagesDir, rootPath))
            continue;

        std::error_code ec;
        if (!std::filesystem::is_directory(packagesDir, ec) || ec)
            continue;

        // Direct folder match takes precedence over a packed archive in the same directory.
        std::filesystem::path directDir = packagesDir / depId;
        if (isNonSymlinkDirectory(directDir))
        {
            auto manifest = readPackageManifest(directDir);
            if (!manifest || manifest->id == depId)
                return directDir;
        }

        // Direct <modId>.brz match.
        std::filesystem::path directBrz = packagesDir / (depId + ".brz");
        if (isRegularNonSymlinkFile(directBrz))
        {
            auto manifest = readPackageManifest(directBrz);
            if (manifest && manifest->id == depId)
                return directBrz;
        }

        // Scan loose subdirectories whose manifest declares modId == depId.
        std::optional<std::filesystem::path> archiveMatch;
        std::filesystem::directory_iterator it(packagesDir, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::directory_iterator end;
        for (; !ec && it != end; it.increment(ec))
        {
            const std::filesystem::path entryPath = it->path();
            if (isNonSymlinkDirectory(entryPath))
            {
                if (auto manifest = readPackageManifest(entryPath); manifest && manifest->id == depId)
                    return entryPath;
            }
            else if (!archiveMatch && isRegularNonSymlinkFile(entryPath) && isBrzExtension(entryPath))
            {
                if (auto manifest = readPackageManifest(entryPath); manifest && manifest->id == depId)
                    archiveMatch = entryPath;
            }
        }

        if (archiveMatch)
            return archiveMatch;
    }

    return std::nullopt;
}

const BrickadiaContentIndex::PackageDiskCache& BrickadiaContentIndex::ensurePackageScanned(const std::filesystem::path& packagePath)
{
    const std::string pkgKey = normalizePathKey(packagePath);
    const bool isArchive = isBrzExtension(packagePath) && isRegularNonSymlinkFile(packagePath);

    auto& cache = packageDiskCaches[pkgKey];
    if (isArchive)
    {
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(packagePath, ec);
        if (cache.scanned && cache.isArchive && !ec && cache.mtime == mtime)
            return cache;

        cache.scanned = true;
        cache.isArchive = true;
        cache.mtime = mtime;
        cache.fileDefinitions.clear();

        auto archive = BrzArchive::open(packagePath);
        if (!archive)
            return cache;

        std::unordered_set<uint32_t> seenBlobs;
        size_t totalScannedBytes = 0;
        size_t scannedFiles = 0;
        for (const BrzFileEntry& entry : archive->files())
        {
            if (!isArchiveDefineLuauPath(entry.path))
                continue;
            if (!seenBlobs.insert(entry.blobIndex).second)
                continue;
            if (++scannedFiles > kMaxDefineFilesPerPackage || totalScannedBytes >= kMaxArchiveScanBytes)
                break;

            const size_t maxRead = std::min(kMaxDefineFileBytes, kMaxArchiveScanBytes - totalScannedBytes);
            if (auto content = archive->readEntry(entry, maxRead))
            {
                totalScannedBytes += content->size();
                cache.fileDefinitions[entry.path] = extractDefinitionsFromSource(*content);
            }
        }
        return cache;
    }

    if (cache.scanned && !cache.isArchive)
        return cache;

    cache.isArchive = false;
    cache.fileDefinitions.clear();
    std::filesystem::path defineDir = packagePath / "define";
    if (!isNonSymlinkDirectory(defineDir))
    {
        cache.scanned = true;
        return cache;
    }

    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(defineDir, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    size_t scannedFiles = 0;
    for (; !ec && it != end; it.increment(ec))
    {
        const std::filesystem::path entryPath = it->path();
        std::error_code entryEc;
        const auto st = std::filesystem::symlink_status(entryPath, entryEc);
        if (entryEc)
            continue;

        if (st.type() == std::filesystem::file_type::directory)
        {
            if (it.depth() >= kMaxDefineWalkDepth || !isNonSymlinkDirectory(entryPath))
                it.disable_recursion_pending();
            continue;
        }

        if (st.type() != std::filesystem::file_type::regular || !isRegularNonSymlinkFile(entryPath))
            continue;

        const std::string ext = toLowerCopy(pathToUtf8(entryPath.extension()));
        if (ext != ".luau" && ext != ".lua")
            continue;
        if (++scannedFiles > kMaxDefineFilesPerPackage)
            break;

        const std::string fileKey = normalizePathKey(entryPath);
        filePathsByKey[fileKey] = pathToUtf8(entryPath);
        if (auto content = readFileBounded(entryPath, kMaxDefineFileBytes))
            cache.fileDefinitions[fileKey] = extractDefinitionsFromSource(*content);
    }

    cache.scanned = true;
    return cache;
}

std::vector<std::filesystem::path> BrickadiaContentIndex::collectConfiguredSearchDirs() const
{
    std::vector<std::filesystem::path> dirs;
    std::unordered_set<std::string> seen;
    for (const auto& [_, jsonIndex] : jsonIndexCache)
    {
        if (!jsonIndex.exists)
            continue;
        for (const std::filesystem::path& dir : jsonIndex.packageSearchDirs)
        {
            if (seen.insert(normalizePathKey(dir)).second)
                dirs.push_back(dir);
        }
    }
    return dirs;
}

void BrickadiaContentIndex::expandPackageDependencies(std::vector<std::filesystem::path>& packages,
    std::unordered_set<std::string>& seenPackages, const std::vector<std::filesystem::path>& configuredSearchDirs)
{
    const std::filesystem::path rootPath =
        (!workspaceRoot.path.empty() && workspaceRoot.scheme == "file") ? pathFromUtf8(workspaceRoot.fsPath()) : std::filesystem::path{};
    for (size_t i = 0; i < packages.size() && packages.size() < kMaxPackages; ++i)
    {
        const std::filesystem::path pkgPath = packages[i];
        if (auto manifest = readPackageManifest(pkgPath))
        {
            std::vector<std::filesystem::path> searchDirs;
            std::unordered_set<std::string> seenDirs;
            const std::filesystem::path parentDir = pkgPath.parent_path();
            if (!parentDir.empty() && seenDirs.insert(canonicalPackageKey(parentDir, rootPath)).second)
                searchDirs.push_back(parentDir);
            for (const std::filesystem::path& dir : configuredSearchDirs)
            {
                if (isSafeLocalPathChain(dir, rootPath) && seenDirs.insert(canonicalPackageKey(dir, rootPath)).second)
                    searchDirs.push_back(dir);
            }

            for (const std::string& dep : manifest->dependencies)
            {
                if (packages.size() >= kMaxPackages)
                    break;
                if (auto depPath = findPackageInDirs(searchDirs, dep))
                {
                    if (seenPackages.insert(canonicalPackageKey(*depPath, rootPath)).second)
                        packages.push_back(*depPath);
                }
            }
        }
    }
}

std::vector<std::filesystem::path> BrickadiaContentIndex::collectWorkspacePackages(std::vector<std::string>& outOpenKeys)
{
    const std::vector<std::filesystem::path> configuredSearchDirs = collectConfiguredSearchDirs();

    std::vector<std::filesystem::path> packagesToScan;
    std::unordered_set<std::string> seenPackages;
    auto queuePackage = [&](const std::filesystem::path& pkgPath)
    {
        if (packagesToScan.size() >= kMaxPackages)
            return;
        if (seenPackages.insert(canonicalPackageKey(pkgPath)).second)
            packagesToScan.push_back(pkgPath);
    };

    auto scanPackagesInDir = [&](const std::filesystem::path& dirPath)
    {
        if (isUncOrDevicePath(dirPath))
            return;
        std::error_code dirEc;
        if (!std::filesystem::is_directory(dirPath, dirEc) || dirEc)
            return;
        std::vector<std::pair<std::string, std::filesystem::path>> found;
        std::filesystem::directory_iterator it(dirPath, std::filesystem::directory_options::skip_permission_denied, dirEc);
        std::filesystem::directory_iterator end;
        for (; !dirEc && it != end; it.increment(dirEc))
        {
            const std::filesystem::path entryPath = it->path();
            if (!isNonSymlinkDirectory(entryPath))
                continue;
            if (isPackageRootDir(entryPath))
                found.emplace_back(normalizePathKey(entryPath), entryPath);
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [_, path] : found)
            queuePackage(path);
    };

    const std::filesystem::path stopRoot =
        (!workspaceTrusted && workspaceRoot.scheme == "file") ? pathFromUtf8(workspaceRoot.fsPath()) : std::filesystem::path{};

    if (workspaceRoot.scheme == "file")
    {
        std::filesystem::path rootPath = pathFromUtf8(workspaceRoot.fsPath());
        if (isPackageRootDir(rootPath))
        {
            queuePackage(rootPath);
        }
        else
        {
            scanPackagesInDir(rootPath);
            if (isNonSymlinkDirectory(rootPath / "Packages"))
                scanPackagesInDir(rootPath / "Packages");
        }
    }

    outOpenKeys.clear();
    outOpenKeys.reserve(inMemoryFileDefinitions.size());
    for (const auto& [fileKey, _] : inMemoryFileDefinitions)
        outOpenKeys.push_back(fileKey);
    std::sort(outOpenKeys.begin(), outOpenKeys.end());

    for (const std::string& fileKey : outOpenKeys)
    {
        auto pathIt = filePathsByKey.find(fileKey);
        if (pathIt == filePathsByKey.end())
            continue;
        if (auto pkgRoot = findEnclosingPackageRoot(pathFromUtf8(pathIt->second).parent_path(), false, false, stopRoot); !pkgRoot.empty())
            queuePackage(pkgRoot);
    }

    expandPackageDependencies(packagesToScan, seenPackages, configuredSearchDirs);

    // Order packages dependency-first so dependent packages override their dependencies.
    std::unordered_map<std::string, size_t> indexByModId;
    indexByModId.reserve(packagesToScan.size());
    std::vector<std::optional<PackageManifest>> manifests(packagesToScan.size());
    for (size_t i = 0; i < packagesToScan.size(); ++i)
    {
        manifests[i] = readPackageManifest(packagesToScan[i]);
        if (manifests[i])
            indexByModId.emplace(manifests[i]->id, i);
    }

    std::vector<std::vector<size_t>> depsByIdx(packagesToScan.size());
    for (size_t i = 0; i < packagesToScan.size(); ++i)
    {
        if (!manifests[i])
            continue;
        for (const std::string& dep : manifests[i]->dependencies)
        {
            if (auto it = indexByModId.find(dep); it != indexByModId.end() && it->second != i)
                depsByIdx[i].push_back(it->second);
        }
    }

    std::vector<uint8_t> visitState(packagesToScan.size(), 0);
    std::vector<std::filesystem::path> ordered;
    ordered.reserve(packagesToScan.size());
    std::vector<std::pair<size_t, size_t>> stack;
    for (size_t start = 0; start < packagesToScan.size(); ++start)
    {
        if (visitState[start] != 0)
            continue;
        visitState[start] = 1;
        stack.emplace_back(start, 0);
        while (!stack.empty())
        {
            auto& [idx, depPos] = stack.back();
            if (depPos < depsByIdx[idx].size())
            {
                const size_t depIdx = depsByIdx[idx][depPos++];
                if (visitState[depIdx] == 0)
                {
                    visitState[depIdx] = 1;
                    stack.emplace_back(depIdx, 0);
                }
            }
            else
            {
                visitState[idx] = 2;
                ordered.push_back(std::move(packagesToScan[idx]));
                stack.pop_back();
            }
        }
    }

    return ordered;
}

BrickadiaContentIndex::VisibleIdSet BrickadiaContentIndex::collectVisibleIds(const AssetIdTarget& target, const Uri& documentUri)
{
    refreshExternalIndices(documentUri);

    VisibleIdSet result;

    const std::filesystem::path stopRoot =
        (!workspaceTrusted && workspaceRoot.scheme == "file") ? pathFromUtf8(workspaceRoot.fsPath()) : std::filesystem::path{};

    std::filesystem::path currentPackageRoot;
    if (documentUri.scheme == "file")
    {
        currentPackageRoot = findEnclosingPackageRoot(pathFromUtf8(documentUri.fsPath()).parent_path(), true, true, stopRoot);
        if (!currentPackageRoot.empty())
        {
            if (auto manifest = readPackageManifest(currentPackageRoot))
                result.ownPackageId = manifest->id;
        }
    }

    auto collectRedirectClass = [&](const std::string& cls, const std::string& fallbackDesc, const std::string& pathPrefix)
    {
        if (!assetRedirectsIniCache.loaded)
            return;
        if (auto it = assetRedirectsIniCache.assets.find(cls); it != assetRedirectsIniCache.assets.end())
        {
            for (const std::string& id : it->second)
            {
                result.ids.insert(id);
                if (auto pathIt = assetRedirectsIniCache.assetPaths.find(id); pathIt != assetRedirectsIniCache.assetPaths.end())
                    result.descriptions[id] = pathPrefix + inlineCode(pathIt->second);
                else if (result.descriptions.find(id) == result.descriptions.end())
                    result.descriptions[id] = fallbackDesc;
            }
        }
    };

    auto collectIndexedAssets = [&](const std::string& className, const std::string& fallbackDesc, const std::string& pathPrefix)
    {
        std::vector<std::string> matchingClasses{className};
        if (auto it = kAssetClassSubclasses.find(className); it != kAssetClassSubclasses.end())
            matchingClasses.insert(matchingClasses.end(), it->second.begin(), it->second.end());

        for (const auto& [_, jsonIndex] : jsonIndexCache)
        {
            if (!jsonIndex.exists)
                continue;
            for (const std::string& cls : matchingClasses)
            {
                if (auto it = jsonIndex.assets.find(cls); it != jsonIndex.assets.end())
                {
                    for (const std::string& id : it->second)
                    {
                        result.ids.insert(id);
                        if (result.descriptions.find(id) == result.descriptions.end())
                            result.descriptions[id] = fallbackDesc;
                    }
                }
            }
        }

        for (const std::string& cls : matchingClasses)
            collectRedirectClass(cls, fallbackDesc, pathPrefix);
    };

    if (target.category == AssetIdCategory::Asset)
    {
        collectIndexedAssets(target.name, inlineCode(target.name) + " asset", inlineCode(target.name) + " asset: ");
    }
    else
    {
        std::unordered_set<std::string> matchingKinds{target.name};
        if (target.includeSubtypes)
        {
            if (auto subIt = definitionKindSubtypes().find(target.name); subIt != definitionKindSubtypes().end())
                matchingKinds.insert(subIt->second.begin(), subIt->second.end());
        }

        if (target.name == "BrickAsset")
            collectIndexedAssets("BrickAsset", "`BrickAsset` redirect", "`BrickAsset`: ");

        // Legacy Blueprint content kinds (e.g. BRDamageType) can also live in DefaultAssetRedirects.ini.
        if (assetRedirectsIniCache.loaded)
        {
            const std::string fallbackDesc = inlineCode(target.name) + " definition";
            const std::string pathPrefix = inlineCode(target.name) + " asset: ";
            for (const std::string& kind : matchingKinds)
            {
                if (kind == "BrickAsset")
                    continue;
                collectRedirectClass(kind, fallbackDesc, pathPrefix);
                collectRedirectClass("BR" + kind, fallbackDesc, pathPrefix);
            }
        }

        std::vector<std::filesystem::path> configuredSearchDirs = collectConfiguredSearchDirs();

        std::vector<std::filesystem::path> packagesToInclude;
        std::unordered_set<std::string> visitedPackages;

        if (!currentPackageRoot.empty())
        {
            packagesToInclude.push_back(currentPackageRoot);
            visitedPackages.insert(canonicalPackageKey(currentPackageRoot));
        }

        expandPackageDependencies(packagesToInclude, visitedPackages, configuredSearchDirs);

        auto addDefsFromFile = [&](const std::string& fileKey, const std::vector<ExtractedDefinition>& defs, const std::string& pkgLabel,
                                   const std::filesystem::path& pkgRoot, bool isArchive)
        {
            for (const auto& def : defs)
            {
                if (matchingKinds.count(def.kind) == 0)
                    continue;

                result.ids.insert(def.id);
                if (!isArchive)
                {
                    const auto pathIt = filePathsByKey.find(fileKey);
                    const std::string& actualPath = pathIt != filePathsByKey.end() ? pathIt->second : fileKey;
                    result.locations[def.id].push_back(DefinitionLocation{actualPath, def.location});
                }

                std::string desc = inlineCode(target.name) + " definition";
                if (!pkgLabel.empty())
                    desc += " in " + inlineCode(pkgLabel);

                if (isArchive)
                {
                    if (!fileKey.empty())
                        desc += " (" + inlineCode(fileKey) + ")";
                }
                else if (!pkgRoot.empty())
                {
                    auto rel = pathFromUtf8(fileKey).lexically_relative(pathFromUtf8(normalizePathKey(pkgRoot)));
                    std::string relStr = pathToUtf8(rel);
#ifdef _WIN32
                    std::replace(relStr.begin(), relStr.end(), '\\', '/');
#endif
                    if (!relStr.empty())
                        desc += " (" + inlineCode(relStr) + ")";
                }
                result.descriptions[def.id] = std::move(desc);
            }
        };

        std::unordered_set<std::string> consumedInMemoryFiles;

        for (const std::filesystem::path& pkgRoot : packagesToInclude)
        {
            const PackageDiskCache& cache = ensurePackageScanned(pkgRoot);
            const bool isArchive = isBrzExtension(pkgRoot);
            std::string pkgLabel = isArchive ? pathToUtf8(pkgRoot.stem()) : pathToUtf8(pkgRoot.filename());
            if (auto manifest = readPackageManifest(pkgRoot); manifest && !manifest->id.empty())
                pkgLabel = manifest->id;

            for (const auto& [fileKey, diskDefs] : cache.fileDefinitions)
            {
                if (!cache.isArchive)
                {
                    if (auto memIt = inMemoryFileDefinitions.find(fileKey); memIt != inMemoryFileDefinitions.end())
                    {
                        addDefsFromFile(fileKey, memIt->second, pkgLabel, pkgRoot, false);
                        consumedInMemoryFiles.insert(fileKey);
                        continue;
                    }
                }

                addDefsFromFile(fileKey, diskDefs, pkgLabel, pkgRoot, cache.isArchive);
            }

            if (!isArchive)
            {
                const std::string defineDirKey = normalizePathKey(pkgRoot / "define");
                for (const auto& [fileKey, memDefs] : inMemoryFileDefinitions)
                {
                    if (consumedInMemoryFiles.count(fileKey))
                        continue;
                    if (isPathUnderDirectory(fileKey, defineDirKey))
                    {
                        addDefsFromFile(fileKey, memDefs, pkgLabel, pkgRoot, false);
                        consumedInMemoryFiles.insert(fileKey);
                    }
                }
            }
        }

        // Always include the current document's own in-memory definitions (e.g. standalone files outside define/).
        if (documentUri.scheme == "file")
        {
            const std::string currentKey = normalizePathKey(pathFromUtf8(documentUri.fsPath()));
            if (!consumedInMemoryFiles.count(currentKey))
            {
                if (auto memIt = inMemoryFileDefinitions.find(currentKey); memIt != inMemoryFileDefinitions.end())
                    addDefsFromFile(currentKey, memIt->second, result.ownPackageId, currentPackageRoot, false);
            }
        }
    }

    for (const std::string& id : result.ids)
    {
        if (id.rfind("base:", 0) == 0)
        {
            result.hasKnownBase = true;
            break;
        }
    }

    return result;
}
