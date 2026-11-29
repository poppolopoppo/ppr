#!/usr/bin/env python3
"""Build a self-contained interactive preview for the stylized worldgen pack.

The output is one offline `preview.html`: every material's albedo, normal,
AO, cavity, height, roughness, emissive, opacity, transmittance, wetness,
fog and material-id tile is embedded as lossless WebP data URIs, so it opens
straight from disk with no server and no network access.

The lit view is a small WebGL tangent-space shader: albedo is converted to
linear, lit by a movable directional light with a hemisphere ambient term,
normal-mapped, multiplied by AO, specularised with the roughness map, plus
emissive, then composited over a checker background with the opacity mask.
An A/B slider splits the tile between raw albedo and the full lit result.
"""
from __future__ import annotations

import argparse
import base64
import io
import json
import os
import time
import tomllib
from typing import Dict, List

from PIL import Image

# The previewer imports the exporter's ORE_VEIN registry so the ore gating
# and the per-ore vein gloss endpoint it decodes against are the same
# values the exporter ships with (no duplicated constants to drift).
from ppr_export_stylized import ORE_VEIN

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PACK = "/home/bek/Projects/ppr/assets/worldgen/stylized"
DEFAULT_MANIFEST = os.path.join(HERE, "output_stylized", "manifest.json")
DEFAULT_OUT = os.path.join(HERE, "output_stylized", "preview.html")

CHANNELS: List[Dict[str, str]] = [
    {"key": "albedo", "label": "Albedo", "suffix": "",
     "desc": "Base colour only. Baked lighting was removed, so this is "
             "the surface colour the realtime lighting multiplies."},
    {"key": "normal", "label": "Normal", "suffix": "_normal",
     "desc": "Tangent-space normal, encoded rgb=(n+1)/2. Flat is "
             "(128,128,255); the engine renormalises every mip."},
    {"key": "height", "label": "Height", "suffix": "_height",
     "desc": "Normalised height field. Bright is high; it is the source "
             "the normal/AO chains are derived from."},
    {"key": "ao", "label": "AO", "suffix": "_ao",
     "desc": "Ambient occlusion. White is unoccluded, dark is occluded; "
             "the lit preview multiplies the diffuse term by it."},
    {"key": "cavity", "label": "Cavity", "suffix": "_cavity",
     "desc": "Crevice mask. Bright sits inside concave detail, useful for "
             "GI decals and dirt accumulation."},
    {"key": "roughness", "label": "Roughness", "suffix": "_roughness",
     "desc": "Grayscale roughness. Bright is rough/diffuse, dark is "
             "smooth/glossy; drives the specular lobe in the preview."},
    {"key": "emissive", "label": "Emissive", "suffix": "_emissive",
     "desc": "Mineral emission follows the ore veins; host rock stays dark. "
             "Crystals/gems carry a broader glow."},
    {"key": "opacity", "label": "Opacity", "suffix": "_opacity",
     "desc": "Alpha coverage. The authored hard chunky tile border: the "
             "interior is opaque, the iso-contour cuts the silhouette."},
    {"key": "transmittance", "label": "Transmittance", "suffix": "_transmittance",
     "desc": "Subsurface/transmission mask. Bright transmits light; "
             "crystals, salts, liquids and gases carry a real field."},
    {"key": "wetness", "label": "Wetness", "suffix": "_wetness",
     "desc": "Wet film pooled in cavities plus low-frequency damp patches. "
             "Bright is wet."},
    {"key": "fog", "label": "Fog", "suffix": "_fog",
     "desc": "Volumetric fog density gate. Gases and liquids are hazy, "
             "rock leans dry."},
    {"key": "material_id", "label": "Material ID", "suffix": "_material_id",
     "desc": "Unique identity colour per material. Every material in the "
             "pack has its own stable label colour."},
]

FAMILY_ORDER = [
    "sediment", "clay", "dark_rock", "refined_carbon", "metal_ore",
    "rusted_ore", "crystal", "halite", "water", "muck", "cavern", "manufactured",
]


def encode(path: str) -> str:
    """Lossless WebP data URI (preserves alpha and map precision)."""
    im = Image.open(path)
    im.load()
    if im.mode not in ("RGB", "RGBA"):
        im = im.convert("RGBA")
    buf = io.BytesIO()
    im.save(buf, "WEBP", lossless=True, quality=100, method=4)
    return "data:image/webp;base64," + base64.b64encode(
        buf.getvalue()).decode("ascii")


def build_data(pack: str, manifest_path: str,
               only: List[str] | None = None) -> Dict:
    manifest = json.load(open(manifest_path, encoding="utf-8"))
    materials = []
    tex = os.path.join(pack, "textures")
    for info in manifest["materials"]:
        name = info["material"]
        if only and name not in only:
            continue
        images = {}
        for ch in CHANNELS:
            p = os.path.join(tex, name + ch["suffix"] + ".png")
            if os.path.exists(p):
                images[ch["key"]] = encode(p)
        descriptor = os.path.join(pack, "materials", f"asset-material_{name}.toml")
        with open(descriptor, "rb") as stream:
            appearance = tomllib.load(stream).get("appearance", {})
        # ore membership and the vein roughness endpoint come from the
        # exporter's ORE_VEIN registry; non-ores get host==vein==0.95.
        # For a non-ore the mineral decode itself is NOT 0 (it clamps to
        # 1 whenever rTex < 0.95) — inertness comes from the uOre gate in
        # the shader, so keep mineral used only inside that gate.
        vein = ORE_VEIN.get(name)
        materials.append({
            "name": name,
            "family": info.get("family", ""),
            "color": info.get("mean_rgb"),
            "metallic": appearance.get("metallic", 0.0),
            "ore": vein is not None,
            "rghHost": 0.95,
            "rghVein": vein.get("gloss", 0.95) if vein else 0.95,
            "images": images,
        })
    if only:
        order = {n: i for i, n in enumerate(only)}
        materials.sort(key=lambda m: order.get(m["name"], 999))
    return {
        "pack": os.path.basename(pack.rstrip("/")),
        "generated": time.strftime("%Y-%m-%d %H:%M"),
        "channels": CHANNELS,
        "families": FAMILY_ORDER,
        "materials": materials,
    }


HTML = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>__PACK__ material viewer</title>
<style>
:root {
  --bg: #0c0e12; --panel: #11151b; --line: #232a35; --text: #d6dde7;
  --dim: #7d8a9c; --accent: #6ea8fe; --chip: #1a2230;
}
* { box-sizing: border-box; }
html, body { margin: 0; height: 100%; overflow: hidden; }
body {
  background: var(--bg); color: var(--text);
  font: 12px/1.45 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  display: flex;
}
#sidebar {
  width: 232px; flex: 0 0 232px; background: var(--panel);
  border-right: 1px solid var(--line); display: flex; flex-direction: column;
  min-height: 0;
}
#brand { padding: 12px 12px 8px; border-bottom: 1px solid var(--line); }
#brand h1 { margin: 0; font-size: 13px; letter-spacing: .04em; color: #fff; }
#brand .sub { color: var(--dim); font-size: 10px; margin-top: 2px; }
#search {
  margin: 8px; padding: 6px 8px; color: var(--text);
  background: #0b0e13; border: 1px solid var(--line); border-radius: 5px;
  font: inherit; outline: none;
}
#search:focus { border-color: var(--accent); }
#matlist { flex: 1; overflow-y: auto; padding-bottom: 12px; }
.fam {
  padding: 10px 12px 3px; color: var(--dim); font-size: 9px;
  letter-spacing: .12em; text-transform: uppercase;
}
.mat {
  display: flex; align-items: center; gap: 8px; width: 100%;
  padding: 4px 12px; border: 0; background: transparent; color: var(--text);
  font: inherit; text-align: left; cursor: pointer;
}
.mat:hover { background: #161c26; }
.mat.active { background: #1b2533; color: #fff; }
.mat .dot { width: 8px; height: 8px; border-radius: 50%; flex: 0 0 auto; }
.mat .nm { flex: 1; overflow: hidden; text-overflow: ellipsis; }
#main { flex: 1; display: flex; flex-direction: column; min-width: 0; min-height: 0; }
#topbar {
  display: flex; align-items: center; gap: 10px; padding: 8px 12px;
  border-bottom: 1px solid var(--line); background: var(--panel);
}
#matname { font-size: 14px; color: #fff; letter-spacing: .02em; }
#matfam { color: var(--dim); font-size: 10px; text-transform: uppercase; letter-spacing: .08em; }
#matcolor { width: 14px; height: 14px; border-radius: 3px; border: 1px solid #0006; }
#topbar .spacer { flex: 1; }
button.tool {
  background: #16202c; color: var(--text); border: 1px solid var(--line);
  border-radius: 5px; padding: 4px 9px; font: inherit; cursor: pointer;
}
button.tool:hover { border-color: var(--accent); color: #fff; }
#stage { flex: 1; min-height: 0; position: relative; display: flex;
         align-items: center; justify-content: center; overflow: hidden; }
canvas { display: block; background: #05070a; box-shadow: 0 0 0 1px var(--line); }
#hint {
  position: absolute; left: 10px; bottom: 8px; color: #5f6b7d; font-size: 10px;
  pointer-events: none;
}
#controls {
  display: flex; flex-wrap: wrap; gap: 10px 18px; padding: 9px 12px;
  border-top: 1px solid var(--line); background: var(--panel);
}
.ctrl { display: flex; align-items: center; gap: 6px; }
.ctrl label { color: var(--dim); }
.ctrl input[type=range] { width: 92px; accent-color: var(--accent); }
.ctrl .val { width: 34px; text-align: right; color: #aeb9c8; }
.ctrl input[type=checkbox] { accent-color: var(--accent); }
select {
  background: #0b0e13; color: var(--text); border: 1px solid var(--line);
  border-radius: 4px; padding: 2px 4px; font: inherit;
}
#channels {
  display: flex; gap: 8px; overflow-x: auto; padding: 8px 12px 10px;
  border-top: 1px solid var(--line); background: #0e1218;
}
.chan { flex: 0 0 auto; width: 88px; cursor: zoom-in; }
.chan img {
  width: 88px; height: 88px; display: block; image-rendering: pixelated;
  background: #05070a; border: 1px solid var(--line); border-radius: 3px;
}
.chan:hover img { border-color: var(--accent); }
.chan .lbl { text-align: center; color: var(--dim); font-size: 9.5px; margin-top: 3px; }
.chan.lit .lbl { color: var(--accent); }
#modal {
  position: fixed; inset: 0; display: none; align-items: center;
  justify-content: center; background: #000c; z-index: 20; padding: 24px;
}
#modal.show { display: flex; }
#modal .box { max-width: 760px; text-align: center; }
#modal img {
  width: min(70vh, 70vw); height: auto; image-rendering: pixelated;
  border: 1px solid var(--line); background: #05070a;
}
#modal .title { color: #fff; font-size: 14px; margin-bottom: 6px; }
#modal .desc { color: var(--dim); margin-top: 8px; max-width: 620px;
                margin-left: auto; margin-right: auto; }
</style>
</head>
<body>
<aside id="sidebar">
  <div id="brand">
    <h1>__PACK__</h1>
    <div class="sub">__COUNT__ materials · __NCH__ channels</div>
    <div class="sub">generated __GENERATED__</div>
  </div>
  <input id="search" placeholder="filter materials…" autocomplete="off" spellcheck="false">
  <div id="matlist"></div>
</aside>
<main id="main">
  <div id="topbar">
    <span id="matcolor"></span>
    <span id="matname">—</span>
    <span id="matfam"></span>
    <span class="spacer"></span>
    <button class="tool" id="prev" title="Previous material (←)">←</button>
    <button class="tool" id="next" title="Next material (→)">→</button>
    <button class="tool" id="save" title="Save the current lit view as PNG">Save PNG</button>
    <button class="tool" id="reset" title="Reset all controls">Reset</button>
  </div>
  <div id="stage">
    <canvas id="gl"></canvas>
    <div id="hint">drag on the tile to move the light · ← / → change material</div>
  </div>
  <div id="controls"></div>
  <div id="channels"></div>
</main>
<div id="modal">
  <div class="box">
    <div class="title" id="modal-title"></div>
    <img id="modal-img" alt="">
    <div class="desc" id="modal-desc"></div>
  </div>
</div>
<script>
const DATA = __DATA__;
const CH = DATA.channels;
const MATS = DATA.materials;
const FAM_ORDER = DATA.families;

const DEFAULTS = {
  tiling: 1, exposure: 1.0, lightInt: 1.05, ambient: 0.35,
  normalStr: 1.0, aoStr: 1.0, rghBias: 0.0, rghOn: 1, emiStr: 1.0,
  opacity: 1, split: 0.0, grid: 0, flipNy: 1, animate: 0,
  az: -0.62, el: 0.72,
};
const p = Object.assign({}, DEFAULTS);

const canvas = document.getElementById('gl');
const stage = document.getElementById('stage');
const gl = canvas.getContext('webgl', {
  antialias: true, preserveDrawingBuffer: true, alpha: false,
});

function fail(msg) {
  const d = document.createElement('div');
  d.style.cssText = 'color:#f88;padding:24px;font:14px monospace;white-space:pre-wrap';
  d.textContent = msg;
  stage.appendChild(d);
  throw new Error(msg);
}
if (!gl) fail('WebGL is not available in this browser.');

const VS = `
attribute vec2 aPos;
varying vec2 vUv;
void main() { vUv = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }
`;
const FS = `
precision highp float;
varying vec2 vUv;
uniform sampler2D uAlb, uNrm, uAo, uRgh, uEmi, uOpa;
uniform float uTiling, uExposure, uLightInt, uAmbient, uNormalStr;
uniform float uAoStr, uRghBias, uRghOn, uEmiStr, uOpacityOn;
uniform float uMetallic, uOre;
uniform float uRghHost, uRghVein;
uniform float uSplit, uGrid, uFlipNy;
uniform vec2 uLight;

vec3 checker(vec2 fc) {
  vec2 q = floor(fc / 16.0);
  float c = mod(q.x + q.y, 2.0);
  return mix(vec3(0.085), vec3(0.145), c);
}
void main() {
  vec2 uv = vUv * uTiling;
  vec3 alb = texture2D(uAlb, uv).rgb;
  vec3 nTex = texture2D(uNrm, uv).xyz * 2.0 - 1.0;
  vec3 n = vec3(nTex.xy * uNormalStr, max(nTex.z, 0.05));
  n.y *= uFlipNy;
  n = normalize(n);

  float aoTex = texture2D(uAo, uv).r;
  float ao = mix(1.0, aoTex, uAoStr);
  float rTex = texture2D(uRgh, uv).r;
  float rgh = mix(rTex, 1.0, uRghBias);
  rgh = mix(0.55, rgh, uRghOn);
  rgh = clamp(rgh, 0.04, 1.0);
  vec3 emi = texture2D(uEmi, uv).rgb;
  float opa = texture2D(uOpa, uv).a;

  float az = uLight.x, el = uLight.y;
  vec3 L = normalize(vec3(cos(el) * sin(az), sin(el), cos(el) * cos(az)));
  vec3 V = vec3(0.0, 0.0, 1.0);
  vec3 H = normalize(L + V);

  vec3 albLin = pow(alb, vec3(2.2));
  vec3 emiLin = pow(emi, vec3(2.2)) * uEmiStr;

  float ndl = max(dot(n, L), 0.0);
  // GGX/Smith/Schlick: broad rough highlights retain dielectric F0,
  // rather than the old roughness-to-specular-intensity interpolation.
  float ndv = max(dot(n, V), 0.001);
  float ndh = max(dot(n, H), 0.0);
  float vdh = max(dot(V, H), 0.0);
  float alpha = rgh * rgh;
  float a2 = alpha * alpha;
  float denom = ndh * ndh * (a2 - 1.0) + 1.0;
  float D = a2 / (3.14159265 * max(denom * denom, 0.000000000001));
  float Gv = 2.0 * ndv / (ndv + sqrt(a2 + (1.0 - a2) * ndv * ndv));
  float Gl = 2.0 * ndl / max(ndl + sqrt(a2 + (1.0 - a2) * ndl * ndl), 0.0001);
  // Ore roughness encodes the shared vein region; metal reflectance is
  // confined to that region, leaving the surrounding rock dielectric.
  // The vein gloss is per-ore, so decode against the two endpoints
  // rather than a hardcoded pair.
  float mineral = clamp((uRghHost - rTex) / max(uRghHost - uRghVein, 1e-3), 0.0, 1.0);
  float metallic = uMetallic * mix(1.0, mineral, uOre);
  vec3 F0 = mix(vec3(0.04), albLin, metallic);
  vec3 F = F0 + (1.0 - F0) * pow(1.0 - vdh, 5.0);
  vec3 spec = D * Gv * Gl * F / max(4.0 * ndv * ndl, 0.0001);
  vec3 diffuse = (1.0 - F) * (1.0 - metallic) * albLin / 3.14159265;
  vec3 ambient = mix(vec3(0.26, 0.24, 0.22), vec3(0.50, 0.58, 0.70),
                     clamp(n.y * 0.5 + 0.5, 0.0, 1.0));

  vec3 lit = albLin * ambient * uAmbient * ao;
  lit += (diffuse + spec) * vec3(1.0, 0.96, 0.90) * ndl * uLightInt * ao;
  lit += emiLin;
  lit *= uExposure;
  lit = clamp(lit, 0.0, 1.0);
  lit = pow(lit, vec3(1.0 / 2.2));

  vec3 col = mix(alb, lit, step(uSplit, vUv.x));

  float a = mix(1.0, opa, uOpacityOn);
  vec3 bg = checker(gl_FragCoord.xy);
  col = mix(bg, col, a);

  vec2 g = fract(vUv * uTiling);
  vec2 gd = min(g, 1.0 - g);
  float grid = 1.0 - smoothstep(0.0, 0.010, min(gd.x, gd.y));
  col = mix(col, vec3(1.0, 0.32, 0.22), grid * uGrid * 0.55);

  gl_FragColor = vec4(col, 1.0);
}
`;

function shader(type, src) {
  const s = gl.createShader(type);
  gl.shaderSource(s, src);
  gl.compileShader(s);
  if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) {
    fail('Shader compile error:\n' + gl.getShaderInfoLog(s));
  }
  return s;
}
const prog = gl.createProgram();
gl.attachShader(prog, shader(gl.VERTEX_SHADER, VS));
gl.attachShader(prog, shader(gl.FRAGMENT_SHADER, FS));
gl.linkProgram(prog);
if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
  fail('Program link error:\n' + gl.getProgramInfoLog(prog));
}
gl.useProgram(prog);

const buf = gl.createBuffer();
gl.bindBuffer(gl.ARRAY_BUFFER, buf);
gl.bufferData(gl.ARRAY_BUFFER,
  new Float32Array([-1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1]), gl.STATIC_DRAW);
const aPos = gl.getAttribLocation(prog, 'aPos');
gl.enableVertexAttribArray(aPos);
gl.vertexAttribPointer(aPos, 2, gl.FLOAT, false, 0, 0);

const U = {};
['uAlb', 'uNrm', 'uAo', 'uRgh', 'uEmi', 'uOpa', 'uTiling', 'uExposure',
 'uLightInt', 'uAmbient', 'uNormalStr', 'uAoStr', 'uRghBias', 'uRghOn',
 'uMetallic', 'uOre', 'uRghHost', 'uRghVein', 'uEmiStr', 'uOpacityOn',
 'uSplit', 'uGrid', 'uFlipNy', 'uLight']
  .forEach(n => { U[n] = gl.getUniformLocation(prog, n); });

function solid(r, g, b, a) {
  const t = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, t);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA,
                gl.UNSIGNED_BYTE, new Uint8Array([r, g, b, a]));
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.REPEAT);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.REPEAT);
  return t;
}
const TEX = {
  uAlb: solid(128, 128, 128, 255),
  uNrm: solid(128, 128, 255, 255),
  uAo: solid(255, 255, 255, 255),
  uRgh: solid(140, 140, 140, 255),
  uEmi: solid(0, 0, 0, 255),
  uOpa: solid(255, 255, 255, 255),
};
const UNITS = { uAlb: 0, uNrm: 1, uAo: 2, uRgh: 3, uEmi: 4, uOpa: 5 };
const SHADER_KEYS = ['albedo', 'normal', 'ao', 'roughness', 'emissive', 'opacity'];
const SHADER_UNITS = ['uAlb', 'uNrm', 'uAo', 'uRgh', 'uEmi', 'uOpa'];

function loadImg(src) {
  return new Promise((res, rej) => {
    const im = new Image();
    im.onload = () => res(im);
    im.onerror = () => rej(new Error('image load failed'));
    im.src = src;
  });
}

function upload(img) {
  const t = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, t);
  gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, true);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, img);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.REPEAT);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.REPEAT);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER,
                   gl.LINEAR_MIPMAP_LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.generateMipmap(gl.TEXTURE_2D);
  return t;
}

let current = -1;
let loadToken = 0;
const listEl = document.getElementById('matlist');
const searchEl = document.getElementById('search');
const channelsEl = document.getElementById('channels');
const modal = document.getElementById('modal');
const modalImg = document.getElementById('modal-img');
const modalTitle = document.getElementById('modal-title');
const modalDesc = document.getElementById('modal-desc');

function colorCss(rgb) {
  if (!rgb || rgb.length < 3) return '#444';
  return `rgb(${rgb[0]},${rgb[1]},${rgb[2]})`;
}

function buildList(filter) {
  filter = (filter || '').toLowerCase();
  listEl.innerHTML = '';
  const byFam = {};
  MATS.forEach((m, i) => {
    if (filter && !m.name.toLowerCase().includes(filter)) return;
    (byFam[m.family] = byFam[m.family] || []).push([m, i]);
  });
  const fams = FAM_ORDER.filter(f => byFam[f]);
  for (const key of Object.keys(byFam)) if (!fams.includes(key)) fams.push(key);
  for (const fam of fams) {
    const h = document.createElement('div');
    h.className = 'fam';
    h.textContent = fam.replace(/_/g, ' ');
    listEl.appendChild(h);
    for (const [m, i] of byFam[fam]) {
      const b = document.createElement('button');
      b.className = 'mat' + (i === current ? ' active' : '');
      b.dataset.idx = i;
      const dot = document.createElement('span');
      dot.className = 'dot';
      dot.style.background = colorCss(m.color);
      const nm = document.createElement('span');
      nm.className = 'nm';
      nm.textContent = m.name;
      b.appendChild(dot); b.appendChild(nm);
      b.addEventListener('click', () => selectMaterial(i));
      listEl.appendChild(b);
    }
  }
}

function markActive() {
  listEl.querySelectorAll('.mat').forEach(el => {
    el.classList.toggle('active', Number(el.dataset.idx) === current);
  });
  const act = listEl.querySelector('.mat.active');
  if (act) act.scrollIntoView({ block: 'nearest' });
}

function buildChannels(m) {
  channelsEl.innerHTML = '';
  for (const ch of CH) {
    const src = m.images[ch.key];
    if (!src) continue;
    const d = document.createElement('div');
    d.className = 'chan' + (SHADER_KEYS.includes(ch.key) ? ' lit' : '');
    d.title = ch.desc;
    const im = document.createElement('img');
    im.src = src;
    im.alt = ch.label;
    const lb = document.createElement('div');
    lb.className = 'lbl';
    lb.textContent = ch.label;
    d.appendChild(im); d.appendChild(lb);
    d.addEventListener('click', () => {
      modalImg.src = src;
      modalTitle.textContent = ch.label;
      modalDesc.textContent = ch.desc;
      modal.classList.add('show');
    });
    channelsEl.appendChild(d);
  }
}

async function selectMaterial(i) {
  if (i < 0 || i >= MATS.length) return;
  const token = ++loadToken;
  current = i;
  markActive();
  const m = MATS[i];
  document.getElementById('matname').textContent = m.name;
  document.getElementById('matfam').textContent = m.family;
  document.getElementById('matcolor').style.background = colorCss(m.color);
  buildChannels(m);
  history.replaceState(null, '', '#' + encodeURIComponent(m.name));

  const imgs = await Promise.all(SHADER_KEYS.map(k => {
    const src = m.images[k];
    return src ? loadImg(src).catch(() => null) : Promise.resolve(null);
  }));
  if (token !== loadToken) return;
  imgs.forEach((img, j) => {
    if (!img) return;
    const u = SHADER_UNITS[j];
    gl.deleteTexture(TEX[u]);
    TEX[u] = upload(img);
  });
}

function resize() {
  const r = stage.getBoundingClientRect();
  const s = Math.max(64, Math.floor(Math.min(r.width - 4, r.height - 4)));
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  canvas.style.width = s + 'px';
  canvas.style.height = s + 'px';
  canvas.width = Math.max(1, Math.floor(s * dpr));
  canvas.height = Math.max(1, Math.floor(s * dpr));
  gl.viewport(0, 0, canvas.width, canvas.height);
}

function draw() {
  gl.useProgram(prog);
  SHADER_UNITS.forEach((u, j) => {
    gl.activeTexture(gl.TEXTURE0 + j);
    gl.bindTexture(gl.TEXTURE_2D, TEX[u]);
    gl.uniform1i(U[u], j);
  });
  gl.uniform1f(U.uMetallic, current >= 0 ? MATS[current].metallic : 0);
  gl.uniform1f(U.uOre, current >= 0 && MATS[current].ore ? 1 : 0);
  // roughness decode endpoints: per-ore vein gloss from ORE_VEIN, host
  // 0.95 (the matrix roughness roughness_data writes); non-ores get
  // 0.95/0.95. The mineral mask itself is NOT 0 for a non-ore (it clamps
  // to 1 whenever rTex < 0.95) — the decode is inert only because uOre
  // is 0, so keep mineral used solely inside the uOre-gated mix.
  gl.uniform1f(U.uRghHost, current >= 0 ? MATS[current].rghHost : 0.95);
  gl.uniform1f(U.uRghVein, current >= 0 ? MATS[current].rghVein : 0.95);
  gl.uniform1f(U.uTiling, p.tiling);
  gl.uniform1f(U.uExposure, p.exposure);
  gl.uniform1f(U.uLightInt, p.lightInt);
  gl.uniform1f(U.uAmbient, p.ambient);
  gl.uniform1f(U.uNormalStr, p.normalStr);
  gl.uniform1f(U.uAoStr, p.aoStr);
  gl.uniform1f(U.uRghBias, p.rghBias);
  gl.uniform1f(U.uRghOn, p.rghOn);
  gl.uniform1f(U.uEmiStr, p.emiStr);
  gl.uniform1f(U.uOpacityOn, p.opacity);
  gl.uniform1f(U.uSplit, p.split);
  gl.uniform1f(U.uGrid, p.grid);
  gl.uniform1f(U.uFlipNy, p.flipNy ? -1.0 : 1.0);
  gl.uniform2f(U.uLight, p.az, p.el);
  gl.drawArrays(gl.TRIANGLES, 0, 6);
}

// ---- controls -------------------------------------------------------------
const SLIDERS = [
  ['exposure', 'Exposure', 0.2, 2.5, 0.01],
  ['lightInt', 'Light', 0, 3, 0.01],
  ['ambient', 'Ambient', 0, 1.2, 0.01],
  ['normalStr', 'Normal', 0, 2, 0.01],
  ['aoStr', 'AO', 0, 1, 0.01],
  ['rghBias', 'Rough bias', 0, 1, 0.01],
  ['emiStr', 'Emissive', 0, 3, 0.01],
  ['split', 'A/B split', 0, 1, 0.01],
];
const TOGGLES = [
  ['rghOn', 'Rough map'],
  ['opacity', 'Opacity'],
  ['grid', 'Tile grid'],
  ['flipNy', 'Invert normal Y'],
  ['animate', 'Orbit light'],
];
const controlsEl = document.getElementById('controls');
const inputs = {};

for (const [key, label, min, max, step] of SLIDERS) {
  const w = document.createElement('div');
  w.className = 'ctrl';
  const l = document.createElement('label');
  l.textContent = label;
  const r = document.createElement('input');
  r.type = 'range'; r.min = min; r.max = max; r.step = step;
  r.value = p[key];
  const v = document.createElement('span');
  v.className = 'val';
  v.textContent = Number(p[key]).toFixed(2);
  r.addEventListener('input', () => {
    p[key] = parseFloat(r.value);
    v.textContent = p[key].toFixed(2);
  });
  inputs[key] = { el: r, val: v };
  w.appendChild(l); w.appendChild(r); w.appendChild(v);
  controlsEl.appendChild(w);
}
for (const [key, label] of TOGGLES) {
  const w = document.createElement('div');
  w.className = 'ctrl';
  const l = document.createElement('label');
  l.textContent = label;
  const c = document.createElement('input');
  c.type = 'checkbox';
  c.checked = !!p[key];
  c.addEventListener('change', () => { p[key] = c.checked ? 1 : 0; });
  inputs[key] = { el: c };
  w.appendChild(c); w.appendChild(l);
  controlsEl.appendChild(w);
}
{
  const w = document.createElement('div');
  w.className = 'ctrl';
  const l = document.createElement('label');
  l.textContent = 'Tiling';
  const s = document.createElement('select');
  for (const n of [1, 2, 4]) {
    const o = document.createElement('option');
    o.value = n; o.textContent = n + '×';
    s.appendChild(o);
  }
  s.value = p.tiling;
  s.addEventListener('change', () => { p.tiling = parseFloat(s.value); });
  inputs.tiling = { el: s };
  w.appendChild(l); w.appendChild(s);
  controlsEl.appendChild(w);
}

function resetControls() {
  Object.assign(p, DEFAULTS);
  for (const [key, label, min, max, step] of SLIDERS) {
    inputs[key].el.value = p[key];
    inputs[key].val.textContent = Number(p[key]).toFixed(2);
  }
  for (const [key] of TOGGLES) inputs[key].el.checked = !!p[key];
  inputs.tiling.el.value = p.tiling;
}

document.getElementById('reset').addEventListener('click', resetControls);
document.getElementById('prev').addEventListener('click', () => {
  selectMaterial((current - 1 + MATS.length) % MATS.length);
});
document.getElementById('next').addEventListener('click', () => {
  selectMaterial((current + 1) % MATS.length);
});
document.getElementById('save').addEventListener('click', () => {
  draw();
  const a = document.createElement('a');
  a.download = (MATS[current] ? MATS[current].name : 'material') +
               (p.split > 0 ? '_ab' : '') + '.png';
  a.href = canvas.toDataURL('image/png');
  a.click();
});
searchEl.addEventListener('input', () => buildList(searchEl.value));
modal.addEventListener('click', () => modal.classList.remove('show'));
window.addEventListener('keydown', e => {
  if (e.key === 'Escape') modal.classList.remove('show');
  if (e.target === searchEl) return;
  if (e.key === 'ArrowLeft') {
    selectMaterial((current - 1 + MATS.length) % MATS.length);
  } else if (e.key === 'ArrowRight') {
    selectMaterial((current + 1) % MATS.length);
  }
});

// drag light
let dragging = false, lx = 0, ly = 0;
canvas.addEventListener('pointerdown', e => {
  dragging = true; lx = e.clientX; ly = e.clientY;
  canvas.setPointerCapture(e.pointerId);
});
canvas.addEventListener('pointermove', e => {
  if (!dragging) return;
  p.az += (e.clientX - lx) * 0.012;
  p.el = Math.max(-1.35, Math.min(1.35, p.el + (e.clientY - ly) * 0.010));
  lx = e.clientX; ly = e.clientY;
});
canvas.addEventListener('pointerup', e => {
  dragging = false;
  try { canvas.releasePointerCapture(e.pointerId); } catch (_) {}
});
canvas.addEventListener('wheel', e => {
  e.preventDefault();
  p.tiling = p.tiling >= 4 ? 1 : p.tiling * 2;
  inputs.tiling.el.value = p.tiling;
}, { passive: false });

new ResizeObserver(resize).observe(stage);
window.addEventListener('resize', resize);
resize();

const initial = decodeURIComponent(location.hash.slice(1));
let start = MATS.findIndex(m => m.name === initial);
if (start < 0) start = 0;
buildList('');
selectMaterial(start);

let last = 0;
function frame(t) {
  if (!last) last = t;
  if (p.animate) p.az += (t - last) / 1000 * 0.7;
  last = t;
  draw();
  requestAnimationFrame(frame);
}
requestAnimationFrame(frame);
</script>
</body>
</html>
"""


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--pack", default=DEFAULT_PACK,
                    help="worldgen pack root (default: stylized)")
    ap.add_argument("--manifest", default=DEFAULT_MANIFEST,
                    help="exporter manifest.json")
    ap.add_argument("--out", default=DEFAULT_OUT,
                    help="output HTML path")
    ap.add_argument("--materials", default="",
                    help="comma-separated subset (quick iteration)")
    args = ap.parse_args()

    only = [s.strip() for s in args.materials.split(",") if s.strip()] or None
    data = build_data(args.pack, args.manifest, only)
    if not data["materials"]:
        raise SystemExit("no materials matched")

    blob = json.dumps(data, separators=(",", ":"))
    html = (HTML.replace("__DATA__", blob)
                .replace("__PACK__", data["pack"])
                .replace("__COUNT__", str(len(data["materials"])))
                .replace("__NCH__", str(len(CHANNELS)))
                .replace("__GENERATED__", data["generated"]))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(html)
    n_imgs = sum(len(m["images"]) for m in data["materials"])
    print(f"wrote {args.out} ({os.path.getsize(args.out) / 1e6:.1f} MB, "
          f"{len(data['materials'])} materials, {n_imgs} channel images)")


if __name__ == "__main__":
    main()
