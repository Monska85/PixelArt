// SPDX-License-Identifier: GPL-3.0-or-later

import { existsSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createHash } from "node:crypto";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import {
  animations,
  connectSimulator,
  expect,
  showFiles,
  showPlaylists,
  type Simulator,
  stored,
  summary,
  test,
  toastWith,
} from "./fixtures";
import { connectScripted, scriptedBoard } from "./scripted";

const published = JSON.parse(
  readFileSync(fileURLToPath(new URL("./site/published.json", import.meta.url)), "utf8"),
) as {
  animations: string[];
  playlists: string[];
  schedules: string[];
};
const [SAME, MISSING, DIFFERENT] = published.animations as [string, string, string];

const library = (page: Page) => page.getByRole("link", { name: "Library", exact: true });
const state = (page: Page, id: string) => page.getByTestId(`state-${id}`);
const sha = (path: string): string => createHash("sha256").update(readFileSync(path)).digest("hex");
const publishedTable = (page: Page) => page.getByRole("table", { name: "Published animations" });
const playlistTable = (page: Page) => page.getByRole("table", { name: "Published playlists" });
const scheduleTable = (page: Page) => page.getByRole("table", { name: "Published schedules" });
const showSchedules = (page: Page) => page.getByRole("tab", { name: /^Schedules/ }).click();

/** A stored file that has the ID of a published one but other content. */
function makeDifferent(simulator: Simulator, id: string, kind: "animations" | "schedules" = "animations"): void {
  const path = stored(simulator, kind, id);
  const document = JSON.parse(readFileSync(path, "utf8")) as { name: string };
  document.name = `${document.name} (changed)`;
  writeFileSync(path, JSON.stringify(document));
}

test("lists published animations, playlists and schedules with their state on the board", async ({
  page,
  simulator,
}) => {
  rmSync(stored(simulator, "animations", MISSING));
  makeDifferent(simulator, DIFFERENT);
  await connectSimulator(page, simulator);
  await library(page).click();

  await expect(page.getByText(/Files published with/)).toContainText("content release 0.2.0");
  await expect(page.getByRole("tab", { name: /^Animations/ })).toContainText(String(published.animations.length));
  await expect(page.getByRole("tab", { name: /^Playlists/ })).toContainText(String(published.playlists.length));
  await expect(page.getByRole("tab", { name: /^Schedules/ })).toContainText(String(published.schedules.length));
  await expect(state(page, SAME)).toHaveText("Same");
  await expect(state(page, MISSING)).toHaveText("Not on the board");
  await expect(state(page, DIFFERENT)).toHaveText("Different");
  await expect(publishedTable(page).locator("tr", { hasText: SAME })).toContainText("Snowflake");
  await expect(page.getByRole("button", { name: "Install all" })).toBeEnabled();
  await expect(page.getByRole("button", { name: `Install ${SAME}` })).toBeDisabled();
  await expect(page.getByRole("button", { name: `Install ${MISSING}` })).toBeEnabled();

  await showPlaylists(page);
  await expect(playlistTable(page).getByTestId("state-default")).toHaveText("Same");
  await showSchedules(page);
  await expect(scheduleTable(page)).toContainText("Seasons");
  await expect(scheduleTable(page).getByTestId("state-default")).toHaveText("Same");
  await expect(page.getByRole("button", { name: "Install default" })).toBeDisabled();
});

test("without a board the library lists the entries and asks to connect", async ({ page }) => {
  await page.goto("/#library");
  await expect(publishedTable(page)).toContainText("Snowflake");
  await expect(page.getByText(/Connect a board to install them/)).toBeVisible();
  await expect(page.getByRole("group", { name: "Connect a board or the simulator to install." }).first()).toBeVisible();
  await expect(page.getByRole("button", { name: "Install all" })).toBeDisabled();
  await expect(page.getByRole("button", { name: `Install ${MISSING}` })).toBeDisabled();
  await expect(page.getByTestId(`state-${MISSING}`)).toHaveCount(0);
  await showSchedules(page);
  await expect(scheduleTable(page)).toContainText("Seasons");
  await expect(scheduleTable(page).getByTestId("state-default")).toHaveCount(0);
  await expect(page.getByRole("button", { name: "Install default" })).toBeDisabled();
});

test("installs a missing published schedule and updates its board state", async ({ page, simulator }) => {
  rmSync(stored(simulator, "schedules", "default"));
  await connectSimulator(page, simulator);
  await library(page).click();
  await showSchedules(page);
  const table = scheduleTable(page);
  await expect(table.getByTestId("state-default")).toHaveText("Not on the board");
  await page.getByRole("button", { name: "Install default" }).click();
  await expect(toastWith(page, "Installed schedule default")).toBeVisible();
  await expect(table.getByTestId("state-default")).toHaveText("Same");
  expect(sha(stored(simulator, "schedules", "default"))).toBe(
    sha(join(fileURLToPath(new URL("./board-files", import.meta.url)), "schedules", "default.json")),
  );
});

test("asks before replacing a different published schedule", async ({ page, simulator }) => {
  makeDifferent(simulator, "default", "schedules");
  await connectSimulator(page, simulator);
  await library(page).click();
  await showSchedules(page);
  await expect(scheduleTable(page).getByTestId("state-default")).toHaveText("Different");
  await page.getByRole("button", { name: "Install default" }).click();
  const dialog = page.getByRole("dialog", { name: "Replace the stored file?" });
  await expect(dialog.getByTestId("differing-files")).toContainText("default");
  await dialog.getByRole("button", { name: "Replace them" }).click();
  await expect(scheduleTable(page).getByTestId("state-default")).toHaveText("Same");
});

test("previews a published animation", async ({ page }) => {
  await page.goto("/#library");
  await page.getByRole("button", { name: `Preview ${SAME}` }).click();
  const preview = page.getByRole("dialog", { name: `Preview of ${SAME}` });
  await expect(preview.getByRole("img", { name: `Preview of ${SAME}` })).toBeVisible();
  await preview.getByRole("button", { name: "Pause" }).click();
  await expect(preview.getByText(/^Frame 1, /)).toBeVisible();
});

test("installs a missing animation and the board lists it", async ({ page, simulator }) => {
  rmSync(stored(simulator, "animations", MISSING));
  await connectSimulator(page, simulator);
  await library(page).click();
  await expect(state(page, MISSING)).toHaveText("Not on the board");
  await page.getByRole("button", { name: `Install ${MISSING}` }).click();
  await expect(state(page, MISSING)).toHaveText("Same");
  await expect(toastWith(page, `Installed animation ${MISSING}`)).toBeVisible();
  expect(sha(stored(simulator, "animations", MISSING))).toBe(
    sha(join(fileURLToPath(new URL("./board-files", import.meta.url)), "animations", `${MISSING}.json`)),
  );
  await page.getByRole("link", { name: "Board", exact: true }).click();
  await showFiles(page);
  await expect(animations(page).locator("code", { hasText: new RegExp(`^${MISSING}$`) })).toBeVisible();
});

test("asks before replacing a different stored file: Cancel, Keep the board's, Replace them", async ({
  page,
  simulator,
}) => {
  makeDifferent(simulator, DIFFERENT);
  const before = sha(stored(simulator, "animations", DIFFERENT));
  await connectSimulator(page, simulator);
  await library(page).click();

  const install = page.getByRole("button", { name: `Install ${DIFFERENT}` });
  // The queue disables the Install button while it asks, so focus goes back to it, or stays on the page when the
  // browser has moved it off the disabled button; never anywhere else.
  const focusBackOnOpener = () =>
    install.evaluate((button) => document.activeElement === button || document.activeElement === document.body);
  await install.click();
  const dialog = page.getByRole("dialog", { name: "Replace the stored file?" });
  await expect(dialog.getByTestId("differing-files")).toContainText(DIFFERENT);
  // A destructive question starts on the safe action.
  await expect(dialog.getByRole("button", { name: "Cancel" })).toBeFocused();
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(dialog).toHaveCount(0);
  expect(await focusBackOnOpener()).toBe(true);
  await expect(state(page, DIFFERENT)).toHaveText("Different");
  expect(sha(stored(simulator, "animations", DIFFERENT))).toBe(before);

  await install.click();
  await page.getByRole("dialog").getByRole("button", { name: "Keep the board's" }).click();
  await expect(dialog).toHaveCount(0);
  expect(await focusBackOnOpener()).toBe(true);
  await expect(toastWith(page, "Nothing to install")).toContainText("The board's files were kept.");
  await expect(state(page, DIFFERENT)).toHaveText("Different");
  expect(sha(stored(simulator, "animations", DIFFERENT))).toBe(before);

  await install.click();
  await page.getByRole("dialog").getByRole("button", { name: "Replace them" }).click();
  await expect(state(page, DIFFERENT)).toHaveText("Same");
  expect(sha(stored(simulator, "animations", DIFFERENT))).not.toBe(before);
});

test("installs everything that is missing, playlists and schedules too", async ({ page, simulator }) => {
  rmSync(stored(simulator, "animations", MISSING));
  rmSync(stored(simulator, "animations", SAME));
  rmSync(stored(simulator, "playlists", "default"));
  rmSync(stored(simulator, "schedules", "default"));
  await connectSimulator(page, simulator);
  await library(page).click();
  await page.getByRole("button", { name: "Install all" }).click();
  // The simulator knows schedules: Everything counts the published schedule. The schedule and the playlist go first,
  // then the animations, as the board's own updates install them.
  const everything = published.animations.length + published.playlists.length + published.schedules.length;
  await page.getByRole("menuitem", { name: `Everything (${everything})` }).click();
  await expect(toastWith(page, "Installed 2 animations, 1 playlist and 1 schedule")).toBeVisible();
  await expect(summary(page)).toContainText(`Installed: default, default, ${SAME}, ${MISSING}`);
  // The playlist's warnings about the animations that came after it are not shown.
  await expect(page.getByRole("status").filter({ hasText: "uploaded with warnings" })).toHaveCount(0);
  await expect(summary(page)).toContainText(`Skipped, the board has the same file: ${DIFFERENT}`);
  for (const id of [MISSING, SAME]) await expect(state(page, id)).toHaveText("Same");
  expect(existsSync(stored(simulator, "animations", MISSING))).toBe(true);
  expect(existsSync(stored(simulator, "animations", SAME))).toBe(true);
  expect(existsSync(stored(simulator, "playlists", "default"))).toBe(true);
  expect(existsSync(stored(simulator, "schedules", "default"))).toBe(true);
});

test("installs everything but the schedules on a board from before schedules", async ({ page }) => {
  const board = await scriptedBoard(page);
  // The board stores the fixture animations that are not published, which the published playlist names too.
  const fixtures = fileURLToPath(new URL("./board-files/animations", import.meta.url));
  for (const name of readdirSync(fixtures)) {
    const id = name.replace(/\.json$/, "");
    if (!published.animations.includes(id)) board.files.animation.set(id, readFileSync(join(fixtures, name)));
  }
  await connectScripted(page, board);
  await expect(page.getByTestId("connection-state")).toHaveText("Connected");
  await library(page).click();
  await showSchedules(page);
  await expect(scheduleTable(page)).toContainText("Seasons");
  await expect(scheduleTable(page).getByTestId("state-default")).toHaveCount(0);
  await expect(
    page.getByText("This board's firmware does not support schedules. Update it to install them."),
  ).toBeVisible();
  await expect(page.getByTestId("firmware-link")).toHaveAttribute("href", "#firmware");
  const installSchedule = page.getByRole("button", { name: "Install default" });
  await expect(installSchedule).toBeDisabled();
  await page.getByRole("group", { name: "Update the board's firmware to install schedules" }).hover();
  await expect(page.getByRole("tooltip")).toHaveText("Update the board's firmware to install schedules");
  await page.getByRole("button", { name: "Install all" }).click();
  await page
    .getByRole("menuitem", { name: `Everything (${published.animations.length + published.playlists.length})` })
    .click();
  await expect(toastWith(page, `Installed ${published.animations.length} animations and 1 playlist`)).toBeVisible();
  for (const id of published.animations) expect(board.files.animation.has(id)).toBe(true);
  expect([...board.files.playlist.keys()]).toEqual(published.playlists);
  expect(board.requests.filter((request) => request.kind === "schedule")).toEqual([]);
});

test("Install all says which animations will not fit, installs the playlist first and skips them", async ({ page }) => {
  const board = await scriptedBoard(page);
  // The board stores the fixture animations that are not published, which the published playlist names too.
  const fixtures = fileURLToPath(new URL("./board-files/animations", import.meta.url));
  for (const name of readdirSync(fixtures)) {
    const id = name.replace(/\.json$/, "");
    if (!published.animations.includes(id)) board.files.animation.set(id, readFileSync(join(fixtures, name)));
  }
  // 40,960 bytes free: the playlist (one block) and one animation (one block) leave the 32 KiB reserve, no more.
  board.storage = { total: 49152, used: 8192 };
  await connectScripted(page, board);
  await expect(page.getByTestId("connection-state")).toHaveText("Connected");
  await library(page).click();
  const everything = `Everything (${published.animations.length + published.playlists.length})`;
  const [first, ...rest] = published.animations as [string, ...string[]];

  await page.getByRole("button", { name: "Install all" }).click();
  await page.getByRole("menuitem", { name: everything }).click();
  const dialog = page.getByRole("dialog", { name: `${rest.length} animations will not fit on the board` });
  await expect(dialog).toContainText("32.0 KB free for playlists and schedules");
  await expect(dialog.getByTestId("not-fitting")).toHaveText(rest.join(""));
  await dialog.getByRole("button", { name: "Cancel" }).click();
  expect(board.requests.some((r) => r.cmd === "put_begin")).toBe(false);

  await page.getByRole("button", { name: "Install all" }).click();
  await page.getByRole("menuitem", { name: everything }).click();
  await dialog.getByRole("button", { name: "Install the rest" }).click();
  await expect(toastWith(page, "Installed 1 animation and 1 playlist")).toContainText(
    `${rest.length} animations did not fit.`,
  );
  const detail = page.getByRole("alert").filter({ hasText: "Install summary" });
  await expect(detail).toContainText(`Skipped, not enough free space: ${rest.join(", ")}`);
  expect(board.requests.filter((r) => r.cmd === "put_begin").map((r) => `${r.kind}/${r.id}`)).toEqual([
    "playlist/default",
    `animation/${first}`,
  ]);
  for (const id of rest) expect(board.files.animation.has(id)).toBe(false);
});

test("refuses a download that does not match the manifest, by size or by SHA-256", async ({ page, simulator }) => {
  rmSync(stored(simulator, "animations", MISSING));
  let damage: "size" | "sha" = "size";
  await page.route(`**/animations/${MISSING}.json`, async (route) => {
    const response = await route.fetch();
    const body = await response.text();
    const changed =
      damage === "size" ? `${body} ` : body.replace(/[a-y]/, (c) => String.fromCharCode(c.charCodeAt(0) + 1));
    await route.fulfill({ response, body: Buffer.from(changed) });
  });
  await connectSimulator(page, simulator);
  await library(page).click();

  await page.getByRole("button", { name: `Install ${MISSING}` }).click();
  await expect(page.getByRole("alert").filter({ hasText: "size" })).toBeVisible();
  await expect(state(page, MISSING)).toHaveText("Not on the board");
  expect(existsSync(stored(simulator, "animations", MISSING))).toBe(false);

  damage = "sha";
  await page.getByRole("button", { name: `Install ${MISSING}` }).click();
  await expect(page.getByRole("alert").filter({ hasText: "SHA-256" })).toBeVisible();
  await expect(state(page, MISSING)).toHaveText("Not on the board");
  expect(existsSync(stored(simulator, "animations", MISSING))).toBe(false);
});

test("treats a manifest of another format as nothing published", async ({ page }) => {
  await page.route("**/manifest.json", (route) =>
    route.fulfill({ json: { format: "pixelart-manifest/2", version: "1.0.0" } }),
  );
  await page.goto("/#library");
  await expect(page.getByTestId("library-empty")).toContainText("Nothing is published yet");
});

test("every installable row the board does not have the same has a visible Install button", async ({
  page,
  simulator,
}) => {
  rmSync(stored(simulator, "animations", MISSING));
  rmSync(stored(simulator, "playlists", "default"));
  makeDifferent(simulator, DIFFERENT);
  await connectSimulator(page, simulator);
  await library(page).click();

  // Direct icon buttons: no menu holds them.
  await expect(page.getByRole("button", { name: /^More actions for / })).toHaveCount(0);
  await expect(page.getByRole("button", { name: `Install ${MISSING}` })).toBeEnabled();
  await expect(page.getByRole("button", { name: `Install ${DIFFERENT}` })).toBeEnabled();
  await expect(page.getByRole("button", { name: `Install ${SAME}` })).toBeDisabled();
  await showPlaylists(page);
  await expect(playlistTable(page).getByTestId("state-default")).toHaveText("Not on the board");
  const install = page.getByRole("button", { name: "Install default" });
  await expect(install).toBeEnabled();
  await install.hover();
  await expect(page.getByRole("tooltip")).toHaveText("Install with its animations");
});

test("Open in editor is a button on each animation row, not a menu item", async ({ page }) => {
  await page.goto("/#library");
  await expect(page.getByRole("button", { name: /^More actions for / })).toHaveCount(0);
  const open = page.getByRole("button", { name: `Open ${SAME} in editor` });
  await open.hover();
  await expect(page.getByRole("tooltip")).toHaveText("Open in editor");
  await open.click();
  await expect(page.getByRole("heading", { name: "Editor", level: 2, exact: true })).toBeVisible();
  await expect(page.getByTestId("editor-source")).toContainText(SAME);
});

test("names the firmware release when the manifest has no content version", async ({ page }) => {
  await page.route("**/manifest.json", (route) =>
    route.fulfill({
      json: {
        format: "pixelart-manifest/1",
        version: "1.2.0",
        released: "2026-01-01",
        firmware: [],
        animations: [],
        playlists: [],
      },
    }),
  );
  await page.goto("/#library");
  await expect(page.getByText(/Files published with/)).toContainText("Files published with release 1.2.0.");
  await showSchedules(page);
  await expect(page.getByRole("tab", { name: /^Schedules/ })).toContainText("0");
  await expect(page.getByText("No schedules are published")).toBeVisible();
});

test("lists the animations of a content release that has no firmware", async ({ page }) => {
  await page.route("**/manifest.json", async (route) => {
    const response = await route.fetch();
    const manifest = (await response.json()) as Record<string, unknown>;
    delete manifest.firmware;
    await route.fulfill({ json: { ...manifest, version: "0.2.0", content_version: "0.2.0" } });
  });
  await page.goto("/#library");
  await expect(page.getByText(/Files published with/)).toContainText("content release 0.2.0");
  await expect(publishedTable(page)).toContainText("Snowflake");
});
