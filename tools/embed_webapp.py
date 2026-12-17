# Script PlatformIO (pre) : compresse webapp/index.html en src/webapp_gz.h
# pour que la web app soit servie par le PixBleep et mise à jour avec le firmware.
import gzip, os
try:
    Import("env")  # noqa: F821  (fourni par PlatformIO)
    root = env["PROJECT_DIR"]  # noqa: F821
except NameError:
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

src = os.path.join(root, "webapp", "index.html")
dst = os.path.join(root, "src", "webapp_gz.h")
with open(src, "rb") as f:
    data = gzip.compress(f.read(), 9, mtime=0)
lines = []
for i in range(0, len(data), 20):
    lines.append("  " + ",".join("0x%02x" % b for b in data[i:i + 20]) + ",")
out = ("// Généré automatiquement par tools/embed_webapp.py — ne pas modifier.\n"
       "#pragma once\n#include <Arduino.h>\n"
       "static const size_t WEBAPP_GZ_LEN = %d;\n"
       "static const uint8_t WEBAPP_GZ[] PROGMEM = {\n%s\n};\n") % (len(data), "\n".join(lines))
# icône de l'écran d'accueil (180 px) servie par le PixBleep
with open(os.path.join(root, "webapp", "icons", "icon-180.png"), "rb") as f:
    icon = f.read()
ilines = []
for i in range(0, len(icon), 20):
    ilines.append("  " + ",".join("0x%02x" % b for b in icon[i:i + 20]) + ",")
out += ("static const size_t ICON_PNG_LEN = %d;\n"
        "static const uint8_t ICON_PNG[] PROGMEM = {\n%s\n};\n") % (len(icon), "\n".join(ilines))
old = open(dst).read() if os.path.exists(dst) else ""
if old != out:
    with open(dst, "w") as f:
        f.write(out)
print("web app embarquée : %d octets compressés" % len(data))
