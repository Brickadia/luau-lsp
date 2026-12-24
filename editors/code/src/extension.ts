import * as vscode from "vscode";
import { execFile } from "child_process";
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

import { HoverColors } from "./hoverColors";
import { LinkColors } from "./linkColors";

import { onTypeFormattingMiddleware } from "./onTypeFormattingMiddleware";

import { registerViewInternalSource } from "./internalSource";

import * as utils from "./utils";

let client: LanguageClient | undefined = undefined;
let hoverColors: HoverColors;
let linkColors: LinkColors;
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

const resolveServerBinaryPath = async (
  context: vscode.ExtensionContext,
): Promise<string> => {
  const serverConfiguration = vscode.workspace.getConfiguration(
    "brickadia-luau.server",
  );
  const serverBinConfig = utils.resolvePath(
    serverConfiguration.get("path", "").trim(),
  );

  if (serverBinConfig !== "") {
    if (!path.isAbsolute(serverBinConfig)) {
      vscode.window.showWarningMessage(
        `Server binary path \`${serverBinConfig}\` must be absolute, falling back to bundled binary`,
      );
    } else {
      const serverBinUri = vscode.Uri.file(serverBinConfig);
      if (await utils.exists(serverBinUri)) {
        return serverBinUri.fsPath;
      }
      vscode.window.showWarningMessage(
        `Server binary at path \`${serverBinUri.fsPath}\` does not exist, falling back to bundled binary`,
      );
    }
  }

  return vscode.Uri.joinPath(
    context.extensionUri,
    "bin",
    os.platform() === "win32" ? "brickadia-luau-lsp.exe" : "brickadia-luau-lsp",
  ).fsPath;
};

const detectBrickadiaWorkspace = (
  serverBinPath: string,
  folderPaths: string[],
): Promise<boolean> => {
  return new Promise((resolve) => {
    execFile(serverBinPath, ["detect", ...folderPaths], { timeout: 5000 }, (err) => {
      resolve(err === null);
    });
  });
};

const shouldActivateForWorkspace = async (
  serverBinPath: string,
): Promise<boolean> => {
  const mode = vscode.workspace
    .getConfiguration("brickadia-luau")
    .get<ActivationMode>("activation", "auto");

  if (mode === "off") {
    return false;
  }
  if (mode === "always") {
    return true;
  }

  const hasExplicitTypesFor = (scope?: vscode.ConfigurationScope) => {
    const typesConfig = vscode.workspace.getConfiguration(
      "brickadia-luau.types",
      scope,
    );
    return (
      Object.keys(
        typesConfig.get<Record<string, string>>("definitionFiles") ?? {},
      ).length > 0 ||
      Object.keys(
        typesConfig.get<Record<string, string>>("contentDefinitionFiles") ?? {},
      ).length > 0 ||
      Object.keys(
        typesConfig.get<Record<string, string>>("terrainDefinitionFiles") ?? {},
      ).length > 0 ||
      (typesConfig.get<string[]>("documentationFiles") ?? []).length > 0
    );
  };

  const folders = vscode.workspace.workspaceFolders;
  if (
    hasExplicitTypesFor() ||
    (folders && folders.some((folder) => hasExplicitTypesFor(folder.uri)))
  ) {
    return true;
  }

  if (!folders || folders.length === 0) {
    return false;
  }

  return detectBrickadiaWorkspace(
    serverBinPath,
    folders.map((folder) => folder.uri.fsPath),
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

  const serverBinPath = await resolveServerBinaryPath(context);
  const debugBinPath = process.env["LUAU_LSP_SERVER_PATH"]
    ? vscode.Uri.file(process.env["LUAU_LSP_SERVER_PATH"]).fsPath
    : serverBinPath;
  const detectBinPath =
    context.extensionMode === vscode.ExtensionMode.Development
      ? debugBinPath
      : serverBinPath;

  if (!(await shouldActivateForWorkspace(detectBinPath))) {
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
        continue;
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
    const expandedBase = utils.resolvePath(baseLuaurcConfig);
    if (/^[\\/]{2}/.test(expandedBase)) {
      vscode.window.showWarningMessage(
        `Ignoring UNC/network base .luaurc path \`${baseLuaurcConfig}\``,
      );
    } else if (!vscode.workspace.isTrusted && !path.isAbsolute(expandedBase)) {
      vscode.window.showWarningMessage(
        `Ignoring relative base .luaurc path \`${baseLuaurcConfig}\` in untrusted workspace`,
      );
    } else {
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
  }

  const run: Executable = {
    command: serverBinPath,
    args,
    transport,
  };

  const debug: Executable = {
    command: debugBinPath,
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
      workspaceTrusted: vscode.workspace.isTrusted,
      coloredHover: true,
    },
    errorHandler: new ClientErrorHandler(4),
    middleware: {
      provideOnTypeFormattingEdits: onTypeFormattingMiddleware,
      provideHover: async (document, position, token, next) =>
        hoverColors.apply(await next(document, position, token)),
      provideDocumentSemanticTokens: async (document, token, next) => {
        const version = document.version;
        const tokens = await next(document, token);
        const legend =
          client?.initializeResult?.capabilities.semanticTokensProvider?.legend;
        // If the text has changed since, VS Code asks again
        if (tokens && legend && document.version === version) {
          linkColors.update(document, tokens, legend.tokenTypes);
        }
        return tokens;
      },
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
  hoverColors = new HoverColors(context);
  linkColors = new LinkColors(context);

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
    vscode.workspace.onDidGrantWorkspaceTrust(() => {
      void requestRestartLanguageServer(context);
    }),
  );

  context.subscriptions.push(
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration("brickadia-luau.activation")) {
        void requestRestartLanguageServer(context);
      } else if (!client && e.affectsConfiguration("brickadia-luau.types")) {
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
      } else if (e.affectsConfiguration("brickadia-luau.analyzeLuaFiles")) {
        vscode.window
          .showInformationMessage(
            "Brickadia Luau file selection has changed, reload server for this to take effect.",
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
