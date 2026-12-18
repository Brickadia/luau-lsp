#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>
#include <cctype>

#include "LSP/Utils.hpp"
#include "LuauFileUtils.hpp"

namespace BrickadiaContentInternal
{

const std::unordered_map<std::string, std::vector<std::string>>& definitionKindSubtypes()
{
    static const std::unordered_map<std::string, std::vector<std::string>> kSubtypes = {
        {"Item", {"Weapon"}},
        {"Pickup", {"ItemPickup", "ResourcePickup"}},
        {"GameRule", {"TeamRule"}},
    };
    return kSubtypes;
}

std::string toLowerCopy(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool startsWithCI(std::string_view text, std::string_view prefix)
{
    if (prefix.size() > text.size())
        return false;
    for (size_t i = 0; i < prefix.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
            return false;
    }
    return true;
}

bool containsCI(std::string_view text, std::string_view needle)
{
    if (needle.empty())
        return true;
    const std::string lowerText = toLowerCopy(text);
    const std::string lowerNeedle = toLowerCopy(needle);
    return lowerText.find(lowerNeedle) != std::string::npos;
}

bool endsWithCI(std::string_view text, std::string_view suffix)
{
    if (suffix.size() > text.size())
        return false;
    return startsWithCI(text.substr(text.size() - suffix.size()), suffix);
}

bool isBrzExtension(const std::filesystem::path& path)
{
    return endsWithCI(path.extension().string(), ".brz");
}

std::optional<std::filesystem::path> findLooseManifestPath(const std::filesystem::path& packageDir)
{
    std::error_code ec;
    const std::filesystem::path rootManifest = packageDir / "bundle.json";
    if (std::filesystem::is_regular_file(rootManifest, ec) && !ec)
        return rootManifest;
    ec.clear();
    const std::filesystem::path legacyManifest = packageDir / "Meta" / "Bundle.json";
    if (std::filesystem::is_regular_file(legacyManifest, ec) && !ec)
        return legacyManifest;
    return std::nullopt;
}

bool isPackageRootDir(const std::filesystem::path& dir)
{
    if (findLooseManifestPath(dir))
        return true;
    std::error_code ec;
    return std::filesystem::is_directory(dir / "define", ec) && !ec;
}

bool isArchiveDefineLuauPath(std::string_view archiveRelPath)
{
    return startsWithCI(archiveRelPath, "define/") && (endsWithCI(archiveRelPath, ".luau") || endsWithCI(archiveRelPath, ".lua"));
}

std::optional<std::pair<std::string, std::string>> matchContentCall(const Luau::AstExprCall* call)
{
    auto methodIndex = call->func->as<Luau::AstExprIndexName>();
    if (!methodIndex)
        return std::nullopt;

    auto kindIndex = methodIndex->expr->as<Luau::AstExprIndexName>();
    if (!kindIndex)
        return std::nullopt;

    auto rootGlobal = kindIndex->expr->as<Luau::AstExprGlobal>();
    if (!rootGlobal || std::string_view(rootGlobal->name.value) != "Content")
        return std::nullopt;

    return std::make_pair(std::string(kindIndex->index.value), std::string(methodIndex->index.value));
}

bool isDefineLuauPath(const std::filesystem::path& path)
{
    const auto ext = path.extension();
    if (ext != ".luau" && ext != ".lua")
        return false;

    for (const auto& segment : path.parent_path())
    {
        if (segment == "define")
            return true;
    }
    return false;
}

bool isPathUnderDirectory(const std::string& normalizedFile, const std::string& normalizedDir)
{
    if (normalizedFile.size() <= normalizedDir.size())
        return false;
    if (normalizedFile.compare(0, normalizedDir.size(), normalizedDir) != 0)
        return false;
    return normalizedFile[normalizedDir.size()] == '/' || (!normalizedDir.empty() && normalizedDir.back() == '/');
}

std::vector<std::string_view> splitLinesView(std::string_view text)
{
    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos <= text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            lines.push_back(text.substr(pos));
            break;
        }
        std::string_view line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        lines.push_back(line);
        pos = nl + 1;
    }
    return lines;
}

std::filesystem::path findEnclosingPackageRoot(
    const std::filesystem::path& startDir, bool fallbackToDefineParent, bool requireManifestOnly)
{
    std::filesystem::path dir = startDir;
    while (!dir.empty())
    {
        const bool matched = requireManifestOnly ? findLooseManifestPath(dir).has_value() : isPackageRootDir(dir);
        if (matched)
            return dir;

        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }

    if (fallbackToDefineParent)
    {
        dir = startDir;
        while (!dir.empty())
        {
            if (dir.filename() == "define")
                return dir.parent_path();

            std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = std::move(parent);
        }
    }

    return {};
}

} // namespace BrickadiaContentInternal

using namespace BrickadiaContentInternal;

size_t BrickadiaContentIndex::PropertyKeyHash::operator()(const PropertyKey& k) const
{
    size_t h = std::hash<std::string>{}(k.moduleName);
    h ^= std::hash<unsigned int>{}(k.location.begin.line) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<unsigned int>{}(k.location.begin.column) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<unsigned int>{}(k.location.end.line) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<unsigned int>{}(k.location.end.column) + 0x9e3779b9 + (h << 6) + (h >> 2);
    return h;
}

size_t BrickadiaContentIndex::PropertyParamKeyHash::operator()(const PropertyParamKey& k) const
{
    size_t h = PropertyKeyHash{}(PropertyKey{k.moduleName, k.location});
    h ^= std::hash<size_t>{}(k.paramIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
    return h;
}

size_t BrickadiaContentIndex::GlobalParamKeyHash::operator()(const GlobalParamKey& k) const
{
    size_t h = std::hash<std::string>{}(k.name);
    h ^= std::hash<size_t>{}(k.paramIndex) + 0x9e3779b9 + (h << 6) + (h >> 2);
    return h;
}

std::string BrickadiaContentIndex::normalizePathKey(const std::filesystem::path& path)
{
    std::string normalized = path.lexically_normal().generic_string();
#ifdef _WIN32
    normalized = toLowerCopy(normalized);
#endif
    while (normalized.size() > 1 && normalized.back() == '/')
        normalized.pop_back();
    return normalized;
}

void BrickadiaContentIndex::setWorkspaceRoot(const Uri& rootUri)
{
    workspaceRoot = rootUri;
}

void BrickadiaContentIndex::addDefinitionsFilePath(const std::string& resolvedPath)
{
    if (resolvedPath.empty())
        return;

    std::filesystem::path p(resolvedPath);
    if (p.is_relative() && !workspaceRoot.path.empty())
        p = std::filesystem::path(workspaceRoot.fsPath()) / p;

    const std::string key = normalizePathKey(p);
    for (const auto& existing : configuredDefinitionsPaths)
    {
        if (normalizePathKey(existing) == key)
            return;
    }

    configuredDefinitionsPaths.push_back(p.string());
}

bool BrickadiaContentIndex::hasDefinitions() const
{
    return !defTypeToContentKind.empty() || !propertyTargets.empty() || !globalFunctionParamTargets.empty() || !typeAliasTargets.empty();
}

std::optional<AssetIdTarget> BrickadiaContentIndex::extractAssetIdTarget(Luau::AstType* astType, bool allowArray) const
{
    if (!astType)
        return std::nullopt;

    while (true)
    {
        if (auto group = astType->as<Luau::AstTypeGroup>())
        {
            astType = group->type;
            continue;
        }

        if (auto unionType = astType->as<Luau::AstTypeUnion>())
        {
            Luau::AstType* single = nullptr;
            bool multiple = false;
            for (Luau::AstType* option : unionType->types)
            {
                if (option->is<Luau::AstTypeOptional>())
                    continue;
                if (auto ref = option->as<Luau::AstTypeReference>(); ref && !ref->prefix && std::string_view(ref->name.value) == "nil")
                    continue;

                if (single)
                {
                    multiple = true;
                    break;
                }
                single = option;
            }

            if (!multiple && single)
            {
                astType = single;
                continue;
            }
        }

        break;
    }

    if (auto tableType = astType->as<Luau::AstTypeTable>())
    {
        if (allowArray && tableType->props.size == 0 && tableType->indexer && tableType->indexer->resultType)
        {
            if (auto inner = extractAssetIdTarget(tableType->indexer->resultType, /* allowArray= */ false))
            {
                inner->isArray = true;
                return inner;
            }
        }
        return std::nullopt;
    }

    auto ref = astType->as<Luau::AstTypeReference>();
    if (!ref)
        return std::nullopt;

    const std::string_view refName(ref->name.value);
    if (refName != "AssetId")
    {
        if (auto it = typeAliasTargets.find(std::string(refName)); it != typeAliasTargets.end())
            return it->second;
        return std::nullopt;
    }

    if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
        return std::nullopt;

    Luau::AstType* param = ref->parameters.data[0].type;
    if (auto strArg = param->as<Luau::AstTypeSingletonString>())
    {
        const std::string argName(strArg->value.data, strArg->value.size);
        if (auto it = defTypeToContentKind.find(argName); it != defTypeToContentKind.end())
            return AssetIdTarget{AssetIdCategory::Definition, it->second, "AssetId<" + argName + ">", false};

        return AssetIdTarget{AssetIdCategory::Asset, argName, "AssetId<\"" + argName + "\">", false};
    }

    if (auto typeArg = param->as<Luau::AstTypeReference>())
    {
        const std::string argName(typeArg->name.value);
        if (auto it = defTypeToContentKind.find(argName); it != defTypeToContentKind.end())
            return AssetIdTarget{AssetIdCategory::Definition, it->second, "AssetId<" + argName + ">", false};

        if (argName.size() > 3 && endsWith(argName, "Def"))
            return AssetIdTarget{AssetIdCategory::Definition, argName.substr(0, argName.size() - 3), "AssetId<" + argName + ">", false};

        return AssetIdTarget{AssetIdCategory::Asset, argName, "AssetId<" + argName + ">", false};
    }

    return std::nullopt;
}

static std::string extractDocCommentAbove(const std::vector<std::string_view>& lines, unsigned int lineIndex)
{
    if (lines.empty() || lineIndex == 0 || lineIndex > lines.size())
        return {};

    std::vector<std::string_view> docLines;
    size_t cur = lineIndex;
    while (cur > 0)
    {
        std::string_view line = lines[--cur];
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        if (line.size() < 3 || line.substr(0, 3) != "---")
            break;
        line.remove_prefix(3);
        if (!line.empty() && line.front() == ' ')
            line.remove_prefix(1);
        docLines.push_back(line);
    }

    if (docLines.empty())
        return {};

    std::string out;
    for (auto it = docLines.rbegin(); it != docLines.rend(); ++it)
    {
        if (!out.empty())
            out.push_back('\n');
        out.append(*it);
    }
    return out;
}

static std::optional<BrickadiaContentIndex::RuntimeHookMeta> parseHookFromType(
    std::string_view propName, Luau::AstType* propType, std::string doc)
{
    auto ref = propType ? propType->as<Luau::AstTypeReference>() : nullptr;
    if (!ref || ref->prefix)
        return std::nullopt;

    auto paramName = [&](size_t idx) -> std::string
    {
        if (idx >= ref->parameters.size || !ref->parameters.data[idx].type)
            return {};
        if (auto pRef = ref->parameters.data[idx].type->as<Luau::AstTypeReference>(); pRef && !pRef->prefix)
            return std::string(pRef->name.value);
        return {};
    };

    const std::string_view wrapper(ref->name.value);
    BrickadiaContentIndex::RuntimeHookMeta hook;
    hook.name.assign(propName);
    hook.doc = std::move(doc);

    if (wrapper == "Notification" && ref->parameters.size == 1)
    {
        hook.eventType = paramName(0);
    }
    else if (wrapper == "FilteredNotification" && ref->parameters.size == 2)
    {
        hook.eventType = paramName(0);
        hook.filterType = paramName(1);
    }
    else if (wrapper == "Operation" && ref->parameters.size == 3)
    {
        hook.isOperation = true;
        hook.guardType = paramName(0);
        hook.interceptType = paramName(1);
        hook.eventType = paramName(2);
    }
    else if (wrapper == "FilteredOperation" && ref->parameters.size == 4)
    {
        hook.isOperation = true;
        hook.guardType = paramName(0);
        hook.interceptType = paramName(1);
        hook.eventType = paramName(2);
        hook.filterType = paramName(3);
    }
    else
    {
        return std::nullopt;
    }

    if (hook.eventType.empty() || (hook.isOperation && (hook.guardType.empty() || hook.interceptType.empty())))
        return std::nullopt;
    return hook;
}

void BrickadiaContentIndex::indexDefinitionsFile(
    const Luau::ModuleName& moduleName, const Luau::SourceModule& sourceModule, std::string_view source)
{
    if (!sourceModule.root)
        return;

    const std::vector<std::string_view> sourceLines = source.empty() ? std::vector<std::string_view>{} : splitLinesView(source);

    struct Pass1Visitor : Luau::AstVisitor
    {
        BrickadiaContentIndex& index;
        const std::vector<std::string_view>& sourceLines;

        Pass1Visitor(BrickadiaContentIndex& idx, const std::vector<std::string_view>& lines)
            : index(idx)
            , sourceLines(lines)
        {
        }

        static std::string extractRegistryFallbackType(const Luau::AstTypeTable* subTable)
        {
            auto unwrapSingleReturn = [](Luau::AstType* propType) -> Luau::AstType*
            {
                auto func = propType ? propType->as<Luau::AstTypeFunction>() : nullptr;
                if (!func || !func->returnTypes)
                    return nullptr;
                auto pack = func->returnTypes->as<Luau::AstTypePackExplicit>();
                if (!pack || pack->typeList.types.size != 1)
                    return nullptr;
                return pack->typeList.types.data[0];
            };

            for (const Luau::AstTableProp& subProp : subTable->props)
            {
                if (std::string_view(subProp.name.value) == "All")
                {
                    Luau::AstType* retTy = unwrapSingleReturn(subProp.type);
                    if (auto arr = retTy ? retTy->as<Luau::AstTypeTable>() : nullptr; arr && arr->indexer && arr->indexer->resultType)
                    {
                        if (auto ref = arr->indexer->resultType->as<Luau::AstTypeReference>(); ref && !ref->prefix)
                            return std::string(ref->name.value);
                    }
                }
            }

            for (const Luau::AstTableProp& subProp : subTable->props)
            {
                if (std::string_view(subProp.name.value) == "Get")
                {
                    Luau::AstType* retTy = unwrapSingleReturn(subProp.type);
                    if (auto unionType = retTy ? retTy->as<Luau::AstTypeUnion>() : nullptr)
                    {
                        Luau::AstType* single = nullptr;
                        for (Luau::AstType* opt : unionType->types)
                        {
                            if (opt->is<Luau::AstTypeOptional>())
                                continue;
                            if (auto r = opt->as<Luau::AstTypeReference>(); r && !r->prefix && std::string_view(r->name.value) == "nil")
                                continue;
                            if (single)
                            {
                                single = nullptr;
                                break;
                            }
                            single = opt;
                        }
                        retTy = single;
                    }
                    if (auto ref = retTy ? retTy->as<Luau::AstTypeReference>() : nullptr; ref && !ref->prefix)
                        return std::string(ref->name.value);
                }
            }

            return {};
        }

        bool visit(Luau::AstStatDeclareGlobal* global) override
        {
            const std::string_view globalName(global->name.value);
            if (globalName == "Content")
            {
                if (auto table = global->type ? global->type->as<Luau::AstTypeTable>() : nullptr)
                {
                    for (const Luau::AstTableProp& prop : table->props)
                    {
                        if (auto ref = prop.type ? prop.type->as<Luau::AstTypeReference>() : nullptr)
                        {
                            if (std::string_view(ref->name.value) != "ContentType")
                                continue;
                            if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
                                continue;
                            if (auto defRef = ref->parameters.data[0].type->as<Luau::AstTypeReference>())
                            {
                                const std::string defName(defRef->name.value);
                                const std::string kindName(prop.name.value);
                                index.defTypeToContentKind[defName] = kindName;
                                index.contentKindToDefType[kindName] = defName;
                            }
                        }
                        else if (auto subTable = prop.type ? prop.type->as<Luau::AstTypeTable>() : nullptr)
                        {
                            std::string fallbackType = extractRegistryFallbackType(subTable);
                            if (!fallbackType.empty())
                                index.runtimeContentRegistries[std::string(prop.name.value)] = std::move(fallbackType);
                        }
                    }
                }
            }
            else if (globalName == "ComponentType")
            {
                if (auto table = global->type ? global->type->as<Luau::AstTypeTable>() : nullptr)
                {
                    index.componentGlobalHooks.clear();
                    for (const Luau::AstTableProp& prop : table->props)
                    {
                        std::string doc = extractDocCommentAbove(sourceLines, prop.location.begin.line);
                        if (auto hook = parseHookFromType(prop.name.value, prop.type, std::move(doc)))
                            index.componentGlobalHooks.push_back(std::move(*hook));
                    }
                }
            }
            return true;
        }

        bool visit(Luau::AstStatDeclareExternType* ext) override
        {
            ExternTypeMeta meta;
            if (ext->superName)
                meta.superName.assign(ext->superName->value);

            for (const Luau::AstDeclaredExternTypeProperty& prop : ext->props)
            {
                const std::string_view propName(prop.name.value);
                if (propName.size() > 2 && propName[0] == '_' && propName[1] == '_')
                {
                    if (auto ref = prop.ty ? prop.ty->as<Luau::AstTypeReference>() : nullptr; ref && !ref->prefix)
                    {
                        meta.phantomField.assign(propName);
                        meta.phantomTargetType.assign(ref->name.value);
                    }
                    continue;
                }

                std::string doc = extractDocCommentAbove(sourceLines, prop.location.begin.line);
                if (auto hook = parseHookFromType(propName, prop.ty, std::move(doc)))
                    meta.hooks.push_back(std::move(*hook));
            }

            index.externTypeMetas[std::string(ext->name.value)] = std::move(meta);
            return false;
        }
    };

    Pass1Visitor pass1{*this, sourceLines};
    sourceModule.root->visit(&pass1);

    struct AliasPassVisitor : Luau::AstVisitor
    {
        BrickadiaContentIndex& index;

        explicit AliasPassVisitor(BrickadiaContentIndex& idx)
            : index(idx)
        {
        }

        bool visit(Luau::AstStatTypeAlias* alias) override
        {
            const std::string aliasName(alias->name.value);
            if (aliasName == "AssetId")
                return false;

            TypeAliasMeta aliasMeta;
            if (alias->generics.size > 0)
            {
                aliasMeta.hasGenericParam = true;
                Luau::AstGenericType* firstGen = alias->generics.data[0];
                if (firstGen && firstGen->defaultValue && firstGen->defaultValue->is<Luau::AstTypeTable>())
                    aliasMeta.defaultIsTable = true;
            }
            if (auto table = alias->type ? alias->type->as<Luau::AstTypeTable>() : nullptr)
                aliasMeta.tablePropCount = table->props.size;
            index.typeAliasMetas[aliasName] = aliasMeta;

            if (auto target = index.extractAssetIdTarget(alias->type, /* allowArray= */ false))
                index.typeAliasTargets[aliasName] = *target;
            return false;
        }
    };

    AliasPassVisitor aliasPass{*this};
    sourceModule.root->visit(&aliasPass);

    struct Pass2Visitor : Luau::AstVisitor
    {
        BrickadiaContentIndex& index;
        const Luau::ModuleName& moduleName;

        Pass2Visitor(BrickadiaContentIndex& idx, const Luau::ModuleName& mod)
            : index(idx)
            , moduleName(mod)
        {
        }

        bool visit(Luau::AstType*) override
        {
            return true;
        }

        bool visit(Luau::AstTypePack*) override
        {
            return true;
        }

        bool visit(Luau::AstTypeTable* table) override
        {
            for (const Luau::AstTableProp& prop : table->props)
            {
                if (auto target = index.extractAssetIdTarget(prop.type, /* allowArray= */ true))
                {
                    index.propertyTargets[PropertyKey{moduleName, prop.location}] = *target;
                }
                else if (auto func = prop.type ? prop.type->as<Luau::AstTypeFunction>() : nullptr)
                {
                    for (size_t i = 0; i < func->argTypes.types.size; ++i)
                    {
                        if (auto paramTarget = index.extractAssetIdTarget(func->argTypes.types.data[i], /* allowArray= */ false))
                            index.propertyFunctionParamTargets[PropertyParamKey{moduleName, prop.location, i}] = *paramTarget;
                    }
                }
            }
            return true;
        }

        bool visit(Luau::AstStatDeclareGlobal* global) override
        {
            if (auto func = global->type ? global->type->as<Luau::AstTypeFunction>() : nullptr)
            {
                for (size_t i = 0; i < func->argTypes.types.size; ++i)
                {
                    if (auto paramTarget = index.extractAssetIdTarget(func->argTypes.types.data[i], /* allowArray= */ false))
                        index.globalFunctionParamTargets[GlobalParamKey{std::string(global->name.value), i}] = *paramTarget;
                }
            }
            return true;
        }

        bool visit(Luau::AstStatDeclareFunction* func) override
        {
            for (size_t i = 0; i < func->params.types.size; ++i)
            {
                if (auto paramTarget = index.extractAssetIdTarget(func->params.types.data[i], /* allowArray= */ false))
                    index.globalFunctionParamTargets[GlobalParamKey{std::string(func->name.value), i}] = *paramTarget;
            }
            return true;
        }
    };

    Pass2Visitor pass2{*this, moduleName};
    sourceModule.root->visit(&pass2);
}

bool BrickadiaContentIndex::isOverlayRelevantDefinition(const ExtractedDefinition& def) const
{
    if (def.kind == "Struct" || def.kind == "Component")
        return true;

    const std::string regKind = resolveRuntimeOverlayKind(def.kind);
    if (regKind.empty())
        return !def.fields.empty() || !def.sourceId.empty();

    auto it = runtimeContentRegistries.find(regKind);
    if (it != runtimeContentRegistries.end() && registryUsesRecordFields(it->second))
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
    std::string cur(typeName);
    for (int depth = 0; depth < 16 && !cur.empty(); ++depth)
    {
        if (cur == ancestor)
            return true;
        auto it = externTypeMetas.find(cur);
        if (it == externTypeMetas.end())
            break;
        cur = it->second.superName;
    }
    return false;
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
    std::string cur(returnType);
    for (int depth = 0; depth < 16 && !cur.empty(); ++depth)
    {
        auto it = externTypeMetas.find(cur);
        if (it == externTypeMetas.end())
            break;
        for (const RuntimeHookMeta& hook : it->second.hooks)
        {
            auto aliasIt = typeAliasMetas.find(hook.eventType);
            if (aliasIt != typeAliasMetas.end() && aliasIt->second.hasGenericParam && aliasIt->second.defaultIsTable)
                return true;
        }
        cur = it->second.superName;
    }
    return false;
}

std::vector<BrickadiaContentIndex::RuntimeHookMeta> BrickadiaContentIndex::collectRegistryHooks(std::string_view returnType) const
{
    std::vector<std::string> chain;
    std::string cur(returnType);
    for (int depth = 0; depth < 16 && !cur.empty() && cur != "Asset" && cur != "Object"; ++depth)
    {
        chain.push_back(cur);
        auto it = externTypeMetas.find(cur);
        if (it == externTypeMetas.end())
            break;
        cur = it->second.superName;
    }

    std::vector<RuntimeHookMeta> hooks;
    std::unordered_set<std::string> seen;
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
            if (seen.insert(hook.name).second)
                hooks.push_back(hook);
        }
    }
    return hooks;
}

static std::filesystem::path normalizeStartDir(const std::filesystem::path& startPath)
{
    if (startPath.empty())
        return {};
    std::error_code ec;
    if (std::filesystem::is_regular_file(startPath, ec) && !ec)
        return startPath.parent_path();
    return startPath;
}

std::optional<std::filesystem::path> discoverBrickadiaDefinitionFile(const std::filesystem::path& startDir, std::string_view fileName)
{
    std::filesystem::path dir = normalizeStartDir(startDir);
    if (dir.empty())
        return std::nullopt;

    const std::filesystem::path leaf(fileName);
    std::error_code ec;
    for (int depth = 0; depth < 5 && !dir.empty(); ++depth)
    {
        const std::filesystem::path candidates[] = {
            dir / ".types" / leaf,
            dir / "Luau" / leaf,
            dir / "Intermediate" / "Luau" / "BrickadiaEditor-Win64" / leaf,
        };
        for (const auto& candidate : candidates)
        {
            ec.clear();
            if (std::filesystem::is_regular_file(candidate, ec) && !ec)
                return candidate;
        }

        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }

    return std::nullopt;
}

std::optional<std::filesystem::path> discoverTerrainDefinitionFile(const std::filesystem::path& startDir)
{
    std::filesystem::path dir = normalizeStartDir(startDir);
    if (dir.empty())
        return std::nullopt;

    std::error_code ec;
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
    {
        const std::filesystem::path candidate = dir / "Terrain.d.luau";
        ec.clear();
        if (std::filesystem::is_regular_file(candidate, ec) && !ec)
            return candidate;

        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }

    return std::nullopt;
}

bool hasBrickadiaManifest(const std::filesystem::path& startDir)
{
    std::filesystem::path dir = normalizeStartDir(startDir);
    if (dir.empty())
        return false;

    for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
    {
        if (findLooseManifestPath(dir).has_value())
            return true;

        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }

    return false;
}

bool isBrickadiaWorkspace(const std::filesystem::path& startDir)
{
    return discoverTerrainDefinitionFile(startDir).has_value() ||
           discoverBrickadiaDefinitionFile(startDir, "Brickadia.d.luau").has_value() ||
           discoverBrickadiaDefinitionFile(startDir, "BrickadiaContent.d.luau").has_value() ||
           discoverBrickadiaDefinitionFile(startDir, "BrickadiaDocs.json").has_value() ||
           hasBrickadiaManifest(startDir);
}

static std::string normalizeDefinitionPackageName(std::string packageName)
{
    if (!Luau::startsWith(packageName, "@"))
        packageName.insert(packageName.begin(), '@');
    return packageName;
}

static std::string resolveWorkspaceFilePath(const Uri& rootUri, const std::string& configuredPath)
{
    std::string expanded = resolvePath(configuredPath);
    if (!rootUri.path.empty() && rootUri.scheme == "file" && !Luau::FileUtils::isAbsolutePath(expanded))
        return rootUri.resolvePath(expanded).fsPath();
    return expanded;
}

BrickadiaResolvedTypes resolveWorkspaceTypeFiles(
    const Uri& rootUri,
    const std::unordered_map<std::string, std::string>& cliDefinitions,
    const std::unordered_map<std::string, std::string>& cliContentDefinitions,
    const std::vector<std::string>& cliDocumentationFiles,
    const ClientTypesConfiguration& configTypes)
{
    BrickadiaResolvedTypes result;

    for (const auto& [pkg, file] : configTypes.definitionFiles)
        result.definitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolveWorkspaceFilePath(rootUri, file));
    for (const auto& [pkg, file] : cliDefinitions)
        result.definitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolvePath(file));

    for (const auto& [pkg, file] : configTypes.contentDefinitionFiles)
        result.contentDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolveWorkspaceFilePath(rootUri, file));
    for (const auto& [pkg, file] : cliContentDefinitions)
        result.contentDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolvePath(file));

    auto appendUniqueDoc = [&](const std::string& resolved)
    {
        const Uri resolvedUri = Uri::file(resolved);
        for (const auto& existing : result.documentationFiles)
        {
            if (Uri::file(existing) == resolvedUri)
                return;
        }
        result.documentationFiles.push_back(resolved);
    };

    for (const auto& file : configTypes.documentationFiles)
        appendUniqueDoc(resolveWorkspaceFilePath(rootUri, file));
    for (const auto& file : cliDocumentationFiles)
        appendUniqueDoc(resolvePath(file));

    const bool hasRootDir = !rootUri.path.empty() && rootUri.scheme == "file";
    const std::filesystem::path rootDir = hasRootDir ? std::filesystem::path(rootUri.fsPath()) : std::filesystem::path{};

    std::optional<std::filesystem::path> discoveredTerrain;
    bool isTerrainWorkspace = result.definitionFiles.count("@terrain") > 0;

    if (result.definitionFiles.empty() && hasRootDir)
    {
        discoveredTerrain = discoverTerrainDefinitionFile(rootDir);
        if (discoveredTerrain)
        {
            result.definitionFiles.emplace("@terrain", discoveredTerrain->string());
            isTerrainWorkspace = true;
        }
        else if (auto discovered = discoverBrickadiaDefinitionFile(rootDir, "Brickadia.d.luau"))
        {
            result.definitionFiles.emplace("@brickadia", discovered->string());
        }
    }

    if (result.contentDefinitionFiles.empty() && !isTerrainWorkspace && cliDefinitions.empty() && hasRootDir)
    {
        if (auto discovered = discoverBrickadiaDefinitionFile(rootDir, "BrickadiaContent.d.luau"))
            result.contentDefinitionFiles.emplace("@content", discovered->string());
    }

    if (result.documentationFiles.empty() && hasRootDir)
    {
        std::optional<std::filesystem::path> discoveredDocs;
        if (discoveredTerrain)
        {
            std::error_code ec;
            const std::filesystem::path siblingDocs = discoveredTerrain->parent_path() / "BrickadiaDocs.json";
            if (std::filesystem::is_regular_file(siblingDocs, ec) && !ec)
                discoveredDocs = siblingDocs;
        }
        if (!discoveredDocs)
            discoveredDocs = discoverBrickadiaDefinitionFile(rootDir, "BrickadiaDocs.json");
        if (discoveredDocs)
            appendUniqueDoc(discoveredDocs->string());
    }

    return result;
}
