import * as vscode from "vscode";

const LINK_TOKEN = "link";

/**
 * Gives the paths of scripts in comments the color that links have in the active theme.
 *
 * The server marks them with their own kind of semantic token. Themes only have colors for the usual kinds, and a token
 * can't use the color of links, but a decoration can.
 */
export class LinkColors {
  private readonly decoration = vscode.window.createTextEditorDecorationType({
    color: new vscode.ThemeColor("textLink.foreground"),
    rangeBehavior: vscode.DecorationRangeBehavior.ClosedClosed,
  });
  private readonly links = new Map<vscode.TextDocument, vscode.Range[]>();

  constructor(context: vscode.ExtensionContext) {
    context.subscriptions.push(
      this.decoration,
      // An editor that opens a document again doesn't always ask for its tokens again
      vscode.window.onDidChangeVisibleTextEditors((editors) =>
        editors.forEach((editor) => this.show(editor)),
      ),
      vscode.workspace.onDidCloseTextDocument((document) =>
        this.links.delete(document),
      ),
    );
  }

  private show(editor: vscode.TextEditor) {
    const links = this.links.get(editor.document);
    if (links) {
      editor.setDecorations(this.decoration, links);
    }
  }

  /** Finds the links in the tokens of a document. The legend has the name of each kind of token. */
  update(
    document: vscode.TextDocument,
    tokens: vscode.SemanticTokens,
    legend: string[],
  ) {
    const type = legend.indexOf(LINK_TOKEN);
    const links: vscode.Range[] = [];
    let line = 0;
    let character = 0;
    // Five numbers for each token. Its position is relative to the one before it.
    for (let i = 0; i + 4 < tokens.data.length; i += 5) {
      const [lines, characters, length, tokenType] = tokens.data.subarray(i);
      line += lines;
      character = lines ? characters : character + characters;
      if (tokenType === type) {
        links.push(
          new vscode.Range(line, character, line, character + length),
        );
      }
    }
    this.links.set(document, links);
    for (const editor of vscode.window.visibleTextEditors) {
      if (editor.document === document) {
        this.show(editor);
      }
    }
  }
}
