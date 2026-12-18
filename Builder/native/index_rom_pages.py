"""Bound the verified ROM interval search to the page containing the address."""

from bisect import bisect_left
import re


PAGE_SHIFT = 7
WIDTHS = (1, 2, 4, 8)
ROW = re.compile(rb"  \{ i32, i32, i32, ptr \} \{ i32 (\d+), i32 (\d+), i32 \d+, ptr @guest_ro\d+ \},?")


def index_rom_pages(source):
    for width in WIDTHS:
        index = f"@guest_ro_index{width} = ".encode()
        index_start = source.index(b"\n" + index) + 1
        index_end = source.index(b"\n]\n", index_start) + 3
        intervals = [tuple(map(int, row)) for row in ROW.findall(source[index_start:index_end])]
        if not intervals or len(intervals) >= 65536 or any(
            last < first or (previous and previous[1] >= first)
            for previous, (first, last) in zip([None, *intervals], intervals)
        ):
            raise ValueError(f"Unexpected readonly intervals for {width}-byte accesses")
        first_page = intervals[0][0] >> PAGE_SHIFT
        page_count = (intervals[-1][1] >> PAGE_SHIFT) - first_page + 1
        if page_count > 16384:
            raise ValueError(f"Sparse readonly address span for {width}-byte accesses")
        starts, ends = zip(*intervals)
        pages = []
        for page in range(first_page, first_page + page_count):
            first = bisect_left(ends, page << PAGE_SHIFT)
            limit = bisect_left(starts, (page + 1) << PAGE_SHIFT)
            pages.append(first | (limit << 16))
        table = f"[{page_count} x i32]"
        symbol = f"@guest_read_pages{width}"
        lines = [", ".join(f"i32 {value}" for value in pages[i:i+16]) for i in range(0, page_count, 16)]
        declaration = f"{symbol} = private constant {table} [\n" + ",\n".join(lines) + "\n]\n"
        marker = f"define internal {{ i{8*width}, i1 }} @guest_read_ro{width}(".encode()
        start = source.index(marker, index_end)
        end = source.index(b"\n}\n", start)
        reader = source[start:end]
        entry, search = reader.split(b"\nsearch:\n", 1)
        if entry.count(b"label %search") != 1:
            raise ValueError(f"Unexpected ROM reader entry for {width}-byte accesses")
        page_lookup = f"""
rom_page:
  %rom_page_ix = lshr i32 %address, {PAGE_SHIFT}
  %rom_slot = sub i32 %rom_page_ix, {first_page}
  %rom_in_span = icmp ult i32 %rom_slot, {page_count}
  br i1 %rom_in_span, label %rom_bounds, label %missing
rom_bounds:
  %rom_ptr = getelementptr inbounds {table}, ptr {symbol}, i32 0, i32 %rom_slot
  %rom_window = load i32, ptr %rom_ptr, align 4
  %rom_first = and i32 %rom_window, 65535
  %rom_limit = lshr i32 %rom_window, 16
  br label %search
search:
""".encode()
        previous = f"%hi = phi i32 [{len(intervals)}, %entry]".encode()
        if search.count(previous) != 1 or search.count(b"%lo = phi i32 [0, %entry]") != 1:
            raise ValueError(f"Unexpected ROM search bounds for {width}-byte accesses")
        search = search.replace(previous, b"%hi = phi i32 [%rom_limit, %rom_bounds]")
        search = search.replace(b"%lo = phi i32 [0, %entry]", b"%lo = phi i32 [%rom_first, %rom_bounds]")
        replacement = (declaration.encode() + entry.replace(b"label %search", b"label %rom_page") +
                       page_lookup + search)
        source = source[:start] + replacement + source[end:]
    return source
