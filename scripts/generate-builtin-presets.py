#!/usr/bin/env python3
"""
One-time generator: turns the vendored LaserGRBL reference database
(src/resources/presets/lasergrbl-materials.psh) into Hazor's own compiled
built-in preset table (src/presets/BuiltinPresetData.{hpp,cpp}).

This script is NOT run by the app or the build -- it is a developer tool,
run once (and again only if the vendored reference is ever re-synced).
It replicates, byte-for-byte, the id-hashing and parsing rules that used
to live in BuiltinPresetCatalog.cpp's runtime XML parser, so regenerating
produces the exact same ids as before.

IMPORTS MANUFACTURER DATA, AND NOTHING ELSE (tmp/feat-preset-calc.md §7).
It used to also bake an APPROXIMATED Cut/Engrave pair for every (model,
material) pair into the same table, which put numbers Hazor guessed and
numbers LaserGRBL measured on a bench side by side with nothing to tell
them apart, and could only ever cover the materials that existed the last
time it ran. That arithmetic now lives in C++, in
src/presets/RuntimePresetGenerator.cpp, and runs per machine at runtime --
see RUNTIME_CALC_NOTE below for what moved where.

Every name this writes is in ENGLISH. The reference database is
multilingual (its Spanish rows are the bulk of it, with a few Italian
ones), so MATERIAL_DISPLAY_NAME_EN below translates a material's LABEL.
It deliberately does NOT touch the id key: a material id is an FNV-1a hash
of the SOURCE name, and rekeying it would orphan every user preset and
every saved project that points at one.
"""
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

NS = "{http://tempuri.org/MaterialDB.xsd}"
MASK64 = (1 << 64) - 1
BUILTIN_BIT = 1 << 63

OPTICAL_RE = re.compile(r"\(([0-9]+(?:\.[0-9]+)?)\s*W", re.IGNORECASE)
THICK_RE = re.compile(r"^\s*([0-9]+(?:[.,][0-9]+)?)\s*(?:mm)?\s*$")

# Known optical powers (in Watts) for models where the name does not have "(X.XW)"
KNOWN_OPTICAL_WATTS = {
    "Atomstack A5 PRO": 5.0,
    "ScuplFun S6": 5.5,
    "NASUM A5 PRO": 5.0,
    "Comgo Z1 10W": 10.0,
    "Comgo Z1 5W": 5.0,
    "Longer RAY5 5W": 5.0,
    "Atomstack M50 10W (A10/S10/X7)": 10.0,
    "SculpFun S9": 5.5,
    "Two Trees TT-25": 2.5,
    "Two Trees TT-50": 5.0,
    "Two Trees TTS-25": 2.5,
    "Two Trees TTS-55": 5.5,
    "Two Trees TS3-55": 5.5,
    "Two Trees TS3-10": 10.0,
    "Two Trees TS2-55": 5.5,
    "Two Trees TS2-10": 10.0,
    "Atomstack X20 Pro": 20.0,
    "MECOLOUR M6W": 6.0,
    "MECOLOUR M10W": 10.0,
    "Longer RAY5 10W": 10.0,
    "Longer RAY5 or B1 20W": 20.0,
    "Longer B1 30W": 30.0,
    "Longer B1 40W": 40.0,
    "Longer Nano": 6.0,
    "Longer Nano Pro": 12.0,
}


# Additional reputable GRBL 1.1 compatible machine models from major manufacturers
EXTRA_MODELS = [
    # --- xTool ---
    {"name": "xTool D1 (5W)", "manufacturer": "xTool", "opticalWatts": 5.0},
    {"name": "xTool D1 (10W)", "manufacturer": "xTool", "opticalWatts": 10.0},
    {"name": "xTool D1 Pro (5W)", "manufacturer": "xTool", "opticalWatts": 5.0},
    {"name": "xTool D1 Pro (10W)", "manufacturer": "xTool", "opticalWatts": 10.0},
    {"name": "xTool D1 Pro (20W)", "manufacturer": "xTool", "opticalWatts": 20.0},
    {"name": "xTool D1 Pro (40W)", "manufacturer": "xTool", "opticalWatts": 40.0},
    {"name": "xTool S1 (20W)", "manufacturer": "xTool", "opticalWatts": 20.0},
    {"name": "xTool S1 (40W)", "manufacturer": "xTool", "opticalWatts": 40.0},
    {"name": "xTool F1 (10W)", "manufacturer": "xTool", "opticalWatts": 10.0},

    # --- Creality ---
    {"name": "Creality CR-Laser Falcon 5W", "manufacturer": "Creality", "opticalWatts": 5.0},
    {"name": "Creality CR-Laser Falcon 10W", "manufacturer": "Creality", "opticalWatts": 10.0},
    {"name": "Creality Falcon2 22W", "manufacturer": "Creality", "opticalWatts": 22.0},
    {"name": "Creality Falcon2 40W", "manufacturer": "Creality", "opticalWatts": 40.0},
    {"name": "Creality Falcon2 Pro 22W", "manufacturer": "Creality", "opticalWatts": 22.0},
    {"name": "Creality Falcon2 Pro 40W", "manufacturer": "Creality", "opticalWatts": 40.0},

    # --- Ortur ---
    {"name": "Ortur Laser Master 2 (5.5W)", "manufacturer": "Ortur", "opticalWatts": 5.5},
    {"name": "Ortur Laser Master 2 S2 (5.5W)", "manufacturer": "Ortur", "opticalWatts": 5.5},
    {"name": "Ortur Laser Master 2 Pro S2 (5.5W)", "manufacturer": "Ortur", "opticalWatts": 5.5},
    {"name": "Ortur Laser Master 2 Pro S2 (10W)", "manufacturer": "Ortur", "opticalWatts": 10.0},
    {"name": "Ortur Laser Master 3 (10W)", "manufacturer": "Ortur", "opticalWatts": 10.0},
    {"name": "Ortur Laser Master 3 (20W)", "manufacturer": "Ortur", "opticalWatts": 20.0},
    {"name": "Ortur Laser Master 3 LE (10W)", "manufacturer": "Ortur", "opticalWatts": 10.0},
    {"name": "Ortur Aufero Laser 1 (5.5W)", "manufacturer": "Ortur", "opticalWatts": 5.5},
    {"name": "Ortur Aufero Laser 2 (5.5W)", "manufacturer": "Ortur", "opticalWatts": 5.5},
    {"name": "Ortur Aufero Laser 2 (10W)", "manufacturer": "Ortur", "opticalWatts": 10.0},

    # --- Sculpfun ---
    {"name": "Sculpfun S10 (10W)", "manufacturer": "Sculpfun", "opticalWatts": 10.0},
    {"name": "Sculpfun S30 (5W)", "manufacturer": "Sculpfun", "opticalWatts": 5.0},
    {"name": "Sculpfun S30 Pro (10W)", "manufacturer": "Sculpfun", "opticalWatts": 10.0},
    {"name": "Sculpfun S30 Pro Max (20W)", "manufacturer": "Sculpfun", "opticalWatts": 20.0},
    {"name": "Sculpfun S30 Ultra 11W", "manufacturer": "Sculpfun", "opticalWatts": 11.0},
    {"name": "Sculpfun S30 Ultra 22W", "manufacturer": "Sculpfun", "opticalWatts": 22.0},
    {"name": "Sculpfun S30 Ultra 33W", "manufacturer": "Sculpfun", "opticalWatts": 33.0},
    {"name": "Sculpfun iCube Pro (5W)", "manufacturer": "Sculpfun", "opticalWatts": 5.0},
    {"name": "Sculpfun iCube Pro Max (10W)", "manufacturer": "Sculpfun", "opticalWatts": 10.0},
    {"name": "Sculpfun SF-A9 (40W)", "manufacturer": "Sculpfun", "opticalWatts": 40.0},

    # --- Atomstack ---
    {"name": "Atomstack A10 Pro (10W)", "manufacturer": "Atomstack", "opticalWatts": 10.0},
    {"name": "Atomstack S10 Pro (10W)", "manufacturer": "Atomstack", "opticalWatts": 10.0},
    {"name": "Atomstack X7 Pro (10W)", "manufacturer": "Atomstack", "opticalWatts": 10.0},
    {"name": "Atomstack A20 Pro (20W)", "manufacturer": "Atomstack", "opticalWatts": 20.0},
    {"name": "Atomstack S20 Pro (20W)", "manufacturer": "Atomstack", "opticalWatts": 20.0},
    {"name": "Atomstack A24 Pro (24W)", "manufacturer": "Atomstack", "opticalWatts": 24.0},
    {"name": "Atomstack A30 Pro (33W)", "manufacturer": "Atomstack", "opticalWatts": 33.0},
    {"name": "Atomstack X30 Pro (33W)", "manufacturer": "Atomstack", "opticalWatts": 33.0},
    {"name": "Atomstack S30 Pro (33W)", "manufacturer": "Atomstack", "opticalWatts": 33.0},
    {"name": "Atomstack A40 Pro (48W)", "manufacturer": "Atomstack", "opticalWatts": 48.0},
    {"name": "Atomstack X40 Pro (48W)", "manufacturer": "Atomstack", "opticalWatts": 48.0},
    {"name": "Atomstack S40 Pro (48W)", "manufacturer": "Atomstack", "opticalWatts": 48.0},
    {"name": "Atomstack P7 M30 (5W)", "manufacturer": "Atomstack", "opticalWatts": 5.0},
    {"name": "Atomstack P9 M50 (10W)", "manufacturer": "Atomstack", "opticalWatts": 10.0},

    # --- Two Trees ---
    {"name": "Two Trees TTS-10 (10W)", "manufacturer": "Two Trees", "opticalWatts": 10.0},
    {"name": "Two Trees TTS-20 Pro (20W)", "manufacturer": "Two Trees", "opticalWatts": 20.0},
    {"name": "Two Trees TS2 20W", "manufacturer": "Two Trees", "opticalWatts": 20.0},

    # --- AlgoLaser ---
    {"name": "AlgoLaser Alpha 22W", "manufacturer": "AlgoLaser", "opticalWatts": 22.0},
    {"name": "AlgoLaser Delta 22W", "manufacturer": "AlgoLaser", "opticalWatts": 22.0},
    {"name": "AlgoLaser Alpha 40W", "manufacturer": "AlgoLaser", "opticalWatts": 40.0},
    {"name": "AlgoLaser DIY Kit 5W", "manufacturer": "AlgoLaser", "opticalWatts": 5.0},
    {"name": "AlgoLaser DIY Kit 10W", "manufacturer": "AlgoLaser", "opticalWatts": 10.0},

    # --- Comgrow ---
    {"name": "Comgrow Z1 20W", "manufacturer": "Comgrow", "opticalWatts": 20.0},
    {"name": "Comgrow T500 (20W)", "manufacturer": "Comgrow", "opticalWatts": 20.0},

    # --- NEJE ---
    {"name": "NEJE Master 2S (5.5W)", "manufacturer": "NEJE", "opticalWatts": 5.5},
    {"name": "NEJE Master 2S Plus (10W)", "manufacturer": "NEJE", "opticalWatts": 10.0},
    {"name": "NEJE 3 Plus (5.5W)", "manufacturer": "NEJE", "opticalWatts": 5.5},
    {"name": "NEJE 3 Pro (A40640 10W)", "manufacturer": "NEJE", "opticalWatts": 10.0},
    {"name": "NEJE 3 Pro (E40 11W)", "manufacturer": "NEJE", "opticalWatts": 11.0},
    {"name": "NEJE 3 Max (A40640 10W)", "manufacturer": "NEJE", "opticalWatts": 10.0},
    {"name": "NEJE 3 Max (E40 11W)", "manufacturer": "NEJE", "opticalWatts": 11.0},
    {"name": "NEJE 3 Max (E80 24W)", "manufacturer": "NEJE", "opticalWatts": 24.0},
    {"name": "NEJE 4 Max (E80 24W)", "manufacturer": "NEJE", "opticalWatts": 24.0},

    # --- iKier ---
    {"name": "iKier K1 Pro 24W", "manufacturer": "iKier", "opticalWatts": 24.0},
    {"name": "iKier K1 Ultra 36W", "manufacturer": "iKier", "opticalWatts": 36.0},
    {"name": "iKier K1 Pro Max 48W", "manufacturer": "iKier", "opticalWatts": 48.0},

    # --- ACMER ---
    {"name": "ACMER P1 S Pro (6W)", "manufacturer": "ACMER", "opticalWatts": 6.0},
    {"name": "ACMER P2 10W", "manufacturer": "ACMER", "opticalWatts": 10.0},
    {"name": "ACMER P2 20W", "manufacturer": "ACMER", "opticalWatts": 20.0},
    {"name": "ACMER P2 33W", "manufacturer": "ACMER", "opticalWatts": 33.0},

    # --- EleksMaker ---
    {"name": "EleksMaker EleksLaser A3 Pro (2.5W)", "manufacturer": "EleksMaker", "opticalWatts": 2.5},
    {"name": "EleksMaker EleksLaser A3 Pro (5.5W)", "manufacturer": "EleksMaker", "opticalWatts": 5.5},
]


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & MASK64
    return h


def builtin_id(key: str) -> int:
    h = fnv1a64(key.encode("utf-8"))
    return BUILTIN_BIT | (h & (BUILTIN_BIT - 1))


def category_for_material_name(name: str) -> str:
    n = name.lower()

    def has(s):
        return s in n

    if has("plywood"):
        return "Plywood"
    if has("mdf"):
        return "MDF"
    if has("acrylic") or has("plexiglas") or has("perspex"):
        return "Acrylic"
    if has("leather"):
        return "Leather"
    if has("kraft") or has("paperboard") or has("paper") or has("cardstock"):
        return "Paper"
    if has("cardboard") or has("kt board") or has("corrugated"):
        return "Cardboard"
    if has("fabric") or has("felt") or has("non-woven") or has("denim") or has("cotton"):
        return "Fabric"
    if (has("metal") or has("steel") or has("aluminum") or has("aluminium")
            or has("anodized") or has("brass") or has("titanium")):
        return "Metal"
    # "pine" on its own, because the catalogue spells the same wood four
    # ways ("Pine", "Pine Board", "Pine wood", "Pinewood") and only the two
    # with "wood" in them were landing in Wood.
    if (has("wood") or has("bamboo") or has("balsa") or has("basswood") or has("cork")
            or has("pine") or has("paulownia")):
        return "Wood"
    return "Other"


def parse_optical_watts(model_name: str) -> float:
    if model_name in KNOWN_OPTICAL_WATTS:
        return KNOWN_OPTICAL_WATTS[model_name]
    m = OPTICAL_RE.search(model_name)
    if m:
        return float(m.group(1))
    m2 = re.search(r"\b([0-9]+(?:\.[0-9]+)?)\s*W\b", model_name, re.IGNORECASE)
    if m2:
        return float(m2.group(1))
    return 0.0


def parse_thickness_mm(raw: str):
    m = THICK_RE.match(raw)
    if not m:
        return None
    return float(m.group(1).replace(",", "."))


def manufacturer_of(model_name: str) -> str:
    if model_name.startswith("Two Trees"):
        return "Two Trees"
    if model_name.startswith("Algo"):
        return "AlgoLaser"
    if model_name.startswith("Comgo"):
        return "Comgrow"
    if model_name.lower().startswith("scuplfun") or model_name.lower().startswith("sculpfun"):
        return "Sculpfun"
    return model_name.split(" ", 1)[0]


def g_format(x: float) -> str:
    # Mirrors QString::arg(double)'s default 'g' formatting closely enough
    # for a display label -- "3" not "3.0", "0.5" stays "0.5".
    return f"{x:.6g}"


def esc(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


# Eleven common material/thickness pairs, seeded as MATERIALS so the
# catalogue covers them even when no LaserGRBL row does. They used to also
# carry per-tier presets written here; those are gone (see
# RUNTIME_CALC_NOTE), but the materials stay, because a user may have bound
# a preset or a project to one and their ids are hashed from the same keys
# this script has always used.
STANDARD_MATERIALS = [
    ("Basswood Plywood", "Plywood", 3.0),
    ("Basswood Plywood", "Plywood", 5.0),
    ("MDF", "MDF", 3.0),
    ("MDF", "MDF", 5.0),
    ("Acrylic", "Acrylic", 3.0),
    ("Acrylic", "Acrylic", 5.0),
    ("Pine", "Wood", 3.0),
    ("Pine", "Wood", 5.0),
    ("Leather", "Leather", 2.0),
    ("Cardboard", "Cardboard", 2.0),
    ("Stainless Steel", "Metal", 0.1),
]


# Canonical material names: resolves synonyms, typos, translations, and
# formatting noise (underscores, unnecessary parenthetical notes) to the
# cleanest, purest name possible.
CANONICAL_MATERIAL_NAME = {
    # --- Spanish / Multilingual translations ---
    "madera contrachapada": "Plywood",
    "plywood": "Plywood",
    "cuero": "Leather",
    "leather": "Leather",
    "neopreno": "Neoprene",
    "neoprene": "Neoprene",
    "tablero kt (color oscuro)": "KT Board",
    "kt board (dark color)": "KT Board",
    "kt board": "KT Board",
    "telas no tejidas (color oscuro)": "Non-Woven Fabric",
    "non-woven fabrics (dark color)": "Non-Woven Fabric",
    "non-woven fabrics": "Non-Woven Fabric",
    "non_woven_fabrics": "Non-Woven Fabric",
    "non-woven fabric": "Non-Woven Fabric",
    "papel kraft": "Kraft Paper",
    "kraft paper": "Kraft Paper",
    "kraftpaper": "Kraft Paper",
    "cartón": "Cardboard",
    "carton": "Cardboard",
    "cardboard (carton)": "Cardboard",
    "cardboard": "Cardboard",
    "acero inox crudo": "Stainless Steel",
    "aluminio anodizado": "Anodized Aluminum",
    "anodised aluminium": "Anodized Aluminum",
    "anodized aluminum": "Anodized Aluminum",
    "barro crudo/horneado": "Raw or Fired Clay",
    "hoja de plástico (color oscuro)": "Plastic Sheet (dark color)",
    "madera maciza": "Solid Wood",
    "metal bañado": "Plated Metal",
    "metal lacado o pintado con spray": "Lacquered or Spray-Painted Metal",
    "piedra mate (canto rodado)": "Matte Stone (Pebble)",
    "tela de algodón (color oscuro)": "Cotton Cloth",
    "cotton cloth (dark color)": "Cotton Cloth",
    "cotton cloth": "Cotton Cloth",

    # --- Wood synonyms & formatting ---
    "pine": "Pine",
    "pine wood": "Pine",
    "pine_board": "Pine",
    "pinewood": "Pine",
    "paulownia plank": "Paulownia",
    "paulownia wood": "Paulownia",
    "cork wood": "Cork",
    "cork": "Cork",

    # --- Metal synonyms ---
    "stainless steel": "Stainless Steel",
    "stainless steel sheet": "Stainless Steel",

    # --- Foam / Plastic / Identifiers with underscores or typos ---
    "foam / eva": "EVA Foam",
    "foam sheet": "EVA Foam",
    "poly_vinyl_chloride": "PVC",
    "coated_metal_card": "Coated Metal Card",
    "colored_a4_paper": "Colored Paper",
    "pcb borad": "PCB Board",
    "pearl paper": "Pearl Paper",
    "iridescent paper": "Iridescent Paper",

    # --- Acrylics & Colors ---
    "acrylic": "Acrylic",
    "acrylic (dark)": "Acrylic",
    "acrylic acid": "Acrylic",
    "acrilyc (dark)": "Acrylic",
    "acrílico": "Acrylic",
    "acrylic(dark)": "Acrylic",
    "acrylic (black)": "Acrylic",
    "black acrylic": "Acrylic",
    "solid pink acrylic": "Pink Acrylic",
    "translucent red acrylic": "Red Acrylic",
}


def canonical_material_name(source_name: str) -> str:
    key = source_name.strip().lower()
    return CANONICAL_MATERIAL_NAME.get(key, source_name.strip())


# Backward-compatible alias for any callers expecting display_material_name
def display_material_name(source_name: str) -> str:
    return canonical_material_name(source_name)


REMARKS_EN = {
    "Importante: reducir la velocidad puede provocar llama":
        "Important: reducing the speed can cause flaming",
}


def display_remarks(remarks: str) -> str:
    return REMARKS_EN.get(remarks, remarks)


# What was removed from this script, and where it went. get_tier() and
# mat_factor() are now tierFor() and materialWorkFactor() in
# src/presets/RuntimePresetGenerator.cpp, unchanged. derive_presets() is
# deriveFromFormula() there, but NOT unchanged -- auditing it against the
# 333 measured cuts in this very reference file found that its per-tier
# reference dwell (tier_baselines) had the sign of its power scaling wrong,
# under-dosing every machine in the reference and worsening with power. It
# was replaced by a dose model fitted to those cuts. STANDARD_PRESETS_BY_TIER
# is gone outright: it carried the same wrong-signed tilt, so it was not an
# independent reference to fall back on.
#
# Do not bring any of it back here: a preset in this table is a claim that a
# manufacturer measured it, and the app has no way to qualify one that was
# guessed.
RUNTIME_CALC_NOTE = "src/presets/RuntimePresetGenerator.cpp"


def main():
    repo_root = Path(__file__).resolve().parents[1]
    psh_path = repo_root / "src/resources/presets/lasergrbl-materials.psh"

    tree = ET.parse(psh_path)
    root = tree.getroot()
    rows = root.findall(f"{NS}Materials")

    def t(r, tag):
        e = r.find(f"{NS}{tag}")
        return e.text.strip() if e is not None and e.text else ""

    model_id_by_name = {}
    material_id_by_key = {}
    models = []
    materials = []
    op_presets = []

    for r in rows:
        visible = t(r, "Visible") != "false"
        model = t(r, "Model")
        material = t(r, "Material")
        thickness_raw = t(r, "Thickness")
        action = t(r, "Action")
        power_raw = t(r, "Power")
        speed_raw = t(r, "Speed")
        cycles_raw = t(r, "Cycles")
        remarks = t(r, "Remarks")

        power = float(power_raw) if power_raw else 100.0
        speed = float(speed_raw) if speed_raw else 1000.0
        try:
            cycles = int(cycles_raw) if cycles_raw else 1
        except ValueError:
            cycles = 0  # QString::toInt() on a non-integer string -> 0

        thickness_mm = parse_thickness_mm(thickness_raw)
        has_thickness = thickness_mm is not None

        # A row without a parseable thickness (LaserGRBL's Thickness column
        # also carries "-" and paper weights like "250 g/mq") has nothing
        # to filter or label the material by, so it is dropped here, once,
        # rather than carried into the compiled table as dead weight.
        if not visible or not model or not material or not has_thickness:
            continue

        if model not in model_id_by_name:
            mid = builtin_id("model:" + model)
            model_id_by_name[model] = mid
            models.append({
                "id": mid,
                "name": model,
                "manufacturer": manufacturer_of(model),
                "opticalWatts": parse_optical_watts(model),
            })
        model_id = model_id_by_name[model]

        c_name = canonical_material_name(material)
        c_cat = category_for_material_name(c_name)
        material_key = c_name.lower() + "|" + f"{thickness_mm:.3f}"
        if material_key not in material_id_by_key:
            matid = builtin_id("material:" + material_key)
            material_id_by_key[material_key] = matid
            materials.append({
                "id": matid,
                "name": c_name,
                "category": c_cat,
                "thicknessMm": thickness_mm,
            })
        material_id = material_id_by_key[material_key]

        op_id = builtin_id("op:" + model + "|" + material.lower() + "|" + thickness_raw + "|" + action)
        process = "Cut" if action.strip().lower() == "cut" else "Engrave"
        power01 = min(1.0, max(0.0, power / 100.0))
        speed_mm_per_sec = max(0.0, speed / 60.0)
        passes = max(1, cycles)
        name = f"{c_name} {g_format(thickness_mm)} mm {action}"

        op_presets.append({
            "id": op_id,
            "modelId": model_id,
            "process": process,
            "power01": power01,
            "speedMmPerSec": speed_mm_per_sec,
            "passes": passes,
            "materialId": material_id,
            "name": name,
            "description": display_remarks(remarks),
        })

    for em in EXTRA_MODELS:
        name = em["name"]
        if name not in model_id_by_name:
            mid = builtin_id("model:" + name)
            model_id_by_name[name] = mid
            models.append({
                "id": mid,
                "name": name,
                "manufacturer": em["manufacturer"],
                "opticalWatts": em["opticalWatts"],
            })

    # The eleven standard material/thickness pairs. They are seeded here as
    # MATERIALS and nothing more: every machine's Cut and Engrave for them is
    # calculated at runtime (RUNTIME_CALC_NOTE), but the material itself is
    # catalogue data a user can bind a preset or a project to, so dropping it
    # would orphan those references. Keys are unchanged from when this script
    # also wrote their presets, so the ids are the same ones.
    for name, cat, thk in STANDARD_MATERIALS:
        c_name = canonical_material_name(name)
        c_cat = category_for_material_name(c_name)
        mat_key = c_name.lower() + "|" + f"{thk:.3f}"
        if mat_key in material_id_by_key:
            continue
        matid = builtin_id("material:" + mat_key)
        material_id_by_key[mat_key] = matid
        materials.append({
            "id": matid,
            "name": c_name,
            "category": c_cat,
            "thicknessMm": thk,
        })


    sys.stderr.write(
        f"models={len(models)} materials={len(materials)} operationPresets={len(op_presets)}\n"
    )

    write_hpp(repo_root)
    write_cpp(repo_root, models, materials, op_presets)


def write_hpp(repo_root: Path):
    hpp_path = repo_root / "src/presets/BuiltinPresetData.hpp"
    hpp_path.write_text(
        """#pragma once

#include "PresetTypes.hpp"

#include <vector>

// Hazor's own built-in preset data -- generated once by
// scripts/generate-builtin-presets.py from the vendored LaserGRBL reference
// database (src/resources/presets/lasergrbl-materials.psh; see its
// PROVENANCE.md). The app never parses that reference at runtime: this is
// the one and only place it is read, offline, by the generator. Re-run the
// script and replace BuiltinPresetData.cpp to re-sync from an updated
// reference -- nothing else needs to change.
namespace builtin_preset_data {

void load(std::vector<MachineModel>& models, std::vector<Material>& materials,
          std::vector<OperationPreset>& operationPresets);

} // namespace builtin_preset_data
""",
        encoding="utf-8",
    )


def write_cpp(repo_root: Path, models, materials, op_presets):
    cpp_path = repo_root / "src/presets/BuiltinPresetData.cpp"
    lines = []
    lines.append('#include "BuiltinPresetData.hpp"')
    lines.append("")
    lines.append("namespace builtin_preset_data {")
    lines.append("")
    lines.append("namespace {")
    lines.append("")

    lines.append("void loadModels(std::vector<MachineModel>& v)")
    lines.append("{")
    lines.append(f"    v.reserve({len(models)});")
    for m in models:
        lines.append(
            "    v.push_back(MachineModel{{ .id = {id}ULL, .name = QStringLiteral(\"{name}\"), "
            ".manufacturer = QStringLiteral(\"{manufacturer}\"), .opticalWatts = {watts}, "
            ".origin = PresetOrigin::Builtin }});".format(
                id=hex(m["id"]),
                name=esc(m["name"]),
                manufacturer=esc(m["manufacturer"]),
                watts=repr(m["opticalWatts"]),
            )
        )
    lines.append("}")
    lines.append("")

    lines.append("void loadMaterials(std::vector<Material>& v)")
    lines.append("{")
    lines.append(f"    v.reserve({len(materials)});")
    for m in materials:
        lines.append(
            "    v.push_back(Material{{ .id = {id}ULL, .name = QStringLiteral(\"{name}\"), "
            ".category = QStringLiteral(\"{category}\"), .thicknessMm = {thk}, "
            ".origin = PresetOrigin::Builtin }});".format(
                id=hex(m["id"]),
                name=esc(m["name"]),
                category=esc(m["category"]),
                thk=repr(m["thicknessMm"]),
            )
        )
    lines.append("}")
    lines.append("")

    CHUNK_SIZE = 5000
    num_chunks = (len(op_presets) + CHUNK_SIZE - 1) // CHUNK_SIZE
    for chunk_idx in range(num_chunks):
        chunk = op_presets[chunk_idx * CHUNK_SIZE : (chunk_idx + 1) * CHUNK_SIZE]
        lines.append(f"void loadOperationPresetsChunk{chunk_idx}(std::vector<OperationPreset>& v)")
        lines.append("{")
        for p in chunk:
            lines.append(
                "    v.push_back(OperationPreset{{ .id = {id}ULL, .modelId = {modelId}ULL, "
                ".process = OperationProcess::{process}, "
                ".params = {{ .speedMmPerSec = {speed}, .power01 = {power}, .passes = {passes} }}, "
                ".materialId = {materialId}ULL, .name = QStringLiteral(\"{name}\"), "
                ".description = QStringLiteral(\"{description}\"), "
                ".origin = PresetOrigin::Builtin }});".format(
                    id=hex(p["id"]),
                    modelId=hex(p["modelId"]),
                    process=p["process"],
                    speed=repr(p["speedMmPerSec"]),
                    power=repr(p["power01"]),
                    passes=p["passes"],
                    materialId=hex(p["materialId"]),
                    name=esc(p["name"]),
                    description=esc(p["description"]),
                )
            )
        lines.append("}")
        lines.append("")

    lines.append("void loadOperationPresets(std::vector<OperationPreset>& v)")
    lines.append("{")
    lines.append(f"    v.reserve({len(op_presets)});")
    for chunk_idx in range(num_chunks):
        lines.append(f"    loadOperationPresetsChunk{chunk_idx}(v);")
    lines.append("}")
    lines.append("")
    lines.append("} // namespace")
    lines.append("")

    lines.append(
        "void load(std::vector<MachineModel>& models, std::vector<Material>& materials,\n"
        "          std::vector<OperationPreset>& operationPresets)"
    )
    lines.append("{")
    lines.append("    loadModels(models);")
    lines.append("    loadMaterials(materials);")
    lines.append("    loadOperationPresets(operationPresets);")
    lines.append("}")
    lines.append("")
    lines.append("} // namespace builtin_preset_data")
    lines.append("")

    cpp_path.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    main()
