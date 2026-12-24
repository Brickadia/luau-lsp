#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>
#include <cctype>

#include "LSP/Completion.hpp"
#include "LSP/DocumentationParser.hpp"
#include "LSP/LuauExt.hpp"
#include "LSP/Workspace.hpp"
#include "Luau/AstQuery.h"

using namespace BrickadiaContentInternal;

namespace
{

constexpr size_t kMaxEditDistanceLen = 256;
constexpr size_t kMaxTableOptions = 256;
constexpr size_t kMaxSuggestionsPerFile = 50;

size_t boundedEditDistance(std::string_view a, std::string_view b, size_t maxDist, std::vector<size_t>& prev, std::vector<size_t>& curr)
{
    const size_t n = a.size();
    const size_t m = b.size();
    if (n > kMaxEditDistanceLen || m > kMaxEditDistanceLen)
        return maxDist + 1;
    if ((n > m ? n - m : m - n) > maxDist)
        return maxDist + 1;
    if (n == 0)
        return m;
    if (m == 0)
        return n;

    prev.resize(m + 1);
    curr.resize(m + 1);
    for (size_t j = 0; j <= m; ++j)
        prev[j] = j;

    for (size_t i = 1; i <= n; ++i)
    {
        curr[0] = i;
        size_t rowMin = curr[0];
        for (size_t j = 1; j <= m; ++j)
        {
            const size_t cost = (std::tolower(static_cast<unsigned char>(a[i - 1])) == std::tolower(static_cast<unsigned char>(b[j - 1]))) ? 0 : 1;
            curr[j] = std::min({prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost});
            if (curr[j] < rowMin)
                rowMin = curr[j];
        }
        if (rowMin > maxDist)
            return maxDist + 1;
        std::swap(prev, curr);
    }
    return prev[m];
}

std::optional<std::string> findClosestMatch(const std::string& input, const std::unordered_set<std::string>& candidates)
{
    if (input.empty() || input.size() > kMaxEditDistanceLen || candidates.empty())
        return std::nullopt;

    auto splitLeaf = [](std::string_view s) -> std::pair<std::string_view, std::string_view>
    {
        const size_t sep = s.find_last_of("/:");
        if (sep == std::string_view::npos)
            return {{}, s};
        return {s.substr(0, sep + 1), s.substr(sep + 1)};
    };

    const auto [inputPrefix, inputLeaf] = splitLeaf(input);
    const size_t maxLeafDist = std::min<size_t>(4, std::max<size_t>(1, inputLeaf.size() / 2));
    const size_t maxFullDist = std::min<size_t>(4, std::max<size_t>(1, input.size() / 4));

    std::optional<std::string> best;
    size_t bestDist = std::max(maxLeafDist, maxFullDist) + 1;
    std::vector<size_t> prev;
    std::vector<size_t> curr;

    for (const std::string& candidate : candidates)
    {
        const auto [candPrefix, candLeaf] = splitLeaf(candidate);
        if (!inputPrefix.empty() && inputPrefix == candPrefix)
        {
            const size_t limit = std::min(maxLeafDist, bestDist);
            const size_t leafDist = boundedEditDistance(inputLeaf, candLeaf, limit, prev, curr);
            if (leafDist <= maxLeafDist && leafDist < inputLeaf.size() &&
                (leafDist < bestDist || (leafDist == bestDist && best && candidate < *best)))
            {
                bestDist = leafDist;
                best = candidate;
            }
            continue;
        }

        const size_t limit = std::min(maxFullDist, bestDist);
        const size_t fullDist = boundedEditDistance(input, candidate, limit, prev, curr);
        if (fullDist <= maxFullDist && (fullDist < bestDist || (fullDist == bestDist && best && candidate < *best)))
        {
            bestDist = fullDist;
            best = candidate;
        }
    }

    return best;
}

void collectTableOptions(Luau::TypeId ty, std::vector<Luau::TypeId>& out)
{
    std::vector<Luau::TypeId> worklist{ty};
    std::unordered_set<Luau::TypeId> seen;
    while (!worklist.empty() && out.size() < kMaxTableOptions)
    {
        Luau::TypeId cur = Luau::follow(worklist.back());
        worklist.pop_back();
        if (!seen.insert(cur).second)
            continue;

        if (auto utv = Luau::get<Luau::UnionType>(cur))
        {
            for (auto it = utv->options.rbegin(); it != utv->options.rend(); ++it)
                worklist.push_back(*it);
        }
        else if (Luau::get<Luau::TableType>(cur))
        {
            out.push_back(cur);
        }
    }
}

std::optional<std::pair<Luau::ModuleName, Luau::Location>> lookupPropertyLocation(Luau::TypeId baseTy, const std::string& propName)
{
    auto props = lookupProp(Luau::follow(baseTy), propName);
    if (props.size() != 1)
        return std::nullopt;

    auto defMod = Luau::getDefinitionModuleName(props[0].baseTableTy);
    auto loc = props[0].property.typeLocation ? props[0].property.typeLocation : props[0].property.location;
    if (!defMod || !loc)
        return std::nullopt;
    return std::make_pair(*defMod, *loc);
}

std::optional<Luau::TypeId> unwrapOptionalType(Luau::TypeId ty)
{
    ty = Luau::follow(ty);
    if (auto utv = Luau::get<Luau::UnionType>(ty))
    {
        std::optional<Luau::TypeId> nonNil;
        for (Luau::TypeId option : utv->options)
        {
            option = Luau::follow(option);
            if (Luau::isNil(option))
                continue;
            if (nonNil)
                return ty;
            nonNil = option;
        }
        return nonNil;
    }
    return ty;
}

std::optional<Luau::TypeId> matchDiscriminatedTable(Luau::TypeId expected, const Luau::AstExprTable* literal)
{
    std::vector<Luau::TypeId> tables;
    collectTableOptions(expected, tables);

    if (tables.size() == 1)
        return tables[0];

    std::optional<Luau::TypeId> match;
    for (Luau::TypeId table : tables)
    {
        auto ttv = Luau::get<Luau::TableType>(table);
        bool fits = true;
        bool told = false;

        for (const auto& item : literal->items)
        {
            auto key = item.key ? item.key->as<Luau::AstExprConstantString>() : nullptr;
            auto value = item.value ? item.value->as<Luau::AstExprConstantString>() : nullptr;
            if (!key || !value)
                continue;

            auto prop = ttv->props.find(std::string(key->value.data, key->value.size));
            if (prop == ttv->props.end() || !prop->second.readTy)
                continue;

            auto singleton = Luau::get<Luau::SingletonType>(Luau::follow(*prop->second.readTy));
            auto constant = singleton ? Luau::get<Luau::StringSingleton>(singleton) : nullptr;
            if (!constant)
                continue;

            if (constant->value == std::string(value->value.data, value->value.size))
                told = true;
            else
                fits = false;
        }

        if (!fits || !told)
            continue;

        if (match)
            return std::nullopt;
        match = table;
    }

    return match;
}

struct PropertyTypeFinder : Luau::AstVisitor
{
    Luau::Location targetLocation;
    Luau::AstType* foundType = nullptr;

    explicit PropertyTypeFinder(Luau::Location loc)
        : targetLocation(loc)
    {
    }

    bool visit(Luau::AstType*) override
    {
        return foundType == nullptr;
    }

    bool visit(Luau::AstTypePack*) override
    {
        return foundType == nullptr;
    }

    bool visit(Luau::AstTypeTable* table) override
    {
        for (const Luau::AstTableProp& prop : table->props)
        {
            if (prop.location == targetLocation)
            {
                foundType = prop.type;
                return false;
            }
        }
        return foundType == nullptr;
    }
};

struct ClosedAncestryFinder : Luau::AstVisitor
{
    Luau::Position pos;
    std::vector<Luau::AstNode*> ancestry;

    explicit ClosedAncestryFinder(Luau::Position pos)
        : pos(pos)
    {
    }

    bool visit(Luau::AstNode* node) override
    {
        if (node->location.containsClosed(pos))
        {
            ancestry.push_back(node);
            return true;
        }
        return false;
    }

    bool visit(Luau::AstExprTable* table) override
    {
        if (!table->location.containsClosed(pos))
            return false;

        ancestry.push_back(table);
        for (const auto& item : table->items)
        {
            if (item.key && item.key->location.containsClosed(pos))
            {
                item.key->visit(this);
                return false;
            }
            if (item.value && item.value->location.containsClosed(pos))
            {
                item.value->visit(this);
                return false;
            }
        }
        return false;
    }

    bool visit(Luau::AstExprCall* call) override
    {
        if (!call->location.containsClosed(pos))
            return false;

        ancestry.push_back(call);
        if (call->func && call->func->location.containsClosed(pos))
        {
            call->func->visit(this);
            return false;
        }
        for (Luau::AstExpr* arg : call->args)
        {
            if (arg->location.containsClosed(pos))
            {
                arg->visit(this);
                return false;
            }
        }
        return false;
    }
};

std::vector<Luau::AstNode*> findAstAncestryClosed(const Luau::SourceModule& sourceModule, Luau::Position pos)
{
    ClosedAncestryFinder finder{pos};
    if (sourceModule.root)
        sourceModule.root->visit(&finder);
    return finder.ancestry;
}

} // namespace

std::optional<AssetIdTarget> BrickadiaContentIndex::lookupPropertyTarget(
    const WorkspaceFolder& workspace, const Luau::ModuleName& moduleName, const Luau::Location& location, PropertyTargetCache* cache) const
{
    const PropertyKey key{moduleName, location};
    if (auto it = propertyTargets.find(key); it != propertyTargets.end())
        return it->second;

    if (cache)
    {
        if (auto it = cache->find(key); it != cache->end())
            return it->second;
    }

    std::optional<AssetIdTarget> result;
    if (auto sourceModule = workspace.frontend.getSourceModule(moduleName); sourceModule && sourceModule->root)
    {
        PropertyTypeFinder finder{location};
        sourceModule->root->visit(&finder);
        if (finder.foundType)
            result = extractAssetIdTarget(finder.foundType, /* allowArray= */ true);
    }

    if (cache)
        cache->emplace(key, result);
    return result;
}

std::optional<Luau::TypeId> BrickadiaContentIndex::resolveExpectedTableType(const Luau::AstExprTable* table,
    const std::vector<Luau::AstNode*>& ancestry, size_t tableIndex, const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule) const
{
    if (module)
    {
        if (auto it = module->astExpectedTypes.find(table))
            return *it;
    }
    if (fallbackModule)
    {
        if (auto it = fallbackModule->astExpectedTypes.find(table))
            return *it;
    }

    if (tableIndex == 0)
        return std::nullopt;

    const Luau::ModulePtr& activeModule = module ? module : fallbackModule;
    Luau::AstNode* parent = ancestry[tableIndex - 1];

    if (auto parentTable = parent->as<Luau::AstExprTable>())
    {
        auto parentExpected = resolveExpectedTableType(parentTable, ancestry, tableIndex - 1, module, fallbackModule);
        if (!parentExpected)
            return std::nullopt;

        for (const auto& item : parentTable->items)
        {
            if (item.value != table)
                continue;

            if (item.kind == Luau::AstExprTable::Item::Kind::Record && item.key)
            {
                if (auto keyStr = item.key->as<Luau::AstExprConstantString>())
                {
                    const std::string fieldName(keyStr->value.data, keyStr->value.size);
                    auto resolvedParent = matchDiscriminatedTable(*parentExpected, parentTable);
                    auto props = lookupProp(resolvedParent ? *resolvedParent : Luau::follow(*parentExpected), fieldName);
                    if (props.size() == 1 && props[0].property.readTy)
                        return unwrapOptionalType(*props[0].property.readTy);
                }
            }
            else if (item.kind == Luau::AstExprTable::Item::Kind::List)
            {
                auto unwrapped = unwrapOptionalType(*parentExpected);
                if (unwrapped)
                {
                    if (auto ttv = Luau::get<Luau::TableType>(Luau::follow(*unwrapped)); ttv && ttv->indexer)
                        return unwrapOptionalType(ttv->indexer->indexResultType);
                }
            }
            break;
        }
        return std::nullopt;
    }

    if (auto call = parent->as<Luau::AstExprCall>())
    {
        std::optional<size_t> argIdx;
        for (size_t i = 0; i < call->args.size; ++i)
        {
            if (call->args.data[i] == table)
            {
                argIdx = i;
                break;
            }
        }
        if (!argIdx)
            return std::nullopt;

        if (activeModule)
        {
            if (auto funcTy = activeModule->astTypes.find(call->func))
            {
                if (auto ftv = Luau::get<Luau::FunctionType>(Luau::follow(*funcTy)))
                {
                    auto [head, _] = Luau::flatten(ftv->argTypes);
                    if (*argIdx < head.size())
                        return unwrapOptionalType(head[*argIdx]);
                }
            }

            if (auto contentMatch = matchContentCall(call))
            {
                const auto& [kind, method] = *contentMatch;
                if ((method == "Define" && *argIdx == 1) || ((method == "Derive" || method == "Copy") && *argIdx == 2))
                {
                    auto lookupInModule = [&](const Luau::ModulePtr& m) -> std::optional<Luau::TypeId>
                    {
                        if (!m)
                            return std::nullopt;
                        Luau::ScopePtr scope = Luau::findScopeAtPosition(*m, call->location.begin);
                        if (!scope)
                            scope = m->getModuleScope();
                        if (scope)
                        {
                            if (auto defIt = contentKindToDefType.find(kind); defIt != contentKindToDefType.end())
                            {
                                if (auto tf = scope->lookupType(defIt->second))
                                    return tf->type;
                            }
                            if (auto tf = scope->lookupType(kind))
                                return tf->type;
                            if (auto tf = scope->lookupType(kind + "Def"))
                                return tf->type;
                        }
                        return std::nullopt;
                    };

                    if (auto ty = lookupInModule(module))
                        return ty;
                    if (auto ty = lookupInModule(fallbackModule))
                        return ty;
                }
            }
        }
        return std::nullopt;
    }

    if (auto statLocal = parent->as<Luau::AstStatLocal>(); statLocal && activeModule)
    {
        for (size_t i = 0; i < statLocal->values.size && i < statLocal->vars.size; ++i)
        {
            if (statLocal->values.data[i] == table && statLocal->vars.data[i]->annotation)
            {
                if (auto resolved = activeModule->astResolvedTypes.find(statLocal->vars.data[i]->annotation))
                    return unwrapOptionalType(*resolved);
            }
        }
    }

    return std::nullopt;
}

std::optional<AssetIdSite> BrickadiaContentIndex::resolveAssetIdSite(const WorkspaceFolder& workspace, const std::vector<Luau::AstNode*>& ancestry,
    const Luau::AstNode* targetNode, const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module,
    const Luau::ModulePtr& fallbackModule, const Uri& documentUri, PropertyTargetCache* propCache) const
{
    if (ancestry.size() < 2)
        return std::nullopt;

    size_t targetIdx = ancestry.size() - 1;
    while (targetIdx > 0 && ancestry[targetIdx] != targetNode)
        --targetIdx;
    if (ancestry[targetIdx] != targetNode || targetIdx == 0)
        return std::nullopt;

    const Luau::ModulePtr& activeModule = module ? module : fallbackModule;
    Luau::AstNode* parent = ancestry[targetIdx - 1];
    const bool isDefine = documentUri.scheme == "file" && isDefineLuauPath(pathFromUtf8(documentUri.fsPath()));

    auto makeContentSite = [&](const std::string& kind, const std::string& method, size_t argIndex) -> std::optional<AssetIdSite>
    {
        if (method == "Get" && argIndex == 0 && !isDefine)
        {
            if (kind == "Sound")
                return AssetIdSite{AssetIdTarget{AssetIdCategory::Asset, "SoundBase", "AssetId<SoundBase>", false}, false};

            auto defIt = contentKindToDefType.find(kind);
            const bool hasSubtypes = definitionKindSubtypes().find(kind) != definitionKindSubtypes().end();
            const bool isRuntimeRegistry = runtimeContentRegistries.find(kind) != runtimeContentRegistries.end();
            if (defIt == contentKindToDefType.end() && !hasSubtypes && !isRuntimeRegistry)
                return std::nullopt;

            const std::string& defTypeName = defIt != contentKindToDefType.end() ? defIt->second : kind;
            AssetIdTarget target{
                AssetIdCategory::Definition,
                kind,
                "AssetId<" + defTypeName + ">",
                false,
                /* includeSubtypes= */ hasSubtypes,
                /* allowNativeNames= */ kind == "GameRule" || kind == "BrickAsset" || kind == "Component",
            };
            return AssetIdSite{std::move(target), /* isDefinitionSite= */ false};
        }

        auto defIt = contentKindToDefType.find(kind);
        const std::string& defTypeName = defIt != contentKindToDefType.end() ? defIt->second : kind;
        const AssetIdTarget target{AssetIdCategory::Definition, kind, "AssetId<" + defTypeName + ">", false};
        if (method == "Define" && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ true};
        if ((method == "Get" || method == "Remove") && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ false};
        if ((method == "Copy" || method == "Derive") && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ false};
        if ((method == "Copy" || method == "Derive") && argIndex == 1)
            return AssetIdSite{target, /* isDefinitionSite= */ true};
        if (method == "Redirect" && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ true};
        if (method == "Redirect" && argIndex == 1)
            return AssetIdSite{target, /* isDefinitionSite= */ false};
        return std::nullopt;
    };

    if (auto call = parent->as<Luau::AstExprCall>())
    {
        std::optional<size_t> argIndex;
        for (size_t i = 0; i < call->args.size; ++i)
        {
            if (call->args.data[i] == targetNode)
            {
                argIndex = i;
                break;
            }
        }
        if (!argIndex)
            return std::nullopt;

        if (auto match = matchContentCall(call))
            return makeContentSite(match->first, match->second, *argIndex);

        if (auto funcGlobal = call->func->as<Luau::AstExprGlobal>())
        {
            if (auto it = globalFunctionParamTargets.find(GlobalParamKey{std::string(funcGlobal->name.value), *argIndex});
                it != globalFunctionParamTargets.end())
                return AssetIdSite{it->second, false};
        }

        if (auto indexName = call->func->as<Luau::AstExprIndexName>(); indexName && activeModule)
        {
            if (auto objTy = activeModule->astTypes.find(indexName->expr))
            {
                const Luau::TypeId followedObj = Luau::follow(*objTy);
                if (auto ttv = Luau::get<Luau::TableType>(followedObj);
                    ttv && ttv->name == "ContentType" && ttv->instantiatedTypeParams.size() == 1)
                {
                    if (auto paramTtv = Luau::get<Luau::TableType>(Luau::follow(ttv->instantiatedTypeParams[0])); paramTtv && paramTtv->name)
                    {
                        std::string kind = *paramTtv->name;
                        if (auto it = defTypeToContentKind.find(kind); it != defTypeToContentKind.end())
                            kind = it->second;
                        else if (kind.size() > 3 && endsWith(kind, "Def"))
                            kind = kind.substr(0, kind.size() - 3);
                        return makeContentSite(kind, std::string(indexName->index.value), *argIndex);
                    }
                }

                if (auto propLoc = lookupPropertyLocation(followedObj, indexName->index.value))
                {
                    if (auto it = propertyFunctionParamTargets.find(PropertyParamKey{propLoc->first, propLoc->second, *argIndex});
                        it != propertyFunctionParamTargets.end())
                        return AssetIdSite{it->second, false};
                }
            }
        }

        return std::nullopt;
    }

    auto resolveTablePropTarget = [&](const Luau::AstExprTable* table, size_t tableIdx, const std::string& fieldName,
                                      bool expectArray) -> std::optional<AssetIdSite>
    {
        auto expected = resolveExpectedTableType(table, ancestry, tableIdx, module, fallbackModule);
        if (!expected)
            return std::nullopt;

        auto tryTable = [&](Luau::TypeId tableTy) -> std::optional<AssetIdTarget>
        {
            auto propLoc = lookupPropertyLocation(tableTy, fieldName);
            if (!propLoc)
                return std::nullopt;

            auto target = lookupPropertyTarget(workspace, propLoc->first, propLoc->second, propCache);
            if (!target || target->isArray != expectArray)
                return std::nullopt;
            return target;
        };

        if (auto matched = matchDiscriminatedTable(*expected, table))
        {
            if (auto target = tryTable(*matched))
                return AssetIdSite{*target, false};
            return std::nullopt;
        }

        // If a union's discriminant hasn't been typed yet, accept if all matching branches agree.
        std::vector<Luau::TypeId> options;
        collectTableOptions(*expected, options);
        std::optional<AssetIdTarget> uniqueTarget;
        for (Luau::TypeId option : options)
        {
            if (auto target = tryTable(option))
            {
                if (uniqueTarget && (uniqueTarget->category != target->category || uniqueTarget->name != target->name))
                    return std::nullopt;
                uniqueTarget = *target;
            }
        }

        if (uniqueTarget)
            return AssetIdSite{*uniqueTarget, false};
        return std::nullopt;
    };

    if (auto table = parent->as<Luau::AstExprTable>())
    {
        for (const auto& item : table->items)
        {
            if (item.value != targetNode)
                continue;

            if (item.kind == Luau::AstExprTable::Item::Kind::Record && item.key)
            {
                if (auto keyStr = item.key->as<Luau::AstExprConstantString>())
                {
                    const std::string fieldName(keyStr->value.data, keyStr->value.size);
                    return resolveTablePropTarget(table, targetIdx - 1, fieldName, /* expectArray= */ false);
                }
            }
            else if (item.kind == Luau::AstExprTable::Item::Kind::List && targetIdx >= 2)
            {
                if (auto outerTable = ancestry[targetIdx - 2]->as<Luau::AstExprTable>())
                {
                    for (const auto& outerItem : outerTable->items)
                    {
                        if (outerItem.value == table && outerItem.kind == Luau::AstExprTable::Item::Kind::Record && outerItem.key)
                        {
                            if (auto keyStr = outerItem.key->as<Luau::AstExprConstantString>())
                            {
                                const std::string fieldName(keyStr->value.data, keyStr->value.size);
                                return resolveTablePropTarget(outerTable, targetIdx - 2, fieldName, /* expectArray= */ true);
                            }
                        }
                    }
                }
            }
            break;
        }
        return std::nullopt;
    }

    if (auto assign = parent->as<Luau::AstStatAssign>(); assign && activeModule)
    {
        for (size_t i = 0; i < assign->values.size && i < assign->vars.size; ++i)
        {
            if (assign->values.data[i] != targetNode)
                continue;

            if (auto indexName = assign->vars.data[i]->as<Luau::AstExprIndexName>())
            {
                if (auto objTy = activeModule->astTypes.find(indexName->expr))
                {
                    if (auto propLoc = lookupPropertyLocation(*objTy, indexName->index.value))
                    {
                        if (auto target = lookupPropertyTarget(workspace, propLoc->first, propLoc->second, propCache); target && !target->isArray)
                            return AssetIdSite{*target, false};
                    }
                }
            }
            break;
        }
        return std::nullopt;
    }

    if (auto statLocal = parent->as<Luau::AstStatLocal>())
    {
        for (size_t i = 0; i < statLocal->values.size && i < statLocal->vars.size; ++i)
        {
            if (statLocal->values.data[i] == targetNode && statLocal->vars.data[i]->annotation)
            {
                if (auto target = extractAssetIdTarget(statLocal->vars.data[i]->annotation, /* allowArray= */ false))
                    return AssetIdSite{*target, false};
            }
        }
        return std::nullopt;
    }

    if (auto assertion = parent->as<Luau::AstExprTypeAssertion>(); assertion && assertion->expr == targetNode)
    {
        if (auto target = extractAssetIdTarget(assertion->annotation, /* allowArray= */ false))
            return AssetIdSite{*target, false};
    }

    return std::nullopt;
}

void BrickadiaContentIndex::completeAssetIds(const WorkspaceFolder& workspace, const TextDocument& textDocument,
    const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule, Luau::Position position,
    const Uri& uri, std::vector<lsp::CompletionItem>& items, const std::vector<Luau::AstNode*>* preferredAncestry)
{
    if (!sourceModule.root)
        return;

    auto ancestry = Luau::findAstAncestryOfPosition(sourceModule, position);
    if (ancestry.empty() || (!ancestry.back()->is<Luau::AstExprConstantString>() && !ancestry.back()->is<Luau::AstExprError>()))
    {
        auto closedAncestry = findAstAncestryClosed(sourceModule, position);
        if (closedAncestry.size() >= 2 &&
            (closedAncestry.back()->is<Luau::AstExprConstantString>() || closedAncestry.back()->is<Luau::AstExprError>()))
            ancestry = std::move(closedAncestry);
    }

    if (ancestry.size() < 2)
        return;

    const Luau::AstNode* strNode = nullptr;
    lsp::Range replaceRange;
    std::string typedPrefix;

    if (auto str = ancestry.back()->as<Luau::AstExprConstantString>())
    {
        if (str->quoteStyle != Luau::AstExprConstantString::QuoteStyle::QuotedSimple &&
            str->quoteStyle != Luau::AstExprConstantString::QuoteStyle::QuotedSingle)
            return;

        if (str->location.begin.line != str->location.end.line)
            return;

        const unsigned int contentBeginCol = str->location.begin.column + 1;
        const unsigned int contentEndCol = str->location.end.column > 0 ? str->location.end.column - 1 : 0;
        if (position.line != str->location.begin.line || position.column < contentBeginCol || position.column > contentEndCol)
            return;

        strNode = str;
        replaceRange = {
            textDocument.convertPosition(Luau::Position{str->location.begin.line, contentBeginCol}),
            textDocument.convertPosition(Luau::Position{str->location.end.line, contentEndCol}),
        };

        const std::string line = textDocument.getLine(position.line);
        if (contentBeginCol <= line.size())
        {
            const size_t prefixLen = std::min<size_t>(position.column - contentBeginCol, line.size() - contentBeginCol);
            typedPrefix = line.substr(contentBeginCol, prefixLen);
        }
    }
    else if (auto err = ancestry.back()->as<Luau::AstExprError>())
    {
        if (err->location.begin.line != position.line || position.column <= err->location.begin.column)
            return;

        const std::string line = textDocument.getLine(position.line);
        if (err->location.begin.column >= line.size())
            return;

        const char quoteChar = line[err->location.begin.column];
        if (quoteChar != '"' && quoteChar != '\'')
            return;

        const unsigned int contentBeginCol = err->location.begin.column + 1;
        const size_t prefixLen = std::min<size_t>(position.column - contentBeginCol, line.size() - contentBeginCol);
        const std::string_view slice(line.data() + contentBeginCol, prefixLen);
        if (slice.find(quoteChar) != std::string_view::npos)
            return;

        strNode = err;
        typedPrefix = std::string(slice);
        replaceRange = {
            textDocument.convertPosition(Luau::Position{position.line, contentBeginCol}),
            textDocument.convertPosition(position),
        };
    }
    else
    {
        return;
    }

    auto site = resolveAssetIdSite(workspace, ancestry, strNode, sourceModule, module, fallbackModule, uri);
    if (!site && preferredAncestry && preferredAncestry->size() >= 2)
        site = resolveAssetIdSite(workspace, *preferredAncestry, preferredAncestry->back(), sourceModule, module, fallbackModule, uri);
    if (!site || site->isDefinitionSite)
        return;

    auto visible = collectVisibleIds(site->target, uri);
    if (visible.ids.empty())
        return;

    items.clear();

    // Return every visible ID so clients with isIncomplete=false can fuzzy-match and handle backspacing.
    std::vector<std::pair<int, std::string>> ranked;
    ranked.reserve(visible.ids.size());
    for (const std::string& id : visible.ids)
    {
        if (typedPrefix.empty() || startsWithCI(id, typedPrefix))
            ranked.emplace_back(0, id);
        else if (containsCI(id, typedPrefix))
            ranked.emplace_back(1, id);
        else
            ranked.emplace_back(2, id);
    }

    std::sort(ranked.begin(), ranked.end(),
        [](const auto& a, const auto& b)
        {
            if (a.first != b.first)
                return a.first < b.first;
            return a.second < b.second;
        });

    for (const auto& [rank, id] : ranked)
    {
        lsp::CompletionItem item;
        item.label = id;
        item.filterText = id;
        item.kind = (site->target.category == AssetIdCategory::Definition) ? lsp::CompletionItemKind::Reference : lsp::CompletionItemKind::File;
        item.detail = site->target.displayType;
        item.sortText = std::string(rank == 0 ? "0_" : (rank == 1 ? "1_" : "2_")) + id;
        item.textEdit = lsp::TextEdit{replaceRange, id};

        if (auto descIt = visible.descriptions.find(id); descIt != visible.descriptions.end() && !descIt->second.empty())
            item.documentation = lsp::MarkupContent{lsp::MarkupKind::Markdown, descIt->second};

        items.push_back(std::move(item));
    }
}

void BrickadiaContentIndex::collectDiagnostics(const WorkspaceFolder& workspace, const TextDocument& textDocument,
    const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module, const Uri& uri, std::vector<lsp::Diagnostic>& diagnostics)
{
    if (!sourceModule.root)
        return;

    struct DiagnosticVisitor : Luau::AstVisitor
    {
        BrickadiaContentIndex& index;
        const WorkspaceFolder& workspace;
        const TextDocument& textDocument;
        const Luau::SourceModule& sourceModule;
        const Luau::ModulePtr& module;
        const Uri& uri;
        std::vector<lsp::Diagnostic>& diagnostics;
        std::vector<Luau::AstNode*> ancestry;
        std::unordered_map<std::string, VisibleIdSet> visibleCache;
        PropertyTargetCache propTargetCache;
        size_t suggestionCount = 0;

        DiagnosticVisitor(BrickadiaContentIndex& index, const WorkspaceFolder& workspace, const TextDocument& textDocument,
            const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module, const Uri& uri, std::vector<lsp::Diagnostic>& diagnostics)
            : index(index)
            , workspace(workspace)
            , textDocument(textDocument)
            , sourceModule(sourceModule)
            , module(module)
            , uri(uri)
            , diagnostics(diagnostics)
        {
        }

        const VisibleIdSet& getVisible(const AssetIdTarget& target)
        {
            const std::string key = (target.category == AssetIdCategory::Definition ? "D:" : "A:") + target.name + (target.includeSubtypes ? "+" : "");
            auto it = visibleCache.find(key);
            if (it == visibleCache.end())
                it = visibleCache.emplace(key, index.collectVisibleIds(target, uri)).first;
            return it->second;
        }

        bool visit(Luau::AstExprTable* table) override
        {
            ancestry.push_back(table);
            for (const auto& item : table->items)
            {
                if (item.key && item.kind == Luau::AstExprTable::Item::Kind::General)
                    item.key->visit(this);
                if (item.value)
                    item.value->visit(this);
            }
            ancestry.pop_back();
            return false;
        }

        bool visit(Luau::AstExprCall* call) override
        {
            ancestry.push_back(call);
            if (call->func)
                call->func->visit(this);
            for (Luau::AstExpr* arg : call->args)
                arg->visit(this);
            ancestry.pop_back();
            return false;
        }

        bool visit(Luau::AstStatAssign* assign) override
        {
            ancestry.push_back(assign);
            for (Luau::AstExpr* var : assign->vars)
                var->visit(this);
            for (Luau::AstExpr* val : assign->values)
                val->visit(this);
            ancestry.pop_back();
            return false;
        }

        bool visit(Luau::AstStatLocal* statLocal) override
        {
            ancestry.push_back(statLocal);
            for (Luau::AstExpr* val : statLocal->values)
                val->visit(this);
            ancestry.pop_back();
            return false;
        }

        bool visit(Luau::AstExprTypeAssertion* assertion) override
        {
            ancestry.push_back(assertion);
            if (assertion->expr)
                assertion->expr->visit(this);
            ancestry.pop_back();
            return false;
        }

        bool visit(Luau::AstExprConstantString* str) override
        {
            if (str->quoteStyle == Luau::AstExprConstantString::QuoteStyle::Unquoted)
                return false;

            ancestry.push_back(str);
            auto site = index.resolveAssetIdSite(workspace, ancestry, str, sourceModule, module, nullptr, uri, &propTargetCache);
            ancestry.pop_back();

            if (!site || site->isDefinitionSite)
                return false;

            const std::string id(str->value.data, str->value.size);
            const size_t colonPos = id.find(':');
            if (site->target.allowNativeNames && colonPos == std::string::npos)
                return false;

            const VisibleIdSet& visible = getVisible(site->target);
            if (visible.ids.empty())
                return false;

            if (visible.ids.count(id) > 0)
                return false;

            const std::string_view idNs = colonPos == std::string::npos ? std::string_view{} : std::string_view(id).substr(0, colonPos);

            if (idNs == "base" && !visible.hasKnownBase)
                return false;

            const bool isError = idNs.empty() || (!visible.ownPackageId.empty() && idNs == visible.ownPackageId) || idNs == "base";

            std::string message = "Unknown " + site->target.name + " '" + id + "'";
            if (suggestionCount < kMaxSuggestionsPerFile)
            {
                ++suggestionCount;
                if (auto suggestion = findClosestMatch(id, visible.ids))
                    message += "; did you mean '" + *suggestion + "'?";
            }

            lsp::Diagnostic diag;
            diag.range = {textDocument.convertPosition(str->location.begin), textDocument.convertPosition(str->location.end)};
            diag.severity = isError ? lsp::DiagnosticSeverity::Error : lsp::DiagnosticSeverity::Warning;
            diag.code = std::string("UnknownAssetId");
            diag.source = "Luau";
            diag.message = std::move(message);
            diagnostics.push_back(std::move(diag));
            return false;
        }
    };

    DiagnosticVisitor visitor{*this, workspace, textDocument, sourceModule, module, uri, diagnostics};
    sourceModule.root->visit(&visitor);
}

std::optional<lsp::Hover> BrickadiaContentIndex::hoverAssetId(const WorkspaceFolder& workspace, const Luau::SourceModule& sourceModule,
    const Luau::ModulePtr& module, const Luau::AstExprConstantString* stringExpr, const Uri& uri)
{
    if (!stringExpr || stringExpr->quoteStyle == Luau::AstExprConstantString::QuoteStyle::Unquoted)
        return std::nullopt;

    auto ancestry = Luau::findAstAncestryOfPosition(sourceModule, stringExpr->location.begin);
    auto site = resolveAssetIdSite(workspace, ancestry, stringExpr, sourceModule, module, nullptr, uri);
    if (!site)
        return std::nullopt;

    const std::string id(stringExpr->value.data, stringExpr->value.size);
    auto visible = collectVisibleIds(site->target, uri);

    std::string content = codeBlock("luau", site->target.displayType);

    if (auto descIt = visible.descriptions.find(id); descIt != visible.descriptions.end() && !descIt->second.empty())
    {
        content += kDocumentationBreaker;
        content += descIt->second;
    }
    else if (!site->isDefinitionSite && !visible.ids.empty())
    {
        content += kDocumentationBreaker;
        content += "Unknown " + inlineCode(site->target.name) + " " + inlineCode("'" + id + "'");
    }

    return lsp::Hover{{lsp::MarkupKind::Markdown, std::move(content)}};
}

std::vector<lsp::Location> BrickadiaContentIndex::gotoDefinitionAssetId(const WorkspaceFolder& workspace, const Luau::SourceModule& sourceModule,
    const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule, const Luau::AstExprConstantString* stringExpr, const Uri& uri)
{
    if (!stringExpr || stringExpr->quoteStyle == Luau::AstExprConstantString::QuoteStyle::Unquoted)
        return {};

    auto ancestry = Luau::findAstAncestryOfPosition(sourceModule, stringExpr->location.begin);
    auto site = resolveAssetIdSite(workspace, ancestry, stringExpr, sourceModule, module, fallbackModule, uri);
    if (!site || site->isDefinitionSite || site->target.category != AssetIdCategory::Definition)
        return {};

    const std::string id(stringExpr->value.data, stringExpr->value.size);
    auto visible = collectVisibleIds(site->target, uri);
    auto locIt = visible.locations.find(id);
    if (locIt == visible.locations.end())
        return {};

    return toLspLocations(workspace, locIt->second);
}

std::vector<lsp::Location> BrickadiaContentIndex::gotoRuntimeOverlayType(
    const WorkspaceFolder& workspace, const std::string& typeName, const Uri& uri)
{
    auto sourceIt = overlayTypeSources.find(typeName);
    if (sourceIt == overlayTypeSources.end())
        return {};

    AssetIdTarget target;
    target.name = sourceIt->second.kind;
    auto visible = collectVisibleIds(target, uri);
    auto locIt = visible.locations.find(sourceIt->second.id);
    if (locIt == visible.locations.end())
        return {};

    return toLspLocations(workspace, locIt->second);
}

std::vector<lsp::Location> BrickadiaContentIndex::toLspLocations(const WorkspaceFolder& workspace, const std::vector<DefinitionLocation>& locations)
{
    std::vector<lsp::Location> results;
    results.reserve(locations.size());
    for (const DefinitionLocation& defLoc : locations)
    {
        const Uri targetUri = Uri::file(defLoc.filePath);
        lsp::Range range;
        if (auto doc = workspace.fileResolver.getTextDocument(targetUri))
        {
            range = {doc->convertPosition(defLoc.location.begin), doc->convertPosition(defLoc.location.end)};
        }
        else
        {
            range = {
                lsp::Position{defLoc.location.begin.line, defLoc.location.begin.column},
                lsp::Position{defLoc.location.end.line, defLoc.location.end.column},
            };
        }
        results.push_back(lsp::Location{targetUri, range});
    }

    return results;
}
