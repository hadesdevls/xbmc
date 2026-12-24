#!/usr/bin/env python3
#
#  Copyright (C) 2026 Hades
#  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
#
#  SPDX-License-Identifier: GPL-2.0-or-later
#  See LICENSES/README.md for more information.
#
# Makes the player information of Hades (the pages that Estuary shows in its DialogPlayerProcessInfo.xml: overview,
# video, Dolby Vision, audio, system and playback, with the tabs that choose them) available to every skin, from Estuary's own files, so that there is one source:
#
#   system/hades/HadesIncludes.xml          the variables and maps that those pages use, and their row includes,
#                                           loaded after the includes of every skin (CSkinInfo::LoadIncludes(): a
#                                           skin's own definitions of the same names come first);
#   system/hades/DialogHadesPlayerInfo.xml  the pages as a dialog of their own (CGUIDialogHadesPlayerInfo),
#                                           for a skin that has none: includes expanded, Estuary's control defaults
#                                           written into each control, Estuary's strings as $ADDON[skin.estuary n],
#                                           its colours as values and its textures from system/hades; its labels
#                                           scroll where their text does not fit, as nobody has measured them in
#                                           every language (for_any_font());
#   system/hades/*.png                      those textures, copied from Estuary's media;
#   system/hades/README.txt                 where those textures come from, and the licences of what is here.
#
# The rounded shapes of the pages are not made here: they are in system/hades/shapes, and Estuary's own pages take
# them from there too (special://xbmc/system/hades/shapes/...).
# The XML files are made of Estuary's and go under the licence of Estuary's code (GPL version 2.0); the textures
# are Estuary's artwork, under its licence (CC BY-SA 4.0): see addons/skin.estuary/LICENSE.txt.
#
# Run from the root of the tree after a change to those pages: tools/hades-playerinfo/make-playerinfo.py
# With --check it only says whether the files are those it would write (exit 1 if not).
import copy
import os
import re
import shutil
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SKIN = os.path.join(ROOT, "addons", "skin.estuary")
OUT = os.path.join(ROOT, "system", "hades")
MEDIA_URL = "special://xbmc/system/hades/"
PAGE_PROPERTY = ("PlayerInfoDialogFocus", "HadesPlayerInfoPage")
# Estuary's own names that the pages use and that another skin may also have, for something else
RENAMES = {
    "VideoCodecVar": "HadesVideoCodecVar",
    "AudioCodecVar": "HadesAudioCodecVar",
    "SubtitleCodecVar": "HadesSubtitleCodecVar",
    "VideoHWDecoder": "HadesVideoHWDecoderVar",
    "VideoResolutionTypeVar": "HadesVideoResolutionTypeVar",
    "DefaultResolutionMap": "HadesResolutionMap",
    "DefaultCodecMap": "HadesCodecMap",
    "DefaultAltAudioMap": "HadesAltAudioMap",
    "DefaultHdrMap": "HadesHdrMap",
}
COLOUR_TAGS = {"textcolor", "shadowcolor", "focusedcolor", "disabledcolor", "selectedcolor", "invalidcolor",
               "colordiffuse"}
TEXTURE_TAGS = {"texture", "texturefocus", "texturenofocus", "alttexturefocus", "alttexturenofocus", "texturebg",
                "lefttexture", "midtexture", "righttexture", "overlaytexture"}
NUMERIC_TAGS = {"left", "right", "top", "bottom", "width", "height", "centerleft", "centerright", "centertop",
                "centerbottom", "itemgap", "textoffsetx", "textoffsety", "depth"}


def fail(message):
    sys.exit("make-playerinfo: " + message)


def parse(path):
    return ET.parse(path).getroot()


def estuary_strings():
    ids = set()
    with open(os.path.join(SKIN, "language", "resource.language.en_gb", "strings.po"), encoding="utf-8") as f:
        for line in f:
            m = re.match(r'msgctxt "#(\d+)"', line)
            if m:
                ids.add(int(m.group(1)))
    return ids


def estuary_colours():
    colours = {}
    for c in parse(os.path.join(SKIN, "colors", "defaults.xml")).iter("color"):
        colours[c.get("name")] = c.text.strip()
    return colours


def constants():
    values = {}
    for c in parse(os.path.join(SKIN, "xml", "Constants_1080.xml")).iter("constant"):
        values[c.get("name")] = (c.text or "").strip()
    return values


STRINGS = estuary_strings()
COLOURS = estuary_colours()
CONSTANTS = constants()
TEXTURES = {}  # the skin's path of each texture used -> the file name in system/hades


def colour(value):
    v = value.strip()
    if re.fullmatch(r"[0-9A-Fa-f]{8}", v) or v.startswith("$") or v == "":
        return v
    if v not in COLOURS:
        fail("colour %r is not one of Estuary's" % v)
    return COLOURS[v]


def texture(value):
    v = value.strip()
    if v.startswith(MEDIA_URL) and not os.path.isfile(os.path.join(OUT, *v[len(MEDIA_URL):].split("/"))):
        fail("%r is not in system/hades" % v)
    if not v or v.startswith("$") or v.startswith("special://") or "$INFO" in v or "$VAR" in v:
        return v
    src = os.path.join(SKIN, "media", v)
    if not os.path.isfile(src):
        fail("texture %r is not in Estuary's media" % v)
    name = v.replace("/", "-")
    TEXTURES[v] = name
    return MEDIA_URL + name


def text(value):
    if value is None:
        return None
    v = value

    def localize(m):
        n = int(m.group(1))
        return "$ADDON[skin.estuary %d]" % n if n in STRINGS else m.group(0)

    v = re.sub(r"\$LOCALIZE\[(\d+)\]", localize, v)
    v = re.sub(r"\[COLOR ([A-Za-z_]+)\]", lambda m: "[COLOR %s]" % colour(m.group(1)), v)
    v = v.replace(PAGE_PROPERTY[0], PAGE_PROPERTY[1])
    for old, new in RENAMES.items():
        v = re.sub(r"(\$(?:ESC)?(?:VAR|MAP)\[\s*)%s\b" % re.escape(old), lambda m: m.group(1) + new, v)
    return v


def rewrite(e):
    """Strings, colours, textures and names of an element and everything in it."""
    for x in e.iter():
        x.text = text(x.text)
        x.tail = text(x.tail)
        for k in list(x.attrib):
            x.set(k, text(x.get(k)))
        if x.tag in COLOUR_TAGS and x.text:
            x.text = colour(x.text)
        if "colordiffuse" in x.attrib:
            x.set("colordiffuse", colour(x.get("colordiffuse")))
        if x.tag in TEXTURE_TAGS and x.text:
            x.text = texture(x.text)
        if x.tag in NUMERIC_TAGS and x.text:
            t = x.text.strip()
            if t in CONSTANTS:
                x.text = CONSTANTS[t]
            elif not re.fullmatch(r"-?[0-9.]+%?|auto|-?[0-9.]+r?|\$PARAM\[\w+\]", t):
                fail("<%s>%s</%s> is not a number" % (x.tag, t, x.tag))


# ---- Estuary's definitions
VARIABLES = {v.get("name"): v for v in parse(os.path.join(SKIN, "xml", "Variables.xml")).iter("variable")}
MAPS = {m.get("name"): m for m in parse(os.path.join(SKIN, "xml", "Includes_Maps.xml")).iter("map")}
INCLUDES = {i.get("name"): i for i in parse(os.path.join(SKIN, "xml", "Includes_HadesPlayerInfo.xml")).iter("include")
            if i.get("name")}
DEFAULTS = {d.get("type"): d for d in parse(os.path.join(SKIN, "xml", "Defaults.xml")).iter("default")}


def params_of(include_call):
    out = {}
    for p in include_call.findall("param"):
        out[p.get("name")] = p.get("value") if p.get("value") is not None else (p.text or "")
    return out


def expand(definition_name, given):
    inc = INCLUDES.get(definition_name)
    if inc is None:
        fail("include %r is not one of Hades' (Includes_HadesPlayerInfo.xml)" % definition_name)
    params = {p.get("name"): (p.text or "") for p in inc.findall("param")}
    params.update(given)
    body = copy.deepcopy(inc.find("definition"))

    def sub(s):
        if s is None:
            return None
        return re.sub(r"\$PARAM\[(\w+)\]", lambda m: params.get(m.group(1), ""), s)

    for x in body.iter():
        x.text = sub(x.text)
        x.tail = sub(x.tail)
        for k in list(x.attrib):
            x.set(k, sub(x.get(k)))
    return list(body)


def expand_includes(e):
    out = []
    for c in list(e):
        if c.tag == "include":
            # (a part that the caller of a row takes or leaves by a parameter: CGUIIncludes leaves out an include whose
            # condition is false. Any other condition is for Kodi to evaluate, and no page has one)
            taken = (c.get("condition") or "true").strip()
            if taken not in ("true", "false"):
                fail("the condition %r of an include is not one that can be known here" % taken)
            if taken == "false":
                continue
            name = c.get("content") or (c.text or "").strip()
            for x in expand(name, params_of(c)):
                expand_includes(x)
                out.append(x)
        else:
            expand_includes(c)
            out.append(c)
    tail = e[-1].tail if len(e) else None
    for c in list(e):
        e.remove(c)
    for c in out:
        e.append(c)
    if len(e):
        e[-1].tail = tail


def for_any_font(e):
    """The letter of these pages is that of Hades in every skin (HADES_FONTS of GUIFontManager.cpp), but a skin can have
    fonts of these names, and a language whose letters Jost does not have is written in another one: nobody here knows how
    wide that is. So that no text of the dialog is cut where it cannot be read, every label scrolls when its text
    is wider than it (Kodi moves a label only while its text does not fit, CGUILabel::Process(): with a letter as
    narrow as Jost nothing moves and nothing is drawn again for it), and a label that wraps on two lines takes
    one line that scrolls (a wider letter may need a third line, which would be cut). A button scrolls its text only while it has the focus (CGUIButtonControl::ProcessText()): one whose
    text does not change colour with the focus says it with a label over it that scrolls, and keeps none of its own.
    What Estuary says is kept as the attribute estuary="..." of <scroll>, <wrapmultiline> and a button's <label>,
    which Kodi does not read, for the tools that measure the pages as Estuary shows them."""
    parent = {c: p for p in e.iter() for c in p}
    for b in [c for c in e.iter("control") if c.get("type") == "button"]:
        label = b.find("label")
        if label is None or not (label.text or "").strip():
            continue
        if (b.findtext("textcolor") or "") != (b.findtext("focusedcolor") or ""):
            continue  # (a tab: its text changes colour with the focus; they are short)
        if any(b.find(tag) is None for tag in ("left", "top", "width", "height")):
            fail("a button of the pages has no position of its own: its text cannot be put over it")
        offset = float(b.findtext("textoffsetx") or 0)
        over = ET.Element("control", {"type": "label"})
        for tag, value in (("left", "%g" % (float(b.findtext("left")) + offset)), ("top", b.findtext("top")),
                           ("width", "%g" % (float(b.findtext("width")) - 2 * offset)), ("height", b.findtext("height")),
                           ("font", b.findtext("font") or "font13"), ("align", b.findtext("align") or "left"),
                           ("aligny", b.findtext("aligny") or "center"), ("textcolor", b.findtext("textcolor")),
                           ("label", label.text), ("scroll", "true"), ("scrollspeed", "40")):
            ET.SubElement(over, tag).text = value
        for v in b.findall("visible"):
            over.append(copy.deepcopy(v))
        label.set("estuary", label.text)
        label.text = ""
        siblings = list(parent[b])
        parent[b].insert(siblings.index(b) + 1, over)
    for c in e.iter("control"):
        if c.get("type") != "label":
            continue
        scroll = c.find("scroll")
        if scroll is None:
            scroll = ET.SubElement(c, "scroll")
            scroll.text = "false"
        if (scroll.text or "").strip() != "true":
            scroll.set("estuary", (scroll.text or "").strip())
            scroll.text = "true"
        wrap = c.find("wrapmultiline")
        if wrap is not None and (wrap.text or "").strip() == "true":
            wrap.set("estuary", "true")
            wrap.text = "false"


def apply_defaults(e):
    """Estuary's <default> of each control's type, for what the control does not say (as CGUIIncludes does)."""
    for c in e.iter("control"):
        d = DEFAULTS.get(c.get("type"))
        if d is None:
            continue
        for tag in d:
            if c.find(tag.tag) is None:
                c.append(copy.deepcopy(tag))


# ---- the dialog
dialog_src = parse(os.path.join(SKIN, "xml", "DialogPlayerProcessInfo.xml"))
controls = dialog_src.find("controls")
groups = controls.findall("control")
if len(groups) != 1 or groups[0].get("type") != "group":
    fail("DialogPlayerProcessInfo.xml is not one panel (a group) any more")
panel = copy.deepcopy(groups[0])
# of the pages of Estuary's panel, the page of live TV (5551) is Kodi's own (PVR): it and its tab stay out,
# for a skin whose player has none; every other page, and the tabs, are the same as in Estuary
tabs = [c for c in panel if c.get("id") == "5550"]
if len(tabs) != 1:
    fail("the tabs of DialogPlayerProcessInfo.xml are not where they were")
for page in list(panel):
    if page.tag == "control" and page.get("type") == "group" and \
            "PlayerInfoDialogFocus),5551)" in (page.findtext("visible") or ""):
        panel.remove(page)
for b in list(tabs[0]):
    if b.tag == "control" and b.get("id") == "5551":
        tabs[0].remove(b)
# (and the ground of that tab, in the capsule behind them)
for capsule in [c for c in panel if c.get("type") == "grouplist" and c.get("id") is None]:
    for ground in list(capsule):
        if ground.get("content") == "HadesPanelTabGround" and \
                any(p.get("name") == "visible" and p.get("value") == "VideoPlayer.Content(livetv)" for p in ground):
            capsule.remove(ground)
if [b.get("id") for b in tabs[0] if b.tag == "control"] != ["5556", "5557", "5555", "5558", "5559", "5554"]:
    fail("the tabs of the pages are not the six of Estuary's panel")

window = ET.Element("window")
ET.SubElement(window, "depth").text = CONSTANTS.get("DepthOSD", "0.40")
dc = ET.SubElement(window, "defaultcontrol", {"always": "true"})
dc.text = "5556"
for a in dialog_src.findall("animation"):
    window.append(copy.deepcopy(a))
ET.SubElement(window, "onload").text = "SetProperty(%s,5556,Home)" % PAGE_PROPERTY[1]
# (opened on a page: ActivateWindow(hadesplayerinfo,playback) and, where the video has it, dolbyvision; its key does so
# in a skin of its own as in Estuary, whose panel has the same)
ET.SubElement(window, "onload", {"condition": "Control.IsVisible(5555) + String.IsEqual(Window(Home).Property("
                                              "hades.info.open),dolbyvision)"}).text = "SetFocus(5555)"
ET.SubElement(window, "onload", {"condition": "String.IsEqual(Window(Home).Property(hades.info.open),playback)"}).text = \
    "SetFocus(5554)"
for name in (PAGE_PROPERTY[1], "HadesPanelTerm", "hades.info.open"):
    ET.SubElement(window, "onunload").text = "ClearProperty(%s,Home)" % name
out_controls = ET.SubElement(window, "controls")
out_controls.append(panel)
expand_includes(out_controls)
apply_defaults(out_controls)
for_any_font(out_controls)
rewrite(window)

# ---- what the dialog uses: variables and maps, transitively
text_of = lambda e: " ".join(filter(None, [x.text for x in e.iter()] + [v for x in e.iter() for v in x.attrib.values()]))
REVERSE = {v: k for k, v in RENAMES.items()}


def names(pattern, s):
    return set(m.strip() for m in re.findall(pattern, s))


used_vars, used_maps = set(), set()
pending = names(r"\$(?:ESC)?VAR\[\s*([A-Za-z0-9_]+)", text_of(window))
while pending:
    n = pending.pop()
    if n in used_vars:
        continue
    src = REVERSE.get(n, n)
    if src not in VARIABLES:
        fail("variable %r is not one of Estuary's" % src)
    used_vars.add(n)
    body = text(ET.tostring(VARIABLES[src], encoding="unicode"))
    pending |= names(r"\$(?:ESC)?VAR\[\s*([A-Za-z0-9_]+)", body)
    used_maps |= names(r"\$(?:ESC)?MAP\[\s*([A-Za-z0-9_]+)", body)
used_maps |= names(r"\$(?:ESC)?MAP\[\s*([A-Za-z0-9_]+)", text_of(window))
maps_out = []
pending = set(used_maps)
done = set()
while pending:
    n = pending.pop()
    if n in done:
        continue
    done.add(n)
    src = REVERSE.get(n, n)
    if src not in MAPS:
        fail("map %r is not one of Estuary's" % src)
    m = copy.deepcopy(MAPS[src])
    m.set("name", n)
    ref = m.get("ref")
    if ref:
        r = RENAMES.get(ref)
        if r is None:
            fail("map %r refers to %r, which has no name of Hades" % (src, ref))
        m.set("ref", r)
        pending.add(r)
    maps_out.append(m)

includes = ET.Element("includes")
for n in sorted(used_vars):
    v = copy.deepcopy(VARIABLES[REVERSE.get(n, n)])
    v.set("name", n)
    includes.append(v)
for m in sorted(maps_out, key=lambda m: m.get("name")):
    includes.append(m)
for n in sorted(INCLUDES):
    includes.append(copy.deepcopy(INCLUDES[n]))
rewrite(includes)

HEADER = ("\n  Generated by tools/hades-playerinfo/make-playerinfo.py from the files of Estuary (skin.estuary: Estuary by\n"
          "  phil65, Team Kodi): DialogPlayerProcessInfo.xml, Variables.xml, Includes_Maps.xml, Includes_HadesPlayerInfo.xml\n"
          "  and Defaults.xml. Do not edit; change those and run it again. Estuary's code is under the GNU General Public\n"
          "  License, version 2.0 (addons/skin.estuary/LICENSE.txt), and so is this file, which is made of it; what the\n"
          "  script adds is Copyright (C) 2026 Hades. SPDX-License-Identifier: GPL-2.0-only\n  %s\n")


def serialize(root, what):
    ET.indent(root, space="\t")
    body = ET.tostring(root, encoding="unicode")
    return '<?xml version="1.0" encoding="UTF-8"?>\n<!--' + (HEADER % what) + "-->\n" + body + "\n"


outputs = {
    "HadesIncludes.xml": serialize(includes, "What every skin is given (CSkinInfo::LoadIncludes(), after the skin's own "
                                             "includes): the variables, maps and row includes of the player "
                                             "information of Hades."),
    "DialogHadesPlayerInfo.xml": serialize(window, "The player information of Hades as a dialog of its own "
                                                   "(CGUIDialogHadesPlayerInfo), for a skin that does not have one."),
}
for skin_path, name in TEXTURES.items():
    with open(os.path.join(SKIN, "media", skin_path), "rb") as f:
        outputs[name] = f.read()
width = max(len(n) for n in TEXTURES.values()) if TEXTURES else 0
outputs["README.txt"] = (
    "What is in this folder (system/hades of LibreELEC Hades): the player information of Hades for every skin,\n"
    "made by tools/hades-playerinfo/make-playerinfo.py from the files of Estuary, Kodi's skin. Do not edit it: change\n"
    "Estuary's files and run the script again.\n"
    "\n"
    "The images are Estuary's artwork, copied unchanged:\n"
    "\n"
    + "".join("  %s  addons/skin.estuary/media/%s\n" % (n.ljust(width), s) for s, n in sorted(TEXTURES.items(), key=lambda x: x[1]))
    + "\n"
    "Estuary by phil65 (Team Kodi). Estuary Artwork is licensed under the Creative Commons Attribution-ShareAlike 4.0\n"
    "licence (https://creativecommons.org/licenses/by-sa/4.0/), and so are these copies.\n"
    "\n"
    "HadesIncludes.xml and DialogHadesPlayerInfo.xml are made of Estuary's code, which is licensed under the GNU General\n"
    "Public License, version 2.0, and they are under that licence; what the script adds to them is Copyright (C) 2026\n"
    "Hades. Estuary's licence: addons/skin.estuary/LICENSE.txt of Kodi's source.\n"
    "\n"
    "The folder upscalers is not made by the script: the mpv shaders of the upscalers of the Dolby Vision bridge,\n"
    "unmodified, with where they come from and their licences (upscalers/SOURCES.md).\n"
    "\n"
    "The folder scopes is not made by the script either: the window of the video analyser of Hades\n"
    "(CGUIDialogHadesScopes) for every skin, written for Hades: Copyright (C) 2026 Hades, GPL-2.0-or-later.\n"
    "\n"
    "Nor the folder shapes: the rounded plates, cards, bars and marks of these pages, which Estuary's own pages and the\n"
    "Hades skin show too. They are drawn by packages/mediacenter/kodi-theme-Hades/shapes.py and icons.py of LibreELEC\n"
    "Hades: Copyright (C) 2026 Hades, under the Creative Commons Attribution-ShareAlike 4.0 licence.\n"
    "\n"
    "Neither is the folder overlays: the windows that go over the video in every skin (CGUIDialogHadesOverlay,\n"
    "CGUIDialogHadesMiniInfo) and the guide that calibrates the display with a colour meter (CGUIDialogHadesMeter), written\n"
    "for Hades under the same licence.\n")

check = "--check" in sys.argv
stale = []
for name, data in outputs.items():
    path = os.path.join(OUT, name)
    mode = "rb" if isinstance(data, bytes) else "r"
    old = None
    if os.path.exists(path):
        with open(path, mode, **({} if mode == "rb" else {"encoding": "utf-8"})) as f:
            old = f.read()
    if old != data:
        stale.append(name)
        if not check:
            os.makedirs(OUT, exist_ok=True)
            with open(path, "wb" if mode == "rb" else "w", **({} if mode == "rb" else {"encoding": "utf-8"})) as f:
                f.write(data)
# (folders of system/hades that another part of Hades puts there, which the script leaves alone: the mpv shaders of
# the upscalers, tools/dvbridge/dvbridge_upscale.c; the window of the video analyser, CGUIDialogHadesScopes; the ones
# that go over the video, CGUIDialogHadesOverlay and CGUIDialogHadesMiniInfo; the shapes of the pages)
OTHERS = {"upscalers", "scopes", "overlays", "shapes"}
extra = sorted(set(os.listdir(OUT)) - set(outputs) - OTHERS) if os.path.isdir(OUT) else []
print("make-playerinfo: %d variables, %d maps, %d includes, %d textures; %s" % (
    len(used_vars), len(maps_out), len(INCLUDES), len(TEXTURES),
    ("stale: " + ", ".join(stale)) if stale else "up to date"))
if extra:
    print("make-playerinfo: not written by it: " + ", ".join(extra))
sys.exit(1 if check and (stale or extra) else 0)
