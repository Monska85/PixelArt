// SPDX-License-Identifier: GPL-3.0-or-later

import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { BoardClient, sha256Hex } from "../src/protocol";
import type { QueueFile } from "../src/queue/plan";
import { runQueue, type Notice, type RunDeps, type RunResult } from "../src/queue/run";
import type { Manifest } from "../src/release/manifest";
import { shownError, toShownError } from "../src/ui/errors";
import { refusalProblem, summaryReport } from "../src/ui/queue/summary";
import { sendQueue } from "../src/ui/upload";
import { FakeBoard } from "./fakeBoard";
import { text } from "./helpers";

const animation = (name: string): Uint8Array =>
  text(
    `{"format":"pixelart/1","name":"${name}","canvas":{"width":16,"height":16},"sprites":{"a":{"points":[[1,1,"#ff0000"]]}},"timeline":[{"show":["a"]}]}`,
  );
const playlist = (animationId: string): Uint8Array =>
  text(`{"format":"pixelart-playlist/1","canvas":{"width":16,"height":16},"items":[{"animation":"${animationId}"}]}`);

async function file(kind: "animation" | "playlist", id: string, bytes: Uint8Array): Promise<QueueFile> {
  return { kind, id, bytes, sha256: await sha256Hex(bytes), origin: `${id}.yaml` };
}

describe("running the queue", () => {
  let board: FakeBoard;
  let client: BoardClient;
  let notices: Notice[];
  let deps: RunDeps;
  const differing = vi.fn();
  const missing = vi.fn();

  beforeEach(async () => {
    vi.useFakeTimers({ toFake: ["setTimeout", "clearTimeout"] });
    board = new FakeBoard();
    client = new BoardClient(board, { firstSeq: 1 });
    await client.handshake();
    notices = [];
    differing.mockReset().mockResolvedValue("replace");
    missing.mockReset().mockResolvedValue(true);
    deps = {
      client,
      ask: { differing, missing },
      notify: (notice) => notices.push(notice),
      storage: async () => board.storage,
      send: (sends, skipped) => sendQueue(client, sends, skipped),
      manifest: null,
    };
  });
  afterEach(() => vi.useRealTimers());

  const begins = (): string[] => board.requests.filter((r) => r.cmd === "put_begin").map((r) => `${r.kind}/${r.id}`);
  const summaryOf = (result: RunResult) => {
    if (result.status !== "summary") throw new Error(`expected a summary, got ${result.status}`);
    return result.summary;
  };

  it("sends missing files, animations first, without a question", async () => {
    const result = await runQueue(deps, [
      await file("playlist", "p", playlist("a")),
      await file("animation", "a", animation("A")),
    ]);
    expect(summaryOf(result).uploaded.map((u) => u.file.id)).toEqual(["a", "p"]);
    expect(begins()).toEqual(["animation/a", "playlist/p"]);
    expect(differing).not.toHaveBeenCalled();
    expect(missing).not.toHaveBeenCalled();
  });

  it("keeps the first of two files with the same kind and ID and says so when they differ", async () => {
    const result = await runQueue(deps, [
      await file("animation", "a", animation("First")),
      await file("animation", "a", animation("First")),
      await file("animation", "a", animation("Second")),
    ]);
    expect(summaryOf(result).uploaded).toHaveLength(1);
    expect(begins()).toEqual(["animation/a"]);
    expect(notices).toEqual([expect.objectContaining({ code: "duplicate", warning: true })]);
    expect(board.files.animation.get("a")).toEqual(animation("First"));
  });

  it("skips an identical file without asking and sends nothing when that is all there is", async () => {
    board.files.animation.set("a", animation("A"));
    const summary = summaryOf(await runQueue(deps, [await file("animation", "a", animation("A"))]));
    expect(summary.skipped).toEqual([expect.objectContaining({ reason: "identical" })]);
    expect(summary.uploaded).toEqual([]);
    expect(differing).not.toHaveBeenCalled();
    expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);
  });

  describe("files that differ from the board's", () => {
    beforeEach(() => board.files.animation.set("a", animation("Old")));

    it("asks once with every differing file and replaces them on Replace", async () => {
      board.files.animation.set("b", animation("OldB"));
      const result = await runQueue(deps, [
        await file("animation", "a", animation("New")),
        await file("animation", "b", animation("NewB")),
        await file("animation", "c", animation("C")),
      ]);
      expect(differing).toHaveBeenCalledOnce();
      expect(differing.mock.calls[0]?.[0].map((e: { file: QueueFile }) => e.file.id)).toEqual(["a", "b"]);
      expect(summaryOf(result).uploaded).toHaveLength(3);
      expect(board.files.animation.get("a")).toEqual(animation("New"));
    });

    it("sends only the missing files on Keep the board's and counts the rest as kept", async () => {
      differing.mockResolvedValue("keep");
      const summary = summaryOf(
        await runQueue(deps, [
          await file("animation", "a", animation("New")),
          await file("animation", "c", animation("C")),
        ]),
      );
      expect(summary.uploaded.map((u) => u.file.id)).toEqual(["c"]);
      expect(summary.skipped).toEqual([expect.objectContaining({ reason: "kept" })]);
      expect(board.files.animation.get("a")).toEqual(animation("Old"));
    });

    it("sends nothing on Cancel", async () => {
      differing.mockResolvedValue(null);
      const result = await runQueue(deps, [
        await file("animation", "a", animation("New")),
        await file("animation", "c", animation("C")),
      ]);
      expect(result).toEqual({ status: "cancelled" });
      expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);
    });
  });

  describe("playlists and their animations", () => {
    it("asks about an animation found nowhere, and Cancel sends nothing", async () => {
      missing.mockResolvedValue(false);
      const result = await runQueue(deps, [await file("playlist", "p", playlist("gone"))]);
      expect(missing).toHaveBeenCalledWith([{ animation: "gone", playlists: ["p"] }]);
      expect(result).toEqual({ status: "cancelled" });
      expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);
    });

    it("sends the playlist anyway when the user agrees", async () => {
      const summary = summaryOf(await runQueue(deps, [await file("playlist", "p", playlist("gone"))]));
      expect(summary.uploaded.map((u) => u.file.id)).toEqual(["p"]);
    });

    it("accepts the board's own copy of an animation without asking", async () => {
      board.files.animation.set("a", animation("A"));
      const summary = summaryOf(await runQueue(deps, [await file("playlist", "p", playlist("a"))]));
      expect(missing).not.toHaveBeenCalled();
      expect(summary.uploaded.map((u) => u.file.id)).toEqual(["p"]);
    });

    describe("from the Library", () => {
      const bytes = animation("Lib");
      const manifest = async (): Promise<Manifest> => ({
        version: "1.0.0",
        contentVersion: null,
        hasFirmware: true,
        animations: [{ id: "lib", name: null, version: 1, size: bytes.length, sha256: await sha256Hex(bytes) }],
        playlists: [],
        schedules: [],
        play: [],
      });

      it("downloads it and sends it before the playlist", async () => {
        const download = vi.fn(async () => bytes);
        const result = await runQueue({ ...deps, manifest: await manifest(), download }, [
          await file("playlist", "p", playlist("lib")),
        ]);
        expect(summaryOf(result).uploaded.map((u) => u.file.id)).toEqual(["lib", "p"]);
        expect(download).toHaveBeenCalledOnce();
        expect(missing).not.toHaveBeenCalled();
      });

      it("counts a download that fails as found nowhere and says why", async () => {
        const download = vi.fn(async () => {
          throw new Error("offline");
        });
        const result = await runQueue({ ...deps, manifest: await manifest(), download }, [
          await file("playlist", "p", playlist("lib")),
        ]);
        expect(notices).toEqual([expect.objectContaining({ context: "Installing animation lib" })]);
        expect(missing).toHaveBeenCalledWith([{ animation: "lib", playlists: ["p"] }]);
        expect(summaryOf(result).uploaded.map((u) => u.file.id)).toEqual(["p"]);
      });

      it("sends the playlist without asking when the download fails but the board stores the animation", async () => {
        board.files.animation.set("lib", bytes);
        const download = vi.fn(async () => {
          throw new Error("offline");
        });
        const result = await runQueue({ ...deps, manifest: await manifest(), download }, [
          await file("playlist", "p", playlist("lib")),
        ]);
        expect(notices).toEqual([expect.objectContaining({ context: "Installing animation lib" })]);
        expect(missing).not.toHaveBeenCalled();
        expect(summaryOf(result).uploaded.map((u) => u.file.id)).toEqual(["p"]);
      });

      it("names only the playlists that reference an animation that cannot be taken", async () => {
        const download = vi.fn(async () => {
          throw new Error("offline");
        });
        await runQueue({ ...deps, manifest: await manifest(), download }, [
          await file("playlist", "p", playlist("lib")),
          await file("playlist", "q", playlist("other")),
        ]);
        expect(missing).toHaveBeenCalledWith(expect.arrayContaining([{ animation: "lib", playlists: ["p"] }]));
        expect(missing.mock.calls[0]?.[0]).not.toContainEqual({ animation: "lib", playlists: ["p", "q"] });
      });

      it("counts a published file that fails the app's check as found nowhere", async () => {
        const download = vi.fn(async () => text(`{"format":"pixelart/1"}`));
        await runQueue({ ...deps, manifest: await manifest(), download }, [
          await file("playlist", "p", playlist("lib")),
        ]);
        expect(notices).toEqual([expect.objectContaining({ code: "rejected" })]);
        expect(missing).toHaveBeenCalledOnce();
      });
    });
  });

  describe("refusals", () => {
    it("refuses with read_failed when the board's list cannot be read", async () => {
      board.override = (r) => (r.cmd === "list" ? { ok: false, error: "busy", message: "try later" } : undefined);
      const result = await runQueue(deps, [await file("animation", "a", animation("A"))]);
      expect(result).toMatchObject({ status: "refused", refusal: { reason: "read_failed", error: { code: "busy" } } });
    });

    it("refuses with read_failed when the board's free space cannot be read", async () => {
      const failing = { ...deps, storage: async () => Promise.reject(new Error("no answer")) };
      const result = await runQueue(failing, [await file("animation", "a", animation("A"))]);
      expect(result).toMatchObject({ status: "refused", refusal: { reason: "read_failed" } });
      expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);
    });

    it("refuses with no_space before sending anything, with the shortage", async () => {
      board.storage = { total: 8192, used: 8192 };
      const result = await runQueue(deps, [await file("animation", "a", animation("A"))]);
      expect(result).toMatchObject({ status: "refused", refusal: { reason: "no_space", space: { short: 4096 } } });
      expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);
    });

    it("refuses a replacement when the board has no room for both copies", async () => {
      board.files.animation.set("a", animation("Old"));
      board.storage = { total: 8192, used: 8192 };
      const result = await runQueue(deps, [await file("animation", "a", animation("New"))]);
      expect(result).toMatchObject({ status: "refused", refusal: { reason: "no_space" } });
    });

    it("refuses with failed when sending throws, as when another upload holds the lock", async () => {
      const error = new Error("locked");
      const result = await runQueue({ ...deps, send: async () => Promise.reject(error) }, [
        await file("animation", "a", animation("A")),
      ]);
      expect(result).toEqual({ status: "refused", refusal: { reason: "failed", error } });
    });
  });

  describe("an install", () => {
    const install = (extra: Partial<RunDeps> = {}): RunDeps => ({ ...deps, install: true, ...extra });
    // 40,960 free: the playlist (one block) leaves 36,864, one animation of one block leaves the 32 KiB reserve.
    const tight = { total: 49152, used: 8192 };
    const queue = async (): Promise<QueueFile[]> => [
      await file("animation", "a", animation("A")),
      await file("animation", "b", animation("B")),
      await file("animation", "c", animation("C")),
      await file("playlist", "p", playlist("a")),
    ];

    it("sends the playlists before the animations", async () => {
      const summary = summaryOf(await runQueue(install(), await queue()));
      expect(begins()).toEqual(["playlist/p", "animation/a", "animation/b", "animation/c"]);
      expect(summary.skipped).toEqual([]);
    });

    it("skips the animations that would leave less than 32 KiB free and sends the rest", async () => {
      board.storage = tight;
      const summary = summaryOf(await runQueue(install(), await queue()));
      expect(begins()).toEqual(["playlist/p", "animation/a"]);
      expect(summary.skipped.map((s) => `${s.file.id} ${s.reason}`)).toEqual(["b no_space", "c no_space"]);
    });

    it("asks before it starts when some animations will not fit, and sends nothing on Cancel", async () => {
      board.storage = tight;
      const noSpace = vi.fn().mockResolvedValue(false);
      const result = await runQueue(install({ ask: { differing, missing, noSpace } }), await queue());
      expect(result).toEqual({ status: "cancelled" });
      expect(noSpace.mock.calls[0]?.[0].map((e: { file: QueueFile }) => e.file.id)).toEqual(["b", "c"]);
      expect(begins()).toEqual([]);

      noSpace.mockResolvedValue(true);
      summaryOf(await runQueue(install({ ask: { differing, missing, noSpace } }), await queue()));
      expect(begins()).toEqual(["playlist/p", "animation/a"]);
    });

    it("does not ask when every animation is skipped and nothing else is left to send", async () => {
      // 28,672 free: no animation leaves the 32 KiB reserve, and the queue holds only animations.
      board.storage = { total: 36864, used: 8192 };
      const noSpace = vi.fn().mockResolvedValue(true);
      const summary = summaryOf(
        await runQueue(install({ ask: { differing, missing, noSpace } }), [
          await file("animation", "a", animation("A")),
          await file("animation", "b", animation("B")),
        ]),
      );
      expect(noSpace).not.toHaveBeenCalled();
      expect(begins()).toEqual([]);
      expect(summary.uploaded).toEqual([]);
      expect(summary.skipped.map((s) => `${s.file.id} ${s.reason}`)).toEqual(["a no_space", "b no_space"]);
    });

    it("does not ask when everything fits", async () => {
      const noSpace = vi.fn().mockResolvedValue(false);
      summaryOf(await runQueue(install({ ask: { differing, missing, noSpace } }), await queue()));
      expect(noSpace).not.toHaveBeenCalled();
    });

    it("still refuses before sending anything when the playlists themselves do not fit", async () => {
      board.storage = { total: 8192, used: 8192 };
      const result = await runQueue(install(), await queue());
      expect(result).toMatchObject({ status: "refused", refusal: { reason: "no_space" } });
      expect(begins()).toEqual([]);
    });

    it("keeps no reserve for an upload that is not an install", async () => {
      board.storage = tight;
      summaryOf(await runQueue(deps, await queue()));
      expect(begins()).toEqual(["animation/a", "animation/b", "animation/c", "playlist/p"]);
    });
  });

  it("returns the summary of a send that failed or was cancelled, not a refusal", async () => {
    board.override = (r) => (r.cmd === "put_end" ? { ok: false, error: "storage_error" } : undefined);
    const summary = summaryOf(await runQueue(deps, [await file("animation", "a", animation("A"))]));
    expect(summary.failed).toMatchObject({ file: { id: "a" } });
  });
});

describe("shown errors", () => {
  it("get different IDs when built in the same millisecond", () => {
    vi.useFakeTimers({ now: 1000, toFake: ["Date"] });
    try {
      const ids = [
        shownError("Opening playlist p", "not_editable", "x").id,
        shownError("Opening playlist p", "not_editable", "x").id,
        toShownError("Uploading", new Error("y")).id,
        refusalProblem({ reason: "busy" }).id,
      ];
      expect(new Set(ids).size).toBe(ids.length);
    } finally {
      vi.useRealTimers();
    }
  });
});

describe("the summary of an install", () => {
  const queued = (kind: QueueFile["kind"], id: string): QueueFile => ({
    kind,
    id,
    bytes: new Uint8Array(10),
    sha256: "0".repeat(64),
    origin: "the Library",
  });
  const notStored = (code: string, id: string) => ({
    severity: "warning",
    code,
    where: "",
    message: `"${id}" is not stored`,
  });

  it("lists the animations that did not fit as skipped for lack of space, in an alert that is not an info", () => {
    const report = summaryReport(
      {
        uploaded: [
          { file: queued("playlist", "p"), warnings: [] },
          { file: queued("animation", "a"), warnings: [] },
        ],
        skipped: [{ file: queued("animation", "b"), reason: "no_space" }],
        failed: null,
        notAttempted: [],
        cancelled: false,
      },
      "Installed",
    );
    expect(report.toast.description).toBe("1 animation did not fit.");
    expect(report.detail?.lines).toContain("Skipped, not enough free space: b");
    expect(report.detail?.failed).toBe(true);
  });

  it("says why nothing was installed when no animation fits", () => {
    const report = summaryReport(
      {
        uploaded: [],
        skipped: [{ file: queued("animation", "b"), reason: "no_space" }],
        failed: null,
        notAttempted: [],
        cancelled: false,
      },
      "Installed",
    );
    expect(report.toast).toMatchObject({
      title: "Nothing to install",
      description: "Not enough free space on the board.",
    });
  });

  it("drops a warning about a file that the same queue stored afterwards, and keeps the others", () => {
    const report = summaryReport(
      {
        uploaded: [
          { file: queued("schedule", "s"), warnings: [notStored("unknown_playlist", "p")] },
          {
            file: queued("playlist", "p"),
            warnings: [notStored("unknown_animation", "a"), notStored("unknown_animation", "gone")],
          },
          { file: queued("animation", "a"), warnings: [] },
        ],
        skipped: [],
        failed: null,
        notAttempted: [],
        cancelled: false,
      },
      "Installed",
    );
    expect(report.warnings).toEqual([["p", [notStored("unknown_animation", "gone")]]]);
  });
});
