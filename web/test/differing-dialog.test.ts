// SPDX-License-Identifier: GPL-3.0-or-later
// @vitest-environment jsdom

import { act, createElement, useEffect } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeAll, describe, expect, it } from "vitest";
import type { Entry } from "../src/protocol";
import type { PlanEntry } from "../src/queue/plan";
import { useUploadDialogs } from "../src/ui/common/UploadDialogs";

const stored = (size: number, sha256: string | null): Entry => ({ id: "a", size, sha256, name: null, version: null });

const differing = (entry: Entry): PlanEntry => ({
  file: { kind: "animation", id: "a", bytes: new Uint8Array(10), sha256: "1".repeat(64), origin: "a.json" },
  status: "different",
  stored: entry,
});

/** Opens the replace dialog for the given entries. */
function Host({ entries }: { entries: PlanEntry[] }) {
  const { dialogs, askDiffering } = useUploadDialogs();
  useEffect(() => {
    void askDiffering(entries);
    // Ask once, on mount.
  }, []);
  return dialogs;
}

describe("the replace dialog", () => {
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

  async function listed(entry: Entry): Promise<string | null | undefined> {
    const container = document.body.appendChild(document.createElement("div"));
    root = createRoot(container);
    await act(async () => root?.render(createElement(Host, { entries: [differing(entry)] })));
    return document.querySelector('[data-testid="differing-files"] li span')?.textContent;
  }

  it("shows an unknown stored size as Unknown", async () => {
    expect(await listed(stored(0, null))).toBe("animation, Unknown on the board, 10 B new");
  });

  it("shows an empty stored file as 0 B", async () => {
    expect(await listed(stored(0, "0".repeat(64)))).toBe("animation, 0 B on the board, 10 B new");
  });
});
