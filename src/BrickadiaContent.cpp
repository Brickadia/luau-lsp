#include "LSP/BrickadiaContent.hpp"
#include "BrickadiaContentInternal.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <initializer_list>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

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
    auto it = std::search(text.begin(), text.end(), needle.begin(), needle.end(),
        [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

bool endsWithCI(std::string_view text, std::string_view suffix)
{
    if (suffix.size() > text.size())
        return false;
    return startsWithCI(text.substr(text.size() - suffix.size()), suffix);
}

std::string pathToUtf8(const std::filesystem::path& path)
{
#ifdef _WIN32
    return Luau::FileUtils::toUtf8(path.wstring());
#else
    return path.string();
#endif
}

std::filesystem::path pathFromUtf8(std::string_view utf8)
{
#ifdef _WIN32
    return std::filesystem::path(Luau::FileUtils::fromUtf8(std::string(utf8)));
#else
    return std::filesystem::path(utf8);
#endif
}

bool isValidPackageId(std::string_view id)
{
    if (id.empty() || id.size() > 64)
        return false;
    for (unsigned char c : id)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok)
            return false;
    }
    return true;
}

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

bool isUncOrDevicePath(const std::filesystem::path& path)
{
    // Inspect native encoding directly so non-CP1252 Unicode characters never throw on Windows.
    const auto& native = path.native();
    using CharT = std::filesystem::path::value_type;
    if (native.find(static_cast<CharT>('\0')) != std::filesystem::path::string_type::npos)
        return true;
    auto isSep = [](CharT c) { return c == static_cast<CharT>('\\') || c == static_cast<CharT>('/'); };
    return native.size() >= 2 && isSep(native[0]) && isSep(native[1]);
}

static bool isLinkOrJunction(const std::filesystem::path& path, const std::filesystem::file_status& st)
{
    if (st.type() == std::filesystem::file_type::symlink)
        return true;
#ifdef _WIN32
    if (st.type() == std::filesystem::file_type::junction)
        return true;
    // Only reject actual symlink/mount-point reparse tags so OneDrive/WOF cloud placeholders still work.
    std::wstring query = path.wstring();
    while (query.size() > 1 && (query.back() == L'\\' || query.back() == L'/'))
    {
        if (query.size() == 3 && ((query[0] >= L'A' && query[0] <= L'Z') || (query[0] >= L'a' && query[0] <= L'z')) && query[1] == L':')
            break;
        query.pop_back();
    }
    const DWORD attrs = GetFileAttributesW(query.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return true;
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        WIN32_FIND_DATAW findData{};
        HANDLE h = FindFirstFileW(query.c_str(), &findData);
        if (h == INVALID_HANDLE_VALUE)
            return true;
        FindClose(h);
        if (findData.dwReserved0 == IO_REPARSE_TAG_SYMLINK || findData.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)
            return true;
    }
#endif
    return false;
}

bool isRegularNonSymlinkFile(const std::filesystem::path& path)
{
    if (path.empty() || isUncOrDevicePath(path))
        return false;
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(path, ec);
    if (ec || st.type() != std::filesystem::file_type::regular)
        return false;
    return !isLinkOrJunction(path, st);
}

bool isNonSymlinkDirectory(const std::filesystem::path& path)
{
    if (path.empty() || isUncOrDevicePath(path))
        return false;
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(path, ec);
    if (ec || st.type() != std::filesystem::file_type::directory)
        return false;
    return !isLinkOrJunction(path, st);
}

bool isSafeLocalPathChain(const std::filesystem::path& path, const std::filesystem::path& trustedPrefix)
{
    if (path.empty() || isUncOrDevicePath(path))
        return false;

    const std::filesystem::path normalized = path.lexically_normal();
    if (isUncOrDevicePath(normalized))
        return false;

    const std::string prefixKey = trustedPrefix.empty() ? std::string{} : BrickadiaContentIndex::normalizePathKey(trustedPrefix);

    std::filesystem::path cur;
    for (const auto& part : normalized)
    {
        cur /= part;
        if (part.empty() || part == "." || part == "/" || part == "\\")
            continue;
        const std::string curKey = BrickadiaContentIndex::normalizePathKey(cur);
        if (!prefixKey.empty() && (curKey == prefixKey || isPathUnderDirectory(prefixKey, curKey)))
            continue;
        if (cur == cur.root_path())
            continue;

        std::error_code ec;
        const auto st = std::filesystem::symlink_status(cur, ec);
        if (ec)
        {
            if (st.type() == std::filesystem::file_type::not_found)
                break;
            return false;
        }
        if (st.type() == std::filesystem::file_type::not_found)
            break;
        if (isLinkOrJunction(cur, st))
            return false;
    }

    return true;
}

std::optional<std::string> readFileBounded(const std::filesystem::path& path, size_t maxBytes)
{
    if (!isRegularNonSymlinkFile(path))
        return std::nullopt;

    std::error_code ec;
    const uintmax_t fileSize = std::filesystem::file_size(path, ec);
    if (ec || fileSize > maxBytes)
        return std::nullopt;

    std::ifstream file(path, std::ios::binary);
    if (!file)
        return std::nullopt;

    std::string out;
    out.reserve(static_cast<size_t>(fileSize));
    char buf[16384];
    while (file)
    {
        file.read(buf, sizeof(buf));
        const std::streamsize count = file.gcount();
        if (count > 0)
        {
            if (static_cast<size_t>(count) > maxBytes - out.size())
                return std::nullopt;
            out.append(buf, static_cast<size_t>(count));
        }
    }
    if (!file.eof() && file.fail())
        return std::nullopt;
    return out;
}

bool isBrzExtension(const std::filesystem::path& path)
{
    return endsWithCI(pathToUtf8(path.extension()), ".brz");
}

std::optional<std::filesystem::path> findLooseManifestPath(const std::filesystem::path& packageDir)
{
    if (isUncOrDevicePath(packageDir))
        return std::nullopt;
    const std::filesystem::path rootManifest = packageDir / "bundle.json";
    if (isRegularNonSymlinkFile(rootManifest))
        return rootManifest;
    const std::filesystem::path metaDir = packageDir / "Meta";
    const std::filesystem::path legacyManifest = metaDir / "Bundle.json";
    if (isNonSymlinkDirectory(metaDir) && isRegularNonSymlinkFile(legacyManifest))
        return legacyManifest;
    return std::nullopt;
}

bool isPackageRootDir(const std::filesystem::path& dir)
{
    if (findLooseManifestPath(dir))
        return true;
    return isNonSymlinkDirectory(dir / "define");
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
    const std::string ext = toLowerCopy(pathToUtf8(path.extension()));
    if (ext != ".luau" && ext != ".lua")
        return false;

    for (const auto& segment : path.parent_path())
    {
        if (toLowerCopy(pathToUtf8(segment)) == "define")
            return true;
    }
    return false;
}

bool isPathUnderDirectory(const std::string& normalizedFile, const std::string& normalizedDir)
{
    if (normalizedDir.empty() || normalizedFile.size() <= normalizedDir.size())
        return false;
    if (normalizedFile.compare(0, normalizedDir.size(), normalizedDir) != 0)
        return false;
    return normalizedDir.back() == '/' || normalizedFile[normalizedDir.size()] == '/';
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

std::filesystem::path findEnclosingPackageRoot(const std::filesystem::path& startDir, bool fallbackToDefineParent,
    bool requireManifestOnly, const std::filesystem::path& stopAtDir)
{
    constexpr int kMaxAncestorDepth = 16;
    const std::string stopKey = stopAtDir.empty() ? std::string{} : BrickadiaContentIndex::normalizePathKey(stopAtDir);
    const std::string startKey = startDir.empty() ? std::string{} : BrickadiaContentIndex::normalizePathKey(startDir);
    const bool enforceStop = !stopKey.empty() && (startKey == stopKey || isPathUnderDirectory(startKey, stopKey));

    auto hitStop = [&](const std::filesystem::path& dir)
    {
        return enforceStop && BrickadiaContentIndex::normalizePathKey(dir) == stopKey;
    };

    std::filesystem::path dir = startDir;
    for (int depth = 0; depth < kMaxAncestorDepth && !dir.empty(); ++depth)
    {
        const bool matched = requireManifestOnly ? findLooseManifestPath(dir).has_value() : isPackageRootDir(dir);
        if (matched)
            return dir;
        if (hitStop(dir))
            break;

        std::filesystem::path parent = dir.parent_path();
        if (parent == dir)
            break;
        dir = std::move(parent);
    }

    if (fallbackToDefineParent)
    {
        dir = startDir;
        for (int depth = 0; depth < kMaxAncestorDepth && !dir.empty(); ++depth)
        {
            if (toLowerCopy(pathToUtf8(dir.filename())) == "define")
            {
                std::filesystem::path parent = dir.parent_path();
                if (!enforceStop || BrickadiaContentIndex::normalizePathKey(parent) == stopKey ||
                    isPathUnderDirectory(BrickadiaContentIndex::normalizePathKey(parent), stopKey))
                    return parent;
                break;
            }
            if (hitStop(dir))
                break;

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
    std::string normalized = pathToUtf8(path.lexically_normal());
#ifdef _WIN32
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    normalized = toLowerCopy(normalized);
#endif
    while (normalized.size() > 1 && normalized.back() == '/')
    {
#ifdef _WIN32
        if (normalized.size() == 3 && std::isalpha(static_cast<unsigned char>(normalized[0])) && normalized[1] == ':')
            break;
#endif
        normalized.pop_back();
    }
    return normalized;
}

void BrickadiaContentIndex::setWorkspaceRoot(const Uri& rootUri)
{
    workspaceRoot = rootUri;
}

void BrickadiaContentIndex::setWorkspaceTrusted(bool trusted)
{
    workspaceTrusted = trusted;
}

void BrickadiaContentIndex::addDefinitionsFilePath(const std::string& resolvedPath)
{
    if (resolvedPath.empty())
        return;

    std::filesystem::path p = pathFromUtf8(resolvedPath);
    if (p.is_relative() && !workspaceRoot.path.empty())
        p = pathFromUtf8(workspaceRoot.fsPath()) / p;

    const std::string key = normalizePathKey(p);
    for (const auto& existing : configuredDefinitionsPaths)
    {
        if (normalizePathKey(pathFromUtf8(existing)) == key)
            return;
    }

    configuredDefinitionsPaths.push_back(pathToUtf8(p));
}

bool BrickadiaContentIndex::hasDefinitions() const
{
    return !defTypeToContentKind.empty() || !runtimeContentRegistries.empty() || !propertyTargets.empty() ||
           !globalFunctionParamTargets.empty() || !typeAliasTargets.empty();
}

static Luau::AstType* unwrapOptionalAstType(Luau::AstType* astType)
{
    while (astType)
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
                if (!option || option->is<Luau::AstTypeOptional>())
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

    return astType;
}

std::optional<AssetIdTarget> BrickadiaContentIndex::extractAssetIdTarget(Luau::AstType* astType, bool allowArray) const
{
    astType = unwrapOptionalAstType(astType);
    if (!astType)
        return std::nullopt;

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
        // Truncate at bare CR so crafted CR-only lines cannot inject declarations into emitted comments.
        if (const size_t cr = line.find('\r'); cr != std::string_view::npos)
            line = line.substr(0, cr);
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
    if (!isValidLuauFieldIdentifier(propName))
        return std::nullopt;

    auto ref = propType ? propType->as<Luau::AstTypeReference>() : nullptr;
    if (!ref || ref->prefix)
        return std::nullopt;

    auto paramName = [&](size_t idx) -> std::string
    {
        if (idx >= ref->parameters.size || !ref->parameters.data[idx].type)
            return {};
        if (auto pRef = ref->parameters.data[idx].type->as<Luau::AstTypeReference>(); pRef && !pRef->prefix)
        {
            const std::string_view name(pRef->name.value);
            if (isValidLuauFieldIdentifier(name))
                return std::string(name);
        }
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
            Luau::AstType* retTy = unwrapOptionalAstType(unwrapSingleReturn(subProp.type));
            if (auto ref = retTy ? retTy->as<Luau::AstTypeReference>() : nullptr; ref && !ref->prefix)
                return std::string(ref->name.value);
        }
    }

    return {};
}

void BrickadiaContentIndex::indexDefinitionsFile(
    const Luau::ModuleName& moduleName, const Luau::SourceModule& sourceModule, std::string_view source)
{
    if (!sourceModule.root)
        return;

    const std::vector<std::string_view> sourceLines = source.empty() ? std::vector<std::string_view>{} : splitLinesView(source);

    // First top-level sweep: Content registries, ComponentType hooks, and extern type metadata.
    for (Luau::AstStat* stat : sourceModule.root->body)
    {
        if (auto global = stat->as<Luau::AstStatDeclareGlobal>())
        {
            const std::string_view globalName(global->name.value);
            if (globalName == "Content")
            {
                if (auto table = global->type ? global->type->as<Luau::AstTypeTable>() : nullptr)
                {
                    for (const Luau::AstTableProp& prop : table->props)
                    {
                        const std::string_view kindName(prop.name.value);
                        if (auto ref = prop.type ? prop.type->as<Luau::AstTypeReference>() : nullptr)
                        {
                            if (std::string_view(ref->name.value) != "ContentType")
                                continue;
                            if (ref->parameters.size != 1 || !ref->parameters.data[0].type)
                                continue;
                            if (auto defRef = ref->parameters.data[0].type->as<Luau::AstTypeReference>())
                            {
                                const std::string defName(defRef->name.value);
                                defTypeToContentKind[defName] = std::string(kindName);
                                contentKindToDefType[std::string(kindName)] = defName;
                            }
                        }
                        else if (auto subTable = prop.type ? prop.type->as<Luau::AstTypeTable>() : nullptr)
                        {
                            if (!isValidLuauFieldIdentifier(kindName))
                                continue;
                            std::string fallbackType = extractRegistryFallbackType(subTable);
                            if (isValidLuauFieldIdentifier(fallbackType))
                                runtimeContentRegistries[std::string(kindName)] = std::move(fallbackType);
                        }
                    }
                }
            }
            else if (globalName == "ComponentType")
            {
                if (auto table = global->type ? global->type->as<Luau::AstTypeTable>() : nullptr)
                {
                    componentGlobalHooks.clear();
                    for (const Luau::AstTableProp& prop : table->props)
                    {
                        std::string doc = extractDocCommentAbove(sourceLines, prop.location.begin.line);
                        if (auto hook = parseHookFromType(prop.name.value, prop.type, std::move(doc)))
                            componentGlobalHooks.push_back(std::move(*hook));
                    }
                }
            }
        }
        else if (auto ext = stat->as<Luau::AstStatDeclareExternType>())
        {
            ExternTypeMeta meta;
            if (ext->superName && isValidLuauFieldIdentifier(ext->superName->value))
                meta.superName.assign(ext->superName->value);

            for (const Luau::AstDeclaredExternTypeProperty& prop : ext->props)
            {
                const std::string_view propName(prop.name.value);
                if (propName.size() > 2 && propName[0] == '_' && propName[1] == '_')
                {
                    if (auto ref = prop.ty ? prop.ty->as<Luau::AstTypeReference>() : nullptr;
                        ref && !ref->prefix && isValidLuauFieldIdentifier(propName) && isValidLuauFieldIdentifier(ref->name.value))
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

            if (isValidLuauFieldIdentifier(ext->name.value))
                externTypeMetas[std::string(ext->name.value)] = std::move(meta);
        }
    }

    // Second top-level sweep: type aliases (after defTypeToContentKind is populated).
    for (Luau::AstStat* stat : sourceModule.root->body)
    {
        auto alias = stat->as<Luau::AstStatTypeAlias>();
        if (!alias)
            continue;

        const std::string aliasName(alias->name.value);

        TypeAliasMeta aliasMeta;
        if (alias->generics.size > 0)
        {
            aliasMeta.hasGenericParam = true;
            Luau::AstGenericType* firstGen = alias->generics.data[0];
            if (firstGen && firstGen->defaultValue && firstGen->defaultValue->is<Luau::AstTypeTable>())
                aliasMeta.defaultIsTable = true;
            for (Luau::AstGenericType* gen : alias->generics)
            {
                if (gen && !gen->defaultValue)
                {
                    aliasMeta.hasRequiredGenericParam = true;
                    break;
                }
            }
        }
        for (Luau::AstGenericTypePack* pack : alias->genericPacks)
        {
            if (pack && !pack->defaultValue)
            {
                aliasMeta.hasRequiredGenericParam = true;
                break;
            }
        }
        if (auto table = alias->type ? alias->type->as<Luau::AstTypeTable>() : nullptr)
            aliasMeta.tablePropCount = table->props.size;
        typeAliasMetas[aliasName] = aliasMeta;

        if (aliasName == "AssetId")
            continue;

        if (auto target = extractAssetIdTarget(alias->type, /* allowArray= */ false))
            typeAliasTargets[aliasName] = *target;
    }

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

static std::filesystem::path normalizeStartDir(const std::filesystem::path& startPath)
{
    if (startPath.empty() || isUncOrDevicePath(startPath))
        return {};
    if (isRegularNonSymlinkFile(startPath))
        return startPath.parent_path();
    return startPath;
}

std::optional<std::filesystem::path> discoverBrickadiaDefinitionFile(const std::filesystem::path& startDir, std::string_view fileName)
{
    std::filesystem::path dir = normalizeStartDir(startDir);
    if (dir.empty())
        return std::nullopt;

    const std::filesystem::path leaf = pathFromUtf8(fileName);
    auto tryDirChain = [&](std::initializer_list<const char*> segments) -> std::optional<std::filesystem::path>
    {
        std::filesystem::path cur = dir;
        for (const char* seg : segments)
        {
            cur /= seg;
            if (!isNonSymlinkDirectory(cur))
                return std::nullopt;
        }
        const std::filesystem::path candidate = cur / leaf;
        if (isRegularNonSymlinkFile(candidate))
            return candidate;
        return std::nullopt;
    };

    for (int depth = 0; depth < 5 && !dir.empty(); ++depth)
    {
        if (auto found = tryDirChain({".types"}))
            return found;
        if (auto found = tryDirChain({"Luau"}))
            return found;
        if (auto found = tryDirChain({"Intermediate", "Luau", "BrickadiaEditor-Win64"}))
            return found;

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

    for (int depth = 0; depth < 4 && !dir.empty(); ++depth)
    {
        const std::filesystem::path candidate = dir / "Terrain.d.luau";
        if (isRegularNonSymlinkFile(candidate))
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
           discoverBrickadiaDefinitionFile(startDir, "BrickadiaTerrain.d.luau").has_value() ||
           discoverBrickadiaDefinitionFile(startDir, "BrickadiaDocs.json").has_value() ||
           hasBrickadiaManifest(startDir);
}

static std::string normalizeDefinitionPackageName(std::string packageName)
{
    if (!Luau::startsWith(packageName, "@"))
        packageName.insert(packageName.begin(), '@');
    return packageName;
}

static std::string resolveWorkspaceFilePath(const Uri& rootUri, const std::string& configuredPath, bool workspaceTrusted)
{
    std::string expanded = resolvePath(configuredPath);
    if (Luau::FileUtils::isUncOrDevicePath(expanded))
        return {};
    if (!Luau::FileUtils::isAbsolutePath(expanded))
    {
        if (!workspaceTrusted)
            return {};
        if (!rootUri.path.empty() && rootUri.scheme == "file")
        {
            std::string resolved = rootUri.resolvePath(expanded).fsPath();
            return Luau::FileUtils::isUncOrDevicePath(resolved) ? std::string{} : resolved;
        }
    }
    return expanded;
}

BrickadiaResolvedTypes resolveWorkspaceTypeFiles(
    const Uri& rootUri,
    const std::unordered_map<std::string, std::string>& cliDefinitions,
    const std::unordered_map<std::string, std::string>& cliContentDefinitions,
    const std::unordered_map<std::string, std::string>& cliTerrainDefinitions,
    const std::vector<std::string>& cliDocumentationFiles,
    const ClientTypesConfiguration& configTypes,
    bool workspaceTrusted)
{
    BrickadiaResolvedTypes result;

    for (const auto& [pkg, file] : configTypes.definitionFiles)
    {
        std::string resolved = resolveWorkspaceFilePath(rootUri, file, workspaceTrusted);
        if (!resolved.empty())
            result.definitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), std::move(resolved));
    }
    for (const auto& [pkg, file] : cliDefinitions)
        result.definitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolvePath(file));

    for (const auto& [pkg, file] : configTypes.contentDefinitionFiles)
    {
        std::string resolved = resolveWorkspaceFilePath(rootUri, file, workspaceTrusted);
        if (!resolved.empty())
            result.contentDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), std::move(resolved));
    }
    for (const auto& [pkg, file] : cliContentDefinitions)
        result.contentDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolvePath(file));

    for (const auto& [pkg, file] : configTypes.terrainDefinitionFiles)
    {
        std::string resolved = resolveWorkspaceFilePath(rootUri, file, workspaceTrusted);
        if (!resolved.empty())
            result.terrainDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), std::move(resolved));
    }
    for (const auto& [pkg, file] : cliTerrainDefinitions)
        result.terrainDefinitionFiles.insert_or_assign(normalizeDefinitionPackageName(pkg), resolvePath(file));

    auto appendUniqueDoc = [&](const std::string& resolved)
    {
        if (resolved.empty())
            return;
        const Uri resolvedUri = Uri::file(resolved);
        for (const auto& existing : result.documentationFiles)
        {
            if (Uri::file(existing) == resolvedUri)
                return;
        }
        result.documentationFiles.push_back(resolved);
    };

    for (const auto& file : configTypes.documentationFiles)
        appendUniqueDoc(resolveWorkspaceFilePath(rootUri, file, workspaceTrusted));
    for (const auto& file : cliDocumentationFiles)
        appendUniqueDoc(resolvePath(file));

    if (!workspaceTrusted)
        return result;

    const bool hasRootDir = !rootUri.path.empty() && rootUri.scheme == "file";
    const std::filesystem::path rootDir = hasRootDir ? pathFromUtf8(rootUri.fsPath()) : std::filesystem::path{};

    std::optional<std::filesystem::path> discoveredTerrain;
    bool isTerrainWorkspace = result.definitionFiles.count("@terrain") > 0;

    if (result.definitionFiles.empty() && hasRootDir)
    {
        discoveredTerrain = discoverTerrainDefinitionFile(rootDir);
        if (discoveredTerrain)
        {
            result.definitionFiles.emplace("@terrain", pathToUtf8(*discoveredTerrain));
            isTerrainWorkspace = true;
        }
        else if (auto discovered = discoverBrickadiaDefinitionFile(rootDir, "Brickadia.d.luau"))
        {
            result.definitionFiles.emplace("@brickadia", pathToUtf8(*discovered));
        }
    }

    if (result.contentDefinitionFiles.empty() && !isTerrainWorkspace && cliDefinitions.empty() && hasRootDir)
    {
        if (auto discovered = discoverBrickadiaDefinitionFile(rootDir, "BrickadiaContent.d.luau"))
            result.contentDefinitionFiles.emplace("@content", pathToUtf8(*discovered));
    }

    if (result.terrainDefinitionFiles.empty() && !isTerrainWorkspace && cliDefinitions.empty() && hasRootDir)
    {
        if (auto discovered = discoverBrickadiaDefinitionFile(rootDir, "BrickadiaTerrain.d.luau"))
            result.terrainDefinitionFiles.emplace("@terrain", pathToUtf8(*discovered));
    }

    if (result.documentationFiles.empty() && hasRootDir)
    {
        std::optional<std::filesystem::path> discoveredDocs;
        if (discoveredTerrain)
        {
            const std::filesystem::path siblingDocs = discoveredTerrain->parent_path() / "BrickadiaDocs.json";
            if (isRegularNonSymlinkFile(siblingDocs))
                discoveredDocs = siblingDocs;
        }
        if (!discoveredDocs)
            discoveredDocs = discoverBrickadiaDefinitionFile(rootDir, "BrickadiaDocs.json");
        if (discoveredDocs)
            appendUniqueDoc(pathToUtf8(*discoveredDocs));
    }

    return result;
}
