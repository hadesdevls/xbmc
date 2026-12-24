#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 LibreELEC Hades
"""The rows of the player information that explain themselves.

A row of the pages of key O that holds a term (FEL, L5, FRL, dialnorm...) can have the focus, and while it does,
the foot of the panel says in a sentence or two what the term means. This tool holds the one table of which row has
which term, and writes into the dialog of a skin what that takes: the id of the row and what is next to it in each
direction, the id of the column, and where "?" (5600) goes on each page. The dialog of Estuary and the one of any
other skin with the same rows come from the same table, and what other skins show (make-playerinfo.py) comes from
Estuary's.

  explain-rows.py <folder with DialogPlayerProcessInfo.xml>...          writes it
  explain-rows.py --check <folder with DialogPlayerProcessInfo.xml>...  says whether it is up to date

The way the focus goes: up from "?" to the first column with a row that can have it; up and down through the rows of a
column, whatever is hidden left out (CGUIWindow::OnMove() follows the same direction from a hidden one); up from the
first to the tab of the page, down from the last to "?"; left and right to the next column with one, to the row that
had the focus there or to the first (CGUIControlGroupList). A row, unlike a tab or a button, does nothing.
"""

import re
import sys
import xml.parsers.expat
from pathlib import Path

DIALOG = "DialogPlayerProcessInfo.xml"
ROWS = ("HadesPanelRow", "HadesPanelRowFlash", "HadesPanelRowWide", "HadesPanelRowText")
E = "$ADDON[skin.estuary %d]"
# the name of a row, as the dialog writes it -> its term (HadesTermVar, Variables.xml)
TERMS = {
    # the picture without its black bars, and what the RPU says of it (L5)
    E % 52760: "area", E % 51839: "area", E % 51840: "area", E % 51841: "area", E % 52005: "area",
    # the display on which the film was graded, and the brightest it has
    E % 51836: "mastering", E % 51833: "mastering",
    "MaxCLL / MaxFALL": "light", E % 52764: "light", E % 51663: "light",
    # base layer, FEL and MEL, and what the enhancement layer adds
    E % 51660: "layers", E % 51835: "layers", E % 61884: "layers", E % 61885: "layers",
    E % 52773: "eotf",
    E % 52775: "signalling", E % 51928: "signalling",
    E % 51661: "profile",
    E % 51662: "l1", "L1 PQ": "l1", E % 51675: "l1",
    E % 51837: "trims", E % 52805: "trims", E % 52090: "trims",
    E % 52768: "rpu", E % 51842: "rpu", E % 51843: "rpu", E % 51844: "rpu", E % 61891: "rpu", "RPU": "rpu",
    E % 61889: "mapped",
    # the sound: how it leaves, its objects, the level of its dialogue
    E % 51816: "sent", E % 52777: "sent", E % 51817: "sent",
    E % 52241: "objects",
    E % 52244: "dialogue", E % 52364: "dialogue",
    # the link with the TV
    E % 61896: "link", E % 61912: "link",
    E % 51832: "depth", E % 61900: "depth",
    "VRR": "vrr", E % 61911: "vrr",
    # the work of the graphics card
    E % 51741: "headroom", E % 51740: "headroom", E % 52769: "headroom",
    E % 51851: "stepdown",
    # what the picture is given besides being drawn as it is
    "$LOCALIZE[66528]": "bands", "$LOCALIZE[66529]": "edges", "$LOCALIZE[66524]": "sharpness",
    # what is saved ahead of the picture
    E % 51864: "ahead", "$LOCALIZE[66110]": "ahead",
}
HELP = 5600  # "?"
FIRST_ROW, LAST_ROW = 5601, 5699
FIRST_COLUMN = {"5556": 5711, "5557": 5721, "5555": 5731, "5558": 5741, "5559": 5751, "5554": 5761}
PAGE = re.compile(r"String\.IsEqual\(Window\(Home\)\.Property\(PlayerInfoDialogFocus\),(\d+)\)")
# what this tool writes, each on a line of its own
WRITTEN = re.compile(r'^[ \t]*(?:<param name="explained" value="true"/>.*|<onup>\d+</onup><onleft>\d+</onleft>'
                     r'<onright>\d+</onright>)\n', re.M)
WRITTEN_ID = re.compile(r'(<control type="grouplist") id="57[1-6]\d"')
HELP_UP = re.compile(r'^[ \t]*<onup condition="String\.IsEqual\(Window\(Home\)\.Property\(PlayerInfoDialogFocus\),\d+\)">'
                     r'57\d\d</onup>\n', re.M)


class Node:
    def __init__(self, tag, attributes, start, parent):
        self.tag, self.attributes, self.start, self.parent = tag, attributes, start, parent
        self.children, self.text, self.end = [], "", None

    def child(self, tag):
        return next((c.text.strip() for c in self.children if c.tag == tag), None)

    def walk(self):
        yield self
        for c in self.children:
            yield from c.walk()

    def page(self):
        node = self
        while node:
            for c in node.children:
                m = PAGE.fullmatch(c.text.strip()) if c.tag == "visible" else None
                if m:
                    return m.group(1)
            node = node.parent
        return None


def parse(data):
    """The elements of a file, each with the place of its first byte: the file is edited in place, so that its
    comments and its lines stay as they were written"""
    parser = xml.parsers.expat.ParserCreate()
    root, stack = [], []

    def start(tag, attributes):
        node = Node(tag, attributes, parser.CurrentByteIndex, stack[-1] if stack else None)
        (stack[-1].children if stack else root).append(node)
        stack.append(node)

    def end(_):
        stack.pop().end = parser.CurrentByteIndex

    def text(value):
        stack[-1].text += value

    parser.StartElementHandler, parser.EndElementHandler, parser.CharacterDataHandler = start, end, text
    parser.Parse(data, True)
    return root[0]


def param(row, name):
    for c in row.children:
        if c.tag == "param" and c.attributes.get("name") == name:
            return c.attributes.get("value", c.text)
    return None


def explained(text):
    """The dialog with its rows that explain themselves, from one with them or without them"""
    text = HELP_UP.sub("", WRITTEN_ID.sub(r"\1", WRITTEN.sub("", text)))
    data = text.encode("utf-8")
    dialog = parse(data)
    pages = {}
    for column in dialog.walk():
        if column.tag != "control" or column.attributes.get("type") != "grouplist" or \
                column.child("orientation") != "vertical" or column.page() is None:
            continue
        rows = [r for r in column.walk() if r.tag == "include" and r.attributes.get("content") in ROWS
                and param(r, "name") in TERMS]
        if rows:
            if column.attributes.get("id"):
                raise SystemExit("a column of the page %s already has an id" % column.page())
            pages.setdefault(column.page(), []).append((column, rows))
    unknown = set(pages) - set(FIRST_COLUMN)
    if unknown:
        raise SystemExit("rows with a term on a page that has no \"?\": %s" % " ".join(sorted(unknown)))
    edits = []  # (place, what goes there)

    def line_after(node, what):
        """A line of its own inside an element, after its first tag, as far in as its children"""
        place = data.index(b">", node.start) + 1
        if data[place:place + 1] != b"\n":
            raise SystemExit("<%s> at byte %d: nothing else may follow it on its line" % (node.tag, node.start))
        begin = data.rindex(b"\n", 0, node.start) + 1
        edits.append((place + 1, data[begin:node.start].decode() + "\t" + what + "\n"))

    number = FIRST_ROW
    ups = []
    for page in sorted(pages, key=lambda p: min(c.start for c, _ in pages[p])):
        columns = pages[page]
        ids = [FIRST_COLUMN[page] + i for i in range(len(columns))]
        # (two arrangements of the same page, shown one at a time, are two sets of columns: from "?" the ones that
        # are hidden lead on to the others, but left and right stay in their own)
        groups = [c.parent for c, _ in columns]
        ups.append('<onup condition="String.IsEqual(Window(Home).Property(PlayerInfoDialogFocus),%s)">%d</onup>' %
                   (page, ids[0]))
        for i, (column, rows) in enumerate(columns):
            before = ids[i - 1] if i and groups[i - 1] is groups[i] else 0
            after = ids[i + 1] if i + 1 < len(ids) and groups[i + 1] is groups[i] else 0
            tag = b'<control type="grouplist"'
            if data[column.start:column.start + len(tag)] != tag:
                raise SystemExit("the column at byte %d is not written as the others" % column.start)
            edits.append((column.start + len(tag), ' id="%d"' % ids[i]))
            line_after(column, "<onup>%s</onup><onleft>%d</onleft><onright>%d</onright>" %
                       (ids[i + 1] if i + 1 < len(ids) else page, before, after))
            for n, row in enumerate(rows):
                values = [("explained", "true"), ("id", number), ("term", TERMS[param(row, "name")]),
                          ("up", number - 1 if n else page), ("down", number + 1 if n + 1 < len(rows) else HELP),
                          ("before", before), ("after", after)]
                line_after(row, "".join('<param name="%s" value="%s"/>' % v for v in values))
                number += 1
    if number > LAST_ROW + 1:
        raise SystemExit("%d rows with a term, more than the ids for them" % (number - FIRST_ROW))
    helps = [c for c in dialog.walk() if c.tag == "control" and c.attributes.get("id") == str(HELP)]
    if len(helps) != 1:
        raise SystemExit('the dialog has %d "?" (%d), not one' % (len(helps), HELP))
    down = next(c for c in helps[0].children if c.tag == "ondown")
    begin = data.rindex(b"\n", 0, down.start) + 1
    edits.append((begin, "".join(data[begin:down.start].decode() + u + "\n" for u in ups)))
    for place, what in sorted(edits, key=lambda e: -e[0]):
        data = data[:place] + what.encode("utf-8") + data[place:]
    parse(data)
    return data.decode("utf-8"), number - FIRST_ROW


def main(arguments):
    check = "--check" in arguments
    folders = [a for a in arguments if a != "--check"]
    if not folders:
        raise SystemExit(__doc__)
    stale = 0
    for folder in folders:
        path = Path(folder) / DIALOG
        now = path.read_bytes().decode("utf-8")
        then, rows = explained(now)
        if check:
            print("%s: %d rows with a term, %s" % (path, rows, "up to date" if now == then else
                                                   "NOT AS THIS TOOL WRITES THEM: run it on that folder"))
            stale += now != then
        else:
            path.write_bytes(then.encode("utf-8"))
            print("%s: %d rows with a term" % (path, rows))
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
