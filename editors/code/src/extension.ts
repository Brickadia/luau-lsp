import * as vscode from "vscode";
import * as fs from "fs";
import * as os from "os";
import * as path from "path";
import {
  CloseAction,
  CloseHandlerResult,
  ErrorAction,
  ErrorHandler,
  ErrorHandlerResult,
  Executable,
  LanguageClient,
  LanguageClientOptions,
  Message,
  ServerOptions,
  TransportKind,
} from "vscode-languageclient/node";

import {
  registerComputeBytecode,
  registerComputeCodeGen,
  registerComputeCompilerRemarks,
} from "./bytecode";

import { onTypeFormattingMiddleware } from "./onTypeFormattingMiddleware";

import { registerViewInternalSource } from "./internalSource";

import * as utils from "./utils";

let client: LanguageClient | undefined = undefined;
const clientDisposables: vscode.Disposable[] = [];
let startInFlight: Promise<void> | undefined = undefined;
let restartQueued = false;
let warnedUpstreamConflict = false;

const FFLAG_KINDS = ["FFlag", "FInt", "DFFlag", "DFInt"];
const UPSTREAM_EXTENSION_ID = "JohnnyMorganz.luau-lsp";
const SUPPRESS_CONFLICT_KEY = "brickadia-luau.suppressUpstreamConflictWarning";

// Commands the server may ask the client to run through `$/command`.
const SERVER_COMMANDS = new Set(["cursorMove"]);

type FFlags = Record<string, string>;
type ActivationMode = "auto" | "always" | "off";

const isAlphanumericUnderscore = (str: string) => {
  return /^[a-zA-Z0-9_]+$/.test(str);
};

class ClientErrorHandler implements ErrorHandler {
  private readonly restarts: number[];

  constructor(private maxRestartCount: number) {
    this.restarts = [];
  }

  public error(
    _error: Error,
    _message: Message,
    count: number,
  ): ErrorHandlerResult {
    if (count && count <= 3) {
      return { action: ErrorAction.Continue };
    }
    return { action: ErrorAction.Shutdown };
  }

  public closed(): CloseHandlerResult {
    this.restarts.push(Date.now());
    if (this.restarts.length <= this.maxRestartCount) {
      return { action: CloseAction.Restart };
    } else {
      const diff = this.restarts[this.restarts.length - 1] - this.restarts[0];
      if (diff <= 3 * 60 * 1000) {
        return {
          action: CloseAction.DoNotRestart,
          message: `The Brickadia Luau language server crashed ${this.maxRestartCount + 1} times in the last 3 minutes. The server will not be restarted. See the output for more information.`,
        };
      } else {
        this.restarts.shift();
        return { action: CloseAction.Restart };
      }
    }
  }
}

const resolveWorkspacePath = (configuredPath: string) => {
  const resolved = utils.resolvePath(configuredPath);
  if (vscode.workspace.workspaceFolders) {
    return utils.resolveUri(vscode.workspace.workspaceFolders[0].uri, resolved);
  }
  return vscode.Uri.file(resolved);
};

const discoverBrickadiaDefinitionFile = (
  fileName: string,
): string | undefined => {
  const folders = vscode.workspace.workspaceFolders;
  if (!folders || folders.length === 0) {
    return undefined;
  }

  for (const folder of folders) {
    let dir = folder.uri.fsPath;
    for (let depth = 0; depth < 5 && dir; depth++) {
      const candidates = [
        path.join(dir, ".types", fileName),
        path.join(dir, "Luau", fileName),
        path.join(dir, "Intermediate", "Luau", "BrickadiaEditor-Win64", fileName),
      ];
      for (const candidate of candidates) {
        if (fs.existsSync(candidate)) {
          return candidate;
        }
      }

      const parent = path.dirname(dir);
      if (parent === dir) {
        break;
      }
      dir = parent;
    }
  }

  return undefined;
};

const discoverTerrainDefinitionFile = (): string | undefined => {
  const folders = vscode.workspace.workspaceFolders;
  if (!folders || folders.length === 0) {
    return undefined;
  }

  for (const folder of folders) {
    let dir = folder.uri.fsPath;
    for (let depth = 0; depth < 4 && dir; depth++) {
      const candidate = path.join(dir, "Terrain.d.luau");
      if (fs.existsSync(candidate)) {
        return candidate;
      }

      const parent = path.dirname(dir);
      if (parent === dir) {
        break;
      }
      dir = parent;
    }
  }

  return undefined;
};

const hasBrickadiaManifest = (): boolean => {
  const folders = vscode.workspace.workspaceFolders;
  if (!folders || folders.length === 0) {
    return false;
  }

  for (const folder of folders) {
    let dir = folder.uri.fsPath;
    for (let depth = 0; depth < 4 && dir; depth++) {
      if (
        fs.existsSync(path.join(dir, "bundle.json")) ||
        fs.existsSync(path.join(dir, "Meta", "Bundle.json"))
      ) {
        return true;
      }

      const parent = path.dirname(dir);
      if (parent === dir) {
        break;
      }
      dir = parent;
    }
  }

  return false;
};

const shouldActivateForWorkspace = (): boolean => {
  const mode = vscode.workspace
    .getConfiguration("brickadia-luau")
    .get<ActivationMode>("activation", "auto");

  if (mode === "off") {
    return false;
  }
  if (mode === "always") {
    return true;
  }

  const typesConfig = vscode.workspace.getConfiguration("brickadia-luau.types");
  const hasExplicitTypes =
    Object.keys(
      typesConfig.get<Record<string, string>>("definitionFiles") ?? {},
    ).length > 0 ||
    Object.keys(
      typesConfig.get<Record<string, string>>("contentDefinitionFiles") ?? {},
    ).length > 0 ||
    (typesConfig.get<string[]>("documentationFiles") ?? []).length > 0;

  if (hasExplicitTypes) {
    return true;
  }

  return (
    discoverTerrainDefinitionFile() !== undefined ||
    discoverBrickadiaDefinitionFile("Brickadia.d.luau") !== undefined ||
    discoverBrickadiaDefinitionFile("BrickadiaContent.d.luau") !== undefined ||
    discoverBrickadiaDefinitionFile("BrickadiaDocs.json") !== undefined ||
    hasBrickadiaManifest()
  );
};

const warnIfUpstreamExtensionEnabled = (context: vscode.ExtensionContext) => {
  if (warnedUpstreamConflict) {
    return;
  }
  if (context.globalState.get<boolean>(SUPPRESS_CONFLICT_KEY, false)) {
    return;
  }
  if (!vscode.extensions.getExtension(UPSTREAM_EXTENSION_ID)) {
    return;
  }

  warnedUpstreamConflict = true;
  void vscode.window
    .showWarningMessage(
      "JohnnyMorganz.luau-lsp is also enabled in this workspace. Disable it for this workspace to avoid duplicate diagnostics.",
      "Open Extensions",
      "Don't Show Again",
    )
    .then((choice) => {
      if (choice === "Open Extensions") {
        void vscode.commands.executeCommand(
          "workbench.extensions.search",
          `@id:${UPSTREAM_EXTENSION_ID}`,
        );
      } else if (choice === "Don't Show Again") {
        void context.globalState.update(SUPPRESS_CONFLICT_KEY, true);
      }
    });
};

const watchDefinitionFiles = (
  context: vscode.ExtensionContext,
  filePaths: string[],
) => {
  if (filePaths.length === 0) {
    return;
  }

  const normalizeName = (name: string) =>
    process.platform === "win32" ? name.toLowerCase() : name;

  const filesByDir = new Map<
    string,
    Map<string, { fullPath: string; mtimeMs: number; size: number }>
  >();
  for (const fullPath of filePaths) {
    const dir = path.dirname(fullPath);
    const base = normalizeName(path.basename(fullPath));
    let stat: fs.Stats;
    try {
      stat = fs.statSync(fullPath);
    } catch {
      continue;
    }

    let entries = filesByDir.get(dir);
    if (!entries) {
      entries = new Map();
      filesByDir.set(dir, entries);
    }
    entries.set(base, { fullPath, mtimeMs: stat.mtimeMs, size: stat.size });
  }

  let debounceTimer: NodeJS.Timeout | undefined = undefined;
  const scheduleReload = () => {
    if (debounceTimer) {
      clearTimeout(debounceTimer);
    }
    debounceTimer = setTimeout(() => {
      debounceTimer = undefined;
      void requestRestartLanguageServer(context);
    }, 500);
  };

  for (const [dir, entries] of filesByDir.entries()) {
    try {
      const watcher = fs.watch(dir, (_eventType, filename) => {
        if (!filename) {
          return;
        }
        const entry = entries.get(normalizeName(filename.toString()));
        if (!entry) {
          return;
        }

        try {
          const stat = fs.statSync(entry.fullPath);
          if (stat.mtimeMs !== entry.mtimeMs || stat.size !== entry.size) {
            entry.mtimeMs = stat.mtimeMs;
            entry.size = stat.size;
            scheduleReload();
          }
        } catch {
          // File may be mid-replace.
        }
      });

      clientDisposables.push(
        new vscode.Disposable(() => {
          watcher.close();
        }),
      );
    } catch {
      // Ignore unwatched directories.
    }
  }

  clientDisposables.push(
    new vscode.Disposable(() => {
      if (debounceTimer) {
        clearTimeout(debounceTimer);
        debounceTimer = undefined;
      }
    }),
  );
};

const stopLanguageServer = async () => {
  for (const disposable of clientDisposables) {
    disposable.dispose();
  }
  clientDisposables.splice(0, clientDisposables.length);
  if (client) {
    const runningClient = client;
    client = undefined;
    await runningClient.stop();
  }
  await vscode.commands.executeCommand(
    "setContext",
    "brickadia-luau.active",
    false,
  );
};

const requestRestartLanguageServer = async (
  context: vscode.ExtensionContext,
) => {
  if (startInFlight) {
    restartQueued = true;
    return;
  }

  do {
    restartQueued = false;
    startInFlight = startLanguageServer(context);
    try {
      await startInFlight;
    } finally {
      startInFlight = undefined;
    }
  } while (restartQueued);
};

const startLanguageServer = async (context: vscode.ExtensionContext) => {
  await stopLanguageServer();

  if (!shouldActivateForWorkspace()) {
    console.log("Brickadia Luau dormant (not a Brickadia workspace)");
    return;
  }

  warnIfUpstreamExtensionEnabled(context);

  console.log("Starting Brickadia Luau Language Server");

  const args = ["lsp"];
  const debugArgs = ["lsp"];

  const addArg = (argument: string, mode: "All" | "Prod" | "Debug" = "All") => {
    if (mode === "All" || mode === "Prod") {
      args.push(argument);
    }
    if (mode === "All" || mode === "Debug") {
      debugArgs.push(argument);
    }
  };

  const typesConfig = vscode.workspace.getConfiguration("brickadia-luau.types");
  const watchedDefinitionFiles: string[] = [];
  const configuredDefinitionFiles =
    typesConfig.get<{ [packageName: string]: string }>("definitionFiles") ?? {};
  const discoveredTerrainDefs =
    Object.keys(configuredDefinitionFiles).length === 0
      ? discoverTerrainDefinitionFile()
      : undefined;
  const isTerrainWorkspace =
    "@terrain" in configuredDefinitionFiles || discoveredTerrainDefs !== undefined;

  // Load runtime and define-stage type definitions.
  for (const [setting, argument, defaultPkg, defaultFileName] of [
    ["definitionFiles", "--definitions", "@brickadia", "Brickadia.d.luau"],
    [
      "contentDefinitionFiles",
      "--content-definitions",
      "@content",
      "BrickadiaContent.d.luau",
    ],
  ] as const) {
    const definitionFilesConfig =
      typesConfig.get<{ [packageName: string]: string }>(setting) ?? {};
    const entries = Object.entries(definitionFilesConfig);

    if (entries.length === 0) {
      if (setting === "definitionFiles" && discoveredTerrainDefs) {
        addArg(`${argument}:@terrain=${discoveredTerrainDefs}`);
        watchedDefinitionFiles.push(discoveredTerrainDefs);
        continue;
      }

      if (setting === "contentDefinitionFiles" && isTerrainWorkspace) {
        continue;
      }

      const discovered = discoverBrickadiaDefinitionFile(defaultFileName);
      if (discovered) {
        addArg(`${argument}:${defaultPkg}=${discovered}`);
        watchedDefinitionFiles.push(discovered);
      }
      continue;
    }

    for (const [packageName, definitionPath] of entries) {
      const uri = resolveWorkspacePath(definitionPath);
      if (await utils.exists(uri)) {
        addArg(`${argument}:${packageName}=${uri.fsPath}`);
        watchedDefinitionFiles.push(uri.fsPath);
      } else {
        vscode.window.showWarningMessage(
          `Definitions file '${packageName}' at ${definitionPath} does not exist, types will not be provided from this file`,
        );
      }
    }
  }

  // Load extra documentation files
  const documentationFilesConfig =
    typesConfig.get<string[]>("documentationFiles") ?? [];
  if (documentationFilesConfig.length === 0) {
    const discovered = discoverBrickadiaDefinitionFile("BrickadiaDocs.json");
    if (discovered) {
      addArg(`--docs=${discovered}`);
      watchedDefinitionFiles.push(discovered);
    }
  } else {
    for (const documentationPath of documentationFilesConfig) {
      const uri = resolveWorkspacePath(documentationPath);
      if (await utils.exists(uri)) {
        addArg(`--docs=${uri.fsPath}`);
        watchedDefinitionFiles.push(uri.fsPath);
      } else {
        vscode.window.showWarningMessage(
          `Documentations file at ${documentationPath} does not exist`,
        );
      }
    }
  }

  watchDefinitionFiles(context, watchedDefinitionFiles);

  // Handle FFlags
  const fflags: FFlags = {};
  const fflagsConfig = vscode.workspace.getConfiguration(
    "brickadia-luau.fflags",
  );

  if (!fflagsConfig.get<boolean>("enableByDefault")) {
    addArg("--no-flags-enabled");
  }

  // Handle overrides
  const overridenFFlags = fflagsConfig.get<FFlags>("override");
  if (overridenFFlags) {
    for (let [name, value] of Object.entries(overridenFFlags)) {
      if (!isAlphanumericUnderscore(name)) {
        vscode.window.showWarningMessage(
          `Invalid FFlag name: '${name}'. It can only contain alphanumeric characters`,
        );
      }

      name = name.trim();
      value = value.trim();

      // Strip kind prefix if it was included
      for (const kind of FFLAG_KINDS) {
        if (name.startsWith(`${kind}`)) {
          name = name.substring(kind.length);
        }
      }

      // Validate that the name and value is valid
      if (name.length > 0 && value.length > 0) {
        fflags[name] = value;
      }
    }
  }

  const serverConfiguration = vscode.workspace.getConfiguration(
    "brickadia-luau.server",
  );

  const serverBinConfig = utils.resolvePath(
    serverConfiguration.get("path", "").trim(),
  );
  const serverBinUri =
    vscode.workspace.workspaceFolders &&
    vscode.workspace.workspaceFolders.length > 0
      ? utils.resolveUri(
          vscode.workspace.workspaceFolders[0].uri,
          serverBinConfig,
        )
      : vscode.Uri.file(serverBinConfig);
  let serverBinPath;

  if (serverBinConfig !== "" && (await utils.exists(serverBinUri))) {
    serverBinPath = serverBinUri.fsPath;
  } else {
    if (serverBinConfig !== "") {
      vscode.window.showWarningMessage(
        `Server binary at path \`${serverBinUri.fsPath}\` does not exist, falling back to bundled binary`,
      );
    }
    serverBinPath = vscode.Uri.joinPath(
      context.extensionUri,
      "bin",
      os.platform() === "win32" ? "server.exe" : "server",
    ).fsPath;
  }

  const transport =
    serverConfiguration.get<"stdio" | "pipe">(
      "communicationChannel",
      "stdio",
    ) === "pipe"
      ? TransportKind.pipe
      : TransportKind.stdio;

  const delayStartup = serverConfiguration.get<boolean>("delayStartup", false);
  if (delayStartup) {
    addArg("--delay-startup");
  }

  // Handle base luaurc
  const baseLuaurcConfig = serverConfiguration.get<string>("baseLuaurc");
  if (baseLuaurcConfig) {
    const uri = resolveWorkspacePath(baseLuaurcConfig);
    if (await utils.exists(uri)) {
      addArg(`--base-luaurc=${uri.fsPath}`);
    } else {
      vscode.window
        .showWarningMessage(
          `Base .luaurc file at ${baseLuaurcConfig} does not exist`,
          "Configure Settings",
        )
        .then((action) => {
          if (action === "Configure Settings") {
            vscode.commands.executeCommand(
              "workbench.action.openSettings",
              "brickadia-luau.server.baseLuaurc",
            );
          }
        });
    }
  }

  const run: Executable = {
    command: serverBinPath,
    args,
    transport,
  };

  // If debugging, run the locally build extension, with local type definitions file
  const debug: Executable = {
    command: process.env["LUAU_LSP_SERVER_PATH"]
      ? vscode.Uri.file(process.env["LUAU_LSP_SERVER_PATH"]).fsPath
      : serverBinPath,
    args: debugArgs,
    transport,
  };

  const serverOptions: ServerOptions = { run, debug };

  const clientOptions: LanguageClientOptions = {
    documentSelector: vscode.workspace
      .getConfiguration("brickadia-luau")
      .get<boolean>("analyzeLuaFiles", false)
      ? [
          { language: "luau", scheme: "file" },
          { language: "luau", scheme: "untitled" },
          { language: "lua", scheme: "file" },
          { language: "lua", scheme: "untitled" },
        ]
      : [
          { language: "luau", scheme: "file" },
          { language: "luau", scheme: "untitled" },
        ],
    diagnosticPullOptions: {
      onChange: vscode.workspace
        .getConfiguration("brickadia-luau.diagnostics")
        .get("pullOnChange", true),
      onSave: vscode.workspace
        .getConfiguration("brickadia-luau.diagnostics")
        .get("pullOnSave", true),
    },
    initializationOptions: {
      fflags,
    },
    markdown: {
      supportHtml: true,
    },
    errorHandler: new ClientErrorHandler(4),
    middleware: {
      provideOnTypeFormattingEdits: onTypeFormattingMiddleware,
    },
  };

  client = new LanguageClient(
    "brickadia-luau",
    "Brickadia Luau Language Server",
    serverOptions,
    clientOptions,
  );

  // Register commands
  client.onNotification("$/command", (params) => {
    if (SERVER_COMMANDS.has(params.command)) {
      vscode.commands.executeCommand(params.command, params.data);
    }
  });

  clientDisposables.push(
    vscode.commands.registerCommand(
      "brickadia-luau.rename",
      async (
        uriString: string,
        position: { line: number; character: number },
      ) => {
        const uri = vscode.Uri.parse(uriString);
        const pos = new vscode.Position(position.line, position.character);
        const editor = vscode.window.activeTextEditor;
        if (editor && editor.document.uri.toString() === uri.toString()) {
          editor.selection = new vscode.Selection(pos, pos);
          await vscode.commands.executeCommand("editor.action.rename");
        }
      },
    ),
  );

  clientDisposables.push(...registerComputeBytecode(context, client));
  clientDisposables.push(...registerComputeCompilerRemarks(context, client));
  clientDisposables.push(...registerComputeCodeGen(context, client));
  clientDisposables.push(...registerViewInternalSource(context, client));

  console.log("LSP Setup");
  await client.start();
  await vscode.commands.executeCommand(
    "setContext",
    "brickadia-luau.active",
    true,
  );
};

export async function activate(context: vscode.ExtensionContext) {
  console.log("Brickadia Luau activated");

  context.subscriptions.push(
    vscode.commands.registerCommand("brickadia-luau.reloadServer", async () => {
      vscode.window.showInformationMessage(
        "Reloading Brickadia Luau Language Server",
      );
      await requestRestartLanguageServer(context);
    }),
    vscode.commands.registerCommand("brickadia-luau.flushTimeTrace", async () => {
      if (client) {
        client.sendNotification("$/flushTimeTrace");
      }
    }),
    vscode.workspace.onDidChangeWorkspaceFolders(() => {
      void requestRestartLanguageServer(context);
    }),
  );

  context.subscriptions.push(
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration("brickadia-luau.activation")) {
        void requestRestartLanguageServer(context);
      } else if (e.affectsConfiguration("brickadia-luau.server")) {
        vscode.window
          .showInformationMessage(
            "Brickadia Luau server configuration has changed, reload server for this to take effect.",
            "Reload Language Server",
          )
          .then((command) => {
            if (command === "Reload Language Server") {
              vscode.commands.executeCommand("brickadia-luau.reloadServer");
            }
          });
      } else if (
        e.affectsConfiguration("brickadia-luau.fflags") ||
        e.affectsConfiguration(
          "brickadia-luau.completion.enableFragmentAutocomplete",
        )
      ) {
        vscode.window
          .showInformationMessage(
            "Brickadia Luau FFlags have been changed, reload server for this to take effect.",
            "Reload Language Server",
          )
          .then((command) => {
            if (command === "Reload Language Server") {
              vscode.commands.executeCommand("brickadia-luau.reloadServer");
            }
          });
      } else if (
        e.affectsConfiguration("brickadia-luau.types") ||
        e.affectsConfiguration("brickadia-luau.platform.type") ||
        e.affectsConfiguration("brickadia-luau.analyzeLuaFiles")
      ) {
        vscode.window
          .showInformationMessage(
            "Brickadia Luau type definitions have been changed, reload server for this to take effect.",
            "Reload Language Server",
          )
          .then((command) => {
            if (command === "Reload Language Server") {
              vscode.commands.executeCommand("brickadia-luau.reloadServer");
            }
          });
      }
    }),
  );

  await requestRestartLanguageServer(context);
}

export async function deactivate() {
  await stopLanguageServer();
}
