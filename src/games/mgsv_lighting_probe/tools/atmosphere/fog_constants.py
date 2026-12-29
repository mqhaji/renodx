"""Fog material constants per capture, named as the fog atlas shader (0x99BEE81F / 0x13EEB68B) reads them.
python -I fog_constants.py [key ...]"""
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).parent
KEYS = sys.argv[1:] or ["hillside", "mb_1230", "mb_2am", "mb_rain", "acc_gold_rain", "sortie", "fulton"]


def block(result, stage, name):
    for b in result["stages"][stage]["constants"]:
        if b["name"] == name:
            raw = bytes.fromhex(b["hex"])
            return struct.unpack(f"<{len(raw) // 4}f", raw)
    return None


def vec(values, index):
    return tuple(round(v, 6) for v in values[index * 4:index * 4 + 4])


for key in KEYS:
    manifest = json.loads((HERE / "dumps" / key / "manifest.json").read_text(encoding="utf8"))
    results = manifest["results"]
    fog = results["constants_fog"]
    scene = block(fog, "PS", "cPSScene")
    material = block(fog, "PS", "cPSMaterial")
    obj = block(fog, "PS", "cPSObject")
    vs_material = block(fog, "VS", "cVSMaterial")
    vs_object = block(fog, "VS", "cVSObject")
    m = [vec(material, i) for i in range(8)]
    fog_param = [vec(scene, 96 // 4 + i) for i in range(3)]  # m_fogParam at byte 384
    k = fog_param[1][0]
    print(f"=== {key}")
    print(f"  m_fogParam      {fog_param}")
    print(f"  slice range     k={k:.6f}  far = 2^(1/k) = {2 ** (1 / k):.1f}  normalize = {fog_param[1][1]}")
    print(f"  m_exposure      {vec(scene, 368 // 16)}   m_fogColor {vec(scene, 432 // 16)}")
    print(f"  eye (localParam0) {vec(obj, 144 // 16)}   sun dir (localParam1) {vec(obj, 160 // 16)}")
    print(f"  density (m0.x)  {m[0][0]}   mieRatio (m0.y) {m[0][1]}   start (m0.z) {m[0][2]}   sunIntensity (m0.w) {m[0][3]}")
    print(f"  skyColor (m1.xyz) {m[1][:3]}   exponent (m1.w) {m[1][3]}")
    print(f"  betaM (m2.xyz)  {m[2][:3]}   mieK scale (m2.w) {m[2][3]}")
    print(f"  betaR (m3.xyz)  {m[3][:3]}   betaU (m3.w) {m[3][3]}")
    print(f"  selfLum (m7.xyz) {m[7][:3]}")
    print(f"  m4 {m[4]}  m5 {m[5]}  m6 {m[6]}")
    if vs_material is not None:
        print(f"  VS m4 {vec(vs_material, 4)}   VS localParam0 {vec(vs_object, 144 // 16)}")
    extinction = [m[2][i] + m[3][i] + m[3][3] for i in range(3)]
    print(f"  color extinction (betaM+betaR+betaU) {tuple(round(e, 6) for e in extinction)}  vs alpha density {m[0][0]}")
