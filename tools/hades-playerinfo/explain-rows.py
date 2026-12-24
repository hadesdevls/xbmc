#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 LibreELEC Hades
"""The rows of the player information that explain themselves.

Every card and every row of the pages of key O can have the focus, and while it does, the foot of the panel says in a
sentence or two what it is. This tool holds the one table of which has which words (a term: FEL, L5, FRL, dialnorm, or
what several rows are about), stops at one that has none, so that a new row cannot be left out, and writes into the
dialog of a skin what that takes: the id of the row and what is next to it in each
direction, the id of the column, and where "?" (5600) goes on each page. The dialog of Estuary and the one of any
other skin with the same rows come from the same table, and what other skins show (make-playerinfo.py) comes from
Estuary's.

  explain-rows.py <folder with DialogPlayerProcessInfo.xml>...          writes it
  explain-rows.py --check <folder with DialogPlayerProcessInfo.xml>...  says whether it is up to date

The way the focus goes: up from "?" to the card of the first column, or to the first row that can have it; up and down through the rows of a
column, whatever is hidden left out (CGUIWindow::OnMove() follows the same direction from a hidden one); up from the
first to the tab of the page, or to the column over this one; down from the last to "?", or to the column under this one;
left and right to the column that is there, to the row that had the focus in it or to the first (CGUIControlGroupList).
A row, unlike a tab or a button, does nothing.
"""

import re
import sys
import xml.parsers.expat
from pathlib import Path

DIALOG = "DialogPlayerProcessInfo.xml"
ROWS = ("HadesPanelCard", "HadesPanelCardFlash", "HadesPanelCardGround", "HadesPanelRow", "HadesPanelRowFlash", "HadesPanelRowWide",
        "HadesPanelRowText", "HadesPanelEvent", "HadesPanelTerm")
E = "$ADDON[skin.estuary %d]"
L = "$LOCALIZE[%d]"


def terms(**groups):
    return {name: term for term, names in groups.items() for name in names}


# the name of a row or a card, as the dialog writes it -> its term (HadesTermVar, Variables.xml)
TERMS = terms(
    # ---- the picture
    # what the file holds: its card, its size and its shape
    film=(E % 52741, E % 51808, L % 31602),
    bitrate=(E % 51812, L % 31603, L % 31606, E % 51676),
    colour=(E % 52761, E % 52762, E % 51809, E % 51860, E % 52806),
    # the picture without its black bars, and what the RPU says of it (L5)
    area=(E % 52760, E % 51839, E % 51840, E % 51841, E % 52005),
    # the display on which the film was graded, and the brightest it has
    mastering=(E % 51836, E % 51833),
    light=("MaxCLL / MaxFALL", E % 52764, E % 51663),
    dynamic=("HDR10+", E % 52060, E % 52061, E % 52062),
    # what Hades does with it: who decodes it, how it is drawn
    hades=(E % 52743, E % 52765, E % 51810, E % 51811, E % 61890),
    # what the picture is given besides being drawn as it is
    bands=(L % 66528,), edges=(L % 66529,), sharpness=(L % 66524,),
    # what the settings of the user change
    yours=(E % 54280, E % 54813, L % 66843, L % 66530, L % 67407, E % 60436, E % 52192, E % 54780),
    mapped=(E % 61889, E % 64551),
    # what goes out
    output=(E % 52745, E % 51801, E % 51681, E % 54350, E % 54544, E % 51827, E % 51829, E % 51665, L % 31607),
    eotf=(E % 52773,),
    signalling=(E % 52775, E % 51928, E % 52000),
    offers=(E % 51667, E % 52776, E % 61909, E % 61910, "Dolby Vision", E % 54524, E % 54523, E % 65757),
    # ---- Dolby Vision
    profile=(E % 51651,),
    # base layer, FEL and MEL, and what the enhancement layer adds
    layers=(E % 51660, E % 51835, E % 61884, E % 61885),
    l1=(L % 67401, E % 55722, E % 51662, "L1 PQ", E % 51675, L % 67237),
    trims=(E % 51837, E % 52805, E % 52090),
    rpu=(E % 52801, E % 52803, E % 52804, E % 52807, E % 52808, E % 52809, E % 52810, E % 51842, E % 51843, E % 51844,
         E % 61891, "RPU"),
    # ---- the sound: what the film brings, how it leaves, its objects, the level of its dialogue
    tracks=(E % 52771, E % 51818, E % 51819, L % 31613, L % 66664),
    sent=(E % 52777, E % 51816),
    objects=(E % 52241,),
    dialogue=(E % 52244, E % 52364),
    speakers=(E % 52812, E % 54935, E % 54946),
    sync=(E % 65753,),
    # ---- a 3D video: what each eye has of it
    eyes=(E % 65758,),
    # ---- the link with the TV, and the work of the graphics card
    link=(E % 61894,),
    depth=(E % 51832,),
    vrr=("VRR",),
    headroom=(E % 51804, E % 52769),
    stepdown=(E % 51851,),
    work=(E % 51749, E % 51847, E % 51850, E % 51852),
    versions=("LibreELEC Hades", E % 61906, E % 61907, E % 61908),
    # ---- the playback: what is saved ahead of the picture, and what was lost
    connection=("$VAR[HadesConnArrivingVar]", L % 66107, L % 66109),
    ahead=(E % 51864, E % 51677, E % 51678, L % 66110, L % 66111, L % 66113, L % 66117),
    lost=(L % 67409, L % 67403, E % 51671, E % 51674),
    live=(L % 31137, L % 19006, L % 19007, L % 19008, L % 19009, L % 19010, L % 19011, L % 19015),
)
# the same name on another page, for something else
ON_PAGE = {("5554", E % 54520): "connection", ("5559", E % 54520): "link"}
# what has no name of its own: something that happened, with its time
UNNAMED = {"HadesPanelEvent": "lost"}
HELP = 5600  # "?"
FIRST_ROW, LAST_ROW = 5801, 5999
FIRST_COLUMN = {"5556": 5711, "5557": 5721, "5555": 5731, "5558": 5741, "5559": 5751, "5554": 5761,
                "5551": 5771}
PAGE = re.compile(r"String\.IsEqual\(Window\(Home\)\.Property\(PlayerInfoDialogFocus\),(\d+)\)")
# what this tool writes, each on a line of its own
WRITTEN = re.compile(r'^[ \t]*(?:<param name="explained" value="true"/>.*|<onup>\d+</onup><ondown>\d+</ondown><onleft>\d+</onleft>'
                     r'<onright>\d+</onright>)\n', re.M)
WRITTEN_ID = re.compile(r'(<control type="grouplist") id="57[1-7]\d"')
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


def term_of(page, row):
    content, name = row.attributes["content"], param(row, "name")
    term = UNNAMED.get(content) or ON_PAGE.get((page, name)) or TERMS.get(name)
    if not term:
        raise SystemExit("page %s: %s %r has no words: give it a term (TERMS)" % (page, content, name))
    return term


def places(columns):
    """What is next to each column of a page, from where they are: (before, after, over, under), each a column or None.
    Columns that are never shown together (each with its own condition) are two sets: only a column without a condition,
    or one of its own set, is next to another. From the last of a set, right leads on to the next set: the ones that
    are hidden pass it on, so that the set that is shown is always reached from the column that is always there"""
    box = {}
    for c in columns:
        left, top, width, height = (float(c.child(k)) for k in ("left", "top", "width", "height"))
        box[c] = (left, top, left + width, top + height)
    whose = {c: c.child("visible") or "" for c in columns}
    sets = list(dict.fromkeys(v for v in whose.values() if v))
    next_to = {}
    for c in columns:
        x0, y0, x1, y1 = box[c]
        with_it = [o for o in columns if o is not c and (whose[o] in ("", whose[c]) or
                                                         (not whose[c] and whose[o] == sets[0]))]
        beside = [o for o in with_it if box[o][1] < y1 and y0 < box[o][3]]
        level = [o for o in with_it if box[o][0] < x1 and x0 < box[o][2]]
        before = max((o for o in beside if box[o][2] <= x0), key=lambda o: (box[o][2], -box[o][1]), default=None)
        after = min((o for o in beside if box[o][0] >= x1), key=lambda o: (box[o][0], box[o][1]), default=None)
        over = max((o for o in level if box[o][3] <= y0), key=lambda o: (box[o][3], -box[o][0]), default=None)
        under = min((o for o in level if box[o][1] >= y1), key=lambda o: (box[o][1], box[o][0]), default=None)
        if after is None and whose[c] and whose[c] != sets[-1]:
            following = sets[sets.index(whose[c]) + 1]
            after = min((o for o in columns if whose[o] == following), key=lambda o: (box[o][0], box[o][1]))
        next_to[c] = (before, after, over, under)
    return next_to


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
        rows = [r for r in column.walk() if r.tag == "include" and r.attributes.get("content") in ROWS]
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
        next_to, number_of = places([c for c, _ in columns]), {c: i for (c, _), i in zip(columns, ids)}
        ups.append('<onup condition="String.IsEqual(Window(Home).Property(PlayerInfoDialogFocus),%s)">%d</onup>' %
                   (page, ids[0]))
        for i, (column, rows) in enumerate(columns):
            before, after, over, under = (number_of.get(c, 0) for c in next_to[column])
            tag = b'<control type="grouplist"'
            if data[column.start:column.start + len(tag)] != tag:
                raise SystemExit("the column at byte %d is not written as the others" % column.start)
            edits.append((column.start + len(tag), ' id="%d"' % ids[i]))
            line_after(column, "<onup>%s</onup><ondown>%d</ondown><onleft>%d</onleft><onright>%d</onright>" %
                       (ids[i + 1] if i + 1 < len(ids) else page, under or HELP, before, after))
            for n, row in enumerate(rows):
                values = [("explained", "true"), ("id", number), ("term", term_of(page, row)),
                          ("up", number - 1 if n else over or page),
                          ("down", number + 1 if n + 1 < len(rows) else under or HELP),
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
