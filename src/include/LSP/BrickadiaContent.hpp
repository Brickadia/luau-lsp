#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "LSP/ClientConfiguration.hpp"
#include "LSP/TextDocument.hpp"
#include "LSP/Uri.hpp"
#include "Luau/Ast.h"
#include "Luau/Module.h"
#include "Protocol/Completion.hpp"
#include "Protocol/Diagnostics.hpp"
#include "Protocol/LanguageFeatures.hpp"
#include "Protocol/Workspace.hpp"

class WorkspaceFolder;

enum class AssetIdCategory
{
    Definition,
    Asset,
};

struct AssetIdTarget
{
    AssetIdCategory category = AssetIdCategory::Definition;
    std::string name;
    std::string displayType;
    bool isArray = false;
    bool includeSubtypes = false;
    bool allowNativeNames = false;
};

struct AssetIdSite
{
    AssetIdTarget target;
    bool isDefinitionSite = false;
};

class BrickadiaContentIndex
{
public:
    void setWorkspaceRoot(const Uri& rootUri);
    void setWorkspaceTrusted(bool trusted);
    void addDefinitionsFilePath(const std::string& resolvedPath);
    void indexDefinitionsFile(const Luau::ModuleName& moduleName, const Luau::SourceModule& sourceModule, std::string_view source = {});

    bool updateDocument(const Uri& uri, const std::string& source);
    bool closeDocument(const Uri& uri);
    bool onDidChangeWatchedFile(const lsp::FileEvent& change);

    bool hasDefinitions() const;
    static std::string normalizePathKey(const std::filesystem::path& path);

    std::string buildRuntimeOverlayDefinitions(const std::unordered_set<std::string>& reservedTypeNames = {});

    /// Finds the content definitions that a type in the runtime overlay was generated from.
    std::vector<lsp::Location> gotoRuntimeOverlayType(const WorkspaceFolder& workspace, const std::string& typeName, const Uri& uri);

    void completeAssetIds(const WorkspaceFolder& workspace, const TextDocument& textDocument, const Luau::SourceModule& sourceModule,
        const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule, Luau::Position position, const Uri& uri,
        std::vector<lsp::CompletionItem>& items, const std::vector<Luau::AstNode*>* preferredAncestry = nullptr);

    void collectDiagnostics(const WorkspaceFolder& workspace, const TextDocument& textDocument, const Luau::SourceModule& sourceModule,
        const Luau::ModulePtr& module, const Uri& uri, std::vector<lsp::Diagnostic>& diagnostics);

    std::optional<lsp::Hover> hoverAssetId(const WorkspaceFolder& workspace, const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module,
        const Luau::AstExprConstantString* stringExpr, const Uri& uri);

    std::vector<lsp::Location> gotoDefinitionAssetId(const WorkspaceFolder& workspace, const Luau::SourceModule& sourceModule,
        const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule, const Luau::AstExprConstantString* stringExpr, const Uri& uri);

private:
    struct PropertyKey
    {
        Luau::ModuleName moduleName;
        Luau::Location location;

        bool operator==(const PropertyKey& other) const
        {
            return moduleName == other.moduleName && location == other.location;
        }
    };

    struct PropertyKeyHash
    {
        size_t operator()(const PropertyKey& k) const;
    };

    struct PropertyParamKey
    {
        Luau::ModuleName moduleName;
        Luau::Location location;
        size_t paramIndex = 0;

        bool operator==(const PropertyParamKey& other) const
        {
            return moduleName == other.moduleName && location == other.location && paramIndex == other.paramIndex;
        }
    };

    struct PropertyParamKeyHash
    {
        size_t operator()(const PropertyParamKey& k) const;
    };

    struct GlobalParamKey
    {
        std::string name;
        size_t paramIndex = 0;

        bool operator==(const GlobalParamKey& other) const
        {
            return name == other.name && paramIndex == other.paramIndex;
        }
    };

    struct GlobalParamKeyHash
    {
        size_t operator()(const GlobalParamKey& k) const;
    };

public:
    enum class WireMode : uint8_t
    {
        None,
        Input,
        Output,
    };

    enum class DefMethod : uint8_t
    {
        Define,
        Derive,
        Copy,
    };

    struct ExtractedFieldSpec
    {
        std::string name;
        std::string type;
        std::string refType;
        WireMode wire = WireMode::None;
        bool isOverride = false;

        bool operator==(const ExtractedFieldSpec& other) const
        {
            return name == other.name && type == other.type && refType == other.refType
                && wire == other.wire && isOverride == other.isOverride;
        }
    };

    struct ExtractedDefinition
    {
        std::string kind;
        std::string id;
        Luau::Location location;
        DefMethod method = DefMethod::Define;
        std::string sourceId;
        bool isAbstract = false;
        std::vector<ExtractedFieldSpec> fields;
    };

    struct RuntimeHookMeta
    {
        std::string name;
        std::string eventType;
        std::string guardType;
        std::string interceptType;
        std::string filterType;
        bool isOperation = false;
        std::string doc;
    };

private:

    struct PackageManifest
    {
        std::string id;
        std::vector<std::string> dependencies;
        std::filesystem::file_time_type mtime{};
    };

    struct ManifestCacheEntry
    {
        std::filesystem::file_time_type mtime{};
        std::optional<PackageManifest> manifest;
    };

    struct PackageDiskCache
    {
        bool scanned = false;
        bool isArchive = false;
        std::filesystem::file_time_type mtime{};
        std::unordered_map<std::string, std::vector<ExtractedDefinition>> fileDefinitions;
    };

    struct JsonIndexFile
    {
        std::filesystem::file_time_type mtime{};
        bool exists = false;
        std::unordered_map<std::string, std::vector<std::string>> assets;
        std::vector<std::filesystem::path> packageSearchDirs;
        std::unordered_map<std::string, ExtractedDefinition> fieldSchemas;
    };

    struct AssetRedirectsIniCache
    {
        std::string path;
        std::filesystem::file_time_type mtime{};
        bool searched = false;
        bool loaded = false;
        std::unordered_map<std::string, std::vector<std::string>> assets;
        std::unordered_map<std::string, std::string> assetPaths;
    };

    struct DefinitionLocation
    {
        std::string filePath;
        Luau::Location location;
    };

    struct VisibleIdSet
    {
        std::unordered_set<std::string> ids;
        std::unordered_map<std::string, std::string> descriptions;
        std::unordered_map<std::string, std::vector<DefinitionLocation>> locations;
        std::string ownPackageId;
        bool hasKnownBase = false;
    };

    Uri workspaceRoot;
    bool workspaceTrusted = true;
    std::vector<std::string> configuredDefinitionsPaths;

    struct ExternTypeMeta
    {
        std::string superName;
        std::string phantomField;
        std::string phantomTargetType;
        std::vector<RuntimeHookMeta> hooks;
    };

    struct TypeAliasMeta
    {
        bool hasGenericParam = false;
        bool hasRequiredGenericParam = false;
        bool defaultIsTable = false;
        size_t tablePropCount = 0;
    };

    std::unordered_map<std::string, std::string> defTypeToContentKind;
    std::unordered_map<std::string, std::string> contentKindToDefType;
    std::map<std::string, std::string> runtimeContentRegistries;
    std::unordered_map<std::string, ExternTypeMeta> externTypeMetas;
    std::unordered_map<std::string, TypeAliasMeta> typeAliasMetas;
    std::vector<RuntimeHookMeta> componentGlobalHooks;

    struct OverlayTypeSource
    {
        std::string kind;
        std::string id;
    };

    /// The content definition behind each type in the runtime overlay, by type name.
    std::unordered_map<std::string, OverlayTypeSource> overlayTypeSources;
    std::unordered_map<std::string, AssetIdTarget> typeAliasTargets;
    std::unordered_map<PropertyKey, AssetIdTarget, PropertyKeyHash> propertyTargets;
    std::unordered_map<GlobalParamKey, AssetIdTarget, GlobalParamKeyHash> globalFunctionParamTargets;
    std::unordered_map<PropertyParamKey, AssetIdTarget, PropertyParamKeyHash> propertyFunctionParamTargets;

    std::unordered_map<std::string, std::string> filePathsByKey;
    std::unordered_map<std::string, std::vector<ExtractedDefinition>> inMemoryFileDefinitions;
    std::unordered_map<std::string, PackageDiskCache> packageDiskCaches;
    std::unordered_map<std::string, ManifestCacheEntry> manifestCache;
    std::unordered_map<std::string, JsonIndexFile> jsonIndexCache;
    AssetRedirectsIniCache assetRedirectsIniCache;

    using PropertyTargetCache = std::unordered_map<PropertyKey, std::optional<AssetIdTarget>, PropertyKeyHash>;

    std::optional<AssetIdTarget> extractAssetIdTarget(Luau::AstType* astType, bool allowArray) const;
    std::optional<AssetIdTarget> lookupPropertyTarget(const WorkspaceFolder& workspace, const Luau::ModuleName& moduleName,
        const Luau::Location& location, PropertyTargetCache* cache = nullptr) const;

    std::optional<AssetIdSite> resolveAssetIdSite(const WorkspaceFolder& workspace, const std::vector<Luau::AstNode*>& ancestry,
        const Luau::AstNode* targetNode, const Luau::SourceModule& sourceModule, const Luau::ModulePtr& module,
        const Luau::ModulePtr& fallbackModule, const Uri& documentUri, PropertyTargetCache* propCache = nullptr) const;

    std::optional<Luau::TypeId> resolveExpectedTableType(const Luau::AstExprTable* table, const std::vector<Luau::AstNode*>& ancestry,
        size_t tableIndex, const Luau::ModulePtr& module, const Luau::ModulePtr& fallbackModule) const;

    bool isOverlayRelevantDefinition(const ExtractedDefinition& def) const;
    bool overlayDefinitionsEqual(const std::vector<ExtractedDefinition>& a, const std::vector<ExtractedDefinition>& b) const;
    bool externTypeInheritsFrom(std::string_view typeName, std::string_view ancestor) const;
    std::string resolveRuntimeOverlayKind(std::string_view kind) const;
    bool registryUsesRecordFields(std::string_view returnType) const;
    std::vector<RuntimeHookMeta> collectRegistryHooks(std::string_view returnType) const;
    std::string mapSchemaFieldToLuauType(const std::string& type, const std::string& refType,
        const std::unordered_map<std::string, std::string>& structTypeNames, const std::unordered_set<std::string>& reservedTypeNames,
        bool nonNullObjectRefs = false) const;

    std::vector<std::filesystem::path> collectConfiguredSearchDirs() const;
    void expandPackageDependencies(std::vector<std::filesystem::path>& packages, std::unordered_set<std::string>& seenPackages,
        const std::vector<std::filesystem::path>& configuredSearchDirs);
    std::vector<std::filesystem::path> collectWorkspacePackages(std::vector<std::string>& outOpenKeys);
    void refreshExternalIndices(const Uri& documentUri);
    void loadJsonIndexFile(const std::filesystem::path& jsonPath);
    void loadAssetRedirectsIni(const std::filesystem::path& startDir);
    const PackageDiskCache& ensurePackageScanned(const std::filesystem::path& packagePath);
    std::optional<PackageManifest> readPackageManifest(const std::filesystem::path& packagePath);
    std::optional<std::filesystem::path> findPackageInDirs(const std::vector<std::filesystem::path>& searchDirs, const std::string& depId);

    VisibleIdSet collectVisibleIds(const AssetIdTarget& target, const Uri& documentUri);
    static std::vector<lsp::Location> toLspLocations(const WorkspaceFolder& workspace, const std::vector<DefinitionLocation>& locations);

    static std::vector<ExtractedDefinition> extractDefinitionsFromSource(const std::string& source);
};

struct BrickadiaResolvedTypes
{
    std::unordered_map<std::string, std::string> definitionFiles;
    std::unordered_map<std::string, std::string> contentDefinitionFiles;
    std::unordered_map<std::string, std::string> terrainDefinitionFiles;
    std::vector<std::string> documentationFiles;
};

std::optional<std::filesystem::path> discoverBrickadiaDefinitionFile(const std::filesystem::path& startDir, std::string_view fileName);
std::optional<std::filesystem::path> discoverTerrainDefinitionFile(const std::filesystem::path& startDir);
bool hasBrickadiaManifest(const std::filesystem::path& startDir);
bool isBrickadiaWorkspace(const std::filesystem::path& startDir);

BrickadiaResolvedTypes resolveWorkspaceTypeFiles(
    const Uri& rootUri,
    const std::unordered_map<std::string, std::string>& cliDefinitions,
    const std::unordered_map<std::string, std::string>& cliContentDefinitions,
    const std::unordered_map<std::string, std::string>& cliTerrainDefinitions,
    const std::vector<std::string>& cliDocumentationFiles,
    const ClientTypesConfiguration& configTypes,
    bool workspaceTrusted = true);
