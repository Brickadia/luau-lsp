#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>
#include <cctype>

using namespace BrickadiaContentInternal;

namespace
{

bool isValidLuauFieldIdentifier(std::string_view name)
{
    if (name.empty())
        return false;
    const char first = name[0];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_'))
        return false;
    for (char ch : name)
    {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'))
            return false;
    }
    static const std::unordered_set<std::string_view> kKeywords = {
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
        "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
    };
    return kKeywords.find(name) == kKeywords.end();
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

std::string allocateRuntimeTypeName(std::string_view id, bool needsKindType,
    const std::unordered_map<std::string, int>& leafCounts, std::unordered_set<std::string>& usedNames)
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

    int suffix = 2;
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

    auto isKnownBaseType = [&](const std::string& name) -> bool
    {
        return reservedTypeNames.empty() || reservedTypeNames.count(name) > 0;
    };

    if (ref == "WeaponStateMachine" || ref == "EmoteType")
        return isKnownBaseType("Asset") ? "Asset?" : "any";

    if (type == "classRef" || type == "objectRef")
    {
        const char* suffix = (nonNullObjectRefs && type == "objectRef") ? "" : "?";
        if (!refType.empty() && isValidLuauFieldIdentifier(refType) && isKnownBaseType(refType))
            return refType + suffix;
        const std::string fallback = type == "classRef" ? "Asset" : "Object";
        return isKnownBaseType(fallback) ? (fallback + suffix) : "any";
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
        std::string_view mapped = it->second;
        const bool nullable = !mapped.empty() && mapped.back() == '?';
        const std::string base(nullable ? mapped.substr(0, mapped.size() - 1) : mapped);
        if (isKnownBaseType(base))
            return std::string(mapped);
        return "any";
    }

    if (externTypeInheritsFrom(ref, "Object"))
    {
        if (isKnownBaseType(ref))
            return nonNullObjectRefs ? ref : (ref + "?");
        return "any";
    }

    if (externTypeInheritsFrom(ref, "Asset"))
    {
        if (isKnownBaseType(ref))
            return ref + "?";
        return "any";
    }

    static const std::unordered_set<std::string_view> kNilableHandleTypes = {
        "Brick", "BrickId", "Component", "EntityId", "PortRef", "Subscription",
    };
    if (kNilableHandleTypes.count(ref) > 0)
    {
        if (isKnownBaseType(ref))
            return ref + "?";
        return "any";
    }

    if (isValidLuauFieldIdentifier(ref) && isKnownBaseType(ref))
        return ref;

    return "any";
}

std::string BrickadiaContentIndex::buildRuntimeOverlayDefinitions(const std::unordered_set<std::string>& reservedTypeNames)
{
    if (runtimeContentRegistries.empty())
        return {};

    refreshExternalIndices(workspaceRoot);

    std::unordered_map<std::string, std::unordered_map<std::string, ExtractedDefinition>> defsByKind;

    auto ingestOne = [&](const ExtractedDefinition& def)
    {
        if (def.kind == "Struct")
        {
            defsByKind["Struct"][def.id] = def;
            return;
        }
        const std::string regKind = resolveRuntimeOverlayKind(def.kind);
        if (!regKind.empty())
            defsByKind[regKind][def.id] = def;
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

    // Ingest in reverse BFS order so dependencies are applied before packages that depend on them.
    for (auto pkgIt = packagesToScan.rbegin(); pkgIt != packagesToScan.rend(); ++pkgIt)
    {
        const PackageDiskCache& cache = ensurePackageScanned(*pkgIt);
        std::vector<std::string> fileKeys;
        fileKeys.reserve(cache.fileDefinitions.size());
        for (const auto& [fileKey, _] : cache.fileDefinitions)
        {
            if (inMemoryFileDefinitions.find(fileKey) == inMemoryFileDefinitions.end())
                fileKeys.push_back(fileKey);
        }
        std::sort(fileKeys.begin(), fileKeys.end());
        for (const std::string& fileKey : fileKeys)
        {
            for (const ExtractedDefinition& def : cache.fileDefinitions.at(fileKey))
                ingestOne(def);
        }
    }

    for (const std::string& fileKey : openKeys)
    {
        auto pathIt = filePathsByKey.find(fileKey);
        if (pathIt == filePathsByKey.end() || !isDefineLuauPath(std::filesystem::path(pathIt->second)))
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

                std::unordered_set<std::string> visited{id};
                std::string cur = rootDef.sourceId;
                while (visited.insert(cur).second)
                {
                    auto it = defs.find(cur);
                    if (it == defs.end() || it->second.sourceId.empty())
                        break;
                    if (it->second.method == DefMethod::Derive)
                    {
                        if (it->second.sourceId != id && defs.count(it->second.sourceId))
                            parentById[id] = it->second.sourceId;
                        break;
                    }
                    if (it->second.method == DefMethod::Copy)
                        cur = it->second.sourceId;
                    else
                        break;
                }
            }

            // Break cycles in parentById so sortedIds is strictly parent-before-child.
            std::unordered_map<std::string, uint8_t> visitState;
            visitState.reserve(sortedIds.size());
            std::unordered_map<std::string, int> depthById;
            depthById.reserve(sortedIds.size());

            std::vector<std::string> lexIds = sortedIds;
            std::sort(lexIds.begin(), lexIds.end());

            auto computeDepth = [&](auto& self, const std::string& id) -> int
            {
                if (auto it = depthById.find(id); it != depthById.end())
                    return it->second;

                auto pIt = parentById.find(id);
                if (pIt == parentById.end())
                {
                    visitState[id] = 2;
                    depthById[id] = 0;
                    return 0;
                }

                visitState[id] = 1;
                const std::string parentId = pIt->second;
                if (visitState[parentId] == 1)
                {
                    parentById.erase(pIt);
                    visitState[id] = 2;
                    depthById[id] = 0;
                    return 0;
                }

                const int depth = self(self, parentId) + 1;
                visitState[id] = 2;
                depthById[id] = depth;
                return depth;
            };

            std::vector<std::pair<int, std::string>> keyedIds;
            keyedIds.reserve(lexIds.size());
            for (const std::string& id : lexIds)
                keyedIds.emplace_back(computeDepth(computeDepth, id), id);

            std::sort(keyedIds.begin(), keyedIds.end());
            sortedIds.clear();
            for (auto& [_, id] : keyedIds)
                sortedIds.push_back(std::move(id));

            for (const std::string& id : sortedIds)
            {
                auto own = computeOwnFields(id);
                auto pIt = parentById.find(id);
                if (pIt == parentById.end())
                {
                    declaredFieldsById.emplace(id, own);
                    accumulatedFieldsById.emplace(id, std::move(own));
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
                    else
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
        std::vector<ExtractedFieldSpec> computeOwnFields(const std::string& id) const
        {
            const ExtractedDefinition& def = defsById->at(id);
            if (def.method != DefMethod::Copy || def.sourceId.empty())
            {
                std::vector<ExtractedFieldSpec> own;
                own.reserve(def.fields.size());
                for (const ExtractedFieldSpec& f : def.fields)
                {
                    if (!f.isOverride && isValidLuauFieldIdentifier(f.name))
                        own.push_back(f);
                }
                return own;
            }

            std::vector<std::string> copyChain;
            std::unordered_set<std::string> visited;
            std::string cur = id;
            while (visited.insert(cur).second)
            {
                auto it = defsById->find(cur);
                if (it == defsById->end())
                    break;
                copyChain.push_back(cur);
                if (it->second.method == DefMethod::Copy && !it->second.sourceId.empty())
                    cur = it->second.sourceId;
                else
                    break;
            }

            std::vector<ExtractedFieldSpec> merged;
            std::unordered_map<std::string, size_t> byName;
            for (auto it = copyChain.rbegin(); it != copyChain.rend(); ++it)
            {
                for (const ExtractedFieldSpec& f : defsById->at(*it).fields)
                {
                    if (f.isOverride || !isValidLuauFieldIdentifier(f.name))
                        continue;
                    if (auto found = byName.find(f.name); found != byName.end())
                        merged[found->second] = f;
                    else
                    {
                        byName[f.name] = merged.size();
                        merged.push_back(f);
                    }
                }
            }
            return merged;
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
        std::string cur(returnType);
        for (int depth = 0; depth < 16 && !cur.empty() && cur != "Asset" && cur != "Object"; ++depth)
        {
            auto it = externTypeMetas.find(cur);
            if (it == externTypeMetas.end())
                break;
            if (!it->second.phantomField.empty())
                return {it->second.phantomField, it->second.phantomTargetType};
            cur = it->second.superName;
        }
        return {};
    };

    std::vector<ActiveRegistry> activeRegistries;
    activeRegistries.reserve(runtimeContentRegistries.size());
    std::unordered_map<std::string, size_t> registryIndexByName;

    for (const auto& [subName, fallbackType] : runtimeContentRegistries)
    {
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
            reg.instanceType = "ScriptComponent";
            reg.readOnlyFields = false;
            reg.requireFields = false;
        }
        else
        {
            auto [phantom, target] = findPhantom(fallbackType);
            if (!phantom.empty() && !target.empty())
            {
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
            structTypeNames[id] = allocateRuntimeTypeName(id, /*needsKindType=*/false, leafCounts, usedTypeNames);

        std::unordered_set<std::string> visited;
        std::vector<std::string> emitOrder;
        emitOrder.reserve(structHierarchy.sortedIds.size());

        auto visitStruct = [&](auto& self, const std::string& id) -> void
        {
            if (!visited.insert(id).second)
                return;
            for (const ExtractedFieldSpec& f : structHierarchy.accumulatedFieldsById.at(id))
            {
                const std::string& ref = !f.refType.empty() ? f.refType : f.type;
                if (structDefsById.count(ref))
                    self(self, ref);
            }
            emitOrder.push_back(id);
        };

        for (const std::string& id : structHierarchy.sortedIds)
            visitStruct(visitStruct, id);

        for (const std::string& id : emitOrder)
        {
            out += "export type " + structTypeNames.at(id) + " = {\n";
            for (const ExtractedFieldSpec& f : structHierarchy.accumulatedFieldsById.at(id))
            {
                out += "\t" + f.name + ": " + mapSchemaFieldToLuauType(f.type, f.refType, structTypeNames, reservedTypeNames) + ",\n";
            }
            out += "}\n\n";
        }
    }

    auto appendNarrowedHook = [&](const RuntimeHookMeta& hook, const std::string& typeName, bool stripSinglePropFilter)
    {
        std::string filterType = hook.filterType;
        if (stripSinglePropFilter && !filterType.empty())
        {
            auto fIt = typeAliasMetas.find(filterType);
            if (fIt != typeAliasMetas.end() && fIt->second.tablePropCount <= 1)
                filterType.clear();
        }

        if (!reservedTypeNames.empty())
        {
            if (reservedTypeNames.count(hook.eventType) == 0)
                return;
            if (hook.isOperation && (reservedTypeNames.count(hook.guardType) == 0 || reservedTypeNames.count(hook.interceptType) == 0))
                return;
            if (!filterType.empty() && reservedTypeNames.count(filterType) == 0)
                return;
        }

        auto aliasIt = typeAliasMetas.find(hook.eventType);
        const bool isGeneric = aliasIt != typeAliasMetas.end() && aliasIt->second.hasGenericParam;

        if (!hook.doc.empty())
        {
            for (std::string_view line : splitLinesView(hook.doc))
            {
                out += "\t--- ";
                out.append(line);
                out += "\n";
            }
        }
        out += "\tread " + hook.name + ": ";
        if (hook.isOperation)
        {
            out += !filterType.empty() ? "FilteredOperation<" : "Operation<";
            out += hook.guardType;
            if (isGeneric)
                out += "<" + typeName + ">";
            out += ", " + hook.interceptType;
            if (isGeneric)
                out += "<" + typeName + ">";
            out += ", " + hook.eventType;
            if (isGeneric)
                out += "<" + typeName + ">";
        }
        else
        {
            out += !filterType.empty() ? "FilteredNotification<" : "Notification<";
            out += hook.eventType;
            if (isGeneric)
                out += "<" + typeName + ">";
        }
        if (!filterType.empty())
            out += ", " + filterType;
        out += ">\n";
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
            const ExtractedDefinition& def = compDefs.at(id);
            const bool hasKind = !def.isAbstract;
            const std::string typeName = allocateRuntimeTypeName(id, hasKind, leafCounts, usedTypeNames);

            emitInstanceExternType(compHierarchy, id, typeName, "ScriptComponent", compTypeNames, /*readOnlyFields=*/false);
            compTypeNames[id] = typeName;

            if (hasKind)
            {
                const std::string kindName = typeName + "Type";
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
                for (const RuntimeHookMeta& hook : componentGlobalHooks)
                    appendNarrowedHook(hook, typeName, /*stripSinglePropFilter=*/true);
                for (const ExtractedFieldSpec& f : compHierarchy.accumulatedFieldsById.at(id))
                {
                    if (f.wire == WireMode::Input)
                        out += "\tread " + f.name + ": InputPort<" + typeName + ">\n";
                    else if (f.wire == WireMode::Output)
                        out += "\tread " + f.name + ": OutputPort<" + typeName + ">\n";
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

        if (!reservedTypeNames.empty())
        {
            if (!reg.recordFields && reservedTypeNames.count(reg.instanceType) == 0)
                continue;
            if (reservedTypeNames.count(reg.fallbackType) == 0)
                continue;
        }

        const auto& defs = defsByKind.at(reg.subName);
        const auto& hierarchy = hIt->second;
        auto& outOverloads = overloadsByRegistry[reg.subName];
        const bool hasKindType = !reg.phantomField.empty() || reg.recordFields;
        const std::vector<RuntimeHookMeta> hooks = hasKindType ? collectRegistryHooks(reg.fallbackType) : std::vector<RuntimeHookMeta>{};
        std::unordered_map<std::string, std::string> typeNames;

        for (const std::string& id : hierarchy.sortedIds)
        {
            if (reg.requireFields && hierarchy.accumulatedFieldsById.at(id).empty())
                continue;

            const ExtractedDefinition& def = defs.at(id);
            const std::string typeName = allocateRuntimeTypeName(id, hasKindType, leafCounts, usedTypeNames);

            if (reg.recordFields)
            {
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
                    out += "declare extern type " + kindName + " extends " + reg.fallbackType + " with\n";
                    if (!reg.phantomField.empty())
                        out += "\tread " + reg.phantomField + ": " + typeName + "\n";
                    for (const RuntimeHookMeta& hook : hooks)
                        appendNarrowedHook(hook, typeName, /*stripSinglePropFilter=*/false);
                    out += "end\n\n";
                    outOverloads.emplace_back(id, kindName);
                }
            }
        }
    }

    // Propagate subclass registry overloads (e.g. WeaponType extends ItemType -> Weapon feeds Item).
    for (const ActiveRegistry& child : activeRegistries)
    {
        if (child.subName == "Component")
            continue;
        auto childIt = overloadsByRegistry.find(child.subName);
        if (childIt == overloadsByRegistry.end() || childIt->second.empty())
            continue;

        for (const ActiveRegistry& parent : activeRegistries)
        {
            if (parent.subName != child.subName && parent.subName != "Component"
                && externTypeInheritsFrom(child.fallbackType, parent.fallbackType))
            {
                auto& dst = overloadsByRegistry[parent.subName];
                dst.insert(dst.end(), childIt->second.begin(), childIt->second.end());
            }
        }
    }

    for (const ActiveRegistry& reg : activeRegistries)
    {
        out += "declare extern type " + reg.subName + "Registry with\n";
        out += "\tread Get: ";
        if (auto it = overloadsByRegistry.find(reg.subName); it != overloadsByRegistry.end())
        {
            for (const auto& [id, kindName] : it->second)
                out += "((id: \"" + escapeLuauStringLiteral(id) + "\") -> " + kindName + "?)\n\t\t& ";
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
