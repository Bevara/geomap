#!/usr/bin/env python3
"""Makes the substitute fonts of this filter from the Liberation fonts 2.1.5.

The names on the map are drawn with the first, sans.ttf, the only one kept here.
They have the Latin, Greek and Cyrillic characters only, without hinting nor
layout tables. The licence of the Liberation fonts (SIL Open Font
License 1.1, see LICENSE) reserves their name to the originals, hence the new
one.

    python3 make_fonts.py liberation-fonts-ttf-2.1.5

Needs fontTools. The archive:
https://github.com/liberationfonts/liberation-fonts/files/7261482/liberation-fonts-ttf-2.1.5.tar.gz
"""
import os
import sys

from fontTools import subset, ttLib

RANGES = [(0x20, 0x7e), (0xa0, 0x17f), (0x192, 0x192), (0x1a0, 0x1a1), (0x1af, 0x1b0),
          (0x218, 0x21b), (0x2c6, 0x2dd), (0x300, 0x30c), (0x323, 0x323), (0x37e, 0x3ce),
          (0x400, 0x45f), (0x490, 0x491), (0x1e80, 0x1e85), (0x1ea0, 0x1ef9),
          (0x2010, 0x2044), (0x20a0, 0x20bf), (0x2100, 0x2126), (0x2153, 0x215e),
          (0x2190, 0x2195), (0x2200, 0x2265), (0x25a0, 0x25cf), (0x2660, 0x2666),
          (0xfb01, 0xfb02)]
FAMILIES = {'Sans': 'sans', 'Serif': 'serif', 'Mono': 'mono'}
STYLES = {'Regular': '', 'Bold': '-bold', 'Italic': '-italic', 'BoldItalic': '-bolditalic'}


def main(source):
    here = os.path.dirname(os.path.abspath(__file__))
    for family, name in FAMILIES.items():
        for style, suffix in STYLES.items():
            if family == 'Mono' and style in ('Italic', 'BoldItalic'):
                continue
            font = ttLib.TTFont(os.path.join(source, 'Liberation%s-%s.ttf' % (family, style)),
                                recalcTimestamp=False)
            options = subset.Options(hinting=False, layout_features=[], name_IDs=[0, 1, 2, 4, 6, 13, 14],
                                     notdef_outline=True, glyph_names=False, recalc_timestamp=False)
            options.drop_tables += ['GSUB', 'GPOS', 'GDEF', 'kern', 'FFTM', 'DSIG', 'gasp']
            tool = subset.Subsetter(options)
            tool.populate(unicodes=[c for a, b in RANGES for c in range(a, b + 1)])
            tool.subset(font)
            for record in font['name'].names:
                if record.nameID in (1, 4, 6):
                    new = 'Bevara Page %s' % family
                    if record.nameID != 1 and style != 'Regular':
                        new += ' ' + style
                    record.string = new.replace(' ', '') if record.nameID == 6 else new
            out = os.path.join(here, name + suffix + '.ttf')
            font.save(out)
            print(os.path.basename(out), os.path.getsize(out), len(font.getBestCmap()))


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
