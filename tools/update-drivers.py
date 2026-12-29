#!/usr/bin/env python3
import hashlib, json, pathlib, shutil, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
AUTO, MANUAL = ROOT / "installer/drivers", ROOT / "installer/drivers-manual"
WANT = {
    "build-touch-driver.yml": {
        "ufs-arm64": (AUTO / "ufs", None), "touch-arm64": (AUTO / "touch", None),
        "battery-arm64": (AUTO / "battery", None), "buttons-arm64": (AUTO / "buttons", None), "usbinput-arm64": (AUTO / "usbinput", None), "bluetooth-arm64": (AUTO / "bluetooth", None),
        "sdcard-arm64": (MANUAL / "sdcard", None),
        "wifi-arm64": (MANUAL / "wifi", None), "cpu-arm64": (MANUAL / "cpu", None),
        "audio-arm64": (MANUAL / "audio", None)},
    "build-mdm.yml": {"lte-arm64": (MANUAL / "lte", None)},
    "build-gpukmd.yml": {"gpu-arm64": (MANUAL / "gpu", None)},
    "build-mesa-umd.yml": {
        "mesa-d3d10umd-arm64": (MANUAL / "gpud3d", {"libgallium_d3d10.dll": "gpud3dA.dll", "libgallium_wgl.dll": "gpuglA.dll"}),
        "mesa-d3d10umd-arm64ec": (MANUAL / "gpud3d", {"libgallium_d3d10.dll": "gpud3dX.dll", "libgallium_wgl.dll": "gpuglX.dll"})},
}

def gh(*a):
    return subprocess.run(["gh", *a, "-R", "URFAVF3MBOY/moto-windows"], cwd=ROOT, check=True, capture_output=True, text=True, encoding="utf-8").stdout

with tempfile.TemporaryDirectory() as tmp:
    ready = []
    for wf, arts in WANT.items():
        runs = json.loads(gh("run", "list", "-w", wf, "-b", "main", "-s", "success", "-L", "1",
                             "--json", "databaseId,headSha,createdAt"))
        if not runs:
            sys.exit(f"{wf}: no successful build")
        r = runs[0]
        for art, (dst, names) in arts.items():
            src = pathlib.Path(tmp) / art
            gh("run", "download", str(r["databaseId"]), "-n", art, "-D", str(src))
            files = {f: (names or {}).get(f.name, f.name) for f in src.rglob("*")
                     if f.is_file() and f.suffix.lower() not in (".pdb", ".map") and (names is None or f.name in names)}
            if not any(n.lower().endswith((".sys", ".dll")) for n in files.values()):
                sys.exit(f"{art}: no driver in it")
            ready.append((dst, files, f"{wf} run {r['databaseId']}, commit {r['headSha'][:7]}, {r['createdAt']}\n"))
    for dst, files, note in ready:
        dst.mkdir(parents=True, exist_ok=True)
        for f, n in files.items():
            shutil.copy(f, dst / n)
            if n.endswith((".sys", ".dll")):
                print(f"{dst.relative_to(ROOT).as_posix()}/{n}  {hashlib.sha256((dst / n).read_bytes()).hexdigest()[:12]}  {note.split(', ')[1]}")
        (dst / "BUILD.txt").write_text(note)

FILES = ROOT / "installer/files"
LOCAL = {"build-out/andload/pvr_vk.dll": "pvr_vk.dll", "build-out/andload-ec/pvr_vkx.dll": "pvr_vkx.dll",
         "build-out/forward/gpud3d.dll": "gpud3d.dll", "build-out/forward/gpugl.dll": "gpugl.dll",
         "build-out/usb/ci/usbio.sys": "usb/usbio.sys",
         "build-out/usb/mwusbd.exe": "usb/mwusbd.exe", "build-out/usb/mwagent.exe": "usb/mwagent.exe", "build-out/usb/mwvnc.exe": "usb/mwvnc.exe",
         "build-out/usb/mwhost.exe": "usb/mwhost.exe"}
(FILES / "usb").mkdir(parents=True, exist_ok=True)
for src, name in LOCAL.items():
    if (ROOT / src).exists():
        shutil.copy(ROOT / src, FILES / name)
        print(f"installer/files/{name}  {hashlib.sha256((FILES / name).read_bytes()).hexdigest()[:12]}  local build")
for name in ["vulkan-1.dll", "fill.bin", *LOCAL.values()]:
    if not (FILES / name).exists():
        print(f"missing: installer/files/{name}")
