// SPDX-License-Identifier: GPL-3.0-or-later
// @vitest-environment jsdom

import { act, createElement } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeAll, describe, expect, it } from "vitest";
import type { BoardClient, Entry } from "../src/protocol";
import { FilesList } from "../src/ui/board/FilesList";
import { TooltipProvider } from "../src/ui/components/tooltip";

const entry = (id: string, size: number, sha256: string | null): Entry => ({
  id,
  size,
  sha256,
  name: null,
  version: null,
});

describe("the size cell of a Files row", () => {
  let root: Root | null = null;

  beforeAll(() => {
    // React reads this flag to allow act() outside a test renderer.
    (globalThis as { IS_REACT_ACT_ENVIRONMENT?: boolean }).IS_REACT_ACT_ENVIRONMENT = true;
    globalThis.ResizeObserver ??= class {
      observe(): void {}
      unobserve(): void {}
      disconnect(): void {}
    };
  });

  afterEach(async () => {
    await act(async () => root?.unmount());
    root = null;
    document.body.replaceChildren();
  });

  it("shows Unknown for size 0 without a SHA-256 and 0 B for an empty file", async () => {
    const container = document.body.appendChild(document.createElement("div"));
    root = createRoot(container);
    const list = {
      status: "known" as const,
      entries: [entry("unreadable", 0, null), entry("empty", 0, "0".repeat(64)), entry("known", 2970, null)],
      staleSince: null,
    };
    const noop = (): void => {};
    await act(async () =>
      root?.render(
        createElement(
          TooltipProvider,
          null,
          createElement(FilesList, {
            client: {} as BoardClient,
            kind: "playlist",
            list,
            activePlaylist: null,
            disabled: false,
            onChanged: noop,
            onError: noop,
            onUpload: noop,
            onNewPlaylist: noop,
            uploadDisabledReason: null,
          }),
        ),
      ),
    );
    const size = (id: string): string | null | undefined =>
      container.querySelector(`[data-testid="size-${id}"]`)?.textContent;
    expect(size("unreadable")).toBe("Unknown");
    expect(size("empty")).toBe("0 B");
    expect(size("known")).toBe("2.9 KB");
  });
});
