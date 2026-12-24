"""Check the slow-open fixture in the application independently of bz_openbench."""
from math import isclose
from pathlib import Path
from tempfile import TemporaryDirectory

from bench import ROOT, check


def inspect(b, path):
    b.run("app.open", path=str(path))
    b.settle(timeout=120)
    tree = b.run("part.tree")
    props = b.run("part.properties")
    states = {f["id"]: f["state"] for f in tree["features"] if not f["suppressed"]}
    problems = [(f["id"], f["name"], f["state"], f.get("message")) for f in tree["features"]
                if not f["suppressed"] and f["state"] != "ok"]
    print(f"{path.name}: {props}, features={len(tree['features'])}, coil={states.get(416)}, "
          f"chamfer={states.get(231)}, problems={problems}", flush=True)
    return props, states


def run(new):
    cube = ROOT / "tests" / "data" / "regression" / "Кубик монолит - угол 3.bzc"
    baseline = cube.read_bytes()
    with TemporaryDirectory(prefix="cube-open-") as work:
        copy = Path(work) / "copy.bzc"
        b = new()
        first, states = inspect(b, cube)
        b.run("doc.save", path=str(copy))
        b.run("doc.close")
        second, reopened = inspect(new(), copy)
        check(cube.read_bytes() == baseline, "the source fixture was overwritten")
        check(first["bodies"] == second["bodies"] == 1, "expected a single solid body")
        for key in ("volume_mm3", "area_mm2"):
            check(first[key] > 0 and isclose(first[key], second[key], rel_tol=1e-7), f"{key} changed")
        for key in ("min", "max"):
            for a, value in zip(first["bounds_mm"][key], second["bounds_mm"][key]):
                check(isclose(a, value, abs_tol=1e-5), f"{key} bounds changed")
        check(states == reopened, "feature status changed on reopen")
        check(states.get(416) == "ok", "the optical channel was not cut")
        check(states.get(231) == "ok", "the 45 degree chamfer did not rebuild")
        check("error" not in states.values(), "one or more active features failed")
