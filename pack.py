"""Build release archives and local store submission drafts. Nothing is uploaded."""
import hashlib
import json
import sys
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

root = Path(__file__).resolve().parent
vendor = root / "third_party" / "amyuni"
# Exact bytes from https://www.amyuni.com/downloads/usbmmidd_v2.zip
hashes = {
    "License.txt": "44c73fc4110979899dbb5054662de581f7d4350939f19bb2d50574f613314ba2",
    "usbmmIdd.inf": "a8750ca15a86742f3012886c9932bb974158cd2d9779cf891c730d976a47726a",
    "usbmmidd.cat": "470149c4cf9970ba59070aa7c9409c9f63a15727de99bab53e7e51f55310779f",
    "x64/usbmmIdd.dll": "dc135d675127113915a7e5aa9fe57c84edad6be41d0890b265ef124ab26ea9e3",
}
for filename, digest in hashes.items():
    original = vendor / filename
    if original.is_symlink() or hashlib.sha256(original.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Amyuni driver file differs from pinned upstream: {filename}")
if sys.argv[1:] == ["--check-driver"]:
    print("Amyuni x64 driver and license verified")
    sys.exit(0)
out = root / "build"
manifest = root / "plugin.json"
meta = json.loads(manifest.read_text(encoding="utf-8"))
worker = out / meta["entry"]["program"]
desktop = out / "NekoMouse.exe"
version = meta["version"]
plugin = out / f"{meta['id']}-{version}.nekoplugin"
kit = out / f"NekoMouse-{version}-win-x64.zip"
source = out / f"NekoMouse-{version}-source.zip"
store = out / f"NekoMouse-{version}-store"
template = root / "STORE.md"
# Keep local settings, notes, build outputs and diagnostic scripts out of the source ZIP.
license_file = vendor / "License.txt"
sources = [manifest, template, root / "README.md", root / "build.cmd", root / "pack.py",
           root / "driver.cpp", *(vendor / file for file in hashes),
           root / "resource.rc", root / "art.cpp", root / "desktop.cpp", root / "plugin.cpp",
           *root.glob("*.h")]
for package, members in (
    (plugin, [manifest, worker, license_file]),
    (kit, [plugin, desktop, root / "README.md", license_file]),
    (source, sorted(sources)),
):
    def arcname(item):
        return item.relative_to(root).as_posix() if package == source else item.name
    with ZipFile(package, "w", compression=ZIP_DEFLATED, compresslevel=9) as archive:
        for item in members:
            if item.is_symlink() or not item.is_file():
                raise ValueError(f"Expected a regular file: {item.name}")
            archive.write(item, arcname(item))
    with ZipFile(package) as archive:
        assert archive.testzip() is None
        assert set(archive.namelist()) == {arcname(item) for item in members}
        assert all(item.read_bytes() == archive.read(arcname(item)) for item in members)
    print(package.name, hashlib.sha256(package.read_bytes()).hexdigest())

mapping = {
    "repo": "mdufu/nekodrop_qd",
    "tag": f"v{version}",
    "asset": plugin.name,
    "sha256": hashlib.sha256(plugin.read_bytes()).hexdigest(),
}
draft = template.read_text(encoding="utf-8").format(
    **mapping, version=version, module=meta["id"], minimum=meta["minNekodrop"])
mapping_path = store / "mappings" / f"{meta['id']}.json"
mapping_path.parent.mkdir(parents=True, exist_ok=True)
mapping_path.write_text(json.dumps(mapping, indent=2) + "\n", encoding="utf-8")
(store / "PR.md").write_text(draft, encoding="utf-8")
print(f"Local drafts: {store.name}")
