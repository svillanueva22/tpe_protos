#!/usr/bin/env python3
"""
fmt_rfc.py -- Format mgmt-rfc.txt in RFC pagination style.
Usage: python fmt_rfc.py [input.txt [output.txt]]
Defaults: docs/mgmt-rfc.txt -> docs/mgmt-rfc-formatted.txt
"""
import sys, re, textwrap

MAX_WIDTH      = 72
LINES_PER_PAGE = 58

PAGE1_HEADER = [
    "ITBA - Protocolos de Comunicacion                   A. Blacker",
    "Trabajo Practico Especial                           B. Fernandez Pacheco",
    "Cuatrimestre 2026/2                                 C. Lanusse",
    "                                                    D. Villanueva",
    "                                                    Diciembre 2026",
]
PAGE_N_HEADER = "Grupo 14               Monitoreo Proxy SOCKSv5            Diciembre 2026"
TITLE         = "Protocolo de Monitoreo para un Proxy SOCKSv5"
FOOTER_LEFT   = "Blacker, et al."
FOOTER_MID    = "2026/2"

# Lines reserved for chrome (not content)
P1_TOP  = len(PAGE1_HEADER) + 2 + 1 + 2   # 5 + 2 + 1 + 2 = 10
PN_TOP  = 1 + 2                             # header + 2 blanks = 3
BOTTOM  = 1 + 1                             # blank before footer + footer = 2
P1_CAP  = LINES_PER_PAGE - P1_TOP - BOTTOM # 46
PN_CAP  = LINES_PER_PAGE - PN_TOP - BOTTOM # 53

SECTION_RE = re.compile(r'^\d+\.\s')
ERRCODE_RE = re.compile(r'^[A-Z][A-Z_]{2,}\s+--')


def make_footer(n: int) -> str:
    right = f"[Pagina {n}]"
    gap   = MAX_WIDTH - len(FOOTER_LEFT) - len(FOOTER_MID) - len(right)
    s1, s2 = gap // 2, gap - gap // 2
    return FOOTER_LEFT + " " * s1 + FOOTER_MID + " " * s2 + right


def center72(s: str) -> str:
    return s.center(MAX_WIDTH)


def classify(block: list) -> str:
    """Return 'heading', 'code', or 'prose'."""
    if not block:
        return "prose"
    first = block[0]
    if SECTION_RE.match(first) and not first[0:1].isspace():
        return "heading"
    indents = {len(l) - len(l.lstrip()) for l in block if l.strip()}
    if not indents:
        return "prose"
    if len(indents) > 1 or max(indents) >= 7:
        return "code"
    for l in block:
        s = l.strip()
        if s.startswith(("S: ", "C: ")):
            return "code"
        if ERRCODE_RE.match(s):
            return "code"
        if ". . ." in l:          # dot-leader (TOC entries)
            return "code"
    return "prose"


def reflow(block: list) -> list:
    nonempty = [l for l in block if l.strip()]
    if not nonempty:
        return []
    indent = len(nonempty[0]) - len(nonempty[0].lstrip())
    prefix = " " * indent
    text   = " ".join(l.strip() for l in nonempty)
    return textwrap.fill(text, width=MAX_WIDTH,
                         initial_indent=prefix,
                         subsequent_indent=prefix).splitlines()


def warn_non_ascii(raw: list) -> None:
    for i, line in enumerate(raw, 1):
        for j, ch in enumerate(line):
            if ord(ch) > 127:
                print(f"WARNING: non-ASCII {repr(ch)} at source line {i}, col {j+1}")


def render(raw: list) -> list:
    """Convert source lines to rendered content lines."""
    chunks, cur = [], []
    for raw_line in raw:
        line = raw_line.rstrip("\r\n")
        if line.strip():
            cur.append(line)
        else:
            if cur:
                chunks.append(cur)
                cur = []
            chunks.append([])
    if cur:
        chunks.append(cur)

    out = []
    for chunk in chunks:
        if not chunk:
            out.append("")
            continue
        btype = classify(chunk)
        if btype in ("code", "heading"):
            for l in chunk:
                if len(l.rstrip()) > MAX_WIDTH:
                    print(f"WARNING: verbatim line exceeds {MAX_WIDTH} cols "
                          f"({len(l.rstrip())} chars): {l.rstrip()[:55]}...")
            out.extend(chunk)
        else:
            out.extend(reflow(chunk))
    return out


def paginate(content: list) -> list:
    pages, pos, pn = [], 0, 1
    while pos < len(content):
        cap = P1_CAP if pn == 1 else PN_CAP
        end = min(pos + cap, len(content))

        if end < len(content):
            # Anti-orphan: don't end page on a section heading
            while (end > pos + 1
                   and not content[end - 1][0:1].isspace()
                   and SECTION_RE.match(content[end - 1])):
                end -= 1

            # Anti-split: defer code block to next page if it fits there
            run_s = end - 1
            while run_s > pos and content[run_s - 1].strip():
                run_s -= 1
            run_e = end
            while run_e < len(content) and content[run_e].strip():
                run_e += 1
            run = content[run_s:run_e]
            if classify(run) == "code" and len(run) <= PN_CAP and run_s > pos:
                end = run_s

        pages.append((pn, content[pos:end]))
        pos = end
        pn += 1
    return pages


def build_page(pn: int, content: list) -> list:
    cap = P1_CAP if pn == 1 else PN_CAP
    if len(content) > cap:
        raise ValueError(f"Page {pn}: {len(content)} content lines > capacity {cap}")

    top = (PAGE1_HEADER + ["", "", center72(TITLE), "", ""]
           if pn == 1 else [PAGE_N_HEADER, "", ""])

    lines = top + list(content)
    while len(lines) < LINES_PER_PAGE - 2:
        lines.append("")
    lines += ["", make_footer(pn)]

    if len(lines) != LINES_PER_PAGE:
        raise AssertionError(f"Page {pn}: {len(lines)} lines (expected {LINES_PER_PAGE})")
    return lines


def verify(path: str) -> None:
    with open(path, encoding="ascii", errors="replace") as f:
        text = f.read()
    pages = text.split("\x0c")
    if pages and not pages[-1].strip():
        pages = pages[:-1]
    errors = 0
    for i, page in enumerate(pages, 1):
        plines = page.split("\n")
        # Strip leading empty (from \n after \x0c) and trailing empty (from final \n)
        while plines and not plines[0]:
            plines.pop(0)
        while plines and not plines[-1]:
            plines.pop()
        if len(plines) != LINES_PER_PAGE:
            print(f"  FAIL page {i}: {len(plines)} lines (expected {LINES_PER_PAGE})")
            errors += 1
        for j, l in enumerate(plines, 1):
            if len(l) > MAX_WIDTH:
                print(f"  FAIL page {i} line {j}: {len(l)} chars > {MAX_WIDTH}")
                errors += 1
    if errors:
        print(f"Verification: {errors} error(s) found.")
    else:
        print(f"Verification OK: {len(pages)} page(s), all {LINES_PER_PAGE} lines, "
              f"all <= {MAX_WIDTH} chars.")


def main():
    if len(sys.argv) < 3:
        print("Usage: python fmt_rfc.py [input.txt [output.txt]]")
        sys.exit(1)
    inp = sys.argv[1]
    out = sys.argv[2]

    with open(inp, encoding="utf-8") as f:
        raw = f.readlines()

    warn_non_ascii(raw)
    content = render(raw)
    pages   = paginate(content)

    page_strings = []
    for pn, plines in pages:
        page = build_page(pn, plines)
        page_strings.append("\n".join(page) + "\n")

    with open(out, "w", encoding="ascii", errors="replace", newline="\n") as f:
        # Pages separated by \x0c\n so the form feed sits on its own line
        f.write("\x0c\n".join(page_strings))

    print(f"Written {len(pages)} page(s) to {out}")
    verify(out)


if __name__ == "__main__":
    main()
