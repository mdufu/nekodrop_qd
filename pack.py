"""Build release archives and local store submission drafts. Nothing is uploaded."""
import hashlib
import json
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

root = Path(__file__).resolve().parent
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
sources = [manifest, template, root / "README.md", root / "build.cmd", root / "pack.py",
           root / "resource.rc", root / "art.cpp", root / "desktop.cpp", root / "plugin.cpp",
           *root.glob("*.h")]
for package, members in (
    (plugin, [manifest, worker]),
    (kit, [plugin, desktop, root / "README.md"]),
    (source, sorted(sources)),
):
    with ZipFile(package, "w", compression=ZIP_DEFLATED, compresslevel=9) as archive:
        for item in members:
            if item.is_symlink() or not item.is_file():
                raise ValueError(f"Expected a regular file: {item.name}")
            archive.write(item, item.name)
    with ZipFile(package) as archive:
        assert archive.testzip() is None
        assert set(archive.namelist()) == {item.name for item in members}
        assert all(item.read_bytes() == archive.read(item.name) for item in members)
    print(package.name, hashlib.sha256(package.read_bytes()).hexdigest())

mapping = {
    "repo": "571941879/nekodrop_qd",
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
