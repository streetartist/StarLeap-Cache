from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
import os
import sys
import json

exe = Path(sys.argv[1]).resolve()
with TemporaryDirectory(dir=".") as work:
    root = Path(work)
    def check(mode, expected=0):
        result = run([exe,mode],cwd=root,capture_output=True)
        assert result.returncode == expected, (mode,result.stdout,result.stderr)
    check("create")
    check("reuse")
    source = root/"source.slc-fixture"
    with source.open("r+b") as f:
        f.write(b"external change")
    check("reuse",1)
    check("cold")
    with source.open("rb") as f:
        assert f.read(15) == b"external change"
    assert len(list(root.glob("cache*.slc-fixture"))) == 2
    check("crash")
    check("reuse",1)
    check("cold")
    check("uncertain",1)
    check("reuse",1)
    check("cold")
    source.rename(root/"original")
    with source.open("wb") as f:
        f.truncate(200*1024*1024)
    check("reuse",1)
    check("cold",1)

with TemporaryDirectory(dir=".") as work:
    root=Path(work)
    def call(*args):
        return run([exe,*args],cwd=root,capture_output=True,check=True).stdout
    call("create","0")
    def info(): return json.loads(call("describe"))
    guid=info()["guid"]
    assert info()["cache_mib"]==0 and not info()["cache_file"] and not list(root.glob("cache*.slc-fixture"))
    call("reuse")
    call("cold","40")
    first=info()["cache_file"]
    assert (root/first).stat().st_size==40*1024**2
    call("cold","0")
    assert not info()["cache_file"] and (root/first).exists()
    call("reuse","0")
    assert run([exe,"reuse","40"],cwd=root,capture_output=True).returncode!=0
    call("cold","40")
    assert info()["guid"]==guid and info()["cache_file"]!=first
