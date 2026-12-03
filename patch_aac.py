# patch_aac.py: builds the AAC decoder without SBR (the HE-AAC "aac+" layer).
#
# SBR needs about 50 KB of RAM in one piece, which the Cardputer can't spare
# next to Wi-Fi and https. Without it, aac+ stations still play: the decoder
# plays their core AAC layer, which only lacks the highest treble (the
# built-in speaker can't reproduce that anyway). ESP8266Audio has no switch
# for this, so the two lines are patched in the downloaded library.
Import("env")
import os

libdir = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"), "ESP8266Audio", "src")
patches = [
    (os.path.join(libdir, "libhelix-aac", "aaccommon.h"),
     "#ifndef ESP8266\n#define AAC_ENABLE_SBR 1",
     "#if !defined(ESP8266) && !defined(ARCHY_NO_SBR)\n#define AAC_ENABLE_SBR 1"),
    (os.path.join(libdir, "AudioGeneratorAAC.h"),
     "#ifdef ESP8266\n    const int outSampleLen = 1024 * 2;",
     "#if defined(ESP8266) || defined(ARCHY_NO_SBR)\n    const int outSampleLen = 1024 * 2;"),
]
for path, old, new in patches:
    if not os.path.isfile(path):
        print("patch_aac: missing", path)
        env.Exit(1)
    text = open(path).read()
    if new in text:
        continue
    if old not in text:
        print("patch_aac: can't patch", path, "(library changed?)")
        env.Exit(1)
    open(path, "w").write(text.replace(old, new))
    print("patch_aac: patched", os.path.basename(path))
