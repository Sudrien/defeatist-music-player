#!/usr/bin/env python3
"""web_page.py -- src/web/page.html.gz, the page the player serves, from the
Tab5's remote_i18n.html: the same page without what this player does not have
(Wi-Fi, which is the system's; crossfade; pausing a download).

    tools/web_page.py          write it
    tools/web_page.py check    say whether it is as it would be written

SPDX-License-Identifier: MIT"""
import gzip
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "../../m5tab5/main/remote_i18n.html")
OUT = os.path.join(HERE, "../src/web/page.html.gz")

# The Tab5 is answered by a tap; here it is a key.
ASKED = "On the player, tap Allow if it shows this code. Close its settings or file list first if one is open."
ANSWER = {
    "en": "On the player, press Enter if it shows this code.",
    "zh-CN": "如果播放器上显示此代码，请在播放器上按 Enter。",
    "ja": "プレーヤーに同じ番号が表示されたら、プレーヤーで Enter を押してください。",
    "es": "En el reproductor, pulsa Enter si muestra este código.",
    "pt": "No reprodutor, pressione Enter se ele mostrar este código.",
    "fr": "Sur le lecteur, appuyez sur Entrée s'il affiche ce code.",
    "it": "Sul lettore, premi Invio se mostra questo codice.",
}


def once(page, old, new):
    if page.count(old) != 1:
        sys.exit(f"web_page: {old!r} is there {page.count(old)} times, not once: look at remote.html")
    return page.replace(old, new)


def build():
    page = open(SRC, encoding="utf-8").read()
    page = once(page, "</head>", "<style>#wifi,#ppause,#hrec,label:has(#sxf),label:has(#sxfa){display:none!important}</style>\n</head>")
    for there in ('id="wifi"', 'id="ppause"', 'id="sxf"', 'id="sxfa"'):
        once(page, there, there)
    page = once(page, "\nwLoad();\n", "\n")
    blob = re.search(r"window\.I18N=(\{.*?\});\(function", page, re.S)
    words = json.loads(blob.group(1))
    if ASKED not in words["t"]:
        sys.exit("web_page: the page's words for being allowed have changed: look at remote.html")
    words["t"][ASKED] = [ANSWER[code] for code, _ in words["langs"]]
    new = json.dumps(words, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/")
    return page[:blob.start(1)] + new + page[blob.end(1):]


def main():
    page = build()
    if sys.argv[1:] == ["check"]:
        # What is in it, not its bytes: another zlib packs them otherwise.
        if not os.path.exists(OUT) or gzip.open(OUT, "rt", encoding="utf-8").read() != page:
            sys.exit("src/web/page.html.gz is not what tools/web_page.py writes now: run it")
        return
    with open(OUT, "wb") as f, gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=f, mtime=0) as g:
        g.write(page.encode("utf-8"))


main()
