#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>
#include <cctype>

using namespace BrickadiaContentInternal;

namespace
{

constexpr size_t kMaxFieldsPerDef = 512;
constexpr size_t kMaxOverloadsPerRegistry = 512;
constexpr size_t kMaxDefsPerKind = 2048;
constexpr size_t kMaxTotalOverlayDefs = 4096;
constexpr size_t kMaxOverlayBytes = 4u * 1024u * 1024u;

template<typename Map, typename Fn>
void walkExternTypeChain(const Map& metas, std::string_view startType, bool stopAtRootTypes, Fn&& fn)
{
    std::string cur(startType);
    for (int depth = 0; depth < 16 && !cur.empty(); ++depth)
    {
        if (stopAtRootTypes && (cur == "Asset" || cur == "Object"))
            break;
        auto it = metas.find(cur);
        if (it == metas.end())
        {
            fn(cur, nullptr);
            break;
        }
        if (!fn(cur, &it->second))
            break;
        cur = it->second.superName;
    }
}

std::string toPascalCase(std::string_view input)
{
    std::string out;
    out.reserve(input.size() + 2);
    bool upperNext = true;
    for (char ch : input)
    {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
        {
            out.push_back(upperNext ? static_cast<char>(std::toupper(static_cast<unsigned char>(ch))) : ch);
            upperNext = false;
        }
        else if (ch >= '0' && ch <= '9')
        {
            out.push_back(ch);
            upperNext = false;
        }
        else
        {
            upperNext = true;
        }
    }
    if (out.empty() || (out[0] >= '0' && out[0] <= '9'))
        out.insert(out.begin(), '_');
    return out;
}

void splitContentId(std::string_view id, std::string_view& outPkg, std::string_view& outDir, std::string_view& outLeaf)
{
    const size_t colon = id.find(':');
    outPkg = colon != std::string_view::npos ? id.substr(0, colon) : std::string_view{};
    const std::string_view path = colon != std::string_view::npos ? id.substr(colon + 1) : id;
    const size_t lastSlash = path.rfind('/');
    if (lastSlash != std::string_view::npos)
    {
        outDir = path.substr(0, lastSlash);
        outLeaf = path.substr(lastSlash + 1);
    }
    else
    {
        outDir = {};
        outLeaf = path;
    }
}

std::string allocateRuntimeTypeName(std::string_view id, bool needsKindType, const std::unordered_map<std::string, int>& leafCounts,
    std::unordered_set<std::string>& usedNames, std::unordered_map<std::string, int>& nextSuffixByBase)
{
    std::string_view pkg, dir, leaf;
    splitContentId(id, pkg, dir, leaf);
    const std::string leafPascal = toPascalCase(leaf);

    auto tryClaim = [&](const std::string& candidate) -> bool
    {
        if (usedNames.count(candidate))
            return false;
        if (needsKindType && usedNames.count(candidate + "Type"))
            return false;
        usedNames.insert(candidate);
        if (needsKindType)
            usedNames.insert(candidate + "Type");
        return true;
    };

    auto leafIt = leafCounts.find(leafPascal);
    if ((leafIt == leafCounts.end() || leafIt->second <= 1) && tryClaim(leafPascal))
        return leafPascal;

    std::string dirLeaf;
    if (!dir.empty())
    {
        dirLeaf = toPascalCase(dir) + leafPascal;
        if (tryClaim(dirLeaf))
            return dirLeaf;
    }

    std::string full = leafPascal;
    if (!pkg.empty())
        full = toPascalCase(pkg) + (dir.empty() ? leafPascal : dirLeaf);

    if (tryClaim(full))
        return full;

    int& suffix = nextSuffixByBase[full];
    if (suffix < 2)
        suffix = 2;
    while (true)
    {
        const std::string numbered = full + "_" + std::to_string(suffix++);
        if (tryClaim(numbered))
            return numbered;
    }
}

std::string escapeLuauStringLiteral(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (char ch : input)
    {
        if (ch == '\\' || ch == '"')
        {
            out.push_back('\\');
            out.push_back(ch);
        }
        else if (ch == '\n')
        {
            out.append("\\n");
        }
        else if (ch == '\r')
        {
            out.append("\\r");
        }
        else if (static_cast<unsigned char>(ch) >= 0x20)
        {
            out.push_back(ch);
        }
    }
    return out;
}

} // namespace

bool BrickadiaContentIndex::isOverlayRelevantDefinition(const ExtractedDefinition& def) const
{
    if (def.kind == "Struct" || def.kind == "Component")
        return true;

    const std::string regKind = resolveRuntimeOverlayKind(def.kind);
    if (regKind.empty())
        return false;

    if (registryUsesRecordFields(runtimeContentRegistries.at(regKind)))
        return true;

    return !def.fields.empty() || !def.sourceId.empty();
}

bool BrickadiaContentIndex::overlayDefinitionsEqual(
    const std::vector<ExtractedDefinition>& a, const std::vector<ExtractedDefinition>& b) const
{
    size_t ia = 0;
    size_t ib = 0;
    while (true)
    {
        while (ia < a.size() && !isOverlayRelevantDefinition(a[ia]))
            ++ia;
        while (ib < b.size() && !isOverlayRelevantDefinition(b[ib]))
            ++ib;

        if (ia == a.size() || ib == b.size())
            return ia == a.size() && ib == b.size();

        const auto& da = a[ia++];
        const auto& db = b[ib++];
        const bool sameHeader = da.kind == db.kind && da.id == db.id && da.method == db.method && da.sourceId == db.sourceId;
        if (!sameHeader || da.isAbstract != db.isAbstract || !(da.fields == db.fields))
            return false;
    }
}

bool BrickadiaContentIndex::externTypeInheritsFrom(std::string_view typeName, std::string_view ancestor) const
{
    bool inherits = false;
    walkExternTypeChain(externTypeMetas, typeName, /*stopAtRootTypes=*/false,
        [&](const std::string& cur, const ExternTypeMeta*) -> bool
        {
            if (cur == ancestor)
            {
                inherits = true;
                return false;
            }
            return true;
        });
    return inherits;
}

std::string BrickadiaContentIndex::resolveRuntimeOverlayKind(std::string_view kind) const
{
    const std::string key(kind);
    if (runtimeContentRegistries.count(key) > 0)
        return key;
    for (const auto& [parent, subs] : definitionKindSubtypes())
    {
        for (const std::string& sub : subs)
        {
            if (sub == kind && runtimeContentRegistries.count(parent) > 0)
                return parent;
        }
    }
    return {};
}

bool BrickadiaContentIndex::registryUsesRecordFields(std::string_view returnType) const
{
    bool usesRecords = false;
    walkExternTypeChain(externTypeMetas, returnType, /*stopAtRootTypes=*/false,
        [&](const std::string&, const ExternTypeMeta* meta) -> bool
        {
            if (!meta)
                return false;
            for (const RuntimeHookMeta& hook : meta->hooks)
            {
                auto aliasIt = typeAliasMetas.find(hook.eventType);
                if (aliasIt != typeAliasMetas.end() && aliasIt->second.hasGenericParam && aliasIt->second.defaultIsTable)
                {
                    usesRecords = true;
                    return false;
                }
            }
            return true;
        });
    return usesRecords;
}

std::vector<BrickadiaContentIndex::RuntimeHookMeta> BrickadiaContentIndex::collectRegistryHooks(std::string_view returnType) const
{
    std::vector<std::string> chain;
    walkExternTypeChain(externTypeMetas, returnType, /*stopAtRootTypes=*/true,
        [&](const std::string& cur, const ExternTypeMeta* meta) -> bool
        {
            chain.push_back(cur);
            return meta != nullptr;
        });

    std::vector<RuntimeHookMeta> hooks;
    std::unordered_map<std::string, size_t> indexByName;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
    {
        auto metaIt = externTypeMetas.find(*it);
        if (metaIt == externTypeMetas.end())
            continue;
        for (const RuntimeHookMeta& hook : metaIt->second.hooks)
        {
            auto aliasIt = typeAliasMetas.find(hook.eventType);
            if (aliasIt == typeAliasMetas.end() || !aliasIt->second.hasGenericParam)
                continue;
            if (auto existing = indexByName.find(hook.name); existing != indexByName.end())
            {
                hooks[existing->second] = hook;
            }
            else
            {
                indexByName[hook.name] = hooks.size();
                hooks.push_back(hook);
            }
        }
    }
    return hooks;
}

std::string BrickadiaContentIndex::mapSchemaFieldToLuauType(const std::string& type, const std::string& refType,
    const std::unordered_map<std::string, std::string>& structTypeNames, const std::unordered_set<std::string>& reservedTypeNames,
    bool nonNullObjectRefs) const
{
    if (type == "boolean" || type == "exec")
        return "boolean";
    if (type == "integer")
        return "integer";
    if (type == "number")
        return "number";
    if (type == "string")
        return "string";
    if (type == "WireValue" || type == "wireValue")
        return "WireValue";

    const std::string& ref = !refType.empty() ? refType : type;

    if (type == "scriptStruct" || ref.find(':') != std::string::npos)
    {
        if (auto it = structTypeNames.find(ref); it != structTypeNames.end())
            return it->second;
        return "any";
    }

    auto knownOrAny = [&](const std::string& typeName, const char* suffix = "") -> std::string
    {
        if (auto aliasIt = typeAliasMetas.find(typeName); aliasIt != typeAliasMetas.end() && aliasIt->second.hasRequiredGenericParam)
            return "any";
        return (reservedTypeNames.empty() || reservedTypeNames.count(typeName) > 0) ? (typeName + suffix) : "any";
    };

    if (ref == "WeaponStateMachine" || ref == "EmoteType")
        return knownOrAny("Asset", "?");

    if (type == "classRef" || type == "objectRef")
    {
        const char* suffix = (nonNullObjectRefs && type == "objectRef") ? "" : "?";
        if (!refType.empty() && isValidLuauFieldIdentifier(refType))
            return knownOrAny(refType, suffix);
        return knownOrAny(type == "classRef" ? "Asset" : "Object", suffix);
    }

    static const std::unordered_map<std::string_view, std::string_view> kLegacyLowerNames = {
        {"brick", "Brick?"},
        {"component", "Component?"},
        {"vector3", "Vector3"},
        {"vector3i", "Vector3i"},
        {"color", "Color"},
        {"byteColor", "ByteColor"},
        {"rotator", "Rotator"},
        {"quat", "Quat"},
    };
    if (auto it = kLegacyLowerNames.find(ref); it != kLegacyLowerNames.end())
    {
        const std::string_view mapped = it->second;
        const bool nullable = mapped.back() == '?';
        const std::string base(nullable ? mapped.substr(0, mapped.size() - 1) : mapped);
        return knownOrAny(base, nullable ? "?" : "");
    }

    if (externTypeInheritsFrom(ref, "Object"))
        return knownOrAny(ref, nonNullObjectRefs ? "" : "?");

    if (externTypeInheritsFrom(ref, "Asset"))
        return knownOrAny(ref, "?");

    static const std::unordered_set<std::string_view> kNilableHandleTypes = {
        "Brick", "BrickId", "Component", "EntityId", "PortRef", "Subscription",
    };
    if (kNilableHandleTypes.count(ref) > 0)
        return knownOrAny(ref, "?");

    if (isValidLuauFieldIdentifier(ref))
        return knownOrAny(ref);

    return "any";
}

std::string BrickadiaContentIndex::buildRuntimeOverlayDefinitions(const std::unordered_set<std::string>& reservedTypeNames)
{
    overlayTypeSources.clear();

    if (runtimeContentRegistries.empty())
        return {};

    refreshExternalIndices(workspaceRoot);

    std::unordered_map<std::string, std::unordered_map<std::string, ExtractedDefinition>> defsByKind;
    size_t totalOverlayDefs = 0;

    auto ingestOne = [&](const ExtractedDefinition& def)
    {
        const std::string targetKind = (def.kind == "Struct") ? std::string("Struct") : resolveRuntimeOverlayKind(def.kind);
        if (targetKind.empty())
            return;

        auto& kindMap = defsByKind[targetKind];
        auto it = kindMap.find(def.id);
        if (it != kindMap.end())
        {
            it->second = def;
            return;
        }
        if (kindMap.size() >= kMaxDefsPerKind || totalOverlayDefs >= kMaxTotalOverlayDefs)
            return;
        kindMap.emplace(def.id, def);
        ++totalOverlayDefs;
    };

    std::vector<std::string> sortedJsonKeys;
    sortedJsonKeys.reserve(jsonIndexCache.size());
    for (const auto& [key, jsonIndex] : jsonIndexCache)
    {
        if (jsonIndex.exists)
            sortedJsonKeys.push_back(key);
    }
    std::sort(sortedJsonKeys.begin(), sortedJsonKeys.end());
    for (const std::string& key : sortedJsonKeys)
    {
        const auto& schemas = jsonIndexCache[key].fieldSchemas;
        std::vector<std::string> ids;
        ids.reserve(schemas.size());
        for (const auto& [id, _] : schemas)
            ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        for (const std::string& id : ids)
            ingestOne(schemas.at(id));
    }

    std::vector<std::string> openKeys;
    const std::vector<std::filesystem::path> packagesToScan = collectWorkspacePackages(openKeys);

    // Ingest in dependency-first order so dependent packages override their dependencies,
    // applying open in-memory files during their owning package's turn.
    std::unordered_set<std::string> consumedOpenKeys;
    for (const std::filesystem::path& pkgPath : packagesToScan)
    {
        const PackageDiskCache& cache = ensurePackageScanned(pkgPath);
        std::vector<std::string> pkgFileKeys;
        pkgFileKeys.reserve(cache.fileDefinitions.size());
        for (const auto& [fileKey, _] : cache.fileDefinitions)
            pkgFileKeys.push_back(fileKey);

        if (!cache.isArchive)
        {
            const std::string defineDirKey = normalizePathKey(pkgPath / "define");
            for (const std::string& openKey : openKeys)
            {
                if (cache.fileDefinitions.find(openKey) == cache.fileDefinitions.end() && isPathUnderDirectory(openKey, defineDirKey))
                    pkgFileKeys.push_back(openKey);
            }
        }

        std::sort(pkgFileKeys.begin(), pkgFileKeys.end());
        for (const std::string& fileKey : pkgFileKeys)
        {
            if (!cache.isArchive)
            {
                if (auto memIt = inMemoryFileDefinitions.find(fileKey); memIt != inMemoryFileDefinitions.end())
                {
                    consumedOpenKeys.insert(fileKey);
                    for (const ExtractedDefinition& def : memIt->second)
                        ingestOne(def);
                    continue;
                }
            }
            for (const ExtractedDefinition& def : cache.fileDefinitions.at(fileKey))
                ingestOne(def);
        }
    }

    for (const std::string& fileKey : openKeys)
    {
        if (consumedOpenKeys.count(fileKey))
            continue;
        auto pathIt = filePathsByKey.find(fileKey);
        if (pathIt == filePathsByKey.end() || !isDefineLuauPath(pathFromUtf8(pathIt->second)))
            continue;
        for (const ExtractedDefinition& def : inMemoryFileDefinitions[fileKey])
            ingestOne(def);
    }

    struct KindHierarchy
    {
        const std::unordered_map<std::string, ExtractedDefinition>* defsById = nullptr;
        std::unordered_map<std::string, std::string> parentById;
        std::unordered_map<std::string, std::vector<ExtractedFieldSpec>> declaredFieldsById;
        std::unordered_map<std::string, std::vector<ExtractedFieldSpec>> accumulatedFieldsById;
        std::vector<std::string> sortedIds;

        void build(const std::unordered_map<std::string, ExtractedDefinition>& defs)
        {
            defsById = &defs;
            sortedIds.reserve(defs.size());
            for (const auto& [id, _] : defs)
                sortedIds.push_back(id);
            std::sort(sortedIds.begin(), sortedIds.end());

            // Resolve Copy chains to their underlying Derive parent using memoization.
            std::unordered_map<std::string, std::string> copyParentMemo;
            for (const std::string& id : sortedIds)
            {
                const ExtractedDefinition& rootDef = defs.at(id);
                if (rootDef.sourceId.empty())
                    continue;

                if (rootDef.method == DefMethod::Derive)
                {
                    if (rootDef.sourceId != id && defs.count(rootDef.sourceId))
                        parentById[id] = rootDef.sourceId;
                    continue;
                }

                if (rootDef.method != DefMethod::Copy)
                    continue;

                std::vector<std::string> chain;
                std::unordered_set<std::string> visited{id};
                std::string cur = rootDef.sourceId;
                std::string resolvedParent;
                while (true)
                {
                    if (auto memoIt = copyParentMemo.find(cur); memoIt != copyParentMemo.end())
                    {
                        resolvedParent = memoIt->second;
                        break;
                    }
                    if (!visited.insert(cur).second)
                        break;
                    auto it = defs.find(cur);
                    if (it == defs.end() || it->second.sourceId.empty())
                        break;
                    if (it->second.method == DefMethod::Derive)
                    {
                        if (defs.count(it->second.sourceId))
                            resolvedParent = it->second.sourceId;
                        break;
                    }
                    if (it->second.method == DefMethod::Copy)
                    {
                        chain.push_back(cur);
                        cur = it->second.sourceId;
                    }
                    else
                    {
                        break;
                    }
                }
                for (const std::string& step : chain)
                    copyParentMemo[step] = resolvedParent;
                copyParentMemo[id] = resolvedParent;
                if (!resolvedParent.empty() && resolvedParent != id)
                    parentById[id] = resolvedParent;
            }

            // Iteratively break cycles in parentById and compute depths so sortedIds is parent-before-child.
            std::unordered_map<std::string, uint8_t> visitState;
            visitState.reserve(sortedIds.size());
            std::unordered_map<std::string, int> depthById;
            depthById.reserve(sortedIds.size());

            std::vector<std::string> stack;
            for (const std::string& startId : sortedIds)
            {
                if (depthById.count(startId))
                    continue;

                stack.clear();
                std::string cur = startId;
                while (true)
                {
                    if (depthById.count(cur))
                        break;
                    visitState[cur] = 1;
                    stack.push_back(cur);

                    auto pIt = parentById.find(cur);
                    if (pIt == parentById.end())
                    {
                        depthById[cur] = 0;
                        visitState[cur] = 2;
                        stack.pop_back();
                        break;
                    }

                    const std::string& parentId = pIt->second;
                    if (visitState[parentId] == 1)
                    {
                        parentById.erase(pIt);
                        depthById[cur] = 0;
                        visitState[cur] = 2;
                        stack.pop_back();
                        break;
                    }
                    if (depthById.count(parentId))
                        break;

                    cur = parentId;
                }

                while (!stack.empty())
                {
                    const std::string node = std::move(stack.back());
                    stack.pop_back();
                    auto pIt = parentById.find(node);
                    const int depth = (pIt != parentById.end()) ? (depthById.at(pIt->second) + 1) : 0;
                    depthById[node] = depth;
                    visitState[node] = 2;
                }
            }

            std::sort(sortedIds.begin(), sortedIds.end(),
                [&](const std::string& a, const std::string& b)
                {
                    const int da = depthById.at(a);
                    const int db = depthById.at(b);
                    return da != db ? da < db : a < b;
                });

            std::unordered_map<std::string, std::vector<ExtractedFieldSpec>> ownFieldsCache;
            ownFieldsCache.reserve(sortedIds.size());

            for (const std::string& id : sortedIds)
            {
                const std::vector<ExtractedFieldSpec>& own = getOwnFields(id, ownFieldsCache);
                auto pIt = parentById.find(id);
                if (pIt == parentById.end())
                {
                    declaredFieldsById.emplace(id, own);
                    accumulatedFieldsById.emplace(id, own);
                    continue;
                }

                std::vector<ExtractedFieldSpec> acc = accumulatedFieldsById.at(pIt->second);
                std::unordered_map<std::string, size_t> byName;
                byName.reserve(acc.size() + own.size());
                for (size_t i = 0; i < acc.size(); ++i)
                    byName[acc[i].name] = i;

                std::vector<ExtractedFieldSpec> declared;
                for (const ExtractedFieldSpec& f : own)
                {
                    if (auto found = byName.find(f.name); found != byName.end())
                    {
                        acc[found->second] = f;
                    }
                    else if (acc.size() < kMaxFieldsPerDef)
                    {
                        byName[f.name] = acc.size();
                        acc.push_back(f);
                        declared.push_back(f);
                    }
                }

                declaredFieldsById.emplace(id, std::move(declared));
                accumulatedFieldsById.emplace(id, std::move(acc));
            }
        }

        std::string_view parentOf(const std::string& id) const
        {
            if (auto it = parentById.find(id); it != parentById.end())
                return it->second;
            return {};
        }

    private:
        const std::vector<ExtractedFieldSpec>& getOwnFields(
            const std::string& id, std::unordered_map<std::string, std::vector<ExtractedFieldSpec>>& cache) const
        {
            if (auto it = cache.find(id); it != cache.end())
                return it->second;

            std::vector<std::string> chain;
            std::unordered_set<std::string> visited;
            std::string cur = id;
            while (visited.insert(cur).second)
            {
                if (cache.count(cur))
                    break;
                auto it = defsById->find(cur);
                if (it == defsById->end())
                    break;
                chain.push_back(cur);
                if (it->second.method == DefMethod::Copy && !it->second.sourceId.empty())
                    cur = it->second.sourceId;
                else
                    break;
            }

            std::vector<ExtractedFieldSpec> acc;
            std::unordered_map<std::string, size_t> byName;
            if (auto cachedBase = cache.find(cur); cachedBase != cache.end())
            {
                acc = cachedBase->second;
                byName.reserve(acc.size());
                for (size_t i = 0; i < acc.size(); ++i)
                    byName[acc[i].name] = i;
            }

            for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            {
                for (const ExtractedFieldSpec& f : defsById->at(*it).fields)
                {
                    if (f.isOverride || !isValidLuauFieldIdentifier(f.name))
                        continue;
                    if (auto found = byName.find(f.name); found != byName.end())
                    {
                        acc[found->second] = f;
                    }
                    else if (acc.size() < kMaxFieldsPerDef)
                    {
                        byName[f.name] = acc.size();
                        acc.push_back(f);
                    }
                }
                cache[*it] = acc;
            }

            return cache.at(id);
        }
    };

    struct ActiveRegistry
    {
        std::string subName;
        std::string fallbackType;
        std::string instanceType;
        std::string phantomField;
        bool readOnlyFields = true;
        bool recordFields = false;
        bool requireFields = true;
    };

    auto findPhantom = [&](std::string_view returnType) -> std::pair<std::string, std::string>
    {
        std::pair<std::string, std::string> found;
        walkExternTypeChain(externTypeMetas, returnType, /*stopAtRootTypes=*/true,
            [&](const std::string&, const ExternTypeMeta* meta) -> bool
            {
                if (!meta)
                    return false;
                if (!meta->phantomField.empty())
                {
                    found = {meta->phantomField, meta->phantomTargetType};
                    return false;
                }
                return true;
            });
        return found;
    };

    std::vector<ActiveRegistry> activeRegistries;
    activeRegistries.reserve(runtimeContentRegistries.size());
    std::unordered_map<std::string, size_t> registryIndexByName;

    for (const auto& [subName, fallbackType] : runtimeContentRegistries)
    {
        if (!isValidLuauFieldIdentifier(subName) || !isValidLuauFieldIdentifier(fallbackType))
            continue;
        if (!reservedTypeNames.empty() && reservedTypeNames.count(fallbackType) == 0)
            continue;

        ActiveRegistry reg;
        reg.subName = subName;
        reg.fallbackType = fallbackType;
        reg.recordFields = registryUsesRecordFields(fallbackType);

        if (reg.recordFields)
        {
            reg.instanceType = fallbackType;
            reg.readOnlyFields = true;
            reg.requireFields = false;
        }
        else if (subName == "Component")
        {
            if (!reservedTypeNames.empty() && reservedTypeNames.count("ScriptComponent") == 0)
                continue;
            reg.instanceType = "ScriptComponent";
            reg.readOnlyFields = false;
            reg.requireFields = false;
        }
        else
        {
            auto [phantom, target] = findPhantom(fallbackType);
            if (isValidLuauFieldIdentifier(phantom) && isValidLuauFieldIdentifier(target))
            {
                if (!reservedTypeNames.empty() && reservedTypeNames.count(target) == 0)
                    continue;
                reg.phantomField = std::move(phantom);
                reg.instanceType = std::move(target);
                reg.readOnlyFields = false;
            }
            else
            {
                reg.instanceType = fallbackType;
                reg.readOnlyFields = true;
            }
            reg.requireFields = true;
        }

        registryIndexByName[subName] = activeRegistries.size();
        activeRegistries.push_back(std::move(reg));
    }

    std::unordered_map<std::string, KindHierarchy> hierarchies;
    for (const auto& [kind, defs] : defsByKind)
        hierarchies[kind].build(defs);

    auto kindRequiresFields = [&](const std::string& kind) -> bool
    {
        if (kind == "Struct")
            return false;
        auto it = registryIndexByName.find(kind);
        return it == registryIndexByName.end() ? true : activeRegistries[it->second].requireFields;
    };

    bool hasAnyOverlayContent = false;
    for (const auto& [kind, hierarchy] : hierarchies)
    {
        if (kind != "Struct" && registryIndexByName.find(kind) == registryIndexByName.end())
            continue;
        if (!kindRequiresFields(kind))
        {
            if (!hierarchy.sortedIds.empty())
            {
                hasAnyOverlayContent = true;
                break;
            }
            continue;
        }
        for (const std::string& id : hierarchy.sortedIds)
        {
            if (!hierarchy.accumulatedFieldsById.at(id).empty())
            {
                hasAnyOverlayContent = true;
                break;
            }
        }
        if (hasAnyOverlayContent)
            break;
    }

    if (!hasAnyOverlayContent)
        return {};

    std::string out;
    out.reserve(4096);
    out += "-- Auto-generated runtime definitions for active script content with custom fields.\n\n";

    std::unordered_set<std::string> usedTypeNames = reservedTypeNames;
    std::unordered_map<std::string, int> nextSuffixByBase;
    for (const char* primitive : {"any", "unknown", "never", "nil", "boolean", "number", "integer", "string", "thread", "buffer", "userdata", "table", "function", "vector"})
        usedTypeNames.insert(primitive);
    for (const ActiveRegistry& reg : activeRegistries)
        usedTypeNames.insert(reg.subName + "Registry");

    std::unordered_map<std::string, int> leafCounts;
    auto countHierarchyLeaves = [&](const std::string& kind, const KindHierarchy& hierarchy)
    {
        const bool requireFields = kindRequiresFields(kind);
        for (const std::string& id : hierarchy.sortedIds)
        {
            if (requireFields && hierarchy.accumulatedFieldsById.at(id).empty())
                continue;
            std::string_view pkg, dir, leaf;
            splitContentId(id, pkg, dir, leaf);
            ++leafCounts[toPascalCase(leaf)];
        }
    };
    if (auto it = hierarchies.find("Struct"); it != hierarchies.end())
        countHierarchyLeaves("Struct", it->second);
    for (const ActiveRegistry& reg : activeRegistries)
    {
        if (auto it = hierarchies.find(reg.subName); it != hierarchies.end())
            countHierarchyLeaves(reg.subName, it->second);
    }

    std::unordered_map<std::string, std::string> structTypeNames;
    if (auto structIt = hierarchies.find("Struct"); structIt != hierarchies.end() && !structIt->second.sortedIds.empty())
    {
        const auto& structDefsById = defsByKind.at("Struct");
        const auto& structHierarchy = structIt->second;

        for (const std::string& id : structHierarchy.sortedIds)
        {
            structTypeNames[id] = allocateRuntimeTypeName(id, /*needsKindType=*/false, leafCounts, usedTypeNames, nextSuffixByBase);
            overlayTypeSources[structTypeNames[id]] = {structDefsById.at(id).kind, id};
        }

        // Iterative post-order traversal so deeply nested structs cannot overflow the call stack.
        std::unordered_set<std::string> visited;
        std::vector<std::string> emitOrder;
        emitOrder.reserve(structHierarchy.sortedIds.size());
        std::vector<std::pair<std::string, size_t>> stack;

        for (const std::string& rootId : structHierarchy.sortedIds)
        {
            if (!visited.insert(rootId).second)
                continue;
            stack.emplace_back(rootId, 0);
            while (!stack.empty())
            {
                auto& [curId, fieldIdx] = stack.back();
                const auto& fields = structHierarchy.accumulatedFieldsById.at(curId);
                bool pushedChild = false;
                while (fieldIdx < fields.size())
                {
                    const ExtractedFieldSpec& f = fields[fieldIdx++];
                    const std::string& ref = !f.refType.empty() ? f.refType : f.type;
                    if (structDefsById.count(ref) && visited.insert(ref).second)
                    {
                        stack.emplace_back(ref, 0);
                        pushedChild = true;
                        break;
                    }
                }
                if (!pushedChild)
                {
                    emitOrder.push_back(std::move(curId));
                    stack.pop_back();
                }
            }
        }

        for (const std::string& id : emitOrder)
        {
            if (out.size() >= kMaxOverlayBytes)
                break;
            out += "export type " + structTypeNames.at(id) + " = {\n";
            for (const ExtractedFieldSpec& f : structHierarchy.accumulatedFieldsById.at(id))
            {
                out += "\t" + f.name + ": " + mapSchemaFieldToLuauType(f.type, f.refType, structTypeNames, reservedTypeNames) + ",\n";
            }
            out += "}\n\n";
        }
    }

    auto appendNarrowedHook = [&](const RuntimeHookMeta& hook, const std::string& typeName, bool stripSinglePropFilter,
                                  std::unordered_set<std::string>* emittedMembers)
    {
        if (!isValidLuauFieldIdentifier(hook.name) || !isValidLuauFieldIdentifier(hook.eventType))
            return;
        if (hook.isOperation && (!isValidLuauFieldIdentifier(hook.guardType) || !isValidLuauFieldIdentifier(hook.interceptType)))
            return;

        std::string filterType = hook.filterType;
        if (stripSinglePropFilter && !filterType.empty())
        {
            auto fIt = typeAliasMetas.find(filterType);
            if (fIt != typeAliasMetas.end() && fIt->second.tablePropCount <= 1)
                filterType.clear();
        }
        if (!filterType.empty() && !isValidLuauFieldIdentifier(filterType))
            return;

        if (!reservedTypeNames.empty())
        {
            if (reservedTypeNames.count(hook.eventType) == 0)
                return;
            if (hook.isOperation && (reservedTypeNames.count(hook.guardType) == 0 || reservedTypeNames.count(hook.interceptType) == 0))
                return;
            if (!filterType.empty() && reservedTypeNames.count(filterType) == 0)
                return;
        }

        if (emittedMembers && !emittedMembers->insert(hook.name).second)
            return;

        auto isGenericAlias = [&](const std::string& aliasName) -> bool
        {
            auto it = typeAliasMetas.find(aliasName);
            return it != typeAliasMetas.end() && it->second.hasGenericParam;
        };

        if (!hook.doc.empty())
        {
            for (std::string_view line : splitLinesView(hook.doc))
            {
                out += "\t--- ";
                for (char ch : line)
                {
                    if (ch != '\r' && ch != '\0')
                        out.push_back(ch);
                }
                out += "\n";
            }
        }
        out += "\tread " + hook.name + ": ";
        if (hook.isOperation)
        {
            out += !filterType.empty() ? "FilteredOperation<" : "Operation<";
            out += hook.guardType;
            if (isGenericAlias(hook.guardType))
                out += "<" + typeName + ">";
            out += ", " + hook.interceptType;
            if (isGenericAlias(hook.interceptType))
                out += "<" + typeName + ">";
            out += ", " + hook.eventType;
            if (isGenericAlias(hook.eventType))
                out += "<" + typeName + ">";
        }
        else
        {
            out += !filterType.empty() ? "FilteredNotification<" : "Notification<";
            out += hook.eventType;
            if (isGenericAlias(hook.eventType))
                out += "<" + typeName + ">";
        }
        if (!filterType.empty())
            out += ", " + filterType;
        out += ">\n";
    };

    // Describes a generated type, whose name doesn't say which content it is for
    auto emitTypeDocumentation = [&](const std::string& description, const std::string& kind, const std::string& id)
    {
        out += "--- " + description + " " + kind + " `" + escapeLuauStringLiteral(id) + "`.\n";
    };

    auto emitInstanceExternType = [&](const KindHierarchy& hierarchy, const std::string& id, const std::string& typeName,
                                      std::string_view baseInstance, const std::unordered_map<std::string, std::string>& emittedTypeNames,
                                      bool readOnlyFields)
    {
        std::string parentName(baseInstance);
        const std::string_view parentId = hierarchy.parentOf(id);
        bool parentEmitted = false;
        if (!parentId.empty())
        {
            if (auto it = emittedTypeNames.find(std::string(parentId)); it != emittedTypeNames.end())
            {
                parentName = it->second;
                parentEmitted = true;
            }
        }

        const auto& fields = parentEmitted ? hierarchy.declaredFieldsById.at(id) : hierarchy.accumulatedFieldsById.at(id);
        out += "declare extern type " + typeName + " extends " + parentName + " with\n";
        for (const ExtractedFieldSpec& f : fields)
        {
            out += readOnlyFields ? "\tread " : "\t";
            out += f.name + ": " + mapSchemaFieldToLuauType(f.type, f.refType, structTypeNames, reservedTypeNames) + "\n";
        }
        out += "end\n\n";
    };

    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> overloadsByRegistry;

    if (auto compIt = hierarchies.find("Component"); compIt != hierarchies.end() && registryIndexByName.count("Component") > 0)
    {
        const auto& compDefs = defsByKind.at("Component");
        const auto& compHierarchy = compIt->second;
        auto& compOverloads = overloadsByRegistry["Component"];
        std::unordered_map<std::string, std::string> compTypeNames;

        for (const std::string& id : compHierarchy.sortedIds)
        {
            if (out.size() >= kMaxOverlayBytes)
                break;

            const ExtractedDefinition& def = compDefs.at(id);
            const bool hasKind = !def.isAbstract;
            const std::string typeName = allocateRuntimeTypeName(id, hasKind, leafCounts, usedTypeNames, nextSuffixByBase);
            overlayTypeSources[typeName] = {def.kind, id};
            if (hasKind)
                overlayTypeSources[typeName + "Type"] = {def.kind, id};

            emitTypeDocumentation("An instance of the", "Component", id);
            emitInstanceExternType(compHierarchy, id, typeName, "ScriptComponent", compTypeNames, /*readOnlyFields=*/false);
            compTypeNames[id] = typeName;

            if (hasKind)
            {
                const std::string kindName = typeName + "Type";
                emitTypeDocumentation("The", "Component", id);
                out += "declare extern type " + kindName + " extends ComponentType with\n";
                out += "\t--- Attaches a component of this type immediately, bypassing trust and undo. Returns the existing one when already attached, nil when refused.\n";
                out += "\t--- @param brick The brick to attach the component to.\n";
                out += "\t--- @return The new or already attached component, or nil when refused.\n";
                out += "\tread Attach: (self: ComponentType, brick: Brick) -> " + typeName + "?\n";
                out += "\t--- The brick's component of this type, or nil.\n";
                out += "\t--- @param brick The brick to look on.\n";
                out += "\t--- @return The component, or nil when the brick has none of this type.\n";
                out += "\tread Get: (self: ComponentType, brick: Brick) -> " + typeName + "?\n";
                out += "\t--- The type's input port constants, inherited ones included.\n";
                out += "\tread inputs: {InputPort<" + typeName + ">}\n";
                out += "\t--- The type's output port constants, inherited ones included.\n";
                out += "\tread outputs: {OutputPort<" + typeName + ">}\n";
                std::unordered_set<std::string> emittedMembers{"Attach", "Get", "inputs", "outputs"};
                for (const RuntimeHookMeta& hook : componentGlobalHooks)
                    appendNarrowedHook(hook, typeName, /*stripSinglePropFilter=*/true, &emittedMembers);
                for (const ExtractedFieldSpec& f : compHierarchy.accumulatedFieldsById.at(id))
                {
                    if ((f.wire == WireMode::Input || f.wire == WireMode::Output) && emittedMembers.insert(f.name).second)
                    {
                        if (f.wire == WireMode::Input)
                            out += "\tread " + f.name + ": InputPort<" + typeName + ">\n";
                        else
                            out += "\tread " + f.name + ": OutputPort<" + typeName + ">\n";
                    }
                }
                out += "end\n\n";
                compOverloads.emplace_back(id, kindName);
            }
        }
    }

    for (const ActiveRegistry& reg : activeRegistries)
    {
        if (reg.subName == "Component")
            continue;
        auto hIt = hierarchies.find(reg.subName);
        if (hIt == hierarchies.end() || hIt->second.sortedIds.empty())
            continue;

        const auto& defs = defsByKind.at(reg.subName);
        const auto& hierarchy = hIt->second;
        auto& outOverloads = overloadsByRegistry[reg.subName];
        const bool hasKindType = !reg.phantomField.empty() || reg.recordFields;
        const std::vector<RuntimeHookMeta> hooks = hasKindType ? collectRegistryHooks(reg.fallbackType) : std::vector<RuntimeHookMeta>{};
        std::unordered_map<std::string, std::string> typeNames;

        for (const std::string& id : hierarchy.sortedIds)
        {
            if (out.size() >= kMaxOverlayBytes)
                break;
            if (reg.requireFields && hierarchy.accumulatedFieldsById.at(id).empty())
                continue;

            const ExtractedDefinition& def = defs.at(id);
            const std::string typeName = allocateRuntimeTypeName(id, hasKindType, leafCounts, usedTypeNames, nextSuffixByBase);
            overlayTypeSources[typeName] = {def.kind, id};
            if (hasKindType)
                overlayTypeSources[typeName + "Type"] = {def.kind, id};

            if (reg.recordFields)
            {
                emitTypeDocumentation(reg.subName == "ChatCommand" ? "The arguments of the" : "The fields of the", reg.subName, id);
                out += "export type " + typeName + " = {\n";
                for (const ExtractedFieldSpec& f : hierarchy.accumulatedFieldsById.at(id))
                {
                    out += reg.readOnlyFields ? "\tread " : "\t";
                    out += f.name + ": " + mapSchemaFieldToLuauType(f.type, f.refType, structTypeNames, reservedTypeNames, /*nonNullObjectRefs=*/true) + ",\n";
                }
                out += "}\n\n";
            }
            else
            {
                emitTypeDocumentation("An instance of the", reg.subName, id);
                emitInstanceExternType(hierarchy, id, typeName, reg.instanceType, typeNames, reg.readOnlyFields);
            }
            typeNames[id] = typeName;

            if (!def.isAbstract || hasKindType)
            {
                if (!hasKindType)
                {
                    outOverloads.emplace_back(id, typeName);
                }
                else
                {
                    const std::string kindName = typeName + "Type";
                    emitTypeDocumentation("The", reg.subName, id);
                    out += "declare extern type " + kindName + " extends " + reg.fallbackType + " with\n";
                    std::unordered_set<std::string> emittedMembers;
                    if (!reg.phantomField.empty())
                    {
                        emittedMembers.insert(reg.phantomField);
                        out += "\tread " + reg.phantomField + ": " + typeName + "\n";
                    }
                    for (const RuntimeHookMeta& hook : hooks)
                        appendNarrowedHook(hook, typeName, /*stripSinglePropFilter=*/false, &emittedMembers);
                    out += "end\n\n";
                    outOverloads.emplace_back(id, kindName);
                }
            }
        }
    }

    // Propagate strict-subclass registry overloads into a separate map to avoid aliasing/exponential growth.
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> propagatedOverloads;
    for (const ActiveRegistry& child : activeRegistries)
    {
        if (child.subName == "Component")
            continue;
        auto childIt = overloadsByRegistry.find(child.subName);
        if (childIt == overloadsByRegistry.end() || childIt->second.empty())
            continue;

        for (const ActiveRegistry& parent : activeRegistries)
        {
            if (parent.subName != child.subName && parent.subName != "Component" && child.fallbackType != parent.fallbackType &&
                externTypeInheritsFrom(child.fallbackType, parent.fallbackType))
            {
                auto& dst = propagatedOverloads[parent.subName];
                for (const auto& entry : childIt->second)
                {
                    if (dst.size() >= kMaxOverloadsPerRegistry)
                        break;
                    dst.push_back(entry);
                }
            }
        }
    }

    for (auto& [parentName, extra] : propagatedOverloads)
    {
        auto& dst = overloadsByRegistry[parentName];
        std::unordered_set<std::string> seenIds;
        seenIds.reserve(dst.size());
        for (const auto& [id, _] : dst)
            seenIds.insert(id);
        for (auto& entry : extra)
        {
            if (dst.size() >= kMaxOverloadsPerRegistry)
                break;
            if (seenIds.insert(entry.first).second)
                dst.push_back(std::move(entry));
        }
    }

    for (const ActiveRegistry& reg : activeRegistries)
    {
        out += "declare extern type " + reg.subName + "Registry with\n";
        out += "\tread Get: ";
        if (auto it = overloadsByRegistry.find(reg.subName); it != overloadsByRegistry.end())
        {
            const size_t limit = std::min(it->second.size(), kMaxOverloadsPerRegistry);
            for (size_t i = 0; i < limit; ++i)
                out += "((id: \"" + escapeLuauStringLiteral(it->second[i].first) + "\") -> " + it->second[i].second + "?)\n\t\t& ";
        }
        out += "((id: string) -> " + reg.fallbackType + "?)\n";
        out += "\tread All: () -> {" + reg.fallbackType + "}\n";
        out += "end\n\n";
    }

    out += "declare Content: {\n";
    for (const ActiveRegistry& reg : activeRegistries)
        out += "\tread " + reg.subName + ": " + reg.subName + "Registry,\n";
    out += "}\n";

    return out;
}
