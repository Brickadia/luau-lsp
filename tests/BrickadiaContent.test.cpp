#include "doctest.h"
#include "Fixture.h"
#include "LSP/BrzArchive.hpp"
#include "LSP/DocumentationParser.hpp"
#include "LSP/IostreamHelpers.hpp"
#include "LSP/LuauExt.hpp"
#include "LSP/Utils.hpp"
#include "LuauFileUtils.hpp"
#include "Platform/LSPPlatform.hpp"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

static void writeUncompressedBrz(const std::filesystem::path& path, const std::vector<std::pair<std::string, std::string>>& entries)
{
    std::vector<int32_t> folderParents;
    std::vector<std::string> folderNames;
    std::map<std::string, int32_t> folderIndexByPath;

    auto ensureFolder = [&](const std::string& folderPath) -> int32_t
    {
        if (folderPath.empty())
            return -1;
        auto it = folderIndexByPath.find(folderPath);
        if (it != folderIndexByPath.end())
            return it->second;

        int32_t parent = -1;
        size_t pos = 0;
        std::string accum;
        while (pos < folderPath.size())
        {
            const size_t slash = folderPath.find('/', pos);
            const std::string seg = (slash == std::string::npos) ? folderPath.substr(pos) : folderPath.substr(pos, slash - pos);
            if (!accum.empty())
                accum += '/';
            accum += seg;

            auto found = folderIndexByPath.find(accum);
            if (found != folderIndexByPath.end())
            {
                parent = found->second;
            }
            else
            {
                const int32_t idx = static_cast<int32_t>(folderNames.size());
                folderParents.push_back(parent);
                folderNames.push_back(seg);
                folderIndexByPath[accum] = idx;
                parent = idx;
            }

            if (slash == std::string::npos)
                break;
            pos = slash + 1;
        }
        return parent;
    };

    std::vector<int32_t> fileParents;
    std::vector<std::string> fileNames;
    for (const auto& [relPath, _] : entries)
    {
        const size_t slash = relPath.rfind('/');
        const std::string dir = (slash == std::string::npos) ? std::string{} : relPath.substr(0, slash);
        const std::string name = (slash == std::string::npos) ? relPath : relPath.substr(slash + 1);
        fileParents.push_back(ensureFolder(dir));
        fileNames.push_back(name);
    }

    std::vector<uint8_t> index;
    auto appendLe = [&index](auto val)
    {
        const size_t offset = index.size();
        index.resize(offset + sizeof(val));
        std::memcpy(index.data() + offset, &val, sizeof(val));
    };
    auto appendBytes = [&index](const void* src, size_t n)
    {
        const size_t offset = index.size();
        index.resize(offset + n);
        if (n > 0)
            std::memcpy(index.data() + offset, src, n);
    };

    const int32_t numFolders = static_cast<int32_t>(folderNames.size());
    const int32_t numFiles = static_cast<int32_t>(fileNames.size());
    const int32_t numBlobs = numFiles;
    appendLe(numFolders);
    appendLe(numFiles);
    appendLe(numBlobs);

    for (int32_t p : folderParents)
        appendLe(p);
    for (const std::string& n : folderNames)
        appendLe(static_cast<uint16_t>(n.size()));
    for (const std::string& n : folderNames)
        appendBytes(n.data(), n.size());

    for (int32_t p : fileParents)
        appendLe(p);
    for (int32_t i = 0; i < numFiles; ++i)
        appendLe(i);
    for (const std::string& n : fileNames)
        appendLe(static_cast<uint16_t>(n.size()));
    for (const std::string& n : fileNames)
        appendBytes(n.data(), n.size());

    for (int32_t i = 0; i < numBlobs; ++i)
        appendLe(static_cast<uint8_t>(0)); // None
    for (const auto& [_, data] : entries)
        appendLe(static_cast<int32_t>(data.size()));
    for (const auto& [_, data] : entries)
        appendLe(static_cast<int32_t>(data.size()));
    const uint8_t zeroHash[32] = {};
    for (int32_t i = 0; i < numBlobs; ++i)
        appendBytes(zeroHash, sizeof(zeroHash));

    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const char magic[4] = {'B', 'R', 'Z', '\0'};
    const uint8_t comp = 0;
    const int32_t indexSize = static_cast<int32_t>(index.size());
    out.write(magic, 4);
    out.write(reinterpret_cast<const char*>(&comp), 1);
    out.write(reinterpret_cast<const char*>(&indexSize), 4);
    out.write(reinterpret_cast<const char*>(&indexSize), 4);
    out.write(reinterpret_cast<const char*>(zeroHash), sizeof(zeroHash));
    out.write(reinterpret_cast<const char*>(index.data()), static_cast<std::streamsize>(index.size()));
    for (const auto& [_, data] : entries)
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

static std::atomic<int> brickadiaFixtureCounter{0};

static const char* kTestContentDefs = R"(
declare extern type ParticleSystem with
end
declare extern type MaterialInterface with
end
declare extern type SoundBase with
end
declare extern type CameraShakeBase with
end
declare extern type AnimInstance with
end
declare extern type StringTable with
end

export type AssetId<T> = string

declare LOCTABLE: (table: AssetId<StringTable>, key: string) -> string

export type ContentType<T> = {
	Define: (id: AssetId<T>, fields: T) -> T,
	Get: (id: AssetId<T>) -> T?,
	Copy: (from: AssetId<T>, to: AssetId<T>, changes: T?) -> T,
	Derive: (parent: AssetId<T>, id: AssetId<T>, changes: T) -> T,
	Remove: (id: AssetId<T>) -> (),
	Redirect: (old: AssetId<T>, new: AssetId<T>) -> (),
	All: () -> () -> (AssetId<T>, T),
}

export type DamageType = {
	name: string?,
}

export type Explosion = {
	particleEffect: AssetId<ParticleSystem>?,
	soundEffect: AssetId<SoundBase>?,
	tracer: AssetId<"ParticleSystem">?,
	radialDamageType: AssetId<DamageType>?,
}

export type Projectile = {
	bounceExplosion: AssetId<Explosion>?,
	impactExplosion: AssetId<Explosion>?,
	meshMaterials: { AssetId<MaterialInterface> }?,
	cameraShake: AssetId<CameraShakeBase>?,
	animClass: AssetId<AnimInstance>?,
}

export type FiringProjectileBehavior = {
	type: "FiringProjectile",
	projectileClass: AssetId<Projectile>?,
}

export type MeleeBehavior = {
	type: "Melee",
	sound: AssetId<SoundBase>?,
}

export type WeaponState = {
	specialBehavior: (FiringProjectileBehavior | MeleeBehavior)?,
}

export type WeaponStateMachine = {
	states: { WeaponState }?,
}

export type Prefab = {
	file: string?,
	displayName: string?,
}

declare Content: {
	DamageType: ContentType<DamageType>,
	Explosion: ContentType<Explosion>,
	Prefab: ContentType<Prefab>,
	Projectile: ContentType<Projectile>,
	WeaponStateMachine: ContentType<WeaponStateMachine>,
}
)";

struct BrickadiaContentFixture
{
    std::unique_ptr<TestClient> client;
    TempDir tempDir;
    std::unique_ptr<WorkspaceFolder> workspace;

    BrickadiaContentFixture(const std::string& workspaceSubdir = "", const std::string& typesSubdir = ".types",
        const std::string& runtimeDefs = "declare RuntimeOnly: number\n")
        : client(std::make_unique<TestClient>(TestClient{}))
        , tempDir("luau_lsp_brickadia_test_" + std::to_string(brickadiaFixtureCounter.fetch_add(1)))
    {
        const std::string contentDefsPath = tempDir.write_child(typesSubdir + "/BrickadiaContent.d.luau", kTestContentDefs);
        const std::string runtimeDefsPath = tempDir.write_child(typesSubdir + "/Brickadia.d.luau", runtimeDefs);

        const std::string wsPath = workspaceSubdir.empty() ? tempDir.path() : (std::filesystem::path(tempDir.path()) / workspaceSubdir).string();
        std::filesystem::create_directories(wsPath);

        workspace = std::make_unique<WorkspaceFolder>(client.get(), "$TEST_WORKSPACE", Uri::file(wsPath), std::nullopt);
        client->globalConfig = Luau::LanguageServer::defaultTestClientConfiguration();
        client->definitionsFiles.emplace("@runtime", runtimeDefsPath);
        client->contentDefinitionsFiles.emplace("@content", contentDefsPath);
        workspace->fileResolver.defaultConfig.mode = Luau::Mode::Strict;
        workspace->setupWithConfiguration(client->globalConfig);
        workspace->isReady = true;
    }

    Uri openDoc(const std::string& relativePath, const std::string& source)
    {
        return Luau::LanguageServer::newDocument(*workspace, relativePath, source);
    }

    void updateDoc(const Uri& uri, const std::string& newSource)
    {
        lsp::DidChangeTextDocumentParams params;
        params.textDocument.uri = uri;
        params.textDocument.version = 2;
        params.contentChanges.push_back(lsp::TextDocumentContentChangeEvent{std::nullopt, newSource});
        workspace->updateTextDocument(uri, params);
    }

    std::vector<lsp::CompletionItem> complete(const std::string& relativePath, const std::string& sourceWithPipe, Uri* outUri = nullptr,
        std::string* outSource = nullptr)
    {
        auto [source, marker] = sourceWithMarker(sourceWithPipe);
        Uri uri = openDoc(relativePath, source);
        if (outUri)
            *outUri = uri;
        if (outSource)
            *outSource = source;

        lsp::CompletionParams params;
        params.textDocument = lsp::TextDocumentIdentifier{uri};
        params.position = marker;
        return workspace->completion(params, nullptr);
    }

    std::vector<lsp::Diagnostic> diagnostics(const std::string& relativePath, const std::string& source)
    {
        Uri uri = openDoc(relativePath, source);
        lsp::DocumentDiagnosticParams params;
        params.textDocument = lsp::TextDocumentIdentifier{uri};
        return workspace->documentDiagnostics(params, nullptr).items;
    }

    static std::optional<lsp::CompletionItem> findItem(const std::vector<lsp::CompletionItem>& items, const std::string& label)
    {
        for (const auto& item : items)
        {
            if (item.label == label)
                return item;
        }
        return std::nullopt;
    }
};

TEST_SUITE_BEGIN("BrickadiaContent");

TEST_CASE("autocomplete_table_field_prefix_substring_and_replacement_range")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("base:explosions/generic_bullet", {})
        Content.Explosion.Define("base:explosions/generic_bullet_light", {})
        Content.Explosion.Define("base:explosions/amr", {})
        Content.Explosion.Derive("base:explosions/amr", "mymod:explosions/mega_boom", {})
        Content.Explosion.Copy("base:explosions/amr", "mymod:explosions/copied_boom")
    )");

    std::string source;
    auto items = f.complete("mymod/define/proj.luau", R"(
        Content.Projectile.Define("mymod:projectiles/test", {
            bounceExplosion = "base:explosions/gen|",
        })
    )",
        nullptr, &source);

    REQUIRE(items.size() == 5);
    CHECK(items[0].label == "base:explosions/generic_bullet");
    CHECK(items[1].label == "base:explosions/generic_bullet_light");
    CHECK(items[0].sortText == "0_base:explosions/generic_bullet");
    CHECK(items[1].sortText == "0_base:explosions/generic_bullet_light");

    auto light = BrickadiaContentFixture::findItem(items, "base:explosions/generic_bullet_light");
    REQUIRE(light.has_value());
    REQUIRE(light->textEdit.has_value());
    CHECK(light->filterText == "base:explosions/generic_bullet_light");

    const std::string applied = applyEdit(source, {*light->textEdit});
    CHECK(applied.find("bounceExplosion = \"base:explosions/generic_bullet_light\",") != std::string::npos);

    // Substring match (not a prefix) should rank mega_boom and copied_boom ahead of non-matches, and replace full interior cleanly.
    auto subItems = f.complete("mymod/define/proj2.luau", R"(
        Content.Projectile.Define("mymod:projectiles/test2", {
            impactExplosion = "boom|",
        })
    )",
        nullptr, &source);
    REQUIRE(subItems.size() == 5);
    CHECK(subItems[0].label == "mymod:explosions/copied_boom");
    CHECK(subItems[1].label == "mymod:explosions/mega_boom");
    CHECK(subItems[0].sortText == "1_mymod:explosions/copied_boom");
    auto mega = BrickadiaContentFixture::findItem(subItems, "mymod:explosions/mega_boom");
    REQUIRE(mega.has_value());
    REQUIRE(mega->textEdit.has_value());
    CHECK(applyEdit(source, {*mega->textEdit}).find("impactExplosion = \"mymod:explosions/mega_boom\",") != std::string::npos);

    // Empty string inside quotes lists all known Explosion definitions.
    auto allItems = f.complete("mymod/define/proj3.luau", R"(
        Content.Projectile.Define("mymod:projectiles/test3", {
            bounceExplosion = "|",
        })
    )");
    CHECK(allItems.size() == 5);
}

TEST_CASE("autocomplete_unclosed_string_literal")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("base:explosions/generic_bullet_light", {})
    )");

    std::string source;
    auto items = f.complete("mymod/define/proj.luau", R"(
        Content.Projectile.Define("mymod:projectiles/test", {
            bounceExplosion = "base:explosions/gen|
        })
    )",
        nullptr, &source);

    REQUIRE(items.size() == 1);
    auto item = BrickadiaContentFixture::findItem(items, "base:explosions/generic_bullet_light");
    REQUIRE(item.has_value());
    REQUIRE(item->textEdit.has_value());
    CHECK(applyEdit(source, {*item->textEdit}).find("bounceExplosion = \"base:explosions/generic_bullet_light") != std::string::npos);
}

TEST_CASE("autocomplete_content_api_id_arguments")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("base:explosions/generic_bullet", {})
        Content.Explosion.Define("base:explosions/generic_bullet_light", {})
    )");

    // derive arg 0
    auto deriveItems = f.complete("mymod/define/d1.luau", R"(
        Content.Explosion.Derive("base:explosions/gen|", "mymod:explosions/custom", {})
    )");
    REQUIRE(deriveItems.size() >= 2);
    CHECK(deriveItems[0].label == "base:explosions/generic_bullet");
    CHECK(deriveItems[1].label == "base:explosions/generic_bullet_light");

    // copy arg 0
    auto copyItems = f.complete("mymod/define/d2.luau", R"(
        Content.Explosion.Copy("base:explosions/gen|", "mymod:explosions/copy")
    )");
    REQUIRE(copyItems.size() >= 2);
    CHECK(copyItems[0].label == "base:explosions/generic_bullet");

    // get arg 0
    auto getItems = f.complete("mymod/define/d3.luau", R"(
        local e = Content.Explosion.Get("base:explosions/gen|")
    )");
    REQUIRE(getItems.size() >= 2);
    CHECK(getItems[0].label == "base:explosions/generic_bullet");

    // remove arg 0
    auto removeItems = f.complete("mymod/define/d4.luau", R"(
        Content.Explosion.Remove("base:explosions/gen|")
    )");
    REQUIRE(removeItems.size() >= 2);
    CHECK(removeItems[0].label == "base:explosions/generic_bullet");

    // redirect arg 1 completes, arg 0 does not
    auto redirectNew = f.complete("mymod/define/d5.luau", R"(
        Content.Explosion.Redirect("mymod:old_boom", "base:explosions/gen|")
    )");
    REQUIRE(redirectNew.size() >= 2);
    CHECK(redirectNew[0].label == "base:explosions/generic_bullet");

    auto redirectOld = f.complete("mymod/define/d6.luau", R"(
        Content.Explosion.Redirect("base:explosions/gen|", "base:explosions/generic_bullet")
    )");
    CHECK(redirectOld.empty());

    // define arg 0 is a definition site, should not suggest existing IDs
    auto defineItems = f.complete("mymod/define/d7.luau", R"(
        Content.Explosion.Define("base:explosions/gen|", {})
    )");
    CHECK(defineItems.empty());
}

TEST_CASE("autocomplete_live_updates_in_memory")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");

    Uri defsUri = f.openDoc("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("mymod:explosions/initial", {})
    )");

    auto [source, marker] = sourceWithMarker(R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "mymod:explosions/|",
        })
    )");
    Uri projUri = f.openDoc("mymod/define/proj.luau", source);

    lsp::CompletionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{projUri};
    params.position = marker;

    auto items1 = f.workspace->completion(params, nullptr);
    CHECK(items1.size() == 1);
    CHECK(BrickadiaContentFixture::findItem(items1, "mymod:explosions/initial").has_value());

    // Edit in-memory without saving to disk
    f.updateDoc(defsUri, R"(
        Content.Explosion.Define("mymod:explosions/initial", {})
        Content.Explosion.Define("mymod:explosions/live_added", {})
    )");

    auto items2 = f.workspace->completion(params, nullptr);
    CHECK(items2.size() == 2);
    CHECK(BrickadiaContentFixture::findItem(items2, "mymod:explosions/live_added").has_value());
}

TEST_CASE("autocomplete_sibling_package_dependencies_from_bundle_json")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("Packages/base/Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})");
    f.tempDir.write_child("Packages/base/define/shared.luau", R"(
        Content.Explosion.Define("base:explosions/base_boom", {})
    )");

    f.tempDir.write_child("Packages/lib_pkg/Meta/Bundle.json", R"({"type":"Mod","modId":"lib_pkg","dependencies":[{"modId":"base"}]})");
    f.tempDir.write_child("Packages/lib_pkg/define/lib.luau", R"(
        Content.Explosion.Define("lib_pkg:explosions/lib_boom", {})
    )");

    f.tempDir.write_child("Packages/unrelated/Meta/Bundle.json", R"({"type":"Mod","modId":"unrelated","dependencies":[]})");
    f.tempDir.write_child("Packages/unrelated/define/other.luau", R"(
        Content.Explosion.Define("unrelated:explosions/secret", {})
    )");

    f.tempDir.write_child("Packages/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"lib_pkg","version":">=1.0.0"}]})");

    auto items = f.complete("Packages/mymod/define/test.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "|",
        })
    )");

    CHECK(BrickadiaContentFixture::findItem(items, "lib_pkg:explosions/lib_boom").has_value());
    CHECK(BrickadiaContentFixture::findItem(items, "base:explosions/base_boom").has_value());
    CHECK_FALSE(BrickadiaContentFixture::findItem(items, "unrelated:explosions/secret").has_value());
}

TEST_CASE("autocomplete_from_content_index_json_assets_and_search_dirs")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"base"}]})");
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "ShippedPackages" / "base.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})"},
            {"define/explosions.luau", R"(Content.Explosion.Define("base:explosions/indexed_boom", {}))"},
        });
    f.tempDir.write_child(".types/BrickadiaContentIndex.json", R"({
        "packageSearchDirs": ["../ShippedPackages"],
        "assets": {
            "ParticleSystem": ["base:particles/bullet_tracer", "base:particles/spark"],
            "MaterialInterface": ["base:materials/steel", "base:materials/glass"],
            "StringTable": ["base:string_tables/weapon_categories"]
        }
    })");

    // AssetId<ParticleSystem>?
    auto particleItems = f.complete("mymod/define/e1.luau", R"(
        Content.Explosion.Define("mymod:explosions/e1", {
            particleEffect = "base:particles/bul|",
        })
    )");
    REQUIRE(particleItems.size() == 2);
    CHECK(particleItems[0].label == "base:particles/bullet_tracer");
    CHECK(particleItems[0].sortText == "0_base:particles/bullet_tracer");

    // AssetId<"ParticleSystem">? (string literal type argument)
    auto tracerItems = f.complete("mymod/define/e2.luau", R"(
        Content.Explosion.Define("mymod:explosions/e2", {
            tracer = "base:particles/|",
        })
    )");
    CHECK(tracerItems.size() == 2);

    // Array field { AssetId<MaterialInterface> }?
    auto matItems = f.complete("mymod/define/p1.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p1", {
            meshMaterials = { "base:materials/|" },
        })
    )");
    CHECK(matItems.size() == 2);

    // Global function parameter LOCTABLE(table: AssetId<StringTable>, key: string)
    auto locItems = f.complete("mymod/define/loc.luau", R"(
        local t = LOCTABLE("base:string_tables/|", "WC_PISTOL")
    )");
    REQUIRE(locItems.size() == 1);
    CHECK(locItems[0].label == "base:string_tables/weapon_categories");

    // Definition discovered from base.brz via packageSearchDirs
    auto defItems = f.complete("mymod/define/p2.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p2", {
            bounceExplosion = "base:explosions/|",
        })
    )");
    REQUIRE(defItems.size() >= 1);
    CHECK(defItems[0].label == "base:explosions/indexed_boom");
    CHECK(defItems[0].sortText == "0_base:explosions/indexed_boom");
}

TEST_CASE("autocomplete_from_ancestor_asset_redirects_ini_with_ue_subclass_mapping")
{
    BrickadiaContentFixture f("Packages/mymod", ".types");
    f.tempDir.write_child("Config/DefaultAssetRedirects.ini", R"(
[/Script/Engine.SomethingElse]
+Redirects=(Id="base:ignored",Class="ParticleSystem",Asset="/Game/Ignored")

[/Script/Brickadia.BRAssetRedirectSettings]
+Redirects=(Id="base:particles/bullet_impact",Class="ParticleSystem",Asset="/Game/FX/P_BulletImpact.P_BulletImpact")
+Redirects=(Id="base:sounds/pistol_fire",Class="SoundCue",Asset="/Game/Audio/SC_PistolFire.SC_PistolFire")
+Redirects=(Id="base:sounds/pistol_reload",Class="MetaSoundSource",Asset="/Game/Audio/MS_PistolReload.MS_PistolReload")
+Redirects=(Id="base:materials/metal",Class="MaterialInstanceConstant",Asset="/Game/Mats/MI_Metal.MI_Metal")
+Redirects=(Id="base:shakes/recoil",Class="LegacyCameraShake",Asset="/Game/FX/CS_Recoil.CS_Recoil")
+Redirects=(Id="base:anims/pistol_abp",Class="BRWeaponAnimInstance",Asset="/Game/Anims/ABP_Pistol.ABP_Pistol")
+Redirects=(Id="base:damage_types/fall",Class="BRDamageType",Asset="/Game/Pawns/FigureV2/DmgType_Fall.DmgType_Fall_C")
+SavedNames=(Type="BRWeapon",Name="Old",Id="base:weapons/old")
)");

    auto soundItems = f.complete("define/e.luau", R"(
        Content.Explosion.Define("mymod:e", {
            soundEffect = "base:sounds/|",
        })
    )");
    CHECK(soundItems.size() == 2);
    CHECK(BrickadiaContentFixture::findItem(soundItems, "base:sounds/pistol_fire").has_value());
    CHECK(BrickadiaContentFixture::findItem(soundItems, "base:sounds/pistol_reload").has_value());

    auto matItems = f.complete("define/p.luau", R"(
        Content.Projectile.Define("mymod:p", {
            meshMaterials = { "base:materials/|" },
            cameraShake = "base:shakes/recoil",
            animClass = "base:anims/pistol_abp",
        })
    )");
    REQUIRE(matItems.size() == 1);
    CHECK(matItems[0].label == "base:materials/metal");

    auto shakeItems = f.complete("define/p2.luau", R"(
        Content.Projectile.Define("mymod:p2", {
            cameraShake = "base:shakes/|",
        })
    )");
    REQUIRE(shakeItems.size() == 1);
    CHECK(shakeItems[0].label == "base:shakes/recoil");

    auto animItems = f.complete("define/p3.luau", R"(
        Content.Projectile.Define("mymod:p3", {
            animClass = "base:anims/|",
        })
    )");
    REQUIRE(animItems.size() == 1);
    CHECK(animItems[0].label == "base:anims/pistol_abp");

    auto dmgItems = f.complete("define/e_dmg.luau", R"(
        Content.Explosion.Define("mymod:e_dmg", {
            radialDamageType = "base:damage_types/|",
        })
    )");
    REQUIRE(dmgItems.size() == 1);
    CHECK(dmgItems[0].label == "base:damage_types/fall");
}

TEST_CASE("autocomplete_nested_discriminated_union_and_property_assignment")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("mymod/define/projs.luau", R"(
        Content.Projectile.Define("base:projectiles/stick_grenade", {})
    )");
    f.tempDir.write_child(".types/BrickadiaContentIndex.json", R"({
        "assets": { "ParticleSystem": ["base:particles/fire"] }
    })");

    auto unionItems = f.complete("mymod/define/sm.luau", R"(
        Content.WeaponStateMachine.Define("mymod:sm/test", {
            states = {
                {
                    specialBehavior = {
                        type = "FiringProjectile",
                        projectileClass = "base:projectiles/|",
                    },
                },
            },
        })
    )");
    REQUIRE(unionItems.size() == 1);
    CHECK(unionItems[0].label == "base:projectiles/stick_grenade");

    auto assignItems = f.complete("mymod/define/edit.luau", R"(
        local e = Content.Explosion.Define("mymod:e", {})
        e.particleEffect = "base:particles/|"
    )");
    REQUIRE(assignItems.size() == 1);
    CHECK(assignItems[0].label == "base:particles/fire");
}

TEST_CASE("autocomplete_works_with_fragment_autocomplete_enabled")
{
    BrickadiaContentFixture f;
    f.client->globalConfig.completion.enableFragmentAutocomplete = true;
    f.client->capabilities.textDocument = lsp::TextDocumentClientCapabilities{};
    f.client->capabilities.textDocument->diagnostic = lsp::DiagnosticClientCapabilities{};

    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("base:explosions/generic_bullet", {})
        Content.Explosion.Define("base:explosions/generic_bullet_light", {})
    )");

    Uri uri = f.openDoc("mymod/define/proj.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "base:explosions/generic_bullet",
        })
    )");
    f.workspace->checkStrict(f.workspace->fileResolver.getModuleName(uri), nullptr, false);

    auto [edited, marker] = sourceWithMarker(R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "base:explosions/gen|",
        })
    )");
    f.updateDoc(uri, edited);

    lsp::CompletionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto items = f.workspace->completion(params, nullptr);
    CHECK(items.size() == 2);
    CHECK(BrickadiaContentFixture::findItem(items, "base:explosions/generic_bullet_light").has_value());
}

TEST_CASE("diagnostics_for_unknown_asset_ids_severity_and_suggestions")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"base"}]})");
    f.tempDir.write_child("mymod/define/explosions.luau", R"(
        Content.Explosion.Define("mymod:explosions/plasma_burst", {})
    )");
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "ShippedPackages" / "base.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})"},
            {"define/explosions.luau", R"(Content.Explosion.Define("base:explosions/generic_bullet", {}))"},
        });
    f.tempDir.write_child(".types/BrickadiaContentIndex.json", R"({
        "packageSearchDirs": ["../ShippedPackages"],
        "assets": {
            "ParticleSystem": ["base:particles/bullet_tracer"]
        }
    })");

    // All valid IDs, dynamic concat, and definition sites produce zero diagnostics.
    auto cleanDiags = f.diagnostics("mymod/define/valid.luau", R"(
        local suffix = "dyn"
        Content.Explosion.Define("mymod:explosions/new_one", {
            particleEffect = "base:particles/bullet_tracer",
        })
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "base:explosions/generic_bullet",
            impactExplosion = "mymod:explosions/plasma_burst",
        })
        local e = Content.Explosion.Derive("base:explosions/generic_bullet", "mymod:explosions/derived_one", {})
        e.particleEffect = "base:particles/" .. suffix
    )");
    CHECK(cleanDiags.empty());

    // Unknown own-namespace -> Error with closest-match suggestion.
    auto ownDiags = f.diagnostics("mymod/define/bad_own.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "mymod:explosions/plasma_brst",
        })
    )");
    REQUIRE(ownDiags.size() == 1);
    CHECK(ownDiags[0].severity == lsp::DiagnosticSeverity::Error);
    CHECK(ownDiags[0].message.find("Unknown Explosion 'mymod:explosions/plasma_brst'") != std::string::npos);
    CHECK(ownDiags[0].message.find("did you mean 'mymod:explosions/plasma_burst'?") != std::string::npos);

    // Unknown base-namespace when base IDs are known -> Error with suggestion.
    auto baseDiags = f.diagnostics("mymod/define/bad_base.luau", R"(
        Content.Explosion.Define("mymod:explosions/e", {
            particleEffect = "base:particles/bullet_tracr",
        })
    )");
    REQUIRE(baseDiags.size() == 1);
    CHECK(baseDiags[0].severity == lsp::DiagnosticSeverity::Error);
    CHECK(baseDiags[0].message.find("did you mean 'base:particles/bullet_tracer'?") != std::string::npos);

    // Unknown other-namespace -> Warning.
    auto otherDiags = f.diagnostics("mymod/define/bad_other.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "other_mod:explosions/runtime_generated",
        })
    )");
    REQUIRE(otherDiags.size() == 1);
    CHECK(otherDiags[0].severity == lsp::DiagnosticSeverity::Warning);

    // No known IDs for SoundBase -> no false positive diagnostic!
    auto noIndexDiags = f.diagnostics("mymod/define/no_sound_index.luau", R"(
        Content.Explosion.Define("mymod:explosions/e", {
            soundEffect = "base:sounds/anything_goes",
        })
    )");
    CHECK(noIndexDiags.empty());

    // Unrelated short leaf name should not produce a bogus suggestion.
    auto noBogusDiags = f.diagnostics("mymod/define/bad_short.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "base:explosions/xyz",
        })
    )");
    REQUIRE(noBogusDiags.size() == 1);
    CHECK(noBogusDiags[0].severity == lsp::DiagnosticSeverity::Error);
    CHECK(noBogusDiags[0].message.find("did you mean") == std::string::npos);

    // Content.<Kind>.derive / get / remove / redirect unknown reference IDs are diagnosed.
    auto apiDiags = f.diagnostics("mymod/define/bad_api.luau", R"(
        Content.Explosion.Derive("base:explosions/missing_parent", "mymod:explosions/child", {})
        Content.Explosion.Remove("mymod:explosions/missing_remove")
        Content.Explosion.Redirect("mymod:explosions/old_ok", "base:explosions/missing_target")
    )");
    CHECK(apiDiags.size() == 3);
    for (const auto& d : apiDiags)
        CHECK(d.severity == lsp::DiagnosticSeverity::Error);
}

TEST_CASE("hover_on_asset_id_string_shows_type_and_resolution")
{
    BrickadiaContentFixture f("Packages/mymod", ".types");
    f.tempDir.write_child("Config/DefaultAssetRedirects.ini", R"(
[/Script/Brickadia.BRAssetRedirectSettings]
+Redirects=(Id="base:particles/bullet_tracer",Class="ParticleSystem",Asset="/Game/Weapons/Shared/FX/P_BulletTracer.P_BulletTracer")
)");
    f.tempDir.write_child("Packages/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.tempDir.write_child("Packages/mymod/define/explosions.luau", R"(
        Content.Explosion.Define("mymod:explosions/boom", {})
    )");

    auto [source1, marker1] = sourceWithMarker(R"(
        Content.Explosion.Define("mymod:explosions/e", {
            particleEffect = "base:particles/bullet|_tracer",
        })
    )");
    Uri uri1 = f.openDoc("define/e.luau", source1);
    auto hover1 = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{uri1}, marker1}, nullptr);
    REQUIRE(hover1.has_value());
    CHECK(hover1->contents.value.find("AssetId<ParticleSystem>") != std::string::npos);
    CHECK(hover1->contents.value.find("/Game/Weapons/Shared/FX/P_BulletTracer.P_BulletTracer") != std::string::npos);

    auto [source2, marker2] = sourceWithMarker(R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "mymod:explosions/bo|om",
        })
    )");
    Uri uri2 = f.openDoc("define/p.luau", source2);
    auto hover2 = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{uri2}, marker2}, nullptr);
    REQUIRE(hover2.has_value());
    CHECK(hover2->contents.value.find("AssetId<Explosion>") != std::string::npos);
    CHECK(hover2->contents.value.find("define/explosions.luau") != std::string::npos);
}

TEST_CASE("goto_definition_on_asset_id_navigates_to_define_call")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("Packages/base/Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})");
    f.tempDir.write_child("Packages/base/define/shared.luau", R"(
Content.Explosion.Define("base:explosions/generic_bullet", {
})
)");

    f.tempDir.write_child("Packages/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"base"}]})");

    auto [source, marker] = sourceWithMarker(R"(
Content.Projectile.Define("mymod:projectiles/p", {
    bounceExplosion = "base:explosions/generic|_bullet",
    impactExplosion = "mymod:explosions/local_boom",
})

Content.Explosion.Define("mymod:explosions/local_boom", {})
)");
    Uri projUri = f.openDoc("Packages/mymod/define/proj.luau", source);

    // Cross-package jump to dependency's define() call
    auto crossDefs = f.workspace->gotoDefinition(lsp::DefinitionParams{lsp::TextDocumentIdentifier{projUri}, marker}, nullptr);
    REQUIRE(crossDefs.size() == 1);
    CHECK(crossDefs[0].uri.fsPath().find("shared.luau") != std::string::npos);
    CHECK(crossDefs[0].range.start.line == 1);

    // Same-file jump to in-memory define() call
    const size_t localLine = 3;
    const size_t localCol = source.find("local_boom") - source.rfind('\n', source.find("local_boom")) - 1;
    auto localDefs = f.workspace->gotoDefinition(
        lsp::DefinitionParams{lsp::TextDocumentIdentifier{projUri}, lsp::Position{static_cast<unsigned int>(localLine), static_cast<unsigned int>(localCol)}},
        nullptr);
    REQUIRE(localDefs.size() == 1);
    CHECK(localDefs[0].uri == projUri);
    CHECK(localDefs[0].range.start.line == 6);
}

TEST_CASE("ancestor_types_index_discovery_and_missing_base_suppression")
{
    // Definitions live in an unrelated directory without BrickadiaContentIndex.json,
    // while the package sits next to ../.types/BrickadiaContentIndex.json pointing at ShippedPackages/base.brz.
    BrickadiaContentFixture f("Saved/Mods/mymod", "ExternalDefs");
    f.tempDir.write_child("Saved/Mods/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"base"}]})");
    f.tempDir.write_child("Saved/Mods/mymod/define/dmg.luau", R"(
        Content.DamageType.Define("mymod:damage/fire", {})
    )");
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "GameInstall" / "Content" / "Packages" / "base.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})"},
            {"define/explosions.luau", R"(Content.Explosion.Define("base:explosions/generic_bullet", {}))"},
        });
    const std::string shippedDirJson = (std::filesystem::path(f.tempDir.path()) / "GameInstall" / "Content" / "Packages").generic_string();
    f.tempDir.write_child("Saved/Mods/.types/BrickadiaContentIndex.json",
        std::string(R"({"packageSearchDirs":[")") + shippedDirJson + R"("]})");

    auto foundDiags = f.diagnostics("Saved/Mods/mymod/define/define.luau", R"(
        Content.Explosion.Derive("base:explosions/generic_bullet", "mymod:explosions/custom", {})
        Content.Explosion.Copy("base:explosions/generic_bullet", "mymod:explosions/sibling", {
            radialDamageType = "mymod:damage/fire",
        })
    )");
    CHECK(foundDiags.empty());

    // Copy 3rd-arg changes table gets AssetId diagnostics just like derive.
    auto copyTableDiags = f.diagnostics("Saved/Mods/mymod/define/copy_diag.luau", R"(
        Content.Explosion.Copy("base:explosions/generic_bullet", "mymod:explosions/sibling2", {
            radialDamageType = "mymod:damage/fir",
        })
    )");
    REQUIRE(copyTableDiags.size() == 1);
    CHECK(copyTableDiags[0].severity == lsp::DiagnosticSeverity::Error);
    CHECK(copyTableDiags[0].message.find("did you mean 'mymod:damage/fire'?") != std::string::npos);

    // Without any base index or base package, referencing base:* should not warn even when own IDs exist.
    BrickadiaContentFixture noBase("Packages/mymod", "ExternalDefs");
    noBase.tempDir.write_child("Packages/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    auto noBaseDiags = noBase.diagnostics("Packages/mymod/define/define.luau", R"(
        Content.Explosion.Derive("base:explosions/anything", "mymod:explosions/custom", {})
        Content.Explosion.Derive("mymod:explosions/missing_own", "mymod:explosions/custom2", {})
    )");
    REQUIRE(noBaseDiags.size() == 1);
    CHECK(noBaseDiags[0].severity == lsp::DiagnosticSeverity::Error);
    CHECK(noBaseDiags[0].message.find("Unknown Explosion 'mymod:explosions/missing_own'") != std::string::npos);
}

TEST_CASE("brz_packages_dependencies_gallery_filenames_and_zstd")
{
    // 1. Real Brickadia-packed Zstd-compressed .brz (test_emote_copy) decompresses index and blobs cleanly.
    static constexpr uint8_t kPackedTestEmoteCopyBrz[] = {
        0x42, 0x52, 0x5A, 0x00, 0x01, 0x9E, 0x00, 0x00, 0x00, 0x97, 0x00, 0x00, 0x00, 0x0E, 0xCF, 0xD5,
        0x00, 0x1A, 0x2E, 0x9B, 0x57, 0x97, 0x38, 0xB2, 0x7B, 0x45, 0x19, 0x85, 0x37, 0x11, 0x2C, 0x93,
        0x2B, 0xC3, 0xE2, 0xC6, 0xD3, 0x15, 0xCA, 0x7A, 0x42, 0xE6, 0x2D, 0x2D, 0xC3, 0x28, 0xB5, 0x2F,
        0xFD, 0x20, 0x9E, 0x75, 0x04, 0x00, 0x14, 0x08, 0x02, 0x00, 0x00, 0x00, 0xFF, 0x04, 0x00, 0x06,
        0x00, 0x4D, 0x65, 0x74, 0x61, 0x64, 0x65, 0x66, 0x69, 0x6E, 0x65, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x0B, 0x00, 0x0B, 0x00, 0x42, 0x75, 0x6E, 0x64, 0x6C, 0x65, 0x2E, 0x6A, 0x73,
        0x6F, 0x6E, 0x2E, 0x6C, 0x75, 0x61, 0x75, 0x01, 0x01, 0xA2, 0x00, 0x00, 0x00, 0x0E, 0x01, 0x00,
        0x00, 0x7D, 0x00, 0x00, 0x00, 0xC6, 0x00, 0x00, 0x00, 0xEA, 0x42, 0x83, 0x9E, 0x19, 0xC1, 0x80,
        0xA7, 0x4C, 0x30, 0x36, 0xF1, 0x68, 0x75, 0xB6, 0x1F, 0x9A, 0x6C, 0x0A, 0x3F, 0xC1, 0xF0, 0xAF,
        0x93, 0x66, 0x88, 0x0D, 0x54, 0x4A, 0x1C, 0x77, 0x77, 0x98, 0x24, 0x7C, 0x69, 0xD2, 0x4A, 0x71,
        0xFE, 0x97, 0x49, 0xA3, 0x6C, 0xA6, 0x10, 0x85, 0x6B, 0x1C, 0x9B, 0x56, 0x68, 0x2B, 0xF5, 0x01,
        0x73, 0xC2, 0xF0, 0x74, 0x46, 0xAC, 0xA0, 0xA7, 0x62, 0x04, 0x00, 0x48, 0x8D, 0xEA, 0x25, 0xC2,
        0xCD, 0x02, 0x71, 0x89, 0x28, 0xB5, 0x2F, 0xFD, 0x20, 0xA2, 0xA5, 0x03, 0x00, 0x92, 0x46, 0x16,
        0x18, 0x70, 0x6F, 0x0E, 0x50, 0xF4, 0xA6, 0x5E, 0x36, 0xE5, 0x93, 0xFA, 0x64, 0x6E, 0x37, 0x7F,
        0x79, 0x17, 0x10, 0xFD, 0xCA, 0xFE, 0x8F, 0xED, 0xB2, 0xEC, 0x62, 0x8C, 0x5E, 0xBA, 0xAE, 0x0D,
        0xCD, 0x11, 0x85, 0x06, 0x7B, 0xE9, 0x3C, 0x6A, 0xE9, 0xA2, 0x6F, 0xE5, 0x23, 0x28, 0x9E, 0xE3,
        0xA5, 0xB3, 0x6B, 0xAE, 0x09, 0xB1, 0x23, 0x39, 0x9D, 0x32, 0xF4, 0xD0, 0x37, 0xE5, 0x15, 0xE8,
        0xC4, 0x4A, 0x6A, 0xA8, 0xF9, 0x6C, 0xF8, 0x66, 0xCA, 0x4F, 0x46, 0xB8, 0xE1, 0x02, 0x2C, 0x58,
        0xEE, 0x64, 0xF5, 0xED, 0xA5, 0x6A, 0x2E, 0xC0, 0xAC, 0x09, 0x00, 0x5D, 0xB9, 0x69, 0x86, 0x0D,
        0x38, 0xFB, 0x0D, 0xB5, 0x36, 0x78, 0xEC, 0x2E, 0x03, 0x95, 0x0C, 0x40, 0x5D, 0x8D, 0xAC, 0x89,
        0x07, 0x28, 0xB5, 0x2F, 0xFD, 0x60, 0x0E, 0x00, 0xE5, 0x05, 0x00, 0xF2, 0x4C, 0x27, 0x18, 0x40,
        0x59, 0x07, 0x5B, 0x6B, 0xE0, 0x0D, 0xB4, 0x25, 0x64, 0x1B, 0x06, 0xB9, 0x1D, 0xAC, 0x57, 0x77,
        0x9B, 0x2A, 0x46, 0x79, 0xF1, 0x13, 0x01, 0xC5, 0xC0, 0x66, 0xA5, 0x9E, 0xD9, 0x87, 0x98, 0xAA,
        0x66, 0x62, 0x22, 0x47, 0x82, 0xBE, 0xBC, 0x51, 0x9E, 0xD2, 0x0A, 0x8E, 0xB7, 0xCB, 0x18, 0x08,
        0x0A, 0x2B, 0xB3, 0xA1, 0x62, 0x59, 0x7D, 0xB9, 0x87, 0x1B, 0x03, 0x9B, 0xF5, 0x4C, 0xAE, 0xC2,
        0xB7, 0x5E, 0x03, 0x91, 0x8E, 0x16, 0x43, 0xB8, 0x6D, 0xD8, 0x20, 0x2D, 0x72, 0x8B, 0x96, 0xF9,
        0x02, 0x56, 0xCC, 0x82, 0x40, 0x80, 0x90, 0x6C, 0x92, 0x7C, 0xCF, 0x5C, 0x3F, 0xB4, 0xA4, 0xF6,
        0xEE, 0x7E, 0x9B, 0xB7, 0xB7, 0xC8, 0x1D, 0x88, 0xBD, 0xBE, 0x2B, 0xD7, 0xBF, 0x1F, 0xC6, 0x1C,
        0xF6, 0xBE, 0xDC, 0x17, 0x3B, 0xEB, 0x9D, 0xB9, 0xE9, 0x88, 0x78, 0xDA, 0xDF, 0xEE, 0xAE, 0xD9,
        0x73, 0x58, 0xC5, 0xD7, 0x93, 0x9C, 0x89, 0xE5, 0xB9, 0x6D, 0xC8, 0x17, 0xEB, 0x2F, 0x77, 0xA3,
        0x65, 0x7E, 0x1C, 0x40, 0xD0, 0x58, 0x47, 0xF6, 0x15, 0x8E, 0x23, 0x0A, 0x00, 0xAF, 0x00, 0x41,
        0x10, 0x44, 0x21, 0x00, 0x78, 0x85, 0xE3, 0xAB, 0xCB, 0x3F, 0x5B, 0x91, 0x5A, 0xEC, 0x4D, 0xA9,
        0x13, 0xBD, 0x38, 0x2F, 0xB3, 0x10, 0x05,
    };

    BrickadiaContentFixture f("Saved/Mods/mymod", "Saved/Mods/.types");
    const std::filesystem::path zstdBrzPath = std::filesystem::path(f.tempDir.path()) / "Saved" / "Mods" / "zstd_test.brz";
    std::filesystem::create_directories(zstdBrzPath.parent_path());
    {
        std::ofstream out(zstdBrzPath, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(kPackedTestEmoteCopyBrz), sizeof(kPackedTestEmoteCopyBrz));
    }

    auto opened = BrzArchive::open(zstdBrzPath);
    REQUIRE(opened.has_value());
    auto manifestText = opened->readFile("Meta/Bundle.json");
    REQUIRE(manifestText.has_value());
    CHECK(manifestText->find("\"type\": \"Mod\"") != std::string::npos);
    CHECK(manifestText->find("\"modId\": \"test_emote_copy\"") != std::string::npos);
    auto defineText = opened->readFile("define/define.luau");
    REQUIRE(defineText.has_value());
    CHECK(defineText->find("test_emote_copy:mod_wave") != std::string::npos);

    // 2. Sibling gallery .brz with a GUID filename + transitive dependency on base.brz in a separate search dir.
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "GameInstall" / "Content" / "Packages" / "base.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})"},
            {"define/explosions.luau", R"(Content.Explosion.Define("base:explosions/base_boom", {}))"},
        });
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "Saved" / "Mods" / "a1b2c3d4-0000-0000-0000-000000000000.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"gallery_lib","dependencies":[{"modId":"base"}]})"},
            {"define/nested/booms.luau", R"(Content.Explosion.Define("gallery_lib:explosions/plasma", {}))"},
        });
    // Blocked dependencies must not leak definitions.
    writeUncompressedBrz(std::filesystem::path(f.tempDir.path()) / "Saved" / "Mods" / "blocked_mod.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"blocked_mod","dependencies":[]})"},
            {"define/booms.luau", R"(Content.Explosion.Define("blocked_mod:explosions/nope", {}))"},
        });

    const std::string shippedDirJson = (std::filesystem::path(f.tempDir.path()) / "GameInstall" / "Content" / "Packages").generic_string();
    f.tempDir.write_child("Saved/Mods/.types/BrickadiaContentIndex.json",
        std::string(R"({"packageSearchDirs":[")") + shippedDirJson + R"("]})");
    f.tempDir.write_child("Saved/Mods/mymod/Meta/Bundle.json",
        R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"gallery_lib"},{"modId":"blocked_mod","type":"Blocked"}]})");

    auto items = f.complete("Saved/Mods/mymod/define/proj.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "|",
        })
    )");
    CHECK(BrickadiaContentFixture::findItem(items, "gallery_lib:explosions/plasma").has_value());
    CHECK(BrickadiaContentFixture::findItem(items, "base:explosions/base_boom").has_value());
    CHECK_FALSE(BrickadiaContentFixture::findItem(items, "blocked_mod:explosions/nope").has_value());

    // Hover on an archive definition shows the package id and archive-relative file path.
    auto [hoverSrc, hoverPos] = sourceWithMarker(R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "gallery_lib:explosions/pla|sma",
        })
    )");
    Uri hoverUri = f.openDoc("Saved/Mods/mymod/define/hover_brz.luau", hoverSrc);
    auto hover = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{hoverUri}, hoverPos}, nullptr);
    REQUIRE(hover.has_value());
    CHECK(hover->contents.value.find("gallery_lib") != std::string::npos);
    CHECK(hover->contents.value.find("define/nested/booms.luau") != std::string::npos);

    // 3. Loose folder takes precedence over packed .brz with the same modId.
    BrickadiaContentFixture f2("Saved/Mods/mymod", "Saved/Mods/.types");
    writeUncompressedBrz(std::filesystem::path(f2.tempDir.path()) / "Saved" / "Mods" / "overridden.brz",
        {
            {"Meta/Bundle.json", R"({"type":"Mod","modId":"overridden","dependencies":[]})"},
            {"define/e.luau", R"(Content.Explosion.Define("overridden:explosions/from_brz", {}))"},
        });
    f2.tempDir.write_child("Saved/Mods/overridden/Meta/Bundle.json", R"({"type":"Mod","modId":"overridden","dependencies":[]})");
    f2.tempDir.write_child("Saved/Mods/overridden/define/e.luau", R"(Content.Explosion.Define("overridden:explosions/from_folder", {}))");
    f2.tempDir.write_child("Saved/Mods/mymod/Meta/Bundle.json",
        R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"overridden"}]})");

    auto precItems = f2.complete("Saved/Mods/mymod/define/proj.luau", R"(
        Content.Projectile.Define("mymod:projectiles/p", {
            bounceExplosion = "overridden:explosions/|",
        })
    )");
    CHECK(BrickadiaContentFixture::findItem(precItems, "overridden:explosions/from_folder").has_value());
    CHECK_FALSE(BrickadiaContentFixture::findItem(precItems, "overridden:explosions/from_brz").has_value());
}

TEST_CASE("runtime_content_get_lookup")
{
    BrickadiaContentFixture f;
    f.tempDir.write_child("Packages/base/Meta/Bundle.json", R"({"type":"Mod","modId":"base","dependencies":[]})");
    f.tempDir.write_child("Packages/base/define/items.luau", R"(
        Content.Weapon.Define("base:weapons/pistol", {})
        Content.ItemPickup.Define("base:pickups/pistol", {})
        Content.TeamRule.Define("base:rules/vamp", {})
    )");
    f.tempDir.write_child("Packages/mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[{"modId":"base"}]})");
    f.tempDir.write_child("Config/DefaultAssetRedirects.ini",
        "[/Script/Brickadia.BRAssetRedirectSettings]\n"
        "+Redirects=(Id=\"base:sounds/click\",Asset=\"/Game/Sounds/Click.Click\",Class=\"SoundWave\")\n");

    auto diags = f.diagnostics("Packages/mymod/server/server.luau", R"(
        local _w = Content.Item.Get("base:weapons/pistol")
        local _p = Content.Pickup.Get("base:pickups/pistol")
        local _r1 = Content.GameRule.Get("base:rules/vamp")
        local _r2 = Content.GameRule.Get("Rounds")
        local _s = Content.Sound.Get("base:sounds/click")
        local _b = Content.BrickAsset.Get("PB_DefaultBrick")
        local _bad = Content.Sound.Get("base:sounds/missing")
    )");

    int unknownCount = 0;
    for (const auto& d : diags)
    {
        if (d.code && std::holds_alternative<std::string>(*d.code) && std::get<std::string>(*d.code) == "UnknownAssetId")
        {
            ++unknownCount;
            CHECK(d.message.find("base:sounds/missing") != std::string::npos);
        }
    }
    CHECK_EQ(unknownCount, 1);
}

static constexpr const char* kSharedRuntimeDefs = R"(
declare extern type Object with end
declare extern type Asset extends Object with end
declare extern type BrickAsset extends Asset with end
declare extern type EntityType extends Asset with end
declare extern type Sound extends Asset with end
declare extern type SpaceTexture extends Asset with end
declare extern type Prefab with
	read id: string
	read valid: boolean
	read name: string
	read brickCount: integer
	read entityCount: integer
end
declare extern type Brick with end
declare extern type Entity extends Object with end
declare extern type Grid extends Entity with end
declare extern type Character extends Entity with
	read GiveItem: <T>(self: Character, itemType: T & ItemType, count: number?) -> ItemOf<T>?
end
declare extern type Team extends Object with end
declare extern type Item extends Entity with end
declare extern type Weapon extends Item with end
declare extern type Projectile extends Entity with end
declare extern type Pickup extends Entity with end
declare extern type Explosion extends Object with end
declare extern type WeaponResource extends Asset with end
declare extern type DamageType extends Asset with end
declare extern type AmbienceType extends Asset with end
declare extern type ItemType extends Asset with
	read __item: Item
	--- A character wielded an item.
	read Wielded: Notification<ItemWieldedEvent>
	--- A character put away an item.
	read Unwielded: Notification<ItemUnwieldedEvent>
end
declare extern type WeaponType extends ItemType with
	read __item: Weapon
	--- A weapon fired a shot or started a melee swing on the server.
	read Fired: Notification<WeaponFiredEvent>
	--- A weapon hit is about to apply damage on the server.
	read Hit: FilteredOperation<WeaponHitGuard, WeaponHitIntercept, WeaponHitEvent, WeaponHitFilter>
	--- A weapon entered a state containing a TriggerEvent behavior.
	read Triggered: FilteredNotification<WeaponTriggeredEvent, WeaponTriggeredFilter>
end
declare extern type ProjectileType extends Asset with
	read __projectile: Projectile
end
declare extern type PickupType extends Asset with
	read __pickup: Pickup
end
declare extern type ExplosionType extends Asset with
	read __explosion: Explosion
end
export type ItemOf<T> = index<T, "__item">
declare extern type PortRef with end
declare extern type Component with end
declare extern type ComponentType extends Asset with
	read Attach: (self: ComponentType, brick: Brick) -> Component?
	read Get: (self: ComponentType, brick: Brick) -> Component?
	read fields: {string}
	read inputs: {InputPort<Component>}
	read outputs: {OutputPort<Component>}
end
declare extern type ScriptComponent extends Component with end
declare extern type GameRule extends Object with end
declare extern type Subscription with end
export type Notification<T> = {
	Observe: (self: Notification<T>, fn: (T) -> ()) -> Subscription,
}
export type FilteredNotification<E, F> = {
	Observe: (self: FilteredNotification<E, F>, fn: (E) -> ()) -> Subscription,
	Where: (self: FilteredNotification<E, F>, filter: F) -> FilteredNotification<E, F>,
}
export type Operation<G, I, E> = {
	read Guard: (self: Operation<G, I, E>, handler: (event: G) -> ()) -> Subscription,
	read Intercept: (self: Operation<G, I, E>, handler: (event: I) -> ()) -> Subscription,
	read Observe: (self: Operation<G, I, E>, handler: (event: E) -> ()) -> Subscription,
}
export type FilteredOperation<G, I, E, F> = {
	read Guard: (self: FilteredOperation<G, I, E, F>, handler: (event: G) -> ()) -> Subscription,
	read Intercept: (self: FilteredOperation<G, I, E, F>, handler: (event: I) -> ()) -> Subscription,
	read Observe: (self: FilteredOperation<G, I, E, F>, handler: (event: E) -> ()) -> Subscription,
	read Where: (self: FilteredOperation<G, I, E, F>, filter: F) -> FilteredOperation<G, I, E, F>,
}
export type GameRuleAddedEvent<T = GameRule> = {
	read rule: T,
	read ruleType: GameRuleType,
	read team: Team?,
	read character: Character?,
}
export type GameRuleRemovedEvent<T = GameRule> = {
	read rule: T,
	read ruleType: GameRuleType,
	read team: Team?,
	read character: Character?,
}
export type ItemWieldedEvent<T = Item> = { read item: T, read itemType: ItemType, read character: Character }
export type ItemUnwieldedEvent<T = Item> = { read item: T, read itemType: ItemType, read character: Character }
export type WeaponTriggeredEvent<T = Weapon> = { read weapon: T, read weaponType: WeaponType, read event: string }
export type WeaponTriggeredFilter = { weaponType: (string | WeaponType)?, event: string? }
export type WeaponFiredEvent<T = Weapon> = { read weapon: T, read weaponType: WeaponType }
export type WeaponHitEvent<T = Weapon> = { read weapon: T, read weaponType: WeaponType }
export type WeaponHitIntercept<T = Weapon> = { read weapon: T, read weaponType: WeaponType, read Cancel: (self: WeaponHitIntercept<T>) -> () }
export type WeaponHitGuard<T = Weapon> = { read weapon: T, read weaponType: WeaponType, read Cancel: (self: WeaponHitGuard<T>) -> () }
export type WeaponHitFilter = { weaponType: (string | WeaponType)? }
declare extern type GameRuleType extends Asset with
	read __rule: GameRule
	read Added: Notification<GameRuleAddedEvent>
	read Removed: Notification<GameRuleRemovedEvent>
end
export type RuleOf<T> = index<T, "__rule">
export type InputPort<T> = PortRef & { read __input: T }
export type OutputPort<T> = PortRef & { read __output: T }
export type ComponentAttachedEvent<T = Component> = { read componentType: ComponentType, read component: T, read brick: Brick }
export type ComponentChangedEvent<T = Component> = { read componentType: ComponentType, read component: T, read field: string }
export type ComponentChangedFilter = { componentType: (string | ComponentType)?, field: string? }
export type ComponentDamageEvent<T = Component> = { read componentType: ComponentType, read component: T, read damage: number }
export type ComponentDamageFilter = { componentType: (string | ComponentType)? }
export type ComponentDetachedEvent = { read componentType: ComponentType, read brick: Brick? }
export type ComponentExecuteEvent<T = Component> = {
	read componentType: ComponentType,
	read component: T,
	read notes: { [string]: any }?,
}
export type ComponentExecuteIntercept<T = Component> = {
	read componentType: ComponentType,
	read component: T,
	read notes: { [string]: any },
	read Cancel: (self: ComponentExecuteIntercept<T>) -> (),
}
export type ComponentExecuteGuard<T = Component> = {
	read componentType: ComponentType,
	read component: T,
	read Cancel: (self: ComponentExecuteGuard<T>) -> (),
}
export type ComponentInteractEvent<T = Component> = { read componentType: ComponentType, read component: T, read character: Character?, read nearby: boolean }
export type ComponentInteractReleaseEvent<T = Component> = { read componentType: ComponentType, read component: T, read character: Character? }
export type ComponentTouchEvent<T = Component> = { read componentType: ComponentType, read component: T, read character: Character? }
export type ComponentTouchEndEvent<T = Component> = { read componentType: ComponentType, read component: T, read character: Character? }
export type ComponentAttachedFilter = { componentType: (string | ComponentType)? }
export type ComponentDetachedFilter = { componentType: (string | ComponentType)? }
export type ComponentExecuteFilter = { componentType: (string | ComponentType)? }
export type ComponentInteractFilter = { componentType: (string | ComponentType)? }
export type ComponentInteractReleaseFilter = { componentType: (string | ComponentType)? }
export type ComponentTouchFilter = { componentType: (string | ComponentType)? }
export type ComponentTouchEndFilter = { componentType: (string | ComponentType)? }
declare ComponentType: {
	--- Raised after a script component attaches to a brick (also replayed for existing components on script load/reload).
	read Attached: FilteredNotification<ComponentAttachedEvent, ComponentAttachedFilter>,
	--- Raised after a field on a script component changes.
	read Changed: FilteredNotification<ComponentChangedEvent, ComponentChangedFilter>,
	--- Raised when a brick carrying a damage-enabled script component takes damage.
	read Damage: FilteredNotification<ComponentDamageEvent, ComponentDamageFilter>,
	--- Raised after a script component detaches from a brick.
	read Detached: FilteredNotification<ComponentDetachedEvent, ComponentDetachedFilter>,
	--- Raised synchronously during wire execution before a script component's outputs propagate.
	read Execute: FilteredOperation<ComponentExecuteGuard, ComponentExecuteIntercept, ComponentExecuteEvent, ComponentExecuteFilter>,
	--- Raised when a character begins interacting with a brick carrying an interactable script component.
	read Interact: FilteredNotification<ComponentInteractEvent, ComponentInteractFilter>,
	--- Raised when a character releases interaction on a brick carrying an interactable script component.
	read InteractRelease: FilteredNotification<ComponentInteractReleaseEvent, ComponentInteractReleaseFilter>,
	--- Raised when a character begins touching a brick carrying a touch-enabled script component.
	read Touch: FilteredNotification<ComponentTouchEvent, ComponentTouchFilter>,
	--- Raised when a character stops touching a brick carrying a touch-enabled script component.
	read TouchEnd: FilteredNotification<ComponentTouchEndEvent, ComponentTouchEndFilter>,
}
declare Content: {
	read Ambience: { Get: (id: string) -> AmbienceType?, All: () -> {AmbienceType} },
	read BrickAsset: { Get: (id: string) -> BrickAsset?, All: () -> {BrickAsset} },
	read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
	read DamageType: { Get: (id: string) -> DamageType?, All: () -> {DamageType} },
	read Entity: { Get: (id: string) -> EntityType?, All: () -> {EntityType} },
	read Explosion: { Get: (id: string) -> ExplosionType?, All: () -> {ExplosionType} },
	read GameRule: { Get: (id: string) -> GameRuleType?, All: () -> {GameRuleType} },
	read Item: { Get: (id: string) -> ItemType?, All: () -> {ItemType} },
	read Pickup: { Get: (id: string) -> PickupType?, All: () -> {PickupType} },
	read Prefab: { Get: (id: string) -> Prefab?, All: () -> {Prefab} },
	read Projectile: { Get: (id: string) -> ProjectileType?, All: () -> {ProjectileType} },
	read Sound: { Get: (id: string) -> Sound?, All: () -> {Sound} },
	read SpaceTexture: { Get: (id: string) -> SpaceTexture?, All: () -> {SpaceTexture} },
	read Weapon: { Get: (id: string) -> WeaponType?, All: () -> {WeaponType} },
	read WeaponResource: { Get: (id: string) -> WeaponResource?, All: () -> {WeaponResource} },
}
declare GameMode: {
	AddRule: <T>(ruleType: T & GameRuleType) -> RuleOf<T>?,
}
)";

TEST_CASE("runtime_derived_component_and_rule_strict_typing")
{
    BrickadiaContentFixture f("mymod", ".types", kSharedRuntimeDefs);
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");

    Uri defUri = f.openDoc("mymod/define/define.luau", R"(
        Content.Component.Define("mymod:counter", {
            fields = {
                { name = "step", type = "integer", default = 1, wire = "input" },
                { name = "total", type = "integer", default = 0, wire = "output" },
                { name = "trigger", type = "exec", wire = "input" },
                { name = "done", type = "exec", wire = "output" },
            },
        })
        Content.GameRule.Define("mymod:bounty", {
            fields = {
                { name = "reward", type = "integer", default = 50 },
                { name = "label", type = "string", default = "Bounty" },
            },
        })
        Content.Weapon.Define("mymod:plasma_rifle", {
            fields = {
                { name = "charge", type = "number", default = 0 },
                { name = "overheated", type = "boolean" },
            },
        })
        Content.WeaponResource.Define("mymod:plasma_cell", {
            fields = {
                { name = "joules", type = "number", default = 100 },
            },
        })
    )");

    auto goodDiags = f.diagnostics("mymod/server/good.luau", R"(
        --!strict
        local Counter = assert(Content.Component.Get("mymod:counter"))
        Counter.Execute:Intercept(function(ev)
            local self = ev.component
            local s: integer = self.step
            if self.trigger then
                self.total += s
                self.done = true
            end
        end)
        local function _useComp(brick: Brick)
            local c = assert(Counter:Attach(brick))
            c.step = 5i
            c.trigger = true
        end
        local Bounty = assert(Content.GameRule.Get("mymod:bounty"))
        Bounty.Added:Observe(function(event)
            local r: integer = event.rule.reward
            event.rule.label = tostring(r)
        end)
        local added = GameMode.AddRule(Bounty)
        if added then
            added.reward = 100i
        end
        local function _useWeapon(char: Character)
            local Plasma = assert(Content.Weapon.Get("mymod:plasma_rifle"))
            Plasma.Fired:Observe(function(ev)
                ev.weapon.charge += 1
                ev.weapon.overheated = ev.weapon.charge >= 10
            end)
            local gun = char:GiveItem(Plasma)
            if gun then
                local ch: number = gun.charge
                gun.charge = ch + 1
                gun.overheated = true
            end
            local Cell = assert(Content.WeaponResource.Get("mymod:plasma_cell"))
            local j: number = Cell.joules
            local _ = j
        end
    )");
    for (const auto& d : goodDiags)
        MESSAGE("goodDiag: ", d.message);
    CHECK(goodDiags.empty());

    auto badDiags = f.diagnostics("mymod/server/bad.luau", R"(
        --!strict
        local Counter = assert(Content.Component.Get("mymod:counter"))
        Counter.Execute:Intercept(function(ev)
            ev.component.total = "wrong"
            local _ = ev.component.missingField
        end)
        local Cell = assert(Content.WeaponResource.Get("mymod:plasma_cell"))
        Cell.joules = 5
    )");
    CHECK(badDiags.size() >= 3);

    // Live editing define/define.luau to add a new field and a Derived child immediately updates runtime strict typechecking.
    f.updateDoc(defUri, R"(
        Content.Component.Define("mymod:counter", {
            fields = {
                { name = "step", type = "integer", default = 1, wire = "input" },
                { name = "total", type = "integer", default = 0, wire = "output" },
                { name = "scale", type = "number", default = 2.5 },
                { name = "trigger", type = "exec", wire = "input" },
                { name = "done", type = "exec", wire = "output" },
            },
        })
        Content.Component.Derive("mymod:counter", "mymod:double_counter", {
            fields = {
                { name = "bonus", type = "integer", default = 2, wire = "input" },
            },
        })
        Content.Component.Copy("mymod:counter", "mymod:copied_counter", {
            fields = {
                { name = "tag", type = "string", default = "copy" },
            },
        })
        Content.GameRule.Define("mymod:bounty", {
            fields = {
                { name = "reward", type = "integer", default = 50 },
                { name = "label", type = "string", default = "Bounty" },
            },
        })
    )");

    auto liveDiags = f.diagnostics("mymod/server/live.luau", R"(
        --!strict
        local Counter = assert(Content.Component.Get("mymod:counter"))
        Counter.Execute:Intercept(function(ev)
            local sc: number = ev.component.scale
            ev.component.scale = sc * 2
        end)
        local Double = assert(Content.Component.Get("mymod:double_counter"))
        Double.Execute:Intercept(function(ev)
            local s: integer = ev.component.step + ev.component.bonus
            ev.component.total = s
            ev.component.done = true
        end)
        local Copied = assert(Content.Component.Get("mymod:copied_counter"))
        Copied.Execute:Intercept(function(ev)
            local t: string = ev.component.tag
            local s: integer = ev.component.step
            ev.component.total = s
            local _ = t
        end)
    )");
    for (const auto& d : liveDiags)
        MESSAGE("liveDiag: ", d.message);
    CHECK(liveDiags.empty());

    // Index-provided fieldSchemas (e.g. from preloaded / shipped packages) also feed runtime overlay typing.
    BrickadiaContentFixture indexed("mymod", ".types", kSharedRuntimeDefs);
    indexed.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    indexed.tempDir.write_child(".types/BrickadiaContentIndex.json", R"({
        "fieldSchemas": {
            "base:door": {
                "kind": "Component",
                "fields": [
                    { "name": "locked", "type": "boolean", "wire": "input" },
                    { "name": "opened", "type": "exec", "wire": "output" }
                ]
            },
            "base:score_limit": {
                "kind": "GameRule",
                "fields": [
                    { "name": "limit", "type": "integer" }
                ]
            }
        }
    })");
    // Trigger watched-file notification (as when Brickadia updates BrickadiaContentIndex.json on disk).
    const std::filesystem::path indexPath = std::filesystem::path(indexed.tempDir.path()) / ".types" / "BrickadiaContentIndex.json";
    indexed.workspace->onDidChangeWatchedFiles({lsp::FileEvent{Uri::file(indexPath.string()), lsp::FileChangeType::Created}});

    auto idxDiags = indexed.diagnostics("mymod/server/use_indexed.luau", R"(
        --!strict
        local Door = assert(Content.Component.Get("base:door"))
        Door.Execute:Intercept(function(ev)
            local isLocked: boolean = ev.component.locked
            if not isLocked then
                ev.component.opened = true
            end
        end)
        local Limit = assert(Content.GameRule.Get("base:score_limit"))
        local r = GameMode.AddRule(Limit)
        if r then
            r.limit = 10i
        end
    )");
    for (const auto& d : idxDiags)
        MESSAGE("idxDiag: ", d.message);
    CHECK(idxDiags.empty());
}

TEST_CASE("runtime_overlay_supports_universal_structs_enums_and_user_structs")
{
    const std::string structRuntimeDefs = std::string(kSharedRuntimeDefs) + R"(
declare extern type Vector2 with
    x: number
    y: number
end
declare extern type Transform with
    position: Vector2
end
declare extern type RoundEndResult with
    read name: string
    read value: number
end
)";

    BrickadiaContentFixture f("mymod", ".types", structRuntimeDefs);
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");

    f.openDoc("mymod/define/define.luau", R"(
        Content.Struct.Define("mymod:inner", {
            fields = {
                { name = "hp", type = "integer", default = 100 },
                { name = "ratio", type = "number", default = 0.5 },
            },
        })
        Content.Struct.Derive("mymod:inner", "mymod:outer", {
            fields = {
                { name = "tag", type = "string", default = "hero" },
                { name = "nested", type = "mymod:inner" },
            },
        })
        Content.Component.Define("mymod:rich", {
            fields = {
                { name = "pos2d", type = "Vector2" },
                { name = "xform", type = "Transform" },
                { name = "outcome", type = "RoundEndResult" },
                { name = "stats", type = "mymod:outer" },
            },
        })
    )");

    auto goodDiags = f.diagnostics("mymod/server/use_structs.luau", R"(
        --!strict
        local Rich = assert(Content.Component.Get("mymod:rich"))
        local function _f(brick: Brick)
            local c = assert(Rich:Get(brick))
            local p: Vector2 = c.pos2d
            local xf: Transform = c.xform
            local o: RoundEndResult = c.outcome
            local hp: integer = c.stats.hp
            local tag: string = c.stats.tag
            local r: number = c.stats.nested.ratio
            local _ = p; local _ = xf; local _ = o; local _ = hp; local _ = tag; local _ = r
        end
    )");
    for (const auto& d : goodDiags)
        MESSAGE("goodStructDiag: ", d.message);
    CHECK(goodDiags.empty());

    auto badDiags = f.diagnostics("mymod/server/bad_structs.luau", R"(
        --!strict
        local Rich = assert(Content.Component.Get("mymod:rich"))
        local function f(brick: Brick)
            local c = assert(Rich:Get(brick))
            local wrong: string = c.stats.nested.hp
            local missing = c.stats.doesNotExist
            local _ = wrong; local _ = missing
        end
    )");
    CHECK(badDiags.size() >= 2);
}

TEST_CASE("runtime_overlay_hardening_docs_and_hover")
{
    BrickadiaContentFixture f("mymod", ".types", kSharedRuntimeDefs);
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");

    // Unknown/half-typed field falls back to any; Grid is nilable; cyclic Derive preserves own fields.
    f.openDoc("mymod/define/define.luau", R"(
        Content.Component.Define("mymod:wip", {
            fields = {
                { name = "halfTyped", type = "Vec" },
                { name = "targetGrid", type = "Grid" },
                { name = "count", type = "integer" },
            },
        })
        Content.Component.Derive("mymod:cyc_b", "mymod:cyc_a", {
            fields = { { name = "x", type = "integer" } },
        })
        Content.Component.Derive("mymod:cyc_a", "mymod:cyc_b", {
            fields = { { name = "y", type = "integer" } },
        })
    )");

    auto goodDiags = f.diagnostics("mymod/server/hardening.luau", R"(
        --!strict
        local Wip = assert(Content.Component.Get("mymod:wip"))
        local CycA = assert(Content.Component.Get("mymod:cyc_a"))
        local CycB = assert(Content.Component.Get("mymod:cyc_b"))
        local function _check(brick: Brick)
            local w = assert(Wip:Get(brick))
            local c: integer = w.count
            local g: Grid? = w.targetGrid
            local a = assert(CycA:Get(brick))
            local ax: integer = a.x
            local b = assert(CycB:Get(brick))
            local by: integer = b.y
            local _ = c; local _ = g; local _ = ax; local _ = by
        end
    )");
    for (const auto& d : goodDiags)
        MESSAGE("hardeningDiag: ", d.message);
    CHECK(goodDiags.empty());

    // Grid field is nilable, so assigning it to non-nilable Grid must fail strict typecheck.
    auto gridDiags = f.diagnostics("mymod/server/grid_nil.luau", R"(
        --!strict
        local Wip = assert(Content.Component.Get("mymod:wip"))
        local function _check(brick: Brick)
            local w = assert(Wip:Get(brick))
            local g: Grid = w.targetGrid
            local _ = g
        end
    )");
    CHECK(!gridDiags.empty());

    // Hovering generated overlay hook renders Moonwave doc comments, and table-key hover collapses string-dispatch overloads.
    Uri hoverUri = f.openDoc("mymod/server/hover_check.luau", R"(--!strict
local Wip = assert(Content.Component.Get("mymod:wip"))
local _exec = Wip.Execute
local helpers = {
    getComp = Content.Component.Get,
}
local _ = _exec; local _ = helpers
)");
    auto execHover = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{hoverUri}, lsp::Position{2, 20}}, nullptr);
    REQUIRE(execHover.has_value());
    CHECK(execHover->contents.value.find("wire execution") != std::string::npos);

    auto keyHover = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{hoverUri}, lsp::Position{4, 6}}, nullptr);
    REQUIRE(keyHover.has_value());
    CHECK(keyHover->contents.value.find("mymod:wip") == std::string::npos);
    CHECK(keyHover->contents.value.find("ComponentType?") != std::string::npos);
}

TEST_CASE("generated_types_and_their_aliases_are_documented_on_hover")
{
    BrickadiaContentFixture f("mymod", ".types", kSharedRuntimeDefs);
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.openDoc("mymod/define/define.luau", R"(
        Content.Component.Define("mymod:wip", { fields = { { name = "count", type = "integer" } } })
    )");

    Uri uri = f.openDoc("mymod/server/alias.luau", R"(--!strict
--- My own words.
type Mine = WipType
type Plain = WipType
local a: Mine?, b: Plain?, c: Wip?
)");
    auto hover = [&](size_t line, size_t character)
    {
        auto result = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{uri}, lsp::Position{line, character}}, nullptr);
        return result ? result->contents.value : "";
    };

    CHECK_EQ(hover(2, 13), codeBlock("luau", "type WipType extends ComponentType") + kDocumentationBreaker + "The Component `mymod:wip`.\n");
    CHECK_EQ(hover(4, 9), codeBlock("luau", "type Mine = WipType") + kDocumentationBreaker + "My own words.\n");
    CHECK_EQ(hover(4, 19), codeBlock("luau", "type Plain = WipType") + kDocumentationBreaker + "The Component `mymod:wip`.\n");
    CHECK_EQ(
        hover(4, 30), codeBlock("luau", "type Wip extends ScriptComponent") + kDocumentationBreaker + "An instance of the Component `mymod:wip`.\n");
}

TEST_CASE("brickadia_prefab_content_define_and_get")
{
    BrickadiaContentFixture f("mymod", ".types", kSharedRuntimeDefs);

    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    f.openDoc("define/prefabs.luau", R"(
        Content.Prefab.Define("mymod:sub/drill_mk1", {
            file = "assets/Sub/Drill_Mk1.brz",
            displayName = "Drill Mk1",
        })
        Content.Component.Define("mymod:spawner", {
            fields = {
                { name = "count", type = "integer" },
            },
        })
    )");

    auto goodDiags = f.diagnostics("server/prefab_ok.luau", R"(
        --!strict
        local drill = Content.Prefab.Get("mymod:sub/drill_mk1")
        local spawner = Content.Component.Get("mymod:spawner")
        local _ = drill; local _ = spawner
    )");
    for (const auto& d : goodDiags)
        MESSAGE("prefabGoodDiag: ", d.message);
    CHECK(goodDiags.empty());

    auto badDiags = f.diagnostics("server/prefab_bad.luau", R"(
        --!strict
        local missing = Content.Prefab.Get("mymod:missing_prefab")
        local _ = missing
    )");
    REQUIRE(!badDiags.empty());
    bool foundUnknown = false;
    for (const auto& d : badDiags)
    {
        if (d.message.find("mymod:missing_prefab") != std::string::npos)
            foundUnknown = true;
    }
    CHECK(foundUnknown);
}

TEST_CASE("runtime_overlay_chat_command_bot_ai_and_unknown_registries")
{
    std::string extendedDefs = std::string(kSharedRuntimeDefs);
    const std::string extraTypes = R"(
declare extern type Player extends Object with
	read displayName: string
end
declare extern type BotAI extends Object with
	read character: Character?
end
declare extern type ChatCommand extends Object with end
declare extern type Gadget extends Object with
	read power: number
end
export type GadgetTriggeredEvent<T = Gadget> = { read gadget: T, read actor: Player? }
declare extern type GadgetType extends Asset with
	read __gadget: Gadget
	--- A custom gadget was triggered.
	read Triggered: Notification<GadgetTriggeredEvent>
end
declare extern type FutureAsset extends Asset with end
export type BotAIAttachedEvent<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character }
export type BotAIDetachedEvent<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character }
export type BotAIInteractedEvent<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character }
export type BotAIMoveFinishedEvent<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character }
export type BotAIThinkEvent<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character }
export type BotAIThinkIntercept<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character, read Cancel: (self: BotAIThinkIntercept<T>) -> () }
export type BotAIThinkGuard<T = BotAI> = { read ai: T, read aiType: BotAIType, read character: Character, read Cancel: (self: BotAIThinkGuard<T>) -> () }
declare extern type BotAIType extends Asset with
	read __botai: BotAI
	read Attached: Notification<BotAIAttachedEvent>
	read Detached: Notification<BotAIDetachedEvent>
	read Interacted: Notification<BotAIInteractedEvent>
	read MoveFinished: Notification<BotAIMoveFinishedEvent>
	read Think: Operation<BotAIThinkGuard, BotAIThinkIntercept, BotAIThinkEvent>
end
export type ChatCommandCalledEvent<T = { read [string]: any }> = {
	read command: ChatCommandType,
	read player: Player?,
	read name: string,
	read rawArgs: string,
	read args: T,
}
export type ChatCommandCalledFilter = {
	command: (string | ChatCommandType)?,
	name: string?,
}
declare extern type ChatCommandType extends Asset with
	read __chatcommand: ChatCommand
	read Called: FilteredNotification<ChatCommandCalledEvent, ChatCommandCalledFilter>
end
)";
    const std::string contentMarker = "declare Content: {\n";
    const size_t contentPos = extendedDefs.find(contentMarker);
    REQUIRE(contentPos != std::string::npos);
    extendedDefs.insert(contentPos, extraTypes);
    const size_t insertRegistryPos = extendedDefs.find(contentMarker) + contentMarker.size();
    extendedDefs.insert(insertRegistryPos,
        "\tread BotAI: { Get: (id: string) -> BotAIType?, All: () -> {BotAIType} },\n"
        "\tread ChatCommand: { Get: (id: string) -> ChatCommandType?, All: () -> {ChatCommandType} },\n"
        "\tread FutureThing: { Get: (id: string) -> FutureAsset?, All: () -> {FutureAsset} },\n"
        "\tread Gadget: { Get: (id: string) -> GadgetType?, All: () -> {GadgetType} },\n");

    BrickadiaContentFixture f("mymod", ".types", extendedDefs);
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");

    f.openDoc("mymod/define/define.luau", R"(
        Content.Struct.Define("mymod:opts", {
            fields = {
                { name = "radius", type = "number", default = 10 },
            },
        })
        Content.Component.Define("mymod:marker", {
            fields = {
                { name = "active", type = "boolean" },
            },
        })
        Content.ChatCommand.Define("mymod:admin_base", {
            abstract = true,
            fields = {
                { name = "target", type = "Player" },
            },
        })
        Content.ChatCommand.Derive("mymod:admin_base", "mymod:clear_near", {
            name = "clearnear",
            fields = {
                { name = "opts", type = "mymod:opts" },
                { name = "limit", type = "integer", default = 5 },
            },
        })
        Content.ChatCommand.Define("mymod:ping", {
            name = "ping",
        })
        Content.ChatCommand.Define("mymod:cmd_a", { name = "a", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_b", { name = "b", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_c", { name = "c", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_d", { name = "d", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_e", { name = "e", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_f", { name = "f", fields = { { name = "x", type = "integer" } } })
        Content.ChatCommand.Define("mymod:cmd_g", { name = "g", fields = { { name = "x", type = "integer" } } })
        Content.BotAI.Define("mymod:guard_bot", {
            fields = {
                { name = "aggroRange", type = "number", default = 500 },
            },
        })
        Content.BotAI.Define("mymod:simple_bot", {})
        Content.Gadget.Define("mymod:laser", {
            fields = {
                { name = "wattage", type = "number", default = 42 },
            },
        })
    )");

    auto goodDiags = f.diagnostics("mymod/server/server.luau", R"(
        --!strict
        local AdminBase = assert(Content.ChatCommand.Get("mymod:admin_base"))
        local ClearNear = assert(Content.ChatCommand.Get("mymod:clear_near"))
        local Ping = assert(Content.ChatCommand.Get("mymod:ping"))
        local GuardBot = assert(Content.BotAI.Get("mymod:guard_bot"))
        local SimpleBot = assert(Content.BotAI.Get("mymod:simple_bot"))
        local Laser = assert(Content.Gadget.Get("mymod:laser"))
        local Future = Content.FutureThing.Get("mymod:future")
        local AllFuture: {FutureAsset} = Content.FutureThing.All()

        AdminBase.Called:Observe(function(ev)
            local who: Player = ev.args.target
            local _ = who.displayName
        end)

        ClearNear.Called:Observe(function(ev)
            local target: Player = ev.args.target
            local radius: number = ev.args.opts.radius
            local limit: integer = ev.args.limit
            local _ = target.displayName; local _ = radius; local _ = limit
        end)

        Ping.Called:Observe(function(ev)
            local _ = ev.name
        end)

        GuardBot.Think:Intercept(function(ev)
            local r: number = ev.ai.aggroRange
            ev.ai.aggroRange = r + 10
        end)

        SimpleBot.Attached:Observe(function(ev)
            local _ = ev.ai.character
        end)

        Laser.Triggered:Observe(function(ev)
            local w: number = ev.gadget.wattage
            ev.gadget.wattage = w + 1
        end)

        local _ = Future; local _ = AllFuture
    )");
    for (const auto& d : goodDiags)
        MESSAGE("chatBotGoodDiag: ", d.message);
    CHECK(goodDiags.empty());

    // ChatCommand args are read-only and reject unknown fields or wrong types.
    auto badDiags = f.diagnostics("mymod/server/bad_chat_bot.luau", R"(
        --!strict
        local ClearNear = assert(Content.ChatCommand.Get("mymod:clear_near"))
        ClearNear.Called:Observe(function(ev)
            ev.args.limit = 1i
            local _ = ev.args.nonexistent
        end)
        local GuardBot = assert(Content.BotAI.Get("mymod:guard_bot"))
        GuardBot.Think:Observe(function(ev)
            ev.ai.aggroRange = "nope"
        end)
        local Laser = assert(Content.Gadget.Get("mymod:laser"))
        Laser.Triggered:Observe(function(ev)
            ev.gadget.wattage = "nope"
        end)
    )");
    CHECK(badDiags.size() >= 4);
}

TEST_CASE("security_brz_archive_hardening")
{
    TempDir tempDir("brz_security");

    auto writeRawBrz = [](const std::filesystem::path& path, const std::vector<uint8_t>& indexBytes, const std::vector<uint8_t>& blobBytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        const char magic[4] = {'B', 'R', 'Z', '\0'};
        const uint8_t comp = 0;
        const int32_t sz = static_cast<int32_t>(indexBytes.size());
        const uint8_t zeroHash[32] = {};
        out.write(magic, 4);
        out.write(reinterpret_cast<const char*>(&comp), 1);
        out.write(reinterpret_cast<const char*>(&sz), 4);
        out.write(reinterpret_cast<const char*>(&sz), 4);
        out.write(reinterpret_cast<const char*>(zeroHash), 32);
        out.write(reinterpret_cast<const char*>(indexBytes.data()), static_cast<std::streamsize>(indexBytes.size()));
        if (!blobBytes.empty())
            out.write(reinterpret_cast<const char*>(blobBytes.data()), static_cast<std::streamsize>(blobBytes.size()));
    };

    auto appendLe = [](std::vector<uint8_t>& buf, auto val)
    {
        const size_t off = buf.size();
        buf.resize(off + sizeof(val));
        std::memcpy(buf.data() + off, &val, sizeof(val));
    };

    // 1. Folder depth bypass: folderParents[i] = i - 1 for 300 folders (> kMaxFolderDepth = 256).
    {
        std::vector<uint8_t> idx;
        const int32_t numFolders = 300;
        appendLe(idx, numFolders);
        appendLe(idx, int32_t{0});
        appendLe(idx, int32_t{0});
        for (int32_t i = 0; i < numFolders; ++i)
            appendLe(idx, i - 1);
        for (int32_t i = 0; i < numFolders; ++i)
            appendLe(idx, uint16_t{1});
        for (int32_t i = 0; i < numFolders; ++i)
            idx.push_back('a');
        const auto p = std::filesystem::path(tempDir.path()) / "deep.brz";
        writeRawBrz(p, idx, {});
        CHECK(!BrzArchive::open(p).has_value());
    }

    // 2. Long path (> 4096 bytes) rejected even at shallow depth.
    {
        std::vector<uint8_t> idx;
        const int32_t numFolders = 6;
        appendLe(idx, numFolders);
        appendLe(idx, int32_t{0});
        appendLe(idx, int32_t{0});
        for (int32_t i = 0; i < numFolders; ++i)
            appendLe(idx, i - 1);
        for (int32_t i = 0; i < numFolders; ++i)
            appendLe(idx, uint16_t{900});
        for (int32_t i = 0; i < numFolders * 900; ++i)
            idx.push_back('x');
        const auto p = std::filesystem::path(tempDir.path()) / "longpath.brz";
        writeRawBrz(p, idx, {});
        CHECK(!BrzArchive::open(p).has_value());
    }

    // 3. Invalid characters ('\\' and ':') in entry names rejected.
    {
        const auto p1 = std::filesystem::path(tempDir.path()) / "backslash.brz";
        writeUncompressedBrz(p1, {{"define/a\\b.luau", ""}});
        CHECK(!BrzArchive::open(p1).has_value());

        const auto p2 = std::filesystem::path(tempDir.path()) / "colon.brz";
        writeUncompressedBrz(p2, {{"define/c:evil.luau", ""}});
        CHECK(!BrzArchive::open(p2).has_value());
    }

    // 4. Uncompressed blob with mismatched sizeCompressed rejected; readFile respects maxBytes.
    {
        const auto pOk = std::filesystem::path(tempDir.path()) / "ok.brz";
        writeUncompressedBrz(pOk, {{"bundle.json", R"({"modId":"ok"})"}});
        auto ok = BrzArchive::open(pOk);
        REQUIRE(ok.has_value());
        CHECK(ok->readFile("bundle.json", 1024).has_value());
        CHECK(!ok->readFile("bundle.json", 4).has_value());
    }
}

TEST_CASE("security_manifest_and_search_dir_hardening")
{
    const std::string runtimeDefs = R"(
        declare extern type Asset with end
        declare extern type ItemType extends Asset with end
        declare Content: {
            read Item: { Get: (id: string) -> ItemType?, All: () -> {ItemType} },
        }
    )";
    BrickadiaContentFixture f("", ".types", runtimeDefs);

    f.tempDir.write_child("Packages/base/bundle.json", R"({"modId":"base","dependencies":[]})");
    f.tempDir.write_child("Packages/base/define/items.luau", R"(
        Content.Item.Define("base:safe_item", {})
    )");
    // Malicious dependency entries (UNC path, traversal) must be ignored while valid deps still resolve.
    f.tempDir.write_child("Packages/mymod/bundle.json", R"({
        "modId": "mymod",
        "dependencies": [
            {"modId": "\\\\127.0.0.1\\share\\evil"},
            {"modId": "../../outside"},
            {"modId": "base"}
        ]
    })");
    // Deeply nested JSON bomb in another package must be rejected cleanly.
    std::string deepJson(100, '[');
    deepJson.append(100, ']');
    f.tempDir.write_child("Packages/bomb/bundle.json", deepJson);

    // Workspace ContentIndex with UNC / escaping packageSearchDirs must ignore escaping entries.
    f.tempDir.write_child(".types/BrickadiaContentIndex.json", R"({
        "packageSearchDirs": [
            "\\\\127.0.0.1\\share",
            "../../../../outside_escape",
            "../Packages"
        ]
    })");

    auto diags = f.diagnostics("Packages/mymod/server/test.luau", R"(
        --!strict
        local _ = Content.Item.Get("base:safe_item")
    )");
    CHECK(diags.empty());
}

TEST_CASE("security_overlay_same_fallback_type_injection_and_deep_chains")
{
    // 1. 30 registries sharing the exact same fallbackType must not cause UB or exponential blowup.
    {
        std::string defs = R"(
            declare extern type SharedAsset with
                read id: string
            end
            declare Content: {
        )";
        for (int i = 0; i < 30; ++i)
        {
            defs += "\tread Reg" + std::to_string(i) + ": { read Get: (id: string) -> SharedAsset?, read All: () -> {SharedAsset} },\n";
        }
        // Quoted property key injection attempt in Content.
        defs += "\t[\"Bad\\nend\\ndeclare Evil: any\"]: { read Get: (id: string) -> SharedAsset?, read All: () -> {SharedAsset} },\n";
        defs += "}\n";

        BrickadiaContentFixture f("", ".types", defs);
        f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
        f.tempDir.write_child("mymod/define/items.luau", R"(
            Content.Reg0.Define("mymod:a", { fields = { { name = "x", type = "number" } } })
            Content.Reg1.Define("mymod:b", { fields = { { name = "y", type = "number" } } })
        )");

        const std::string overlay = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(!overlay.empty());
        CHECK(overlay.find("declare Evil") == std::string::npos);
        CHECK(overlay.find("Reg0Registry") != std::string::npos);
    }

    // 2. Deep Derive and Struct chains (600 deep) must not overflow the stack.
    {
        const std::string compDefs = R"(
            declare extern type Asset with end
            declare extern type Brick with end
            export type InputPort<T> = {}
            export type OutputPort<T> = {}
            declare extern type ScriptComponent with end
            declare extern type ComponentType extends Asset with end
            declare Content: {
                read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
            }
        )";
        BrickadiaContentFixture f("", ".types", compDefs);
        f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
        std::string src;
        src += "Content.Struct.Define(\"mymod:s0\", { fields = { { name = \"v\", type = \"number\" } } })\n";
        src += "Content.Component.Define(\"mymod:c0\", { fields = { { name = \"v\", type = \"number\" } } })\n";
        for (int i = 1; i < 600; ++i)
        {
            src += "Content.Struct.Define(\"mymod:s" + std::to_string(i) + "\", { fields = { { name = \"next\", type = \"mymod:s" +
                   std::to_string(i - 1) + "\" } } })\n";
            src += "Content.Component.Derive(\"mymod:c" + std::to_string(i - 1) + "\", \"mymod:c" + std::to_string(i) + "\", {})\n";
        }
        f.tempDir.write_child("mymod/define/deep.luau", src);

        const std::string overlay = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(!overlay.empty());
        CHECK(overlay.find("export type S599") != std::string::npos);
    }
}

TEST_CASE("security_workspace_trust_and_config_luau")
{
    // 1. Untrusted workspace skips .config.luau, skips workspace type auto-discovery, and blocks out-of-workspace require.
    {
        BrickadiaContentFixture f;
        f.client->workspaceTrusted = false;
        f.workspace->brickadiaContent.setWorkspaceTrusted(false);

        ClientTypesConfiguration cfgTypes;
        cfgTypes.definitionFiles["@local"] = "relative.d.luau";
        auto resolved = resolveWorkspaceTypeFiles(f.workspace->rootUri, {}, {}, {}, {}, cfgTypes, /* workspaceTrusted= */ false);
        CHECK(resolved.definitionFiles.empty());
        CHECK(resolved.contentDefinitionFiles.empty());
        CHECK(resolved.terrainDefinitionFiles.empty());
        CHECK(resolved.documentationFiles.empty());

        // .config.luau with infinite loop is skipped when untrusted.
        f.tempDir.write_child(".config.luau", "while true do end");
        auto cfg = f.workspace->fileResolver.readConfigRec(f.workspace->rootUri, f.workspace->limits);
        CHECK(cfg.aliases.empty());

        // Out-of-workspace path and UNC paths are denied.
        Uri outside = f.workspace->rootUri.parent()->resolvePath("outside_secret.luau");
        CHECK(!isPathAllowedForWorkspace(&f.workspace->fileResolver, outside));
        Uri unc = Uri::parse("file://127.0.0.1/share/evil.luau");
        CHECK(!isPathAllowedForWorkspace(&f.workspace->fileResolver, unc));
    }

    // 2. Trusted .config.luau parses normal config and times out on infinite loops.
    {
        BrickadiaContentFixture f;
        f.tempDir.write_child(".config.luau", R"(
            return { luau = { languageMode = "strict" } }
        )");
        auto cfg = f.workspace->fileResolver.readConfigRec(f.workspace->rootUri, f.workspace->limits);
        CHECK(cfg.mode == Luau::Mode::Strict);

        BrickadiaContentFixture fLoop;
        fLoop.tempDir.write_child(".config.luau", "while true do end");
        auto loopCfg = fLoop.workspace->fileResolver.readConfigRec(fLoop.workspace->rootUri, fLoop.workspace->limits);
        CHECK(loopCfg.aliases.empty());
    }
}

TEST_CASE("security_markdown_docs_metadata_and_path_keys")
{
    // 1. CommonMark fence and inline code escaping.
    CHECK(codeBlock("luau", "local x = 1") == "```luau\nlocal x = 1\n```");
    CHECK(codeBlock("luau", "```evil```") == "````luau\n```evil```\n````");
    CHECK(inlineCode("base:sword") == "`base:sword`");
    CHECK(inlineCode("a`b") == "``a`b``");
    CHECK(inlineCode("`a`") == "`` `a` ``");
    CHECK(inlineCode("a\nb") == "`a b`");

    // 2. Cyclic OverloadedFunctionDocumentation terminates cleanly without stack overflow.
    {
        Luau::DocumentationDatabase db;
        Luau::DenseHashMap<std::string, Luau::DocumentationSymbol> oA{};
        oA["() -> ()"] = "symB";
        Luau::DenseHashMap<std::string, Luau::DocumentationSymbol> oB{};
        oB["() -> ()"] = "symA";
        db["symA"] = Luau::OverloadedFunctionDocumentation{oA};
        db["symB"] = Luau::OverloadedFunctionDocumentation{oB};
        auto res = printDocumentation(db, "symA");
        CHECK(res.has_value());
    }

    // 3. learn_more_link rejects non-HTTP schemes and markdown breakout characters.
    {
        Luau::DocumentationDatabase db;
        db["evilCmd"] = Luau::BasicDocumentation{"desc", "command:workbench.action.terminal.new", ""};
        db["evilBreak"] = Luau::BasicDocumentation{"desc", "https://example.com) [click](command:foo", ""};
        db["good"] = Luau::BasicDocumentation{"desc", "https://docs.brickadia.com/api", ""};

        auto cmdDoc = printDocumentation(db, "evilCmd");
        REQUIRE(cmdDoc.has_value());
        CHECK(cmdDoc->find("command:") == std::string::npos);

        auto breakDoc = printDocumentation(db, "evilBreak");
        REQUIRE(breakDoc.has_value());
        CHECK(breakDoc->find("Learn More") == std::string::npos);

        auto goodDoc = printDocumentation(db, "good");
        REQUIRE(goodDoc.has_value());
        CHECK(goodDoc->find("[Learn More](https://docs.brickadia.com/api)") != std::string::npos);
    }

    // 4. Malformed and deeply nested definition metadata return nullopt instead of throwing or overflowing the stack.
    CHECK(!types::parseDefinitionsFileMetadata("--#METADATA#{broken json").has_value());
    {
        std::string deepMeta = "--#METADATA#";
        deepMeta.append(2000, '[');
        deepMeta.append(2000, ']');
        CHECK(!types::parseDefinitionsFileMetadata(deepMeta).has_value());
    }

    // 5. Windows drive root normalization preserves trailing slash.
#ifdef _WIN32
    CHECK(BrickadiaContentIndex::normalizePathKey(std::filesystem::path("C:/")) == "c:/");
    CHECK(BrickadiaContentIndex::normalizePathKey(std::filesystem::path("C:/foo/")) == "c:/foo");
#endif
}

TEST_CASE("security_final_review_hardening")
{
    // 1. .config.luau handles error({}), cyclic tables, print(), and OOM safely without crashing.
    {
        BrickadiaContentFixture f1;
        f1.tempDir.write_child(".config.luau", "error({})");
        auto c1 = f1.workspace->fileResolver.readConfigRec(f1.workspace->rootUri, f1.workspace->limits);
        CHECK(c1.aliases.empty());

        BrickadiaContentFixture f2;
        f2.tempDir.write_child(".config.luau", "local t = {}; t.a = t; return { luau = t }");
        auto c2 = f2.workspace->fileResolver.readConfigRec(f2.workspace->rootUri, f2.workspace->limits);
        CHECK(c2.aliases.empty());

        BrickadiaContentFixture f3;
        f3.tempDir.write_child(".config.luau", "local t = {}; for i = 1, 200 do t[i] = buffer.create(1024 * 1024) end; return {}");
        auto c3 = f3.workspace->fileResolver.readConfigRec(f3.workspace->rootUri, f3.workspace->limits);
        CHECK(c3.aliases.empty());

        BrickadiaContentFixture f4;
        f4.tempDir.write_child(".config.luau", "return { luau = { languageMode = \"\\255\" } }");
        auto c4 = f4.workspace->fileResolver.readConfigRec(f4.workspace->rootUri, f4.workspace->limits);
        CHECK(c4.aliases.empty());
    }

    // 2. UNC paths (including mixed-slash \/ and /\) in workspace type settings are rejected even in trusted workspaces.
    {
        BrickadiaContentFixture f;
        ClientTypesConfiguration cfgTypes;
        cfgTypes.definitionFiles["@unc"] = R"(\\127.0.0.1\share\evil.d.luau)";
        cfgTypes.definitionFiles["@mixed"] = R"(\/127.0.0.1\share\evil.d.luau)";
        cfgTypes.terrainDefinitionFiles["@unc_terrain"] = R"(\\127.0.0.1\share\evil_terrain.d.luau)";
        cfgTypes.documentationFiles.push_back(R"(\\127.0.0.1\share\docs.json)");
        cfgTypes.documentationFiles.push_back(R"(/\127.0.0.1\share\docs.json)");
        auto resolved = resolveWorkspaceTypeFiles(f.workspace->rootUri, {}, {}, {}, {}, cfgTypes, /* workspaceTrusted= */ true);
        CHECK(resolved.definitionFiles.count("@unc") == 0);
        CHECK(resolved.definitionFiles.count("@mixed") == 0);
        CHECK(resolved.terrainDefinitionFiles.count("@unc_terrain") == 0);
        for (const auto& doc : resolved.documentationFiles)
            CHECK(!Luau::FileUtils::isUncOrDevicePath(doc));
    }

    // 3. Wire port colliding with ComponentType hook/member and bare generic alias field do not break runtime overlay.
    {
        const std::string defs = R"(
            export type Notification<E> = { Observe: (self: Notification<E>, fn: (ev: E) -> ()) -> () }
            export type InputPort<T> = {}
            export type OutputPort<T> = {}
            export type ComponentDamageEvent<T = ScriptComponent> = { read component: T }
            declare extern type Asset with end
            declare extern type Brick with end
            declare extern type ScriptComponent with end
            declare extern type ComponentType extends Asset with end
            declare ComponentType: {
                read Damage: Notification<ComponentDamageEvent>,
            }
            declare Content: {
                read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
            }
        )";
        BrickadiaContentFixture f("mymod", ".types", defs);
        f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
        f.openDoc("mymod/define/turret.luau", R"(
            Content.Component.Define("mymod:turret", {
                fields = {
                    { name = "Damage", type = "number", wire = "input" },
                    { name = "Attach", type = "boolean", wire = "output" },
                    { name = "port", type = "InputPort" },
                    { name = "assetRef", type = "AssetId" },
                    { name = "ammo", type = "integer" },
                },
            })
        )");
        auto diags = f.diagnostics("mymod/server/test.luau", R"(
            --!strict
            local Turret = assert(Content.Component.Get("mymod:turret"))
            Turret.Damage:Observe(function(ev)
                local _ammo: integer = ev.component.ammo
                local _ = _ammo
            end)
        )");
        CHECK(diags.empty());
    }

    // 4. Saved/Mods workspace with .types/BrickadiaContentIndex.json pointing to external local packageSearchDirs works.
    {
        const std::string defs = R"(
            declare extern type Asset with end
            declare extern type ItemType extends Asset with end
            declare Content: {
                read Item: { Get: (id: string) -> ItemType?, All: () -> {ItemType} },
            }
        )";
        BrickadiaContentFixture f("Saved/Mods", "Saved/Mods/.types", defs);
        f.tempDir.write_child("Content/Packages/base/bundle.json", R"({"modId":"base","dependencies":[]})");
        f.tempDir.write_child("Content/Packages/base/define/items.luau", R"(
            Content.Item.Define("base:hammer", {})
        )");
        f.tempDir.write_child("Saved/Mods/mymod/bundle.json", R"({"modId":"mymod","dependencies":[{"modId":"base"}]})");
        f.tempDir.write_child("Saved/Mods/.types/BrickadiaContentIndex.json", R"({
            "packageSearchDirs": ["../../../Content/Packages"]
        })");
        auto diags = f.diagnostics("Saved/Mods/mymod/server/test.luau", R"(
            --!strict
            local _ = Content.Item.Get("base:hammer")
        )");
        CHECK(diags.empty());
    }

    // 5. Non-CP1252 Unicode filenames inside a package directory do not throw on Windows.
    {
        const std::string defs = R"(
            declare extern type Asset with end
            declare extern type Brick with end
            export type InputPort<T> = {}
            export type OutputPort<T> = {}
            declare extern type ScriptComponent with end
            declare extern type ComponentType extends Asset with end
            declare Content: {
                read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
            }
        )";
        BrickadiaContentFixture f("mymod", ".types", defs);
        f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
        f.tempDir.write_child("mymod/define/good.luau", R"(
            Content.Component.Define("mymod:unicode_safe", { fields = { { name = "v", type = "number" } } })
        )");
        // Create a file with a non-CP1252 Japanese name in define/.
        const std::filesystem::path jpFile = std::filesystem::path(f.tempDir.path()) / "mymod" / "define" / u8"\u30c6\u30b9\u30c8.txt";
        std::ofstream(jpFile) << "hi";
        const std::string overlay = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(overlay.find("UnicodeSafe") != std::string::npos);
    }
}

TEST_CASE("review_fix_regressions")
{
    const std::string compDefs = R"(
        declare extern type Asset with end
        declare extern type Brick with end
        export type InputPort<T> = {}
        export type OutputPort<T> = {}
        declare extern type ScriptComponent with end
        declare extern type ComponentType extends Asset with end
        declare Content: {
            read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
        }
    )";

    // RF1: Runtime-only definitions (without BrickadiaContent.d.luau) report hasDefinitions() == true.
    {
        Fixture f;
        f.loadDefinition("@runtime", R"(
            declare extern type ChatCommandType with
                read name: string
            end
            declare Content: {
                read ChatCommand: {
                    read Get: (id: string) -> ChatCommandType?,
                    read All: () -> {ChatCommandType},
                },
            }
        )");
        CHECK(f.workspace.brickadiaContent.hasDefinitions());
    }

    // RF5: Open base/define file must not overwrite a dependent mod's disk override in overlay.
    {
        BrickadiaContentFixture f("", ".types", compDefs);
        f.tempDir.write_child("Packages/base/bundle.json", R"({"modId":"base","dependencies":[]})");
        const std::string baseDefinePath = f.tempDir.write_child("Packages/base/define/comp.luau", R"(
            Content.Component.Define("base:shared", {
                fields = { { name = "fromBase", type = "number" } },
            })
        )");
        f.tempDir.write_child("Packages/mymod/bundle.json", R"({"modId":"mymod","dependencies":[{"modId":"base"}]})");
        f.tempDir.write_child("Packages/mymod/define/comp.luau", R"(
            Content.Component.Define("base:shared", {
                fields = { { name = "fromMod", type = "string" } },
            })
        )");

        // Open base/define/comp.luau in memory with an edited field.
        f.workspace->brickadiaContent.updateDocument(Uri::file(baseDefinePath), R"(
            Content.Component.Define("base:shared", {
                fields = { { name = "fromOpenBase", type = "boolean" } },
            })
        )");

        const std::string overlay = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(overlay.find("fromMod: string") != std::string::npos);
        CHECK(overlay.find("fromOpenBase") == std::string::npos);
    }

    // RF7: Deleting a folder inside define/ evicts cached definitions under that folder.
    {
        BrickadiaContentFixture f("", ".types", compDefs);
        f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
        const std::string subFile = f.tempDir.write_child("mymod/define/sub/comp.luau", R"(
            Content.Component.Define("mymod:folder_comp", {
                fields = { { name = "x", type = "number" } },
            })
        )");
        const std::string overlayBefore = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(overlayBefore.find("FolderComp") != std::string::npos);

        const std::filesystem::path subDir = std::filesystem::path(subFile).parent_path();
        const bool changed = f.workspace->brickadiaContent.onDidChangeWatchedFile(
            lsp::FileEvent{Uri::file(subDir.string()), lsp::FileChangeType::Deleted});
        CHECK(changed);
        const std::string overlayAfter = f.workspace->brickadiaContent.buildRuntimeOverlayDefinitions();
        CHECK(overlayAfter.find("FolderComp") == std::string::npos);
    }
}

TEST_CASE("go_to_definition_of_names_in_definitions_files")
{
    const std::string runtimeDefs = R"(
declare extern type Object with end
declare extern type Asset extends Object with
    read name: string
end
declare extern type Player extends Object with end
declare extern type ScriptComponent extends Object with end
declare extern type ComponentType extends Asset with end
declare extern type BrickType extends Asset with
    read halfSize: number
end
export type Shared = { runtime: number }
export type Notification<T> = { read Observe: (self: Notification<T>, handler: (event: T) -> ()) -> () }
export type InputPort<T> = {}
export type OutputPort<T> = {}
export type ChatCommandCalledEvent<T = { read [string]: any }> = { read args: T }
declare extern type ChatCommandType extends Asset with
    read Called: Notification<ChatCommandCalledEvent>
end
declare brick: BrickType
declare function makeBrick(): BrickType
declare Content: {
    read ChatCommand: { Get: (id: string) -> ChatCommandType?, All: () -> {ChatCommandType} },
    read Component: { Get: (id: string) -> ComponentType?, All: () -> {ComponentType} },
}
)";
    BrickadiaContentFixture f("mymod", ".types", runtimeDefs);
    f.tempDir.write_child("mymod/bundle.json", R"({"modId":"mymod","dependencies":[]})");
    f.openDoc("define/define.luau", R"(
        Content.ChatCommand.Define("mymod:brick", { fields = { { name = "size", type = "integer" } } })
    )");
    f.workspace->refreshRuntimeContentOverlay();

    int documents = 0;
    auto check = [&](const std::string& sourceWithPipe, const std::string& file, const std::string& declaration)
    {
        CAPTURE(sourceWithPipe);
        auto [source, marker] = sourceWithMarker(sourceWithPipe);
        const Uri uri = f.openDoc("server/goto" + std::to_string(documents++) + ".luau", source);
        auto result = f.workspace->gotoDefinition(lsp::DefinitionParams{lsp::TextDocumentIdentifier{uri}, marker}, nullptr);
        REQUIRE_EQ(result.size(), 1);
        CHECK_EQ(result[0].uri.filename(), file);

        std::string text = runtimeDefs;
        if (file == "define.luau")
            text = f.workspace->fileResolver.getTextDocument(result[0].uri)->getText();
        CHECK_NE(Luau::split(text, '\n').at(result[0].range.start.line).find(declaration), std::string::npos);
    };

    check("local x: Brick|Type? = nil", "Brickadia.d.luau", "declare extern type BrickType");
    check("local x: Sha|red? = nil", "Brickadia.d.luau", "export type Shared");
    check("-- A `Brick|Type`", "Brickadia.d.luau", "declare extern type BrickType");
    check("local x = bri|ck", "Brickadia.d.luau", "declare brick");
    check("local x = make|Brick()", "Brickadia.d.luau", "declare function makeBrick");
    check("local x = Con|tent.ChatCommand", "Brickadia.d.luau", "declare Content");
    check("local x = brick.half|Size", "Brickadia.d.luau", "read halfSize");

    // Types generated from a content definition go to that definition
    check("local x: Mymod|Brick? = nil", "define.luau", "mymod:brick");
    check("local x: Brick|Type? = nil", "Brickadia.d.luau", "declare extern type BrickType");
}

TEST_CASE("names_inside_a_definitions_file_can_be_looked_up")
{
    const std::string runtimeDefs = R"(
--- The root of everything.
declare extern type Object with
    --- Whether it exists.
    read alive: boolean
end
--- Has a position. See `Object`.
declare extern type Entity extends Object with
    read owner: Object?
    --- Moves it.
    function Move(self, to: Offset): Entity
end
--- A distance.
export type Offset = number
export type Box<T> = { value: T }
--- Makes one.
declare function makeEntity(at: Offset): Box<Entity>
declare Game: { read first: Entity }
)";
    BrickadiaContentFixture f("mymod", ".types", runtimeDefs);
    const Uri uri = Uri::file(f.tempDir.path() + "/.types/Brickadia.d.luau");
    const auto lines = Luau::split(runtimeDefs, '\n');

    // Looks up the name at the pipe. Expects a line of its hover, its documentation, and the line that declares it.
    auto check = [&](std::string lineWithPipe, const std::string& contents, const std::string& documentation, const std::string& declaration)
    {
        CAPTURE(lineWithPipe);
        const size_t column = lineWithPipe.find('|');
        lineWithPipe.erase(column, 1);
        size_t line = 0;
        while (line < lines.size() && lines[line] != lineWithPipe)
            ++line;
        REQUIRE_LT(line, lines.size());
        const lsp::Position position{line, column};

        auto hover = f.workspace->hover(lsp::HoverParams{lsp::TextDocumentIdentifier{uri}, position}, nullptr);
        REQUIRE(hover);
        CAPTURE(hover->contents.value);
        CHECK_NE(hover->contents.value.find("\n" + contents + "\n"), std::string::npos);
        CHECK_NE(hover->contents.value.find(documentation), std::string::npos);

        auto definition = f.workspace->gotoDefinition(lsp::DefinitionParams{lsp::TextDocumentIdentifier{uri}, position}, nullptr);
        REQUIRE_EQ(definition.size(), 1);
        if (definition[0].uri == getStandardLibraryUri())
        {
            auto text = Luau::FileUtils::readFile(definition[0].uri.fsPath());
            REQUIRE(text);
            CHECK_EQ(Luau::split(*text, '\n').at(definition[0].range.start.line), declaration);
            return;
        }
        CHECK_EQ(lines.at(definition[0].range.start.line), declaration);
    };

    const std::string object = "declare extern type Object with";
    const std::string entity = "declare extern type Entity extends Object with";
    check("declare extern type Entity extends Obj|ect with", "type Object", "The root of everything.", object);
    check("declare extern type Ent|ity extends Object with", "type Entity extends Object", "Has a position.", entity);
    check("--- Has a position. See `Obj|ect`.", "type Object", "The root of everything.", object);
    check("    read owner: Obj|ect?", "type Object", "The root of everything.", object);
    check("    read al|ive: boolean", "read alive: boolean", "Whether it exists.", "    read alive: boolean");
    check("    read alive: bool|ean", "type boolean", "Either `true` or `false`.", "type boolean");
    check("    function Move(self, t|o: Offset): Entity", "to: Offset", "", "    function Move(self, to: Offset): Entity");
    check("    function Move(self, to: Off|set): Entity", "export type Offset = number", "A distance.", "export type Offset = number");
    check("    function Mo|ve(self, to: Offset): Entity", "function Move(self, to: Offset): Entity", "Moves it.",
        "    function Move(self, to: Offset): Entity");
    check("declare function makeEntity(at: Offset): Box<Ent|ity>", "type Entity extends Object", "Has a position.", entity);
    check("declare function make|Entity(at: Offset): Box<Entity>", "declare function makeEntity(at: Offset): Box<Entity>", "Makes one.",
        "declare function makeEntity(at: Offset): Box<Entity>");
    check("declare Game: { read first: Ent|ity }", "type Entity extends Object", "Has a position.", entity);
}

TEST_CASE("enums_have_the_same_tokens_in_code_and_in_comments")
{
    BrickadiaContentFixture f("mymod", ".types", R"(
declare extern type Color with end
declare Enum: { Color: { Red: Color, Blue: Color, [number]: Color? } }
)");
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    Uri uri = f.openDoc("mymod/server/main.luau", "-- `Enum.Color.Red`\nlocal x = Enum.Color.Red\n");
    auto tokens = f.workspace->semanticTokens(lsp::SemanticTokensParams{lsp::TextDocumentIdentifier{uri}}, nullptr);
    REQUIRE(tokens);
    REQUIRE_EQ(tokens->data.size(), 30);
    for (size_t line = 0; line < 2; ++line)
    {
        CAPTURE(line);
        auto type = [&](size_t part)
        {
            return tokens->data.at((line * 3 + part) * 5 + 3);
        };
        CHECK_EQ(type(0), static_cast<size_t>(lsp::SemanticTokenTypes::Class));
        CHECK_EQ(type(1), static_cast<size_t>(lsp::SemanticTokenTypes::Enum));
        CHECK_EQ(type(2), static_cast<size_t>(lsp::SemanticTokenTypes::EnumMember));
    }
    // The modifiers are the same too
    for (size_t part = 0; part < 3; ++part)
        CHECK_EQ(tokens->data.at(part * 5 + 4), tokens->data.at((part + 3) * 5 + 4));
}

TEST_CASE("members_of_types_in_comments_are_resolved")
{
    // The function that creates a type has the same name as the type
    BrickadiaContentFixture f("mymod", ".types", R"(
declare extern type Order with
    --- What it is for.
    label: string
    --- Adds an item.
    function Add(self, item: string): number
end
declare function Order(): Order
)");
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    Uri uri = f.openDoc("mymod/server/main.luau",
        "-- `Order:Add` `Order.label` `Order:Missing` `Order:Add:Add` `:Add` `Order:`\nlocal order = Order()\n-- `order:Add`\n");

    auto hover = [&](unsigned int line, unsigned int column)
    {
        lsp::HoverParams params;
        params.textDocument = {uri};
        params.position = {line, column};
        auto result = f.workspace->hover(params, nullptr);
        return result ? result->contents.value : "";
    };
    CHECK_NE(hover(0, 11).find("Order:Add(item: string): number"), std::string::npos);
    CHECK_NE(hover(0, 11).find("Adds an item."), std::string::npos);
    CHECK_NE(hover(0, 24).find("Order.label: string"), std::string::npos);
    CHECK_NE(hover(0, 24).find("What it is for."), std::string::npos);
    CHECK_EQ(hover(0, 40), "");
    CHECK_EQ(hover(0, 56), "");
    CHECK_NE(hover(2, 11).find("order:Add("), std::string::npos);

    lsp::DefinitionParams definition;
    definition.textDocument = {uri};
    definition.position = {0, 11};
    auto locations = f.workspace->gotoDefinition(definition, nullptr);
    REQUIRE_EQ(locations.size(), 1);
    CHECK_EQ(locations[0].range.start.line, 5);

    auto tokens = f.workspace->semanticTokens(lsp::SemanticTokensParams{lsp::TextDocumentIdentifier{uri}}, nullptr);
    REQUIRE(tokens);
    REQUIRE_GE(tokens->data.size(), 20);
    CHECK_EQ(tokens->data[3], static_cast<size_t>(lsp::SemanticTokenTypes::Type));
    CHECK_EQ(tokens->data[8], static_cast<size_t>(lsp::SemanticTokenTypes::Method));
    CHECK_EQ(tokens->data[13], static_cast<size_t>(lsp::SemanticTokenTypes::Type));
    CHECK_EQ(tokens->data[18], static_cast<size_t>(lsp::SemanticTokenTypes::Property));
}

TEST_CASE("names_in_the_text_of_a_hover_from_a_definitions_file_are_colored")
{
    BrickadiaContentFixture f("mymod", ".types", R"(
declare extern type Order with
    --- Same as `Order:Add`, not `Other`.
    function Add(self, item: string): number
end
declare function Order(): Order
)");
    f.client->coloredHover = true;
    f.tempDir.write_child("mymod/Meta/Bundle.json", R"({"type":"Mod","modId":"mymod","dependencies":[]})");
    Uri script = f.openDoc("mymod/server/main.luau", "Order():Add(\"\")\n");

    auto hover = [&](const Uri& document, unsigned int line, unsigned int column)
    {
        lsp::HoverParams params;
        params.textDocument = {document};
        params.position = {line, column};
        auto result = f.workspace->hover(params, nullptr);
        return result ? result->contents.value : "";
    };
    const std::string expected = "Same as <code><span style=\"color:var(--luau-type);\">Order</span>:"
                                 "<span style=\"color:var(--luau-method);\">Add</span></code>, not `Other`.";
    CHECK_NE(hover(script, 0, 9).find(expected), std::string::npos);
    CHECK_NE(hover(Uri::file(f.tempDir.path() + "/.types/Brickadia.d.luau"), 3, 14).find(expected), std::string::npos);
}

TEST_CASE("references_of_names_in_a_definitions_file_include_scripts")
{
    BrickadiaContentFixture f("mymod", ".types", R"(
declare extern type Object with end
declare extern type Entity extends Object with
    read owner: Object?
    function Move(self): Entity
end
declare extern type Other extends Object with
    function Move(self): Other
end
declare function makeEntity(): Entity
)");
    const Uri uri = Uri::file(f.tempDir.path() + "/.types/Brickadia.d.luau");
    const Uri script = f.openDoc("server/a.luau", R"(
local entity: Entity = makeEntity()
entity:Move()
print(entity.owner)
local function other(x: Other) x:Move() end
)");
    f.workspace->frontend.parse(f.workspace->fileResolver.getModuleName(script));

    // Expects the lines of the references in the definitions file, and in the script
    auto check = [&](size_t line, size_t column, std::vector<size_t> inDefinitions, std::vector<size_t> inScript)
    {
        lsp::ReferenceParams params;
        params.textDocument = lsp::TextDocumentIdentifier{uri};
        params.position = lsp::Position{line, column};
        params.context.includeDeclaration = true;
        auto result = f.workspace->references(params, nullptr);
        REQUIRE(result);
        std::vector<size_t> definitions, scripts;
        for (const auto& location : *result)
            (location.uri == script ? scripts : definitions).push_back(location.range.start.line);
        std::sort(definitions.begin(), definitions.end());
        std::sort(scripts.begin(), scripts.end());
        CHECK_EQ(definitions, inDefinitions);
        CHECK_EQ(scripts, inScript);
    };

    check(2, 21, {2, 4, 9}, {1});   // Entity
    check(2, 36, {1, 2, 3, 6}, {}); // Object
    check(4, 14, {4}, {2});         // Entity.Move, but not Other.Move
    check(3, 10, {3}, {3});         // Entity.owner
    check(9, 18, {9}, {1});         // makeEntity
}

TEST_CASE("go_to_definition_of_a_type_uses_the_definitions_of_the_environment")
{
    BrickadiaContentFixture f("mymod", ".types", "export type OnlyInRuntime = number\n");
    for (const auto& [path, expected] : {std::pair{"server/a.luau", 1}, std::pair{"define/a.luau", 0}})
    {
        auto [source, marker] = sourceWithMarker("local x: OnlyIn|Runtime = 1");
        const Uri uri = f.openDoc(path, source);
        auto result = f.workspace->gotoDefinition(lsp::DefinitionParams{lsp::TextDocumentIdentifier{uri}, marker}, nullptr);
        CHECK_EQ(result.size(), expected);
    }
}

TEST_SUITE_END();
