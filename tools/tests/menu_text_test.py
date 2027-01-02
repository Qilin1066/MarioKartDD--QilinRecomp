#!/usr/bin/env python3
"""The settings menu's texts against mkdd/src/menu_phrases.inc: every text the menu says has its line there, every line
is still said, and a line's languages keep its places (% and {}) and stay within the letters of the menu's font.
`--list` prints the texts without a line."""
import json
import re
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2] / "mkdd/src"
LITERAL = r'"(?:[^"\\]|\\.)*"'
STRING = rf"{LITERAL}(?:\s*{LITERAL})*"
PLACES = re.compile(r"%(?:%|[-+0-9.]*[a-z])|\{\d\}")
LANGUAGES = 7


def text_of(literals):
    return "".join(json.loads(part) for part in re.findall(LITERAL, literals))


def arguments(text, start):
    """The call's text from its opening bracket to the one that closes it."""
    depth, i = 0, start
    while True:
        if text[i] == '"':
            i = re.compile(LITERAL).match(text, i).end()
            continue
        depth += {"(": 1, ")": -1}.get(text[i], 0)
        i += 1
        if depth == 0:
            return text[start:i]


def worded(text):
    """Whether a text has words to translate, not only a number's format or an identity."""
    return bool(re.search(r"[A-Za-z]{2}", PLACES.sub("", text.split("##")[0]).removesuffix(" ms")))


def said():
    menu = (SOURCE / "menu.cpp").read_text(encoding="utf-8")
    found = set()
    for call in re.finditer(r"\b(ui::\w+|tr|filled|notify|ask_defaults|language_name|percent)(?=\()", menu):
        found |= {text_of(m[0]) for m in re.finditer(STRING, arguments(menu, call.end()))}
    for name in re.findall(rf"constexpr const char\* k\w+(?:\[\])? = ({STRING}|\{{[^}}]*\}});", menu):
        found |= {text_of(m[0]) for m in re.finditer(STRING, name)}
    found |= {text_of(m) for m in re.findall(rf"note_ = ({STRING});", menu)}
    found |= {text_of(m) for m in re.findall(rf'\{{\d+, \d+, ({STRING})\}}', menu)}
    found |= {text_of(m) for m in re.findall(rf'(?:\?|:|return) ({STRING})', menu) if m.startswith(('"Saved c', '"The', '"None', '"Auto'))}
    main = (SOURCE / "main.cpp").read_text(encoding="utf-8")
    for call in re.finditer(r"\b(?:menu->(?:notify|pause_note)|mkdd::filled)(?=\()", main):
        found |= {text_of(m[0]) for m in re.finditer(STRING, arguments(main, call.end()))}
    renderer = (SOURCE / "renderer.cpp").read_text(encoding="utf-8")
    found |= {text_of(m) for m in re.findall(rf"(?:kNoFsr3\w*|notice) = ({STRING});", renderer)}
    card = (SOURCE / "card.cpp").read_text(encoding="utf-8")
    found |= {text_of(m) for m in re.findall(rf"\b(?:tell_player|tell_failure|tell_left_out|worded)\(({STRING})", card)}
    # The reasons other parts give with their numbers in them (menu_text.cpp's reason).
    found |= {text_of(m) for m in re.findall(LITERAL, re.search(r"kReasons\[\] = \{\n(.*?)\n\};", (SOURCE / "menu_text.cpp").read_text(encoding="utf-8"), re.S)[1])}
    layout = (SOURCE / "touch_layout.hpp").read_text(encoding="utf-8")
    found |= {text_of(m[0]) for m in re.finditer(LITERAL, re.search(r"kNames\[kControls\] = \{([^}]*)\}", layout)[1])}
    settings = (SOURCE / "settings.cpp").read_text(encoding="utf-8")
    found |= {text_of(m) for m in re.findall(rf"problems->push_back\(({STRING})\)", settings) if m.startswith('"mkdd.ini')}
    # A pad's inputs as the menu names them; what is printed on the pad itself, and "Pad A", are the same everywhere.
    pads = "".join(re.search(rf"{table}\[\w*\] = \{{(.*?)\}};", settings, re.S)[1] for table in ("kPadNames", "kPrinted", "kControlLabels"))
    found |= {text for text in (text_of(m) for m in re.findall(LITERAL, pads)) if re.match(r"((Left|Right) |C-)?stick |D-pad |Pad (Up|Down|Left|Right)$|. \(trigger|Cross$|Circle$|Square$|Stick half way|Triangle$", text, re.I)}
    found |= {text_of(m) for m in re.findall(LITERAL, re.search(r"kHotkeyLabels\[\w*\] = \{(.*?)\};", settings, re.S)[1])}
    found.add("Mouse")
    network = (SOURCE / "eth.hpp").read_text(encoding="utf-8")
    found |= {text_of(m) for m in re.findall(LITERAL, re.search(r"lan_mismatch_text\(LanMatch m\) \{(.*?)\n\}", network, re.S)[1])}
    stop = (SOURCE / "stop_words.hpp").read_text(encoding="utf-8")
    found |= {text_of(m) for m in re.findall(rf"\btr\(({STRING})\)", stop)}
    tuning = (SOURCE / "tuning.hpp").read_text(encoding="utf-8")
    found |= {text_of(m[0]) for m in re.finditer(STRING, tuning.split("limit_text(", 1)[1])}
    return {text.split("##")[0] for text in found if worded(text)}


# Said as they are in every language: names, and what goes into a file or report.
AS_THEY_ARE = {"AMD FSR 3", "none", "auto", "unknown", "file://", "card", "Start"}


def main():
    table = {}
    for number, line in enumerate((SOURCE / "menu_phrases.inc").read_text(encoding="utf-8").splitlines(), 1):
        if line.startswith("//") or not line:
            continue
        row = [json.loads(part) for part in re.findall(LITERAL, line)]
        assert len(row) == LANGUAGES, f"line {number}: {len(row)} languages"
        assert row[0] not in table, f"line {number}: twice: {row[0]}"
        for text in row:
            assert text.strip(), f"line {number}: an empty text"
            assert PLACES.findall(text) == PLACES.findall(row[0]), f"line {number}: other places than the English: {text}"
            assert all(ord(c) < 0x100 for c in text), f"line {number}: a letter the menu's font hasn't: {text}"
            assert "##" not in text, f"line {number}: ## is ImGui's: {text}"
        table[row[0]] = row
    texts = said()
    missing = sorted(texts - set(table) - AS_THEY_ARE)
    if "--list" in sys.argv:
        print("\n".join(json.dumps(text) for text in missing))
        return
    assert not missing, "texts without a line in menu_phrases.inc: " + json.dumps(missing, indent=1)
    assert not (stale := sorted(set(table) - texts)), "lines nobody says any more: " + json.dumps(stale, indent=1)
    print(f"menu texts: {len(table)} in {LANGUAGES} languages")


if __name__ == "__main__":
    main()
