#!/usr/bin/env python3
"""Freeze this image's configuration defaults, never its runtime state."""
import hashlib, os, pathlib, shutil, sys
root=pathlib.Path(sys.argv[1]); sdk=pathlib.Path(__file__).resolve().parents[1]/'sdk'
factory=root/'usr/share/factory'
shutil.rmtree(factory,ignore_errors=True)
# Reproducible root-only defaults, independent of the build shell's umask.
os.umask(0o077)
factory.mkdir(parents=True)
shutil.copyfile(sdk/'rootfs/legacy-ssh.sha256',factory/'legacy-ssh.sha256')
shutil.copytree(root/'etc',factory/'etc',symlinks=True)
hash=hashlib.sha256()
for p in sorted((factory/'etc').rglob('*')):
    hash.update(str(p.relative_to(factory)).encode())
    hash.update(str(p.lstat().st_mode & 0o7777).encode())
    if p.is_symlink(): hash.update(p.readlink().as_posix().encode())
    elif p.is_file(): hash.update(p.read_bytes())
(factory/'config-generation').write_text(hash.hexdigest()+'\n')
