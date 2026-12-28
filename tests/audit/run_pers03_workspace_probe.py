"""Link the Linux test-only rename wrapper with the exact breezecad objects."""
from pathlib import Path
import subprocess,shlex,sys
build=Path(sys.argv[1]).resolve()
source=Path(__file__).with_name("pers03_workspace_probe.cpp").resolve()
cmds=subprocess.check_output(["ninja","-C",str(build),"-t","commands","breezecad"],text=True).splitlines()
compile=next(c for c in cmds if "src/app/CMakeFiles/breezecad.dir/main.cpp.o" in c and " -c " in c)
args=shlex.split(compile)
args[args.index("-o")+1]=str(build/"pers03_workspace_probe.o")
args[-1]=str(source)
for opt in ["-MF","-MT"]:
 idx=args.index(opt);args[idx+1]=str(build/"pers03_workspace_probe.d")
subprocess.run(args,cwd=build,check=True)
link=next(c for c in reversed(cmds) if "src/app/CMakeFiles/breezecad.dir/main.cpp.o" in c and " -c " not in c)
link=link.replace("src/app/CMakeFiles/breezecad.dir/main.cpp.o",str(build/"pers03_workspace_probe.o"))
link=link.replace(" -o bin/breezecad ", " -Wl,--wrap=rename -o bin/pers03_workspace_probe ")
assert "bin/pers03_workspace_probe" in link
subprocess.run(link,cwd=build,shell=True,check=True)
