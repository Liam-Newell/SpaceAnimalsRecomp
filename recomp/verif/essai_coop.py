"""Essai du co-op local (runtime/os/input.cpp et svc_hid.cpp), sans le jeu ni manette.

  python essai_coop.py <dossier de travail>

Compile verif/essai_coop.cpp (qui inclut input.cpp et svc_hid.cpp tels quels, avec de fausses manettes SDL et des
bouchons du noyau) avec le compilateur du runtime (build.find_cxx, drapeaux de build.BASE_FLAGS), puis le lance. Il
imprime un « ok » par scénario et « tout passe » si tout est bon : manettes qui rejoignent à leur premier appui, appui
retenu des joueurs 2 à 4, même manette vue deux fois (Steam Input), vibrations par joueur, DisconnectNpad, manette
débranchée, local_players = 1, Npad No2 dans la mémoire partagée de hid, applet « manettes » (ShowControllerSupport).
"""
import os
import shutil
import subprocess
import sys

sys.stdout.reconfigure(encoding="utf-8", errors="replace")
ICI = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.dirname(ICI)
sys.path.insert(0, RECOMP)
import build  # noqa: E402
import plateforme  # noqa: E402

travail = os.path.abspath(sys.argv[1])
shutil.rmtree(travail, ignore_errors=True)
os.makedirs(travail)
exe = os.path.join(travail, "essai_coop" + (".exe" if os.name == "nt" else ""))
cxx = build.find_cxx()
cmd = [cxx] + build.BASE_FLAGS + ["-O1", "-Wall", "-Wno-unused-function",
                                  "-I" + os.path.join(build.RUNTIME, "third_party")]
if os.name == "nt":
    cmd += ["-D_WIN32_WINNT=0x0A00", "-DWINVER=0x0A00"]
else:
    inc, _ = plateforme.sdl3()   # en-têtes de SDL3 (input.cpp les inclut sous Linux) ; sinon ceux du système
    if inc:
        cmd.append("-I" + inc)
cmd += [os.path.join(ICI, "essai_coop.cpp"), "-o", exe]
cmd += ["-luser32"] if os.name == "nt" else ["-lpthread", "-ldl"]
r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
if r.returncode or not os.path.exists(exe):
    print(r.stdout + r.stderr)
    print("compilation de essai_coop.cpp impossible")
    sys.exit(1)
avertissements = (r.stdout + r.stderr).count("warning:")
r = subprocess.run([exe], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
print(r.stdout + r.stderr, end="")
print(f"({os.path.basename(cxx)}, {avertissements} avertissement(s) à la compilation)")
sys.exit(r.returncode)
