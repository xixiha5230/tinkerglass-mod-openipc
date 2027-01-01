// SPDX-License-Identifier: AGPL-3.0-or-later
// Use Tinkerglass's actual marketplace planner with a memory-only N3 filesystem.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { readBundle } from "../build/deps/tinkerglass/host/core/src/bundle.ts";
import { firmwareInfo } from "../build/deps/tinkerglass/host/core/src/contract.ts";
import { makeFlatPlan, parseFlatIndex } from "../build/deps/tinkerglass/host/core/src/flat.ts";
import { readLocalModRelease } from "../build/deps/tinkerglass/host/core/src/mod/compose.ts";
import { readInstalledLocalMod, readInstalledModsFrom } from "../build/deps/tinkerglass/host/core/src/mod/installed.ts";
import { configText, needsReload, parseConfig, settingShown } from "../build/deps/tinkerglass/host/core/src/mod/manifest.ts";
import { planMarketplace } from "../build/deps/tinkerglass/host/core/src/mod/plan.ts";

const [bundle, zip, previous] = process.argv.slice(2);
const firmware = "01.00.0900", platform = "zv300";
const core = await readBundle(readFileSync(bundle), "local");
assert.equal(core.meta.platform, platform);
assert(core.meta.mods.every(m => m.manifest.id.startsWith("core.")));
const offline = async () => { throw Error("unexpected network request"); };

async function preview(state, selected, remove = []) {
  const plan = await planMarketplace(core, state?.installed ?? null, [], remove, firmware,
    offline, offline, selected, state?.load, platform);
  assert.deepEqual(plan.plan.warnings, []);
  const flat = await makeFlatPlan(plan.plan, firmwareInfo(firmware, platform));
  const files = new Map(flat.files.map(f => [f.dest, f.data]));
  assert.equal(files.size, flat.files.length);
  for (const path of files.keys()) {
    assert(path.startsWith("/vendor/") || path.startsWith(flat.dir + "/"));
    assert(!path.endsWith(".key") && !path.endsWith("/gs.import"));
  }

  const read = async (path, limit) => {
    const data = files.get(path);
    assert(data && data.length <= limit, path);
    return new TextDecoder("utf-8", { fatal: true }).decode(data);
  };
  const index = parseFlatIndex(await read(flat.dir + "/flat.index", 512 * 1024));
  assert(index);
  const status = { installed: true, version: index.version, mods: index.mods, dir: flat.dir };
  const installed = await readInstalledModsFrom(async () => status, read);
  assert(installed?.flat);
  const load = mod => readInstalledLocalMod(installed, mod, async path => files.get(path) ?? null);
  const mod = installed.mods.find(m => m.id === "openipc");
  assert.equal(files.has("/vendor/tg_openipc.so"), !!mod);
  assert.equal(files.has("/vendor/tg_openipc_viewer"), !!mod);
  return { installed, load, release: mod && await load(mod), changes: plan.changes.map(c => c.action) };
}

const release = await readLocalModRelease(readFileSync(zip));
const first = await preview(null, [release]);
assert.deepEqual(first.changes, ["add"]);
assert.equal(first.release.sha256, release.sha256);
// The desktop form reads the installed schema. Existing settings files
// lack record_osd, and changing it must leave both bands intact.
const { manifest } = first.release.mod.meta;
const legacy = parseConfig(manifest, "freq_100=CH104 5520MHz\nfreq_149=CH161 5805MHz\nwidth=20 MHz\n");
assert.equal(legacy.record_osd, true);
assert.equal(needsReload(manifest, ["record_osd"]), false);
for (const freq_group of manifest.config.freq_group.options) {
  for (const record_osd of [false, true]) {
    const values = { ...legacy, freq_group, record_osd };
    assert(settingShown(manifest.config, manifest.config.record_osd, values));
    const text = configText(manifest, values);
    assert(text.split("\n").includes("record_osd=" + Number(record_osd)));
    assert.deepEqual(parseConfig(manifest, text), values);
  }
}
const before = previous ? await preview(null, [await readLocalModRelease(readFileSync(previous))]) : first;
const after = await preview(before, [release]);
assert.deepEqual(after.changes, [previous ? "update" : "keep"]);
assert.equal(after.release.sha256, release.sha256);
const removed = await preview(after, [], ["openipc"]);
assert.deepEqual(removed.changes, ["remove"]);
assert(!removed.release);
console.log("N3 install, readback, " + after.changes[0] + " and removal previews passed with " + core.meta.version);
