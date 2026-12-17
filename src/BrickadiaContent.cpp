#include "LSP/BrickadiaContent.hpp"

#include <algorithm>
#include <cctype>
#include <queue>
#include <sstream>

#include "LSP/BrzArchive.hpp"
#include "LSP/Completion.hpp"
#include "LSP/DocumentationParser.hpp"
#include "LSP/LuauExt.hpp"
#include "LSP/Utils.hpp"
#include "LSP/Workspace.hpp"
#include "Luau/AstQuery.h"
#include "Luau/Parser.h"
#include "LuauFileUtils.hpp"
#include "nlohmann/json.hpp"

namespace
{

const std::unordered_map<std::string, std::vector<std::string>> kAssetClassSubclasses = {
    {"MaterialInterface", {"Material", "MaterialInstance", "MaterialInstanceConstant", "MaterialInstanceDynamic"}},
    {"SoundBase", {"SoundWave", "SoundCue", "MetaSoundSource"}},
    {"CameraShakeBase", {"LegacyCameraShake"}},
    {"AnimInstance", {"BRWeaponAnimInstance"}},
    {"BrickAsset", {"BasicBrick", "ProceduralBrick", "ProceduralGateBrick"}},
};

// Runtime Content.<Kind>.Get accepts base kinds whose definitions are registered under specialized define-stage kinds.
const std::unordered_map<std::string, std::vector<std::string>> kDefinitionKindSubtypes = {
    {"Item", {"Weapon"}},
    {"Pickup", {"ItemPickup", "ResourcePickup"}},
    {"GameRule", {"TeamRule"}},
};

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

size_t editDistance(std::string_view a, std::string_view b)
{
    const size_t n = a.size();
    const size_t m = b.size();
    if (n == 0)
        return m;
    if (m == 0)
        return n;

    std::vector<size_t> prev(m + 1);
    std::vector<size_t> curr(m + 1);
    for (size_t j = 0; j <= m; ++j)
        prev[j] = j;

    for (size_t i = 1; i <= n; ++i)
    {
        curr[0] = i;
        for (size_t j = 1; j <= m; ++j)
        {
            const size_t cost = (std::tolower(static_cast<unsigned char>(a[i - 1])) == std::tolower(static_cast<unsigned char>(b[j - 1]))) ? 0 : 1;
            curr[j] = std::min({prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, curr);
    }
    return prev[m];
}

std::optional<std::string> findClosestMatch(const std::string& input, const std::unordered_set<std::string>& candidates)
{
    if (input.empty() || candidates.empty())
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

    for (const std::string& candidate : candidates)
    {
        const auto [candPrefix, candLeaf] = splitLeaf(candidate);
        if (!inputPrefix.empty() && inputPrefix == candPrefix)
        {
            const size_t leafDist = editDistance(inputLeaf, candLeaf);
            if (leafDist <= maxLeafDist && leafDist < inputLeaf.size() &&
                (leafDist < bestDist || (leafDist == bestDist && best && candidate < *best)))
            {
                bestDist = leafDist;
                best = candidate;
            }
            continue;
        }

        const size_t fullDist = editDistance(input, candidate);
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
    ty = Luau::follow(ty);
    if (auto utv = Luau::get<Luau::UnionType>(ty))
    {
        for (Luau::TypeId option : utv->options)
            collectTableOptions(option, out);
    }
    else if (Luau::get<Luau::TableType>(ty))
    {
        out.push_back(ty);
    }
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

std::optional<std::string> extractIniQuotedField(std::string_view line, std::string_view key)
{
    std::string pattern;
    pattern.reserve(key.size() + 2);
    pattern.append(key);
    pattern.append("=\"");

    const size_t pos = line.find(pattern);
    if (pos == std::string_view::npos)
        return std::nullopt;

    const size_t start = pos + pattern.size();
    const size_t end = line.find('"', start);
    if (end == std::string_view::npos)
        return std::nullopt;

    return std::string(line.substr(start, end - start));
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

enum class OverlayKind : size_t
{
    Struct = 0,
    Component,
    GameRule,
    Item,
    Weapon,
    Projectile,
    Pickup,
    Explosion,
    WeaponResource,
    DamageType,
    Ambience,
    Count,
};

constexpr size_t kOverlayKindCount = static_cast<size_t>(OverlayKind::Count);

std::optional<OverlayKind> classifyOverlayKind(std::string_view kind)
{
    if (kind == "Struct")
        return OverlayKind::Struct;
    if (kind == "Component")
        return OverlayKind::Component;
    if (kind == "GameRule" || kind == "TeamRule")
        return OverlayKind::GameRule;
    if (kind == "Item")
        return OverlayKind::Item;
    if (kind == "Weapon")
        return OverlayKind::Weapon;
    if (kind == "Projectile")
        return OverlayKind::Projectile;
    if (kind == "Pickup" || kind == "ItemPickup" || kind == "ResourcePickup")
        return OverlayKind::Pickup;
    if (kind == "Explosion")
        return OverlayKind::Explosion;
    if (kind == "WeaponResource")
        return OverlayKind::WeaponResource;
    if (kind == "DamageType")
        return OverlayKind::DamageType;
    if (kind == "Ambience")
        return OverlayKind::Ambience;
    return std::nullopt;
}

bool isOverlayRelevantDefinition(const BrickadiaContentIndex::ExtractedDefinition& def)
{
    auto kind = classifyOverlayKind(def.kind);
    if (!kind)
        return false;

    const bool alwaysIncluded = *kind == OverlayKind::Struct || *kind == OverlayKind::Component || *kind == OverlayKind::GameRule;
    if (alwaysIncluded)
        return true;

    return !def.fields.empty() || !def.sourceId.empty();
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

void BrickadiaContentIndex::indexDefinitionsFile(const Luau::ModuleName& moduleName, const Luau::SourceModule& sourceModule)
{
    if (!sourceModule.root)
        return;

    struct Pass1Visitor : Luau::AstVisitor
    {
        BrickadiaContentIndex& index;

        explicit Pass1Visitor(BrickadiaContentIndex& idx)
            : index(idx)
        {
        }

        bool visit(Luau::AstStatDeclareGlobal* global) override
        {
            if (std::string_view(global->name.value) == "Content")
            {
                if (auto table = global->type ? global->type->as<Luau::AstTypeTable>() : nullptr)
                {
                    for (const Luau::AstTableProp& prop : table->props)
                    {
                        auto ref = prop.type ? prop.type->as<Luau::AstTypeReference>() : nullptr;
                        if (!ref || std::string_view(ref->name.value) != "ContentType")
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
                }
            }
            return true;
        }
    };

    Pass1Visitor pass1{*this};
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
            if (std::string_view(alias->name.value) == "AssetId")
                return false;

            if (auto target = index.extractAssetIdTarget(alias->type, /* allowArray= */ false))
                index.typeAliasTargets[std::string(alias->name.value)] = *target;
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

static bool overlayDefinitionsEqual(
    const std::vector<BrickadiaContentIndex::ExtractedDefinition>& a, const std::vector<BrickadiaContentIndex::ExtractedDefinition>& b)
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
    const std::string key = normalizePathKey(fsPath);
    filePathsByKey[key] = fsPath;

    auto defs = extractDefinitionsFromSource(source);
    const bool isDefine = isDefineLuauPath(std::filesystem::path(fsPath));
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

    if (defs.empty())
        inMemoryFileDefinitions[key].clear();
    else
        inMemoryFileDefinitions[key] = std::move(defs);

    return overlayChanged;
}

bool BrickadiaContentIndex::closeDocument(const Uri& uri)
{
    if (uri.scheme != "file")
        return false;

    const std::filesystem::path fsPath(uri.fsPath());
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
            if (auto content = Luau::FileUtils::readFile(fsPath.string()))
            {
                filePathsByKey[key] = fsPath.string();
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

    const std::filesystem::path fsPath(change.uri.fsPath());
    const std::string filename = fsPath.filename().string();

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
        if (cache.isArchive || !isPathUnderDirectory(key, pkgKey))
            continue;

        matchedPackage = true;
        auto existingIt = cache.fileDefinitions.find(key);
        const std::vector<ExtractedDefinition>& oldDefs = existingIt != cache.fileDefinitions.end() ? existingIt->second : kEmptyDefs;

        if (change.type == lsp::FileChangeType::Deleted)
        {
            if (!overlayDefinitionsEqual(oldDefs, kEmptyDefs))
                overlayChanged = true;
            cache.fileDefinitions.erase(key);
        }
        else if (isDefine)
        {
            if (auto content = Luau::FileUtils::readFile(fsPath.string()))
            {
                filePathsByKey[key] = fsPath.string();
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
    std::error_code ec;
    const bool exists = std::filesystem::is_regular_file(jsonPath, ec) && !ec;
    if (!exists)
    {
        jsonIndexCache.erase(key);
        return;
    }

    const auto mtime = std::filesystem::last_write_time(jsonPath, ec);
    if (auto it = jsonIndexCache.find(key); it != jsonIndexCache.end() && it->second.exists && !ec && it->second.mtime == mtime)
        return;

    JsonIndexFile entry;
    entry.exists = true;
    entry.mtime = mtime;

    auto contents = Luau::FileUtils::readFile(jsonPath.string());
    if (!contents)
    {
        jsonIndexCache[key] = std::move(entry);
        return;
    }

    nlohmann::json doc = nlohmann::json::parse(*contents, nullptr, /* allow_exceptions= */ false);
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
        for (const auto& item : doc["packageSearchDirs"])
        {
            if (item.is_string())
            {
                const std::string raw = item.get<std::string>();
                if (!raw.empty())
                {
                    std::filesystem::path dirPath(raw);
                    if (dirPath.is_relative())
                        dirPath = jsonPath.parent_path() / dirPath;
                    entry.packageSearchDirs.push_back(dirPath.lexically_normal());
                }
            }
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
        iniPath = assetRedirectsIniCache.path;
        if (!std::filesystem::is_regular_file(iniPath, ec) || ec)
        {
            assetRedirectsIniCache = AssetRedirectsIniCache{};
            iniPath.clear();
        }
    }

    if (iniPath.empty() && !assetRedirectsIniCache.searched)
    {
        assetRedirectsIniCache.searched = true;
        std::filesystem::path dir = startDir;
        while (!dir.empty())
        {
            std::filesystem::path candidate = dir / "Config" / "DefaultAssetRedirects.ini";
            if (std::filesystem::is_regular_file(candidate, ec) && !ec)
            {
                iniPath = candidate;
                assetRedirectsIniCache.path = iniPath.string();
                break;
            }
            std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = parent;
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

    auto contents = Luau::FileUtils::readFile(iniPath.string());
    if (!contents)
        return;

    std::istringstream stream(*contents);
    std::string line;
    bool inSection = false;
    while (std::getline(stream, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        std::string_view sv(line);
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
        std::filesystem::path dir = std::filesystem::path(defPath).parent_path();
        if (!dir.empty())
            loadJsonIndexFile(dir / "BrickadiaContentIndex.json");
    }

    auto scanAncestorTypesDir = [this](std::filesystem::path dir)
    {
        std::error_code ec;
        for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
        {
            std::filesystem::path candidate = dir / ".types" / "BrickadiaContentIndex.json";
            if (std::filesystem::is_regular_file(candidate, ec) && !ec)
            {
                loadJsonIndexFile(candidate);
                break;
            }
            std::filesystem::path parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = parent;
        }
    };

    if (documentUri.scheme == "file")
        scanAncestorTypesDir(std::filesystem::path(documentUri.fsPath()).parent_path());
    if (!workspaceRoot.path.empty())
        scanAncestorTypesDir(std::filesystem::path(workspaceRoot.fsPath()));

    if (!workspaceRoot.path.empty())
        loadAssetRedirectsIni(std::filesystem::path(workspaceRoot.fsPath()));
    else if (documentUri.scheme == "file")
        loadAssetRedirectsIni(std::filesystem::path(documentUri.fsPath()).parent_path());
}

std::optional<BrickadiaContentIndex::PackageManifest> BrickadiaContentIndex::readPackageManifest(const std::filesystem::path& packagePath)
{
    std::error_code ec;
    const bool isArchive = isBrzExtension(packagePath) && std::filesystem::is_regular_file(packagePath, ec) && !ec;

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

    const std::string key = normalizePathKey(cacheTarget);
    const auto mtime = std::filesystem::last_write_time(cacheTarget, ec);
    if (auto it = manifestCache.find(key); it != manifestCache.end() && !ec && it->second.mtime == mtime)
        return it->second;

    std::optional<std::string> contents;
    if (isArchive)
    {
        auto archive = BrzArchive::open(packagePath);
        if (!archive)
            return std::nullopt;
        contents = archive->readFile("bundle.json");
        if (!contents)
            contents = archive->readFile("Meta/Bundle.json");
    }
    else
    {
        contents = Luau::FileUtils::readFile(cacheTarget.string());
    }

    if (!contents)
        return std::nullopt;

    nlohmann::json doc = nlohmann::json::parse(*contents, nullptr, /* allow_exceptions= */ false);
    if (doc.is_discarded() || !doc.is_object())
        return std::nullopt;

    PackageManifest manifest;
    manifest.mtime = mtime;
    if (doc.contains("modId") && doc["modId"].is_string())
        manifest.id = doc["modId"].get<std::string>();
    else
        manifest.id = isArchive ? packagePath.stem().string() : packagePath.filename().string();

    if (doc.contains("dependencies") && doc["dependencies"].is_array())
    {
        for (const auto& dep : doc["dependencies"])
        {
            if (dep.is_string())
                manifest.dependencies.push_back(dep.get<std::string>());
            else if (dep.is_object() && dep.contains("modId") && dep["modId"].is_string())
            {
                if (!dep.contains("type") || !dep["type"].is_string() || dep["type"].get<std::string>() != "Blocked")
                    manifest.dependencies.push_back(dep["modId"].get<std::string>());
            }
        }
    }

    manifestCache[key] = manifest;
    return manifest;
}

std::optional<std::filesystem::path> BrickadiaContentIndex::findPackageInDirs(
    const std::vector<std::filesystem::path>& searchDirs, const std::string& depId)
{
    if (depId.empty())
        return std::nullopt;

    for (const std::filesystem::path& packagesDir : searchDirs)
    {
        if (packagesDir.empty())
            continue;

        std::error_code ec;
        if (!std::filesystem::is_directory(packagesDir, ec) || ec)
            continue;

        // Direct folder match takes precedence over a packed archive in the same directory.
        std::filesystem::path directDir = packagesDir / depId;
        if (std::filesystem::is_directory(directDir, ec) && !ec)
        {
            auto manifest = readPackageManifest(directDir);
            if (!manifest || manifest->id == depId)
                return directDir;
        }

        // Direct <modId>.brz match.
        std::filesystem::path directBrz = packagesDir / (depId + ".brz");
        if (std::filesystem::is_regular_file(directBrz, ec) && !ec)
        {
            auto manifest = readPackageManifest(directBrz);
            if (manifest && manifest->id == depId)
                return directBrz;
        }

        // Scan loose subdirectories whose manifest declares modId == depId.
        std::optional<std::filesystem::path> archiveMatch;
        for (const auto& entry : std::filesystem::directory_iterator(packagesDir, ec))
        {
            if (ec)
                break;

            std::error_code entryEc;
            if (entry.is_directory(entryEc) && !entryEc)
            {
                if (auto manifest = readPackageManifest(entry.path()); manifest && manifest->id == depId)
                    return entry.path();
            }
            else if (!archiveMatch && entry.is_regular_file(entryEc) && !entryEc && isBrzExtension(entry.path()))
            {
                if (auto manifest = readPackageManifest(entry.path()); manifest && manifest->id == depId)
                    archiveMatch = entry.path();
            }
        }

        if (archiveMatch)
            return archiveMatch;
    }

    return std::nullopt;
}

static std::filesystem::path findEnclosingPackageRoot(
    const std::filesystem::path& startDir, bool fallbackToDefineParent = false, bool requireManifestOnly = false)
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

const BrickadiaContentIndex::PackageDiskCache& BrickadiaContentIndex::ensurePackageScanned(const std::filesystem::path& packagePath)
{
    const std::string pkgKey = normalizePathKey(packagePath);
    std::error_code ec;
    const bool isArchive = isBrzExtension(packagePath) && std::filesystem::is_regular_file(packagePath, ec) && !ec;

    auto& cache = packageDiskCaches[pkgKey];
    if (isArchive)
    {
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

        for (const BrzFileEntry& entry : archive->files())
        {
            if (!isArchiveDefineLuauPath(entry.path))
                continue;
            if (auto content = archive->readEntry(entry))
                cache.fileDefinitions[entry.path] = extractDefinitionsFromSource(*content);
        }
        return cache;
    }

    if (cache.scanned && !cache.isArchive)
        return cache;

    cache.scanned = true;
    cache.isArchive = false;
    cache.fileDefinitions.clear();
    std::filesystem::path defineDir = packagePath / "define";
    if (!std::filesystem::is_directory(defineDir, ec) || ec)
        return cache;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(defineDir, ec))
    {
        if (ec || !entry.is_regular_file(ec))
            continue;
        const auto ext = entry.path().extension();
        if (ext != ".luau" && ext != ".lua")
            continue;

        const std::string fileKey = normalizePathKey(entry.path());
        filePathsByKey[fileKey] = entry.path().string();
        if (auto content = Luau::FileUtils::readFile(entry.path().string()))
            cache.fileDefinitions[fileKey] = extractDefinitionsFromSource(*content);
    }

    return cache;
}

BrickadiaContentIndex::VisibleIdSet BrickadiaContentIndex::collectVisibleIds(const AssetIdTarget& target, const Uri& documentUri)
{
    refreshExternalIndices(documentUri);

    VisibleIdSet result;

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

        if (assetRedirectsIniCache.loaded)
        {
            for (const std::string& cls : matchingClasses)
            {
                if (auto it = assetRedirectsIniCache.assets.find(cls); it != assetRedirectsIniCache.assets.end())
                {
                    for (const std::string& id : it->second)
                    {
                        result.ids.insert(id);
                        if (auto pathIt = assetRedirectsIniCache.assetPaths.find(id); pathIt != assetRedirectsIniCache.assetPaths.end())
                            result.descriptions[id] = pathPrefix + pathIt->second + "`";
                        else if (result.descriptions.find(id) == result.descriptions.end())
                            result.descriptions[id] = fallbackDesc;
                    }
                }
            }
        }
    };

    if (target.category == AssetIdCategory::Asset)
    {
        collectIndexedAssets(target.name, "`" + target.name + "` asset", "`" + target.name + "` asset: `");
    }
    else
    {
        std::unordered_set<std::string> matchingKinds{target.name};
        if (target.includeSubtypes)
        {
            if (auto subIt = kDefinitionKindSubtypes.find(target.name); subIt != kDefinitionKindSubtypes.end())
                matchingKinds.insert(subIt->second.begin(), subIt->second.end());
        }

        if (target.name == "BrickAsset")
            collectIndexedAssets("BrickAsset", "`BrickAsset` redirect", "`BrickAsset`: `");

        // Legacy Blueprint content kinds (e.g. BRDamageType) can also live in DefaultAssetRedirects.ini.
        if (assetRedirectsIniCache.loaded)
        {
            for (const std::string& kind : matchingKinds)
            {
                if (kind == "BrickAsset")
                    continue;
                for (const std::string& cls : {kind, "BR" + kind})
                {
                    if (auto it = assetRedirectsIniCache.assets.find(cls); it != assetRedirectsIniCache.assets.end())
                    {
                        for (const std::string& id : it->second)
                        {
                            result.ids.insert(id);
                            if (auto pathIt = assetRedirectsIniCache.assetPaths.find(id); pathIt != assetRedirectsIniCache.assetPaths.end())
                                result.descriptions[id] = "`" + target.name + "` asset: `" + pathIt->second + "`";
                            else if (result.descriptions.find(id) == result.descriptions.end())
                                result.descriptions[id] = "`" + target.name + "` definition";
                        }
                    }
                }
            }
        }

        std::vector<std::filesystem::path> configuredSearchDirs = collectConfiguredSearchDirs();

        std::filesystem::path currentPackageRoot;
        if (documentUri.scheme == "file")
            currentPackageRoot = findEnclosingPackageRoot(std::filesystem::path(documentUri.fsPath()).parent_path(), true, true);

        std::vector<std::filesystem::path> packagesToInclude;
        std::unordered_set<std::string> visitedPackages;

        if (!currentPackageRoot.empty())
        {
            if (auto manifest = readPackageManifest(currentPackageRoot))
                result.ownPackageId = manifest->id;

            packagesToInclude.push_back(currentPackageRoot);
            visitedPackages.insert(normalizePathKey(currentPackageRoot));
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

                std::string desc = "`" + target.name + "` definition";
                if (!pkgLabel.empty())
                    desc += " in `" + pkgLabel + "`";

                if (isArchive)
                {
                    if (!fileKey.empty())
                        desc += " (`" + fileKey + "`)";
                }
                else if (!pkgRoot.empty())
                {
                    std::error_code ec;
                    auto rel = std::filesystem::path(fileKey).lexically_relative(normalizePathKey(pkgRoot));
                    if (!rel.empty() && !ec)
                        desc += " (`" + rel.generic_string() + "`)";
                }
                result.descriptions[def.id] = std::move(desc);
            }
        };

        std::unordered_set<std::string> consumedInMemoryFiles;

        for (const std::filesystem::path& pkgRoot : packagesToInclude)
        {
            const PackageDiskCache& cache = ensurePackageScanned(pkgRoot);
            const bool isArchive = isBrzExtension(pkgRoot);
            std::string pkgLabel = isArchive ? pkgRoot.stem().string() : pkgRoot.filename().string();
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
            const std::string currentKey = normalizePathKey(documentUri.fsPath());
            if (!consumedInMemoryFiles.count(currentKey))
            {
                if (auto memIt = inMemoryFileDefinitions.find(currentKey); memIt != inMemoryFileDefinitions.end())
                    addDefsFromFile(currentKey, memIt->second, result.ownPackageId, currentPackageRoot, false);
            }
        }
    }

    if (result.ownPackageId.empty() && documentUri.scheme == "file")
    {
        const std::filesystem::path pkgRoot = findEnclosingPackageRoot(std::filesystem::path(documentUri.fsPath()).parent_path(), false, true);
        if (!pkgRoot.empty())
        {
            if (auto manifest = readPackageManifest(pkgRoot))
                result.ownPackageId = manifest->id;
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

std::optional<AssetIdTarget> BrickadiaContentIndex::lookupPropertyTarget(
    const WorkspaceFolder& workspace, const Luau::ModuleName& moduleName, const Luau::Location& location) const
{
    if (auto it = propertyTargets.find(PropertyKey{moduleName, location}); it != propertyTargets.end())
        return it->second;

    if (auto sourceModule = workspace.frontend.getSourceModule(moduleName); sourceModule && sourceModule->root)
    {
        PropertyTypeFinder finder{location};
        sourceModule->root->visit(&finder);
        if (finder.foundType)
            return extractAssetIdTarget(finder.foundType, /* allowArray= */ true);
    }

    return std::nullopt;
}

std::optional<Luau::TypeId> BrickadiaContentIndex::resolveExpectedTableType(const WorkspaceFolder& workspace, const Luau::AstExprTable* table,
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
        auto parentExpected = resolveExpectedTableType(workspace, parentTable, ancestry, tableIndex - 1, module, fallbackModule);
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
    const Luau::ModulePtr& fallbackModule, const Uri& documentUri) const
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
    const bool isDefine = documentUri.scheme == "file" && isDefineLuauPath(std::filesystem::path(documentUri.fsPath()));

    auto makeContentSite = [&](const std::string& kind, const std::string& method, size_t argIndex) -> std::optional<AssetIdSite>
    {
        if (method == "Get" && argIndex == 0 && !isDefine)
        {
            if (kind == "Sound")
                return AssetIdSite{AssetIdTarget{AssetIdCategory::Asset, "SoundBase", "AssetId<SoundBase>", false}, false, std::nullopt};

            auto defIt = contentKindToDefType.find(kind);
            const bool hasSubtypes = kDefinitionKindSubtypes.find(kind) != kDefinitionKindSubtypes.end();
            if (defIt == contentKindToDefType.end() && !hasSubtypes)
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
            return AssetIdSite{std::move(target), /* isDefinitionSite= */ false, std::nullopt};
        }

        auto defIt = contentKindToDefType.find(kind);
        const std::string& defTypeName = defIt != contentKindToDefType.end() ? defIt->second : kind;
        const AssetIdTarget target{AssetIdCategory::Definition, kind, "AssetId<" + defTypeName + ">", false};
        if (method == "Define" && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ true, std::nullopt};
        if ((method == "Get" || method == "Remove") && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ false, std::nullopt};
        if ((method == "Copy" || method == "Derive") && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ false, std::nullopt};
        if ((method == "Copy" || method == "Derive") && argIndex == 1)
            return AssetIdSite{target, /* isDefinitionSite= */ true, std::nullopt};
        if (method == "Redirect" && argIndex == 0)
            return AssetIdSite{target, /* isDefinitionSite= */ true, std::nullopt};
        if (method == "Redirect" && argIndex == 1)
            return AssetIdSite{target, /* isDefinitionSite= */ false, std::nullopt};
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
                return AssetIdSite{it->second, false, std::nullopt};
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

                auto props = lookupProp(followedObj, indexName->index.value);
                if (props.size() == 1)
                {
                    auto defMod = Luau::getDefinitionModuleName(props[0].baseTableTy);
                    auto loc = props[0].property.typeLocation ? props[0].property.typeLocation : props[0].property.location;
                    if (defMod && loc)
                    {
                        if (auto it = propertyFunctionParamTargets.find(PropertyParamKey{*defMod, *loc, *argIndex});
                            it != propertyFunctionParamTargets.end())
                            return AssetIdSite{it->second, false, std::nullopt};
                    }
                }
            }
        }

        return std::nullopt;
    }

    auto resolveTablePropTarget = [&](const Luau::AstExprTable* table, size_t tableIdx, const std::string& fieldName,
                                      bool expectArray) -> std::optional<AssetIdSite>
    {
        auto expected = resolveExpectedTableType(workspace, table, ancestry, tableIdx, module, fallbackModule);
        if (!expected)
            return std::nullopt;

        auto tryTable = [&](Luau::TypeId tableTy) -> std::optional<AssetIdTarget>
        {
            auto props = lookupProp(Luau::follow(tableTy), fieldName);
            if (props.size() != 1)
                return std::nullopt;

            auto defMod = Luau::getDefinitionModuleName(props[0].baseTableTy);
            auto loc = props[0].property.typeLocation ? props[0].property.typeLocation : props[0].property.location;
            if (!defMod || !loc)
                return std::nullopt;

            auto target = lookupPropertyTarget(workspace, *defMod, *loc);
            if (!target || target->isArray != expectArray)
                return std::nullopt;
            return target;
        };

        if (auto matched = matchDiscriminatedTable(*expected, table))
        {
            if (auto target = tryTable(*matched))
                return AssetIdSite{*target, false, fieldName};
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
            return AssetIdSite{*uniqueTarget, false, fieldName};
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
                    const std::string fieldName(indexName->index.value);
                    auto props = lookupProp(Luau::follow(*objTy), fieldName);
                    if (props.size() == 1)
                    {
                        auto defMod = Luau::getDefinitionModuleName(props[0].baseTableTy);
                        auto loc = props[0].property.typeLocation ? props[0].property.typeLocation : props[0].property.location;
                        if (defMod && loc)
                        {
                            if (auto target = lookupPropertyTarget(workspace, *defMod, *loc); target && !target->isArray)
                                return AssetIdSite{*target, false, fieldName};
                        }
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
                    return AssetIdSite{*target, false, std::nullopt};
            }
        }
        return std::nullopt;
    }

    if (auto assertion = parent->as<Luau::AstExprTypeAssertion>(); assertion && assertion->expr == targetNode)
    {
        if (auto target = extractAssetIdTarget(assertion->annotation, /* allowArray= */ false))
            return AssetIdSite{*target, false, std::nullopt};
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
            auto site = index.resolveAssetIdSite(workspace, ancestry, str, sourceModule, module, nullptr, uri);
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

            const bool isError = idNs.empty() || (!visible.ownPackageId.empty() && idNs == visible.ownPackageId) ||
                                 (idNs == "base" && visible.hasKnownBase);

            std::string message = "Unknown " + site->target.name + " '" + id + "'";
            if (auto suggestion = findClosestMatch(id, visible.ids))
                message += "; did you mean '" + *suggestion + "'?";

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
        content += "Unknown `" + site->target.name + "` `'" + id + "'`";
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

    std::vector<lsp::Location> results;
    results.reserve(locIt->second.size());
    for (const DefinitionLocation& defLoc : locIt->second)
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

std::string mapSchemaFieldToLuauType(const std::string& type, const std::string& refType,
    const std::unordered_map<std::string, std::string>& structTypeNames, const std::unordered_set<std::string>& reservedTypeNames)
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
        if (!refType.empty() && isValidLuauFieldIdentifier(refType) && isKnownBaseType(refType))
            return refType + "?";
        const std::string fallback = type == "classRef" ? "Asset" : "Object";
        return isKnownBaseType(fallback) ? (fallback + "?") : "any";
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

    static const std::unordered_set<std::string_view> kNilableRefTypes = {
        "AmbienceType", "Asset", "Audio", "Brick", "BrickAsset", "BrickId", "BrickType", "Character",
        "Component", "ComponentType", "DamageType", "Drop", "Entity", "EntityId", "EntityType",
        "Explosion", "ExplosionType", "Font", "GameRule", "GameRuleType", "Grid", "Item", "ItemType",
        "Music", "Object", "OneShotAudio", "Particle", "PhysicsEntity", "Pickup", "PickupType",
        "Player", "PortRef", "Projectile", "ProjectileType", "SkyEnvironment", "Sound",
        "SpaceTexture", "Subscription", "Team", "WaterEnvironment", "Weapon", "WeaponResource",
        "WeaponType", "WheelEngineAudio",
    };

    if (kNilableRefTypes.count(ref) > 0)
    {
        if (isKnownBaseType(ref))
            return ref + "?";
        return "any";
    }

    if (isValidLuauFieldIdentifier(ref) && isKnownBaseType(ref))
        return ref;

    return "any";
}

} // namespace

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
    for (size_t i = 0; i < packages.size(); ++i)
    {
        const std::filesystem::path pkgPath = packages[i];
        if (auto manifest = readPackageManifest(pkgPath))
        {
            std::vector<std::filesystem::path> searchDirs;
            std::unordered_set<std::string> seenDirs;
            const std::filesystem::path parentDir = pkgPath.parent_path();
            if (!parentDir.empty() && seenDirs.insert(normalizePathKey(parentDir)).second)
                searchDirs.push_back(parentDir);
            for (const std::filesystem::path& dir : configuredSearchDirs)
            {
                if (seenDirs.insert(normalizePathKey(dir)).second)
                    searchDirs.push_back(dir);
            }

            for (const std::string& dep : manifest->dependencies)
            {
                if (auto depPath = findPackageInDirs(searchDirs, dep))
                {
                    if (seenPackages.insert(normalizePathKey(*depPath)).second)
                        packages.push_back(*depPath);
                }
            }
        }
    }
}

std::string BrickadiaContentIndex::buildRuntimeOverlayDefinitions(const std::unordered_set<std::string>& reservedTypeNames)
{
    refreshExternalIndices(workspaceRoot);

    std::array<std::unordered_map<std::string, ExtractedDefinition>, kOverlayKindCount> defsByKind;

    auto ingestOne = [&](const ExtractedDefinition& def)
    {
        if (auto kind = classifyOverlayKind(def.kind))
            defsByKind[static_cast<size_t>(*kind)][def.id] = def;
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

    const std::vector<std::filesystem::path> configuredSearchDirs = collectConfiguredSearchDirs();

    std::vector<std::filesystem::path> packagesToScan;
    std::unordered_set<std::string> seenPackages;
    auto queuePackage = [&](const std::filesystem::path& pkgPath)
    {
        if (seenPackages.insert(normalizePathKey(pkgPath)).second)
            packagesToScan.push_back(pkgPath);
    };

    auto scanPackagesInDir = [&](const std::filesystem::path& dirPath)
    {
        std::error_code dirEc;
        if (!std::filesystem::is_directory(dirPath, dirEc) || dirEc)
            return;
        std::vector<std::pair<std::string, std::filesystem::path>> found;
        for (const auto& entry : std::filesystem::directory_iterator(dirPath, dirEc))
        {
            if (dirEc)
                break;
            std::error_code entryEc;
            if (!entry.is_directory(entryEc) || entryEc)
                continue;
            if (isPackageRootDir(entry.path()))
                found.emplace_back(normalizePathKey(entry.path()), entry.path());
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [_, path] : found)
            queuePackage(path);
    };

    if (workspaceRoot.scheme == "file")
    {
        std::filesystem::path rootPath(workspaceRoot.fsPath());
        if (isPackageRootDir(rootPath))
        {
            queuePackage(rootPath);
        }
        else
        {
            scanPackagesInDir(rootPath);
            scanPackagesInDir(rootPath / "Packages");
        }
    }

    std::vector<std::string> openKeys;
    openKeys.reserve(inMemoryFileDefinitions.size());
    for (const auto& [fileKey, _] : inMemoryFileDefinitions)
        openKeys.push_back(fileKey);
    std::sort(openKeys.begin(), openKeys.end());

    std::unordered_set<std::string> visitedOpenDirs;
    for (const std::string& fileKey : openKeys)
    {
        auto pathIt = filePathsByKey.find(fileKey);
        if (pathIt == filePathsByKey.end())
            continue;

        std::filesystem::path dir = std::filesystem::path(pathIt->second).parent_path();
        while (!dir.empty())
        {
            if (!visitedOpenDirs.insert(normalizePathKey(dir)).second)
                break;
            if (isPackageRootDir(dir))
            {
                queuePackage(dir);
                break;
            }
            auto parent = dir.parent_path();
            if (parent == dir)
                break;
            dir = std::move(parent);
        }
    }

    expandPackageDependencies(packagesToScan, seenPackages, configuredSearchDirs);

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

    std::array<KindHierarchy, kOverlayKindCount> hierarchies;
    for (size_t i = 0; i < kOverlayKindCount; ++i)
        hierarchies[i].build(defsByKind[i]);

    auto kindRequiresFields = [](OverlayKind k) -> bool
    {
        return k != OverlayKind::Struct && k != OverlayKind::Component && k != OverlayKind::GameRule;
    };

    bool hasAnyOverlayContent = false;
    for (size_t i = 0; i < kOverlayKindCount && !hasAnyOverlayContent; ++i)
    {
        const OverlayKind k = static_cast<OverlayKind>(i);
        if (!kindRequiresFields(k))
        {
            hasAnyOverlayContent = !hierarchies[i].sortedIds.empty();
            continue;
        }

        for (const std::string& id : hierarchies[i].sortedIds)
        {
            if (!hierarchies[i].accumulatedFieldsById.at(id).empty())
            {
                hasAnyOverlayContent = true;
                break;
            }
        }
    }

    if (!hasAnyOverlayContent)
        return {};

    struct RegistrySpec
    {
        const char* subName;
        const char* fallbackType;
        std::optional<OverlayKind> primaryKind;
        std::optional<OverlayKind> extraKind;
    };

    static constexpr std::array<RegistrySpec, 21> kRegistries = {{
        {"Ambience", "AmbienceType", OverlayKind::Ambience, std::nullopt},
        {"Audio", "Audio", std::nullopt, std::nullopt},
        {"BrickAsset", "BrickAsset", std::nullopt, std::nullopt},
        {"Component", "ComponentType", OverlayKind::Component, std::nullopt},
        {"DamageType", "DamageType", OverlayKind::DamageType, std::nullopt},
        {"Entity", "EntityType", std::nullopt, std::nullopt},
        {"Explosion", "ExplosionType", OverlayKind::Explosion, std::nullopt},
        {"Font", "Font", std::nullopt, std::nullopt},
        {"GameRule", "GameRuleType", OverlayKind::GameRule, std::nullopt},
        {"Item", "ItemType", OverlayKind::Item, OverlayKind::Weapon},
        {"Music", "Music", std::nullopt, std::nullopt},
        {"OneShotAudio", "OneShotAudio", std::nullopt, std::nullopt},
        {"Particle", "Particle", std::nullopt, std::nullopt},
        {"Pickup", "PickupType", OverlayKind::Pickup, std::nullopt},
        {"Prefab", "Prefab", std::nullopt, std::nullopt},
        {"Projectile", "ProjectileType", OverlayKind::Projectile, std::nullopt},
        {"Sound", "Sound", std::nullopt, std::nullopt},
        {"SpaceTexture", "SpaceTexture", std::nullopt, std::nullopt},
        {"Weapon", "WeaponType", OverlayKind::Weapon, std::nullopt},
        {"WeaponResource", "WeaponResource", OverlayKind::WeaponResource, std::nullopt},
        {"WheelEngineAudio", "WheelEngineAudio", std::nullopt, std::nullopt},
    }};

    std::string out;
    out.reserve(4096);
    out += "-- Auto-generated runtime definitions for active script content with custom fields.\n\n";

    std::unordered_set<std::string> usedTypeNames = reservedTypeNames;
    for (const char* primitive : {"any", "unknown", "never", "nil", "boolean", "number", "integer", "string", "thread", "buffer", "userdata", "table", "function", "vector"})
        usedTypeNames.insert(primitive);
    for (const RegistrySpec& reg : kRegistries)
        usedTypeNames.insert(std::string(reg.subName) + "Registry");

    std::unordered_map<std::string, int> leafCounts;
    for (size_t i = 0; i < kOverlayKindCount; ++i)
    {
        const bool requireFields = kindRequiresFields(static_cast<OverlayKind>(i));
        for (const std::string& id : hierarchies[i].sortedIds)
        {
            if (requireFields && hierarchies[i].accumulatedFieldsById.at(id).empty())
                continue;
            std::string_view pkg, dir, leaf;
            splitContentId(id, pkg, dir, leaf);
            ++leafCounts[toPascalCase(leaf)];
        }
    }

    const auto& structDefsById = defsByKind[static_cast<size_t>(OverlayKind::Struct)];
    const auto& structHierarchy = hierarchies[static_cast<size_t>(OverlayKind::Struct)];
    std::unordered_map<std::string, std::string> structTypeNames;

    for (const std::string& id : structHierarchy.sortedIds)
        structTypeNames[id] = allocateRuntimeTypeName(id, /*needsKindType=*/false, leafCounts, usedTypeNames);

    if (!structHierarchy.sortedIds.empty())
    {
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

    struct NarrowedHookSpec
    {
        const char* name;
        const char* eventBase;
        const char* filterType;
        bool isOperation;
        bool isGeneric;
        const char* doc;
    };

    auto appendNarrowedHook = [&](const NarrowedHookSpec& hook, const std::string& typeName)
    {
        if (hook.doc)
        {
            out += "\t--- ";
            out += hook.doc;
            out += "\n";
        }
        out += "\tread ";
        out += hook.name;
        out += ": ";
        if (hook.isOperation)
        {
            out += hook.filterType ? "FilteredOperation<" : "Operation<";
            out += hook.eventBase;
            out += "Guard";
            if (hook.isGeneric)
                out += "<" + typeName + ">";
            out += ", ";
            out += hook.eventBase;
            out += "Intercept";
            if (hook.isGeneric)
                out += "<" + typeName + ">";
            out += ", ";
            out += hook.eventBase;
            out += "Event";
            if (hook.isGeneric)
                out += "<" + typeName + ">";
        }
        else
        {
            out += hook.filterType ? "FilteredNotification<" : "Notification<";
            out += hook.eventBase;
            out += "Event";
            if (hook.isGeneric)
                out += "<" + typeName + ">";
        }
        if (hook.filterType)
        {
            out += ", ";
            out += hook.filterType;
        }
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

    std::array<std::vector<std::pair<std::string, std::string>>, kOverlayKindCount> overloadsByKind;

    const std::vector<NarrowedHookSpec> componentHooks = {
        {"Attached", "ComponentAttached", nullptr, false, true, "Raised after a script component attaches to a brick (also replayed for existing components on script load/reload)."},
        {"Changed", "ComponentChanged", "ComponentChangedFilter", false, true, "Raised after a field on a script component changes."},
        {"Damage", "ComponentDamage", "ComponentDamageFilter", false, true, "Raised when a brick carrying a damage-enabled script component takes damage."},
        {"Detached", "ComponentDetached", nullptr, false, false, "Raised after a script component detaches from a brick."},
        {"Execute", "ComponentExecute", nullptr, true, true, "Raised synchronously during wire execution before a script component's outputs propagate."},
        {"Interact", "ComponentInteract", nullptr, false, true, "Raised when a character begins interacting with a brick carrying an interactable script component."},
        {"InteractRelease", "ComponentInteractRelease", nullptr, false, true, "Raised when a character releases interaction on a brick carrying an interactable script component."},
        {"Touch", "ComponentTouch", nullptr, false, true, "Raised when a character begins touching a brick carrying a touch-enabled script component."},
        {"TouchEnd", "ComponentTouchEnd", nullptr, false, true, "Raised when a character stops touching a brick carrying a touch-enabled script component."},
    };

    {
        const size_t idx = static_cast<size_t>(OverlayKind::Component);
        const auto& compDefs = defsByKind[idx];
        const auto& compHierarchy = hierarchies[idx];
        auto& compOverloads = overloadsByKind[idx];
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
                for (const NarrowedHookSpec& hook : componentHooks)
                    appendNarrowedHook(hook, typeName);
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

    auto emitClassFieldTypes = [&](OverlayKind kind, std::string_view baseInstance, std::string_view baseClassType,
                                   std::string_view phantomField, const std::vector<NarrowedHookSpec>& hooks, bool readOnlyFields)
    {
        const size_t idx = static_cast<size_t>(kind);
        const auto& defs = defsByKind[idx];
        const auto& hierarchy = hierarchies[idx];
        auto& outOverloads = overloadsByKind[idx];
        const bool requireFields = kindRequiresFields(kind);
        const bool hasKindType = !phantomField.empty();
        std::unordered_map<std::string, std::string> typeNames;

        for (const std::string& id : hierarchy.sortedIds)
        {
            if (requireFields && hierarchy.accumulatedFieldsById.at(id).empty())
                continue;

            const ExtractedDefinition& def = defs.at(id);
            const std::string typeName = allocateRuntimeTypeName(id, hasKindType, leafCounts, usedTypeNames);

            emitInstanceExternType(hierarchy, id, typeName, baseInstance, typeNames, readOnlyFields);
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
                    out += "declare extern type " + kindName + " extends " + std::string(baseClassType) + " with\n";
                    out += "\tread " + std::string(phantomField) + ": " + typeName + "\n";
                    for (const NarrowedHookSpec& hook : hooks)
                        appendNarrowedHook(hook, typeName);
                    out += "end\n\n";
                    outOverloads.emplace_back(id, kindName);
                }
            }
        }
    };

    const std::vector<NarrowedHookSpec> ruleHooks = {
        {"Added", "GameRuleAdded", nullptr, false, true, "A game rule was added to the game mode, a team, or a character."},
        {"Removed", "GameRuleRemoved", nullptr, false, true, "A game rule was removed from the game mode, a team, or a character."},
    };
    const std::vector<NarrowedHookSpec> pickupHooks = {
        {"Taken", "PickupTaken", nullptr, false, true, "A character took a pickup, whether through native item/ammo pickup logic or pickup:Take(character)."},
        {"Touch", "PickupTouch", nullptr, true, true, "A character touched an enabled pickup. Cancelling skips the pickup's native attempt and Observe handlers."},
    };
    const std::vector<NarrowedHookSpec> itemHooks = {
        {"Wielded", "ItemWielded", nullptr, false, true, "A character wielded an item."},
        {"Unwielded", "ItemUnwielded", nullptr, false, true, "A character put away an item."},
    };
    const std::vector<NarrowedHookSpec> weaponHooks = {
        {"Wielded", "ItemWielded", nullptr, false, true, "A character wielded an item."},
        {"Unwielded", "ItemUnwielded", nullptr, false, true, "A character put away an item."},
        {"Triggered", "WeaponTriggered", "WeaponTriggeredFilter", false, true, "A weapon entered a state containing a TriggerEvent behavior."},
        {"Fired", "WeaponFired", nullptr, false, true, "A weapon fired a shot or started a melee swing on the server."},
        {"Hit", "WeaponHit", "WeaponHitFilter", true, true, "A weapon hit is about to apply damage on the server."},
    };
    const std::vector<NarrowedHookSpec> projectileHooks = {
        {"Spawned", "ProjectileSpawned", "ProjectileSpawnedFilter", false, true, "A projectile spawned on the server."},
        {"Stopped", "ProjectileStopped", "ProjectileStoppedFilter", false, true, "A projectile stopped (impacted or exploded on direct hit) on the server."},
        {"Bounced", "ProjectileBounced", "ProjectileBouncedFilter", false, true, "A projectile bounced off a surface on the server."},
        {"TimedOut", "ProjectileTimedOut", "ProjectileTimedOutFilter", false, true, "A projectile expired at the end of its lifetime on the server."},
        {"Hit", "ProjectileHit", "ProjectileHitFilter", true, true, "A server-simulated projectile is about to apply direct hit damage."},
    };

    emitClassFieldTypes(OverlayKind::GameRule, "GameRule", "GameRuleType", "__rule", ruleHooks, false);
    emitClassFieldTypes(OverlayKind::Pickup, "Pickup", "PickupType", "__pickup", pickupHooks, false);
    emitClassFieldTypes(OverlayKind::Item, "Item", "ItemType", "__item", itemHooks, false);
    emitClassFieldTypes(OverlayKind::Weapon, "Weapon", "WeaponType", "__item", weaponHooks, false);
    emitClassFieldTypes(OverlayKind::Projectile, "Projectile", "ProjectileType", "__projectile", projectileHooks, false);
    emitClassFieldTypes(OverlayKind::Explosion, "Explosion", "ExplosionType", "__explosion", {}, false);
    emitClassFieldTypes(OverlayKind::WeaponResource, "WeaponResource", "", "", {}, true);
    emitClassFieldTypes(OverlayKind::DamageType, "DamageType", "", "", {}, true);
    emitClassFieldTypes(OverlayKind::Ambience, "AmbienceType", "", "", {}, true);

    std::vector<const RegistrySpec*> activeRegistries;
    activeRegistries.reserve(kRegistries.size());
    for (const RegistrySpec& reg : kRegistries)
    {
        if (reservedTypeNames.empty() || reservedTypeNames.count(reg.fallbackType) > 0)
            activeRegistries.push_back(&reg);
    }

    for (const RegistrySpec* reg : activeRegistries)
    {
        out += "declare extern type " + std::string(reg->subName) + "Registry with\n";
        out += "\tread Get: ";
        if (reg->primaryKind)
        {
            for (const auto& [id, kindName] : overloadsByKind[static_cast<size_t>(*reg->primaryKind)])
                out += "((id: \"" + escapeLuauStringLiteral(id) + "\") -> " + kindName + "?)\n\t\t& ";
        }
        if (reg->extraKind)
        {
            for (const auto& [id, kindName] : overloadsByKind[static_cast<size_t>(*reg->extraKind)])
                out += "((id: \"" + escapeLuauStringLiteral(id) + "\") -> " + kindName + "?)\n\t\t& ";
        }
        out += "((id: string) -> " + std::string(reg->fallbackType) + "?)\n";
        out += "\tread All: () -> {" + std::string(reg->fallbackType) + "}\n";
        out += "end\n\n";
    }

    out += "declare Content: {\n";
    for (const RegistrySpec* reg : activeRegistries)
        out += "\tread " + std::string(reg->subName) + ": " + std::string(reg->subName) + "Registry,\n";
    out += "}\n";

    return out;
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
