# Brickadia Luau

Luau language server and VS Code extension for [Brickadia](https://brickadia.com) mods and terrain scripts. Forked from [JohnnyMorganz/luau-lsp](https://github.com/JohnnyMorganz/luau-lsp).

## Installation

Install **Brickadia Luau** (`brickadia.brickadia-luau`) from the VS Code Marketplace.

You can also download a `.vsix` from [GitHub Releases](https://github.com/Brickadia/luau-lsp/releases) and install it with **Extensions > `...` > Install from VSIX...** or `code --install-extension <file>.vsix`.

## Setup

### Mods

Launch Brickadia once so it writes `Brickadia.d.luau`, `BrickadiaContent.d.luau`, and `BrickadiaDocs.json` into `Saved/Mods/.types/`. Open your mod folder (or `Saved/Mods`) in VS Code (or point any LSP client / `brickadia-luau-lsp analyze` at it) and the language server picks them up automatically.

- Scripts under `define/` check against `BrickadiaContent.d.luau`.
- All other scripts check against `Brickadia.d.luau` plus registered content from the workspace, `.brz` dependencies, and `DefaultAssetRedirects.ini`.
- `AssetId` strings have autocomplete, hover docs, go-to-definition, and validation.
- Names of types, variables and functions in backticks inside comments, such as `` `MyType` ``, `` `Module.member` `` or `` `Enum.BrickMaterial.Plastic` ``, have hover docs, go-to-definition, and highlighting. In hovers, they have the colors of your theme. Paths of scripts that start with `./`, such as `` `./define/define.luau` ``, also have hover docs and go-to-definition.

### Terrain

Open an exported terrain script folder. The language server picks up `Terrain.d.luau` and `BrickadiaDocs.json` automatically.

## Coexisting with JohnnyMorganz's Luau LSP

This extension uses its own ID (`brickadia.brickadia-luau`) and `brickadia-luau.*` settings.

- By default, `brickadia-luau.activation` is `"auto"`. It only starts in workspaces with Brickadia type definitions or a `bundle.json` manifest and stays inactive in Roblox or other Luau workspaces.
- If you also have `JohnnyMorganz.luau-lsp` installed, disable it for your Brickadia workspace in the Extensions panel so both servers do not report duplicate diagnostics.
- Set `"brickadia-luau.activation": "always"` to run it in all `.luau` workspaces.

## Settings

All settings are under `brickadia-luau.*`:

- `brickadia-luau.activation`: `"auto"` (default), `"always"`, or `"off"`.
- `brickadia-luau.types.definitionFiles`: Override runtime definition files (`Brickadia.d.luau` or `Terrain.d.luau`).
- `brickadia-luau.types.contentDefinitionFiles`: Override define-stage definition files (`BrickadiaContent.d.luau`).
- `brickadia-luau.types.documentationFiles`: Override documentation files (`BrickadiaDocs.json`).
- `brickadia-luau.diagnostics.workspace`: Check all files in the workspace instead of only open files.
- `brickadia-luau.inlayHints.*`: Parameter name, variable type, and return type inlay hints.

## License

MIT. See [LICENSE.md](LICENSE.md). Based on [JohnnyMorganz/luau-lsp](https://github.com/JohnnyMorganz/luau-lsp).
