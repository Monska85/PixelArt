// SPDX-License-Identifier: GPL-3.0-or-later
// @vitest-environment jsdom

import { act, createElement } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeAll, describe, expect, it } from "vitest";
import type { Entry } from "../src/protocol";
import { StorageCard } from "../src/ui/board/StorageCard";

const entry = (id: string, size: number, sha256: string | null): Entry => ({
  id,
  size,
  sha256,
  name: null,
  version: null,
});

describe("the estimate of the Storage card", () => {
  let root: Root | null = null;

  beforeAll(() => {
    // React reads this flag to allow act() outside a test renderer.
    (globalThis as { IS_REACT_ACT_ENVIRONMENT?: boolean }).IS_REACT_ACT_ENVIRONMENT = true;
  });

  afterEach(async () => {
    await act(async () => root?.unmount());
    root = null;
    document.body.replaceChildren();
  });

  async function estimate(animations: Entry[]): Promise<string | null | undefined> {
    const container = document.body.appendChild(document.createElement("div"));
    root = createRoot(container);
    await act(async () =>
      root?.render(createElement(StorageCard, { storage: { total: 983_040, used: 4_096 }, animations, playlists: [] })),
    );
    return container.querySelector('[data-testid="storage-estimate"]')?.textContent;
  }

  it("gives no estimate when no animation has a known size", async () => {
    expect(await estimate([entry("a", 0, null), entry("b", 0, null)])).toBe(
      "None of the stored animations has a known size above 0 B, so there is no estimate.",
    );
  });

  it("gives no estimate when every animation of known size is empty", async () => {
    expect(await estimate([entry("a", 0, "0".repeat(64)), entry("b", 0, null)])).toBe(
      "None of the stored animations has a known size above 0 B, so there is no estimate.",
    );
  });

  it("asks for an animation when none is stored", async () => {
    expect(await estimate([])).toBe("Store an animation to see how many more would fit.");
  });
});
