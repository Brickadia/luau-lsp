import { readFile } from "fs/promises";
import * as path from "path";
import * as vscode from "vscode";

/**
 * Gives the names in the text of a hover the same colors as in code.
 *
 * The server marks each name with its semantic token, as in `color:var(--luau-class-defaultLibrary)`. Extensions can't ask
 * VS Code for the color of a token, so this finds it as VS Code does, in the file of the active theme.
 */

type TokenColor = {
  scope?: string | string[];
  settings?: { foreground?: string };
};
type SemanticColors = Record<string, string | { foreground?: string }>;

export type Theme = {
  include?: string;
  tokenColors?: TokenColor[] | string;
  semanticHighlighting?: boolean;
  semanticTokenColors?: SemanticColors;
};

/** The scopes to look up for a token selector, in order */
export type TokenScopes = Record<string, string[]>;

/** What VS Code uses, from its tokenClassificationRegistry.ts */
const DEFAULT_SCOPES: TokenScopes = {
  namespace: ["entity.name.namespace"],
  type: ["entity.name.type", "support.type"],
  class: ["entity.name.type.class", "support.class"],
  enum: ["entity.name.type.enum"],
  function: ["entity.name.function", "support.function"],
  method: ["entity.name.function.member", "support.function"],
  variable: ["variable.other.readwrite", "entity.name.variable"],
  property: ["variable.other.property"],
  string: ["string"],
  enumMember: ["variable.other.enummember"],
  "variable.readonly": ["variable.other.constant"],
  "property.readonly": ["variable.other.constant.property"],
  "type.defaultLibrary": ["support.type"],
  "class.defaultLibrary": ["support.class"],
  "variable.defaultLibrary": ["support.variable", "support.other.variable"],
  "variable.defaultLibrary.readonly": ["support.constant"],
  "property.defaultLibrary": ["support.variable.property"],
  "property.defaultLibrary.readonly": ["support.constant.property"],
  "function.defaultLibrary": ["support.function"],
  "method.defaultLibrary": ["support.function"],
};

/**
 * What the server starts a hover with that has colors. Comments can come from mods of others, and could have the same HTML
 * in them, but never at the very start.
 */
const COLORED_HOVER = "<!--luau-colors-->";

/** The server's token for the path of a script, which has the color of a link. Hovers can use that one by its name. */
const LINK_TOKEN = "link";
const LINK_COLOR = "var(--vscode-textLink-foreground)";

const HEX_COLOR = /^#(?:[0-9a-f]{3,4}|[0-9a-f]{6}|[0-9a-f]{8})$/i;

/** Themes that include each other would otherwise be read forever */
const MAX_INCLUDED_THEMES = 10;

const MARKED_NAME = /<span style="color:var\(--luau-([a-zA-Z-]+)\);">([\w./-]+)<\/span>/g;

/** Themes are JSON files that can have comments and trailing commas */
export function parseTheme(text: string): Theme {
  const strings = /("(?:\\.|[^"\\])*")/;
  return JSON.parse(
    text
      .replace(/^\uFEFF/, "")
      .replace(
        /("(?:\\.|[^"\\])*")|\/\/[^\r\n]*|\/\*[\s\S]*?\*\//g,
        (_, string) => string ?? "",
      )
      .split(strings)
      .map((part, i) => (i % 2 ? part : part.replace(/,(?=\s*[}\]])/g, "")))
      .join(""),
  );
}

async function readTheme(
  file: string,
  remaining = MAX_INCLUDED_THEMES,
): Promise<Theme> {
  const theme = parseTheme(await readFile(file, "utf8"));
  const base =
    theme.include && remaining > 0
      ? await readTheme(
          path.join(path.dirname(file), theme.include),
          remaining - 1,
        )
      : {};
  const colors = (t: Theme) =>
    Array.isArray(t.tokenColors) ? t.tokenColors : [];
  return {
    tokenColors: [...colors(base), ...colors(theme)],
    semanticHighlighting:
      theme.semanticHighlighting ?? base.semanticHighlighting,
    semanticTokenColors: {
      ...base.semanticTokenColors,
      ...theme.semanticTokenColors,
    },
  };
}

function findScopeColor(theme: Theme, scope: string): string | undefined {
  let color: string | undefined;
  let bestLength = 0;
  for (const rule of theme.tokenColors as TokenColor[]) {
    const scopes = Array.isArray(rule.scope)
      ? rule.scope
      : (rule.scope ?? "").split(",");
    for (const selector of scopes.map((s) => s.trim())) {
      const matches = selector && `${scope}.`.startsWith(`${selector}.`);
      if (matches && selector.length >= bestLength && rule.settings?.foreground) {
        bestLength = selector.length;
        color = rule.settings.foreground;
      }
    }
  }
  return color;
}

/** Finds the value of the most specific selector, such as `property.readonly`, that matches the token and has a value */
function findMostSpecific<T>(
  token: string,
  selectors: [string, T][],
  getColor: (value: T) => string | undefined,
): string | undefined {
  const [type, ...modifiers] = token.split("-");
  let color: string | undefined;
  let bestScore = -1;
  for (const [selector, value] of selectors) {
    const [name, language] = selector.split(":");
    const [selectedType, ...selectedModifiers] = name.split(".");
    if (
      (selectedType !== "*" && selectedType !== type) ||
      (language && language !== "luau") ||
      !selectedModifiers.every((modifier) => modifiers.includes(modifier))
    ) {
      continue;
    }
    const score =
      selectedModifiers.length * 100 +
      (selectedType === "*" ? 0 : 100) +
      (language ? 10 : 0);
    const candidate = score >= bestScore ? getColor(value) : undefined;
    if (candidate) {
      bestScore = score;
      color = candidate;
    }
  }
  return color;
}

/** Finds the color of a token written as its type and modifiers, such as `variable-readonly` */
export function findTokenColor(
  theme: Theme,
  languageScopes: TokenScopes,
  token: string,
): string | undefined {
  return (
    findMostSpecific(
      token,
      Object.entries(theme.semanticTokenColors ?? {}),
      (value) => (typeof value === "string" ? value : value.foreground),
    ) ??
    findMostSpecific(
      token,
      [...Object.entries(DEFAULT_SCOPES), ...Object.entries(languageScopes)],
      (scopes) => {
        for (const scope of scopes) {
          const color = findScopeColor(theme, scope);
          if (color) {
            return color;
          }
        }
      },
    )
  );
}

/** Replaces the marks of the server with colors, or removes them where there is no color */
export function applyColors(
  markdown: string,
  getColor: (token: string) => string | undefined,
): string {
  return markdown.replace(MARKED_NAME, (_, token, name) => {
    const color = getColor(token);
    return color && (color === LINK_COLOR || HEX_COLOR.test(color))
      ? `<span style="color:${color};">${name}</span>`
      : name;
  });
}

function getThemeName(): string | undefined {
  const { ColorThemeKind } = vscode;
  const kind = vscode.window.activeColorTheme.kind;
  const window = vscode.workspace.getConfiguration("window");
  const workbench = vscode.workspace.getConfiguration("workbench");
  if (window.get("autoDetectHighContrast")) {
    if (kind === ColorThemeKind.HighContrast) {
      return workbench.get("preferredHighContrastColorTheme");
    }
    if (kind === ColorThemeKind.HighContrastLight) {
      return workbench.get("preferredHighContrastLightColorTheme");
    }
  }
  if (window.get("autoDetectColorScheme")) {
    return workbench.get(
      kind === ColorThemeKind.Light
        ? "preferredLightColorTheme"
        : "preferredDarkColorTheme",
    );
  }
  return workbench.get("colorTheme");
}

async function readActiveTheme(): Promise<Theme | undefined> {
  const name = getThemeName();
  for (const extension of vscode.extensions.all) {
    const themes = extension.packageJSON.contributes?.themes ?? [];
    for (const { id, label, path: file } of themes) {
      if (id === name || (!id && label === name)) {
        return readTheme(path.join(extension.extensionPath, file));
      }
    }
  }
  return undefined;
}

/** Semantic highlighting can be off, and then the names in comments have no colors either */
function isHighlighted(theme: Theme): boolean {
  const setting = vscode.workspace
    .getConfiguration("editor.semanticHighlighting")
    .get<boolean | string>("enabled");
  return typeof setting === "boolean"
    ? setting
    : (theme.semanticHighlighting ?? false);
}

export class HoverColors {
  private theme: Promise<Theme | undefined> | undefined;
  private readonly languageScopes: TokenScopes;

  constructor(context: vscode.ExtensionContext) {
    this.languageScopes =
      context.extension.packageJSON.contributes.semanticTokenScopes[0].scopes;
    context.subscriptions.push(
      vscode.window.onDidChangeActiveColorTheme(() => {
        this.theme = undefined;
      }),
    );
  }

  async apply(
    hover: vscode.Hover | null | undefined,
  ): Promise<vscode.Hover | null | undefined> {
    const marked = hover?.contents.filter(
      (content): content is vscode.MarkdownString =>
        content instanceof vscode.MarkdownString &&
        content.value.startsWith(COLORED_HOVER),
    );
    if (!marked?.length) {
      return hover;
    }

    this.theme ??= readActiveTheme().catch((error) => {
      console.error("Could not read the colors of the active theme", error);
      return undefined;
    });
    const theme = await this.theme;
    for (const content of marked) {
      content.value = applyColors(
        content.value.slice(COLORED_HOVER.length),
        (token) =>
          theme && isHighlighted(theme)
            ? token === LINK_TOKEN
              ? LINK_COLOR
              : findTokenColor(theme, this.languageScopes, token)
            : undefined,
      );
      content.supportHtml = true;
    }
    return hover;
  }
}
