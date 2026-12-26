"""Package the tested shared object; point the root Mod Browser catalog at those exact bytes."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tomllib
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'src'
REPO = '5vi5t/MGV-PengVIn'
ID = 'mgv-voice'


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--out', type=Path, default=ROOT / 'dist')
    cli.add_argument('--write-catalog', action='store_true', help='maintainers only: prepare a new release')
    cli.add_argument('--metadata-only', action='store_true', help='check the committed release metadata without a binary')
    args = cli.parse_args()
    manifest = (ROOT / 'mod.toml').read_bytes()
    require(manifest == (SRC / 'mod.toml').read_bytes(), 'mod.toml copies differ')
    mod = tomllib.loads(manifest.decode())
    version, library = mod['version'], mod['library']
    require(re.fullmatch(r'\d+\.\d+\.\d+', version) and library == 'mgv_voice.so', 'bad manifest')
    asset = f'MGV-PengVIn-{version}-linux-x86_64.zip'
    readme = (ROOT / 'README.md').read_bytes()
    require(f'https://github.com/{REPO}/releases/download/v{version}/{asset}'.encode() in readme, 'stale README link')
    require(b'<title_dir>/mgv_voice/' in readme and b'<pengvin_dir>' in readme,
            'use neutral path examples in the Installed tab')
    require(not re.search(rb'\b(?:gta\s*(?:6|vi)?|grand\s+theft\s+auto)\b', readme + manifest, re.I),
            'remove explicit title names from the packaged README and manifest')
    catalog = ROOT / 'catalog.json'
    entry = dict(id=ID, name=mod['name'], version=version, author='5vi5t', category='Audio',
                 summary='Русская озвучка MGVDub: диалоги и внутриигровое ТВ.',
                 description='Linux x86-64, ABI 1.6+, libopus.so.0. Данные MGVDub нужны отдельно: положите voices.idx и паки в mgv_voice рядом с игрой. Не храните их внутри папки плагина.',
                 library=library, upstream=f'https://github.com/{REPO}')
    if args.metadata_only:
        pre = json.loads(catalog.read_text())['mods'][0]['prebuilt']
        digest, size = pre['sha256'], pre['size']
        require(re.fullmatch('[a-f0-9]{64}', digest) and 0 < size <= 256 << 20, 'bad archive metadata')
    else:
        so = SRC / library
        header = so.read_bytes()[:20]
        require(header[:6] == b'\x7fELF\x02\x01' and header[16:20] == b'\x03\x00\x3e\x00', 'expected x86-64 ELF shared object')
        exports = subprocess.check_output(['nm', '-D', '--defined-only', so], text=True)
        require(re.search(r' T pengvin_mod_entry$', exports, re.M), 'missing entry point')
        args.out.mkdir(parents=True, exist_ok=True)
        target = args.out / asset
        with ZipFile(target, 'w') as archive:
            for name, data in [('mod.toml', manifest), (library, so.read_bytes()), ('README.md', readme)]:
                info = ZipInfo(f'{ID}/{name}')
                info.external_attr = 0o100644 << 16
                archive.writestr(info, data, compress_type=ZIP_DEFLATED, compresslevel=9)
        digest, size = hashlib.sha256(target.read_bytes()).hexdigest(), target.stat().st_size
        (args.out / (asset + '.sha256')).write_text(f'{digest}  {asset}\n')
    entry['prebuilt'] = dict(repo=REPO, tag='v'+version, asset=asset, sha256=digest, size=size)
    expected = dict(schema_version=1, branch='main', mods=[entry])
    if args.write_catalog and not args.metadata_only:
        catalog.write_text(json.dumps(expected, ensure_ascii=False, indent=2)+'\n')
    require(json.loads(catalog.read_text()) == expected, 'catalog does not match the release; check build toolchain and version')
    print(asset, size, digest)


if __name__ == '__main__':
    main()
