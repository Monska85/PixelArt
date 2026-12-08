// SPDX-License-Identifier: GPL-3.0-or-later

// What the board stores: listing, download, upload, delete, settings
// (docs/protocol/protocol-v1.md#commands) with the recovery of tools/pixelart.py.

import { DEFAULT_PLAYLIST_ID, DEFAULT_SCHEDULE_ID, type PlayMode } from "../engine/scheduleChoice";
import { FILE_LIMITS } from "../engine/types";
import {
  BoardError,
  errorFromReply,
  PUT_END_TIMEOUT_MS,
  type BoardClient,
  type Kind,
  type WireDiagnostic,
  parseDiagnostics,
} from "./client";
import { isToken } from "./auth";
import type { Body } from "./framing";
import { isCount, isRecord } from "./guards";

export interface Entry {
  id: string;
  size: number;
  sha256: string | null;
  name: string | null;
  version: number | null;
}

/** Whether the stored file has this lowercase hexadecimal SHA-256. */
export const sameSha = (entry: Entry, sha256: string): boolean =>
  entry.sha256 !== null && entry.sha256.toLowerCase() === sha256;

export interface Settings {
  brightness: number;
  /** The active playlist as a client older than `play` sees it: `default` in Automatic, else the first of `playlists`. */
  playlist: string;
  // What to play (docs/protocol/protocol-v1.md#settings_get-settings_set): present when the firmware knows schedules.
  play?: PlayMode;
  playlists?: string[];
  /** The schedule My choice, Schedule plays; `default` unless set. */
  schedule?: string;
  // The settings of WiFi and updates (docs/protocol/protocol-v1.md): present when the board's firmware has them.
  wifi_power?: string;
  update_mode?: string;
  update_firmware?: boolean;
  update_animations?: boolean;
  check_hours?: number;
  install_start?: number;
  install_end?: number;
  timezone?: string;
  time_sync_hours?: number;
  ntp_server?: string;
  animation_source?: string;
  network_login?: boolean;
  /** Read only, and only over USB. */
  token?: string;
}

/** The settings a client can change: every one but the token. */
export type SettingsChanges = Partial<Omit<Settings, "token">>;

export const DEFAULT_NTP_SERVER = "pool.ntp.org";
export const DEFAULT_TIME_SYNC_HOURS = 6;

/**
 * The settings of a board that was never set up, and after `delete_all` with `settings`. `play`, `playlists`,
 * `time_sync_hours` and `ntp_server` exist only on a firmware that knows schedules.
 */
export const DEFAULT_SETTINGS: Readonly<Settings> = {
  brightness: 100,
  playlist: DEFAULT_PLAYLIST_ID,
  play: "auto",
  playlists: [DEFAULT_PLAYLIST_ID],
  schedule: DEFAULT_SCHEDULE_ID,
  time_sync_hours: DEFAULT_TIME_SYNC_HOURS,
  ntp_server: DEFAULT_NTP_SERVER,
};

const MAX_RESUMES = 5;
const UPLOAD_ATTEMPTS = 2;

export async function sha256Hex(bytes: Uint8Array): Promise<string> {
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes as BufferSource));
  return Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("");
}

export function toBase64(bytes: Uint8Array): string {
  let binary = "";
  for (const byte of bytes) binary += String.fromCharCode(byte);
  return btoa(binary);
}

/** Standard base64 with padding; anything else is an error. */
export function fromBase64(text: string): Uint8Array {
  if (text.length % 4 !== 0 || !/^[A-Za-z0-9+/]*={0,2}$/.test(text))
    throw new BoardError("protocol", "the board sent invalid base64");
  const binary = atob(text);
  return Uint8Array.from(binary, (c) => c.charCodeAt(0));
}

/**
 * A list entry. `id` is always a text; `size` can be left out by a board on firmware older than #70 for a file whose
 * size it cannot read, and counts as 0, as the current firmware sends it. A `size` that is present must be a whole
 * number. The others can be left out (docs/protocol/protocol-v1.md#list).
 */
function parseEntry(e: unknown, kind: Kind): Entry {
  if (!isRecord(e) || typeof e.id !== "string" || (e.size !== undefined && !isCount(e.size)))
    throw new BoardError("protocol", `the board sent a ${kind} list entry without a valid id and size`);
  return {
    id: e.id,
    size: e.size === undefined ? 0 : e.size,
    sha256: typeof e.sha256 === "string" ? e.sha256 : null,
    name: typeof e.name === "string" && e.name !== "" ? e.name : null,
    version: isCount(e.version) ? e.version : null,
  };
}

/** More entries than any board can store: a hostile board with ever-larger ids would page forever. */
const MAX_LISTED_ENTRIES = 4096;

/** Every stored file of one kind, page by page. */
export async function listFiles(client: BoardClient, kind: Kind): Promise<Entry[]> {
  const out: Entry[] = [];
  let after: string | null = null;
  for (;;) {
    const reply: Body = await client.command("list", after === null ? { kind } : { kind, after });
    if (!Array.isArray(reply.entries))
      throw new BoardError("protocol", `the board sent a ${kind} list without entries`);
    const entries = reply.entries.map((e) => parseEntry(e, kind));
    out.push(...entries);
    if (out.length > MAX_LISTED_ENTRIES)
      throw new BoardError("protocol", `the board lists more than ${MAX_LISTED_ENTRIES} ${kind} files`);
    const last = entries[entries.length - 1];
    if (reply.more !== true || !last) return out;
    if (after !== null && last.id <= after)
      throw new BoardError("protocol", `the board repeats a page of the ${kind} list`);
    after = last.id;
  }
}

class Changed extends BoardError {
  constructor(message: string) {
    super("changed", message);
  }
}

async function downloadOnce(client: BoardClient, kind: Kind, id: string, known?: Entry): Promise<Uint8Array> {
  const entry = known ?? (await listFiles(client, kind)).find((e) => e.id === id);
  if (!entry) throw new BoardError("not_found", `no ${kind} '${id}' on the board`);
  if (entry.sha256 === null) throw new BoardError("protocol", `the board lists no SHA-256 for ${kind} '${id}'`);
  const limit = Math.min(client.info?.limits[kind] ?? FILE_LIMITS[kind], FILE_LIMITS[kind]);
  if (entry.size > limit)
    throw new BoardError(
      "protocol",
      `the board reports ${entry.size} bytes for ${kind} '${id}', above the limit of ${limit}`,
    );
  const data = new Uint8Array(entry.size);
  let have = 0;
  for (;;) {
    const reply = await client.command("get", { kind, id, offset: have, length: client.chunkSize });
    const part = fromBase64(typeof reply.data === "string" ? reply.data : "");
    if (have + part.length > entry.size || reply.size !== entry.size)
      throw new Changed("the file changed while it was read");
    data.set(part, have);
    have += part.length;
    if (have === entry.size) break;
    if (part.length === 0) throw new BoardError("protocol", "the board returned no data before the end of the file");
  }
  if ((await sha256Hex(data)) !== entry.sha256) throw new Changed("the downloaded file does not match its SHA-256");
  return data;
}

/**
 * The bytes of a stored file, checked against the SHA-256 that `list` reports. A changed file is read once more.
 * `known` is the entry of a list read a moment ago: it saves listing the kind again, and a mismatch (the file changed
 * since) is followed by a fresh list.
 */
export async function downloadFile(client: BoardClient, kind: Kind, id: string, known?: Entry): Promise<Uint8Array> {
  try {
    return await downloadOnce(client, kind, id, known);
  } catch (error) {
    if (!(error instanceof Changed)) throw error;
  }
  try {
    return await downloadOnce(client, kind, id);
  } catch (error) {
    if (error instanceof Changed) throw new BoardError("changed", `${error.message}: try again`);
    throw error;
  }
}

export async function deleteFile(client: BoardClient, kind: Kind, id: string): Promise<void> {
  await client.command("delete", { kind, id });
}

interface DeleteAllResult {
  /** Null for a firmware older than the play file, which leaves the count out. */
  play: number | null;
  /** Null for a firmware older than schedules, which leaves the count out. */
  schedules: number | null;
  schedules_v2: number | null;
  playlists: number;
  animations: number;
  /** The settings after the reset, when the settings were reset. */
  settings?: Settings;
}

/** Removing many files takes the board a while: the same wait as for `put_end`. */
const DELETE_ALL_TIMEOUT_MS = PUT_END_TIMEOUT_MS;

/**
 * Removes every play file, schedule, playlist and animation and, with `resetSettings`, then puts the settings back to their defaults. A
 * failure reply throws: `unknown_command` on a firmware without `delete_all`, `bad_request` on one that does not know
 * `settings` (nothing is removed then), `storage_error` when a file or the settings could not be changed.
 */
export async function deleteAll(client: BoardClient, { resetSettings = false } = {}): Promise<DeleteAllResult> {
  const reply = await client.command("delete_all", resetSettings ? { settings: true } : {}, DELETE_ALL_TIMEOUT_MS);
  if (
    !isCount(reply.playlists) ||
    !isCount(reply.animations) ||
    (reply.schedules !== undefined && !isCount(reply.schedules)) ||
    (reply.schedules_v2 !== undefined && !isCount(reply.schedules_v2)) ||
    (reply.play !== undefined && !isCount(reply.play))
  )
    throw new BoardError("protocol", "the board sent invalid counts for delete_all");
  const removed = {
    play: isCount(reply.play) ? reply.play : null,
    schedules: isCount(reply.schedules) ? reply.schedules : null,
    schedules_v2: isCount(reply.schedules_v2) ? reply.schedules_v2 : null,
    playlists: reply.playlists,
    animations: reply.animations,
  };
  if (!resetSettings) return removed;
  if (typeof reply.settings !== "object" || reply.settings === null)
    throw new BoardError("protocol", "the board sent no settings after resetting them");
  return { ...removed, settings: parseSettings(reply) };
}

const TEXT_SETTINGS = [
  "wifi_power",
  "update_mode",
  "timezone",
  "schedule",
  "ntp_server",
  "animation_source",
  "token",
] as const;
const FLAG_SETTINGS = ["update_firmware", "update_animations", "network_login"] as const;
const NUMBER_SETTINGS = ["check_hours", "install_start", "install_end", "time_sync_hours"] as const;

function parseSettings(reply: Body): Settings {
  const s = isRecord(reply.settings) ? reply.settings : {};
  const settings: Settings = {
    brightness: isCount(s.brightness) ? s.brightness : 0,
    playlist: typeof s.playlist === "string" ? s.playlist : "",
  };
  // A setting is kept only when it has the right type: an older firmware lacks them, a newer one may add more.
  for (const key of TEXT_SETTINGS) if (typeof s[key] === "string") settings[key] = s[key];
  for (const key of FLAG_SETTINGS) if (typeof s[key] === "boolean") settings[key] = s[key];
  for (const key of NUMBER_SETTINGS) if (isCount(s[key])) settings[key] = s[key];
  if (s.play === "auto" || s.play === "playlists" || s.play === "schedule") settings.play = s.play;
  if (Array.isArray(s.playlists) && s.playlists.length > 0 && s.playlists.every((id) => typeof id === "string"))
    settings.playlists = s.playlists as string[];
  return settings;
}

export async function getSettings(client: BoardClient): Promise<Settings> {
  return parseSettings(await client.command("settings_get"));
}

export async function setSettings(client: BoardClient, changes: SettingsChanges): Promise<Settings> {
  return parseSettings(await client.command("settings_set", changes));
}

/** `token_regenerate`, over USB only: a new token replaces the old one, and the board closes its WiFi client. */
export async function regenerateToken(client: BoardClient): Promise<string> {
  const reply = await client.command("token_regenerate");
  if (typeof reply.token !== "string" || !isToken(reply.token))
    throw new BoardError("protocol", "the board sent an invalid token");
  return reply.token;
}

export class UploadCancelled extends Error {
  constructor() {
    super("upload cancelled");
  }
}

/** The board lost the upload: no_upload, or it restarted. */
class UploadGone extends BoardError {
  constructor(message: string) {
    super("no_upload", message);
  }
}

interface UploadOptions {
  signal?: AbortSignal;
  /** Bytes acknowledged by the board so far. */
  onProgress?: (done: number, total: number) => void;
}

async function bootChanged(client: BoardClient): Promise<boolean> {
  const before = client.info?.bootId ?? null;
  try {
    const reply = await client.command("info");
    const now = typeof reply.boot_id === "number" ? reply.boot_id : null;
    const changed = before !== null && now !== before;
    // Later checks compare against the boot that is running now.
    if (changed && client.info) {
      client.info.bootId = now;
      client.onRestart?.();
    }
    return changed;
  } catch {
    return false;
  }
}

/** The message of `busy` during an upload: the board holds one upload, and another connection has it. */
export const UPLOAD_BUSY_MESSAGE =
  "the board is receiving a file over its other connection (USB or WiFi): try again when that upload ends";

function fail(reply: Body): never {
  if (reply.error === "no_upload") throw new UploadGone(errorFromReply(reply).message);
  if (reply.error === "busy") throw new BoardError("busy", UPLOAD_BUSY_MESSAGE, [], reply);
  throw errorFromReply(reply);
}

async function uploadOnce(
  client: BoardClient,
  kind: Kind,
  id: string,
  data: Uint8Array,
  options: UploadOptions,
): Promise<WireDiagnostic[]> {
  const begun = await client.request("put_begin", { kind, id, size: data.length, sha256: await sha256Hex(data) });
  if (begun.ok !== true) fail(begun);
  let offset = 0;
  let resumes = 0;
  options.onProgress?.(0, data.length);
  while (offset < data.length) {
    if (options.signal?.aborted) throw new UploadCancelled();
    const chunk = data.subarray(offset, offset + client.chunkSize);
    const reply = await client.request("put_chunk", { offset, data: toBase64(chunk) });
    if (reply.ok === true) {
      if (!isCount(reply.received) || reply.received <= offset || reply.received > data.length)
        throw new BoardError(
          "protocol",
          `the board reported ${String(reply.received)} bytes received at offset ${offset}`,
        );
      offset = reply.received;
      options.onProgress?.(offset, data.length);
    } else if (
      reply.error === "bad_offset" &&
      resumes < MAX_RESUMES &&
      isCount(reply.expected) &&
      reply.expected <= data.length
    ) {
      resumes++;
      offset = reply.expected;
    } else {
      if (reply.error !== "no_upload" && (await bootChanged(client))) throw new UploadGone("the board restarted");
      fail(reply);
    }
  }
  if (options.signal?.aborted) throw new UploadCancelled();
  const reply = await client.request("put_end", {}, PUT_END_TIMEOUT_MS);
  if (reply.ok !== true) {
    if (reply.error !== "no_upload" && reply.error !== "invalid_file" && (await bootChanged(client)))
      throw new UploadGone("the board restarted");
    fail(reply);
  }
  return parseDiagnostics(reply.warnings);
}

export async function abortUpload(client: BoardClient): Promise<void> {
  try {
    await client.request("put_abort");
  } catch {
    // Nothing more to do: the board drops the upload after 10 seconds.
  }
}

/**
 * put_begin, put_chunk..., put_end. Returns the warnings of the board's validation.
 * When the board lost the upload it starts again from put_begin, once. Any other
 * failure, and a cancel, send put_abort. Throws UploadCancelled when cancelled.
 */
export async function uploadFile(
  client: BoardClient,
  kind: Kind,
  id: string,
  data: Uint8Array,
  options: UploadOptions = {},
): Promise<WireDiagnostic[]> {
  for (let attempt = 0; attempt < UPLOAD_ATTEMPTS; attempt++) {
    try {
      return await uploadOnce(client, kind, id, data, options);
    } catch (error) {
      if (error instanceof UploadGone && attempt + 1 < UPLOAD_ATTEMPTS) continue;
      // A lost link cannot take put_abort: the caller sends it after reconnecting.
      if (!(error instanceof BoardError && (error.code === "connection_lost" || error.code === "no_reply")))
        await abortUpload(client);
      throw error;
    }
  }
  throw new BoardError("upload_failed", "the upload failed");
}
