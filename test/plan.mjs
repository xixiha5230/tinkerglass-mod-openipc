// SPDX-License-Identifier: AGPL-3.0-or-later
// Use Tinkerglass's actual marketplace planner with a memory-only N3 filesystem.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { readBundle } from "../build/deps/tinkerglass/host/core/src/bundle.ts";
import { device, firmwareInfo } from "../build/deps/tinkerglass/host/core/src/contract.ts";
import { readLocalModRelease } from "../build/deps/tinkerglass/host/core/src/mod/compose.ts";
import { readInstalledLocalMod, readInstalledModsFrom } from "../build/deps/tinkerglass/host/core/src/mod/installed.ts";
import { configText, needsReload, parseConfig, settingShown, supportsFirmware } from "../build/deps/tinkerglass/host/core/src/mod/manifest.ts";
import { planMarketplace } from "../build/deps/tinkerglass/host/core/src/mod/plan.ts";

const [bundle, zip, previous, firmware = "01.00.0900"] = process.argv.slice(2);
const platform = "zv300";
const info = firmwareInfo(firmware, platform);
assert.equal(info.status, "supported");
const core = await readBundle(readFileSync(bundle), "local");
assert.equal(core.meta.platform, platform);
assert(core.meta.mods.every(m => m.manifest.id.startsWith("core.")));
const offline = async () => { throw Error("unexpected network request"); };

async function preview(state, selected, remove = []) {
  const plan = await planMarketplace(core, state?.installed ?? null, [], remove, firmware,
    offline, offline, selected, state?.load, platform);
  assert.deepEqual(plan.plan.warnings, []);
  const model = plan.plan;
  const flat = info.installLayout === "vendor_flat";
  let files, root, status;
  if (flat) {
    const { makeFlatPlan, parseFlatIndex } = await import("../build/deps/tinkerglass/host/core/src/flat.ts");
    const layout = await makeFlatPlan(model, info);
    files = new Map(layout.files.map(f => [f.dest, f.data]));
    assert.equal(files.size, layout.files.length);
    root = layout.dir;
    const index = parseFlatIndex(new TextDecoder().decode(files.get(root + "/flat.index")));
    assert(index);
    status = { installed: true, version: index.version, mods: index.mods, dir: root };
  } else {
    root = device.paths.vendor_root + "/" + model.dir;
    files = new Map(model.files.map(f => [root + "/" + f.path, f.data]));
    assert.equal(files.size, model.files.length);
    files.set(root + "/index", new TextEncoder().encode(model.index));
    const mods = model.mods.map(({ manifest: m }) => ({
      id: m.id, version: m.version, kind: m.id.startsWith("core.") ? "core" : "mod",
    }));
    status = { installed: true, version: model.version, mods, dir: model.dir };
  }
  for (const path of files.keys()) {
    assert(path.startsWith(root + "/") || (flat && path.startsWith("/vendor/")));
    assert(!path.endsWith(".key") && !path.endsWith("/gs.import"));
  }

  const read = async (path, limit) => {
    const data = files.get(path);
    assert(data && data.length <= limit, path);
    return new TextDecoder("utf-8", { fatal: true }).decode(data);
  };
  const installed = await readInstalledModsFrom(async () => status, read);
  assert.equal(installed?.dir, status.dir);
  assert.equal(!!installed.flat, flat);
  const load = mod => readInstalledLocalMod(installed, mod, async path => files.get(path) ?? null);
  const mod = installed.mods.find(m => m.id === "openipc");
  assert.equal(files.has(flat ? "/vendor/tg_openipc.so" : root + "/mods/openipc/openipc.so"), !!mod);
  assert.equal(files.has(flat ? "/vendor/tg_openipc_viewer" : root + "/mods/openipc/bin/viewer"), !!mod);
  assert.equal(files.has(root + "/mods/openipc/assets/ap.bin"), !!mod);
  return { installed, load, release: mod && await load(mod), changes: plan.changes.map(c => c.action) };
}

const release = await readLocalModRelease(readFileSync(zip));
const first = await preview(null, [release]);
assert.deepEqual(first.changes, ["add"]);
assert.equal(first.release.sha256, release.sha256);
// The desktop form reads the installed schema. Existing settings files
// lack record_osd, and changing it must leave both bands intact.
const { manifest } = first.release.mod.meta;
assert(supportsFirmware(manifest, platform, firmware));
assert(!supportsFirmware(manifest, platform, "01.00.1000"));
assert(!supportsFirmware(manifest, "zv200", firmware));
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
console.log("N3 " + firmware + " install, readback, " + after.changes[0] + " and removal previews passed with " + core.meta.version);
