/*
 *  KML, alone or in its ZIP package (KMZ), and GPX - see geo.h.
 *
 *  KML: placemarks and Google's tracks, with their colours. What a file refers
 *  to is not seen: network links, pictures laid on the ground, icons, models.
 */

#include <stdlib.h>
#include <string.h>

#include "geo.h"

/* ------------------------------------------------------------------------- */
/* The package                                                               */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *name;    /* not terminated */
	size_t len;
	double csize, usize, offset;
	unsigned int method, flags;
} ZipEntry;

typedef struct
{
	const unsigned char *data;
	size_t size;
	ZipEntry *e;
	size_t n, cap;
} Zip;

static unsigned int u16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static double u32(const unsigned char *p) { return u16(p) + 65536.0 * u16(p + 2); }
static double u64(const unsigned char *p) { return u32(p) + 4294967296.0 * u32(p + 4); }

static int zip_open(Zip *z, const unsigned char *data, size_t size)
{
	size_t i, at;
	double count, start;
	memset(z, 0, sizeof(*z));
	z->data = data;
	z->size = size;
	if (size < 22)
		return GEO_ERR_BITSTREAM;
	/* the directory is found from the end, before a comment of 64 kB at most */
	for (i = size - 22;; i--)
	{
		if (memcmp(data + i, "PK\5\6", 4) == 0)
			break;
		if (!i || size - i > 22 + 65535)
			return GEO_ERR_BITSTREAM;
	}
	count = u16(data + i + 10);
	start = u32(data + i + 16);
	if ((count == 65535 || start == 4294967295.0) && i >= 20 && memcmp(data + i - 20, "PK\6\7", 4) == 0)
	{
		double r = u64(data + i - 12);
		if (r + 56 > (double)size || memcmp(data + (size_t)r, "PK\6\6", 4) != 0)
			return GEO_ERR_BITSTREAM;
		count = u64(data + (size_t)r + 32);
		start = u64(data + (size_t)r + 48);
	}
	if (start > (double)size)
		return GEO_ERR_BITSTREAM;
	at = (size_t)start;
	while (z->n < count)
	{
		const unsigned char *h = data + at, *x;
		ZipEntry *e;
		size_t len, extra, comment;
		int err;
		if (size - at < 46 || memcmp(h, "PK\1\2", 4) != 0)
			return GEO_ERR_BITSTREAM;
		len = u16(h + 28);
		extra = u16(h + 30);
		comment = u16(h + 32);
		if (size - at - 46 < len + extra + comment)
			return GEO_ERR_BITSTREAM;
		err = geo_grow((void **)&z->e, &z->cap, z->n, 1, sizeof(ZipEntry));
		if (err != GEO_OK)
			return err;
		e = &z->e[z->n++];
		e->flags = u16(h + 8);
		e->method = u16(h + 10);
		e->csize = u32(h + 20);
		e->usize = u32(h + 24);
		e->offset = u32(h + 42);
		e->name = (const char *)h + 46;
		e->len = len;
		/* the zip64 field holds, in this order, the values that are at their
		 * maximum in the header */
		for (x = h + 46 + len; extra >= 4 && extra - 4 >= u16(x + 2);)
		{
			size_t n = u16(x + 2);
			if (u16(x) == 1)
			{
				const unsigned char *q = x + 4, *qe = q + n;
				if (e->usize == 4294967295.0 && qe - q >= 8)
				{
					e->usize = u64(q);
					q += 8;
				}
				if (e->csize == 4294967295.0 && qe - q >= 8)
				{
					e->csize = u64(q);
					q += 8;
				}
				if (e->offset == 4294967295.0 && qe - q >= 8)
					e->offset = u64(q);
			}
			extra -= 4 + n;
			x += 4 + n;
		}
		at += 46 + len + u16(h + 30) + comment;
	}
	return GEO_OK;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int zip_read(const Zip *z, const ZipEntry *e, unsigned char **out, size_t *size)
{
	const unsigned char *h;
	size_t at, n;
	*out = NULL;
	if (e->flags & 1)
		return GEO_ERR_VARIANT;
	if (e->offset + 30 > (double)z->size)
		return GEO_ERR_BITSTREAM;
	h = z->data + (size_t)e->offset;
	if (memcmp(h, "PK\3\4", 4) != 0)
		return GEO_ERR_BITSTREAM;
	at = (size_t)e->offset + 30 + u16(h + 26) + u16(h + 28);
	/* deflate cannot do better than 1032 to 1: the size announced is checked
	 * before it is allocated */
	if (at > z->size || e->csize > (double)(z->size - at) || e->usize > e->csize * 1032 + 64 || e->usize > 1.5e9)
		return GEO_ERR_BITSTREAM;
	n = (size_t)e->usize;
	*out = malloc(n + 1);
	if (!*out)
		return GEO_ERR_MEMORY;
	if (e->method == 0 && e->csize == e->usize)
		memcpy(*out, z->data + at, n);
	else if (e->method != 8 || geo_inflate(*out, n, z->data + at, (size_t)e->csize) != (long)n)
	{
		free(*out);
		*out = NULL;
		return e->method == 8 || e->method == 0 ? GEO_ERR_BITSTREAM : GEO_ERR_VARIANT;
	}
	(*out)[n] = 0;
	*size = n;
	return GEO_OK;
}

/* ------------------------------------------------------------------------- */
/* Its XML                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *p, *end;
	const char *name, *attrs, *attrs_end;
	size_t len;
	int closing, empty;
} Xml;

/* The next tag; name without its namespace prefix. */
static int xml_next(Xml *x)
{
	for (;;)
	{
		const char *s = memchr(x->p, '<', (size_t)(x->end - x->p)), *q;
		char quote = 0;
		if (!s || ++s >= x->end)
			return 0;
		if (x->end - s >= 3 && memcmp(s, "!--", 3) == 0)
		{
			for (q = s + 3; x->end - q >= 3 && memcmp(q, "-->", 3) != 0; q++)
				;
			if (x->end - q < 3)
				return 0;
			x->p = q + 3;
			continue;
		}
		if (x->end - s >= 8 && memcmp(s, "![CDATA[", 8) == 0)
		{
			for (q = s + 8; x->end - q >= 3 && memcmp(q, "]]>", 3) != 0; q++)
				;
			if (x->end - q < 3)
				return 0;
			x->p = q + 3;
			continue;
		}
		for (q = s; q < x->end && (quote || *q != '>'); q++)
		{
			if (quote)
			{
				if (*q == quote)
					quote = 0;
			}
			else if (*q == '"' || *q == '\'')
				quote = *q;
		}
		if (q >= x->end)
			return 0;
		x->p = q + 1;
		if (*s == '?' || *s == '!')
			continue;
		x->closing = *s == '/';
		if (x->closing)
			s++;
		x->name = s;
		for (; s < q && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && *s != '/'; s++)
			if (*s == ':')
				x->name = s + 1;
		x->len = (size_t)(s - x->name);
		x->attrs = s;
		x->attrs_end = q;
		x->empty = !x->closing && q > s && q[-1] == '/';
		return 1;
	}
}

static int is(const Xml *x, const char *name) { return x->len == strlen(name) && memcmp(x->name, name, x->len) == 0; }

static const char *attr(const Xml *x, const char *name, size_t *len)
{
	const char *s = x->attrs, *n, *v;
	size_t want = strlen(name), have;
	while (s < x->attrs_end)
	{
		char quote;
		while (s < x->attrs_end && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == '/'))
			s++;
		n = s;
		while (s < x->attrs_end && *s != '=' && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n')
		{
			if (*s == ':')
				n = s + 1;
			s++;
		}
		have = (size_t)(s - n);
		while (s < x->attrs_end && *s != '"' && *s != '\'')
			s++;
		if (s >= x->attrs_end)
			return NULL;
		quote = *s++;
		v = s;
		while (s < x->attrs_end && *s != quote)
			s++;
		if (have == want && memcmp(n, name, want) == 0)
		{
			*len = (size_t)(s - v);
			return v;
		}
		s++;
	}
	return NULL;
}

static int attr_number(const Xml *x, const char *name, double *v)
{
	size_t n;
	const char *s = attr(x, name, &n);
	return s && geo_number(&s, s + n, v);
}

/* The text after the opening tag just read, up to the next tag or in CDATA. */
static const char *content(const Xml *x, size_t *len)
{
	const char *s = x->p, *e;
	*len = 0;
	if (x->empty)
		return s;
	while (s < x->end && (unsigned char)*s <= ' ')
		s++;
	if (x->end - s >= 9 && memcmp(s, "<![CDATA[", 9) == 0)
	{
		s += 9;
		for (e = s; x->end - e >= 3 && memcmp(e, "]]>", 3) != 0; e++)
			;
	}
	else
		for (e = s; e < x->end && *e != '<'; e++)
			;
	while (e > s && (unsigned char)e[-1] <= ' ')
		e--;
	*len = (size_t)(e - s);
	return s;
}

static size_t utf8(char *o, unsigned long c)
{
	if (c < 0x80) { o[0] = (char)c; return 1; }
	if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
	if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
	o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
	return 4;
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }

/* A name: its entities replaced, and Latin-1 turned into UTF-8. */
static int name_of(Geo *g, const Xml *x, int latin1, size_t *at)
{
	static const struct { const char *name; char c; } known[] = {{"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'}, {"quot;", '"'}, {"apos;", '\''}};
	char out[256];
	size_t len, n = 0, i, k;
	const char *s = content(x, &len);
	for (i = 0; i < len && n < sizeof(out) - 4; i++)
	{
		if (s[i] != '&')
		{
			if (latin1 && (unsigned char)s[i] >= 0x80)
				n += utf8(out + n, (unsigned char)s[i]);
			else
				out[n++] = s[i];
			continue;
		}
		if (i + 3 < len && s[i + 1] == '#')
		{
			const int x16 = lower(s[i + 2]) == 'x';
			unsigned long c = 0;
			int d;
			for (k = i + 2 + (size_t)x16; k < len && (d = hex(s[k])) >= 0 && d < (x16 ? 16 : 10) && c < 0x110000; k++)
				c = c * (x16 ? 16 : 10) + (unsigned long)d;
			if (k < len && s[k] == ';' && c >= ' ' && c < 0x110000)
			{
				n += utf8(out + n, c);
				i = k;
				continue;
			}
		}
		for (k = 0; k < 5; k++)
			if (len - i - 1 >= strlen(known[k].name) && memcmp(s + i + 1, known[k].name, strlen(known[k].name)) == 0)
				break;
		out[n++] = k < 5 ? known[k].c : '&';
		if (k < 5)
			i += strlen(known[k].name);
	}
	return geo_text(g, out, n, at);
}

static int is_latin1(const char *data, size_t size)
{
	size_t i;
	for (i = 0; i + 10 < size && i < 100 && data[i] != '>'; i++)
		if (memcmp(data + i, "8859-1", 6) == 0 || memcmp(data + i, "indows-125", 10) == 0)
			return 1;
	return 0;
}

/* ------------------------------------------------------------------------- */
/* KML                                                                       */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *id, *url;       /* a map of styles only has the url */
	size_t len, ulen;
	GeoStyle style;
} Shared;

typedef struct
{
	Shared *s;
	size_t n, cap;
} Styles;

static int by_id(const void *a, const void *b)
{
	const Shared *p = a, *q = b;
	const int c = memcmp(p->id, q->id, p->len < q->len ? p->len : q->len);
	return c ? c : p->len < q->len ? -1 : p->len > q->len;
}

static const Shared *find_style(const Styles *t, const char *url, size_t len)
{
	Shared want;
	const char *mark;
	int hops;
	const Shared *f = NULL;
	for (hops = 0; hops < 8 && url; hops++)
	{
		mark = memchr(url, '#', len);
		want.id = mark ? mark + 1 : url;
		want.len = len - (size_t)(want.id - url);
		f = t->n ? bsearch(&want, t->s, t->n, sizeof(Shared), by_id) : NULL;
		if (!f)
			return NULL;
		url = f->url;
		len = f->ulen;
	}
	return url ? NULL : f;
}

static void merge(GeoStyle *to, const GeoStyle *from)
{
	if (from->has & GEO_HAS_LINE)
		memcpy(to->line, from->line, 4);
	if (from->has & GEO_HAS_WIDTH)
		to->width = from->width;
	if (from->has & GEO_HAS_FILL)
		memcpy(to->fill, from->fill, 4);
	if (from->has & GEO_HAS_MARK)
		memcpy(to->mark, from->mark, 4);
	if (from->has & GEO_HAS_DRAWN)
	{
		to->no_line = from->no_line;
		to->no_fill = from->no_fill;
	}
	to->has |= from->has;
}

/* aabbggrr */
static int color(const Xml *x, unsigned char *c)
{
	size_t len;
	const char *s = content(x, &len);
	int i;
	if (len && *s == '#')
	{
		s++;
		len--;
	}
	if (len != 8)
		return 0;
	for (i = 0; i < 4; i++)
	{
		const int a = hex(s[i * 2]), b = hex(s[i * 2 + 1]);
		if (a < 0 || b < 0)
			return 0;
		c[3 - i] = (unsigned char)(a * 16 + b);
	}
	return 1;
}

static int number(const Xml *x, double *v)
{
	size_t len;
	const char *s = content(x, &len);
	return geo_number(&s, s + len, v);
}

/* "lon,lat[,alt] ...", or "lon lat alt" in Google's tracks. A space after the
 * comma is not allowed, and seen. */
static int coordinates(Geo *g, const Xml *x, int track)
{
	size_t len;
	const char *s = content(x, &len), *end = s + len;
	int err = GEO_OK;
	while (err == GEO_OK && s < end)
	{
		double v[3];
		int n = 0;
		while (s < end && (unsigned char)*s <= ' ')
			s++;
		while (n < 3 && geo_number(&s, end, &v[n]))
		{
			const char *q = s;
			n++;
			while (q < end && (unsigned char)*q <= ' ')
				q++;
			if (q < end && *q == ',')
			{
				for (s = q + 1; s < end && (unsigned char)*s <= ' '; s++)
					;
			}
			else if (track)
				s = q;
			else
				break;
		}
		if (n >= 2)
			err = geo_point(g, v[0], v[1]);
		if (track)
			break;
		/* what is left of a tuple that is not one */
		while (s < end && (unsigned char)*s > ' ')
			s++;
	}
	return err;
}

typedef enum { PART_NONE, PART_LINE, PART_POLY, PART_ICON, PART_OTHER } Part;

int geo_load_kml(Geo *g, const char *data, size_t size)
{
	enum { NOTHING, POLYGON, TRACK } open = NOTHING;
	const int latin1 = is_latin1(data, size);
	int err = GEO_OK, place = 0, point = 0, hidden = 0, in_map = 0, normal = 0;
	size_t from = 0, name = 0, url = 0, i;
	Styles styles = {0};
	GeoStyle own, *style = NULL;
	size_t shared = 0;
	Part part = PART_NONE;
	Xml x = {0};

	if (size >= 2 && ((unsigned char)data[0] >= 0xFE || !data[0] || !data[1]))
		return GEO_ERR_VARIANT; /* UTF-16 */
	g->geographic = 1;
	memset(&own, 0, sizeof(own));
	x.p = data;
	x.end = data + size;
	while (err == GEO_OK && xml_next(&x))
	{
		if (x.closing || x.empty)
		{
			if ((open == POLYGON && is(&x, "Polygon")) || (open == TRACK && is(&x, "Track")))
			{
				geo_end(g);
				open = NOTHING;
			}
			else if (is(&x, "Point"))
				point = 0;
			else if (is(&x, "LineStyle") || is(&x, "PolyStyle") || is(&x, "IconStyle") || is(&x, "LabelStyle") || is(&x, "BalloonStyle") || is(&x, "ListStyle"))
				part = PART_NONE;
			else if (is(&x, "Style"))
				style = NULL;
			else if (is(&x, "StyleMap"))
				in_map = 0;
			else if (is(&x, "Placemark"))
			{
				if (open != NOTHING)
					geo_end(g);
				open = NOTHING;
				for (i = from; place && i < g->ns; i++)
				{
					g->s[i].name = name;
					g->s[i].url = url;
					g->s[i].hidden = hidden;
					g->s[i].style = own;
				}
				place = 0;
			}
			continue;
		}
		if (is(&x, "Placemark"))
		{
			if (open != NOTHING)
				geo_end(g);
			open = NOTHING;
			place = 1;
			from = g->ns;
			name = url = 0;
			hidden = point = 0;
			memset(&own, 0, sizeof(own));
		}
		else if (is(&x, "name"))
		{
			if (place && !name)
				err = name_of(g, &x, latin1, &name);
		}
		else if (is(&x, "visibility"))
		{
			double v;
			if (place && number(&x, &v))
				hidden = v == 0;
		}
		else if (is(&x, "Style") || is(&x, "StyleMap"))
		{
			size_t len;
			const char *id = attr(&x, "id", &len);
			const int map = x.len == 8;
			if (in_map && !map)
				style = normal ? &styles.s[shared].style : NULL;
			else if (place && !id)
				style = map ? NULL : &own;
			else
			{
				err = geo_grow((void **)&styles.s, &styles.cap, styles.n, 1, sizeof(Shared));
				if (err != GEO_OK)
					break;
				shared = styles.n++;
				memset(&styles.s[shared], 0, sizeof(Shared));
				styles.s[shared].id = id ? id : "";
				styles.s[shared].len = id ? len : 0;
				style = map ? NULL : place ? &own : &styles.s[shared].style;
				in_map = map;
				normal = 0;
			}
		}
		else if (is(&x, "key"))
		{
			size_t len;
			const char *s = content(&x, &len);
			if (in_map)
				normal = len == 6 && memcmp(s, "normal", 6) == 0;
		}
		else if (is(&x, "styleUrl"))
		{
			size_t len;
			const char *s = content(&x, &len);
			if (in_map)
			{
				if (normal)
				{
					styles.s[shared].url = s;
					styles.s[shared].ulen = len;
				}
			}
			else if (place && len)
				url = (size_t)(s - data);
		}
		else if (is(&x, "LineStyle"))
			part = PART_LINE;
		else if (is(&x, "PolyStyle"))
			part = PART_POLY;
		else if (is(&x, "IconStyle"))
			part = PART_ICON;
		else if (is(&x, "LabelStyle") || is(&x, "BalloonStyle") || is(&x, "ListStyle"))
			part = PART_OTHER;
		else if (style && is(&x, "color"))
		{
			if (part == PART_LINE && color(&x, style->line))
				style->has |= GEO_HAS_LINE;
			else if (part == PART_POLY && color(&x, style->fill))
				style->has |= GEO_HAS_FILL;
			else if (part == PART_ICON && color(&x, style->mark))
				style->has |= GEO_HAS_MARK;
		}
		else if (style && part == PART_LINE && is(&x, "width"))
		{
			double v;
			if (number(&x, &v) && v >= 0 && v < 1000)
			{
				style->width = (float)v;
				style->has |= GEO_HAS_WIDTH;
			}
		}
		else if (style && part == PART_POLY && (is(&x, "fill") || is(&x, "outline")))
		{
			double v;
			if (number(&x, &v))
			{
				*(x.len == 4 ? &style->no_fill : &style->no_line) = v == 0;
				style->has |= GEO_HAS_DRAWN;
			}
		}
		else if (is(&x, "Polygon") || is(&x, "Track"))
		{
			if (open != NOTHING)
				geo_end(g);
			open = x.len == 7 ? POLYGON : TRACK;
			err = geo_begin(g, open == POLYGON ? GEO_POLYGON : GEO_LINES);
			if (err == GEO_OK && open == TRACK)
				err = geo_ring(g);
		}
		else if (is(&x, "Point"))
			point = 1;
		else if (is(&x, "coord"))
		{
			if (open == TRACK)
				err = coordinates(g, &x, 1);
		}
		else if (is(&x, "coordinates"))
		{
			if (open == POLYGON)
			{
				err = geo_ring(g);
				if (err == GEO_OK)
					err = coordinates(g, &x, 0);
				continue;
			}
			if (open == TRACK)
				geo_end(g);
			open = NOTHING;
			err = geo_begin(g, point ? GEO_POINTS : GEO_LINES);
			if (err == GEO_OK)
				err = geo_ring(g);
			if (err == GEO_OK)
				err = coordinates(g, &x, 0);
			if (err == GEO_OK)
				geo_end(g);
		}
	}
	if (err == GEO_OK && open != NOTHING)
		geo_end(g);

	if (err == GEO_OK)
	{
		int seen = 0;
		if (styles.n)
			qsort(styles.s, styles.n, sizeof(Shared), by_id);
		for (i = 0; i < g->ns; i++)
		{
			seen |= !g->s[i].hidden;
			if (g->s[i].url)
			{
				const char *u = data + g->s[i].url, *e = u;
				const Shared *f;
				while (e < x.end && *e != '<' && *e != ']' && (unsigned char)*e > ' ')
					e++;
				f = find_style(&styles, u, (size_t)(e - u));
				if (f)
				{
					GeoStyle s = f->style;
					merge(&s, &g->s[i].style);
					g->s[i].style = s;
				}
				g->s[i].url = 0;
			}
		}
		/* a file whose places are all unticked is still opened to see them */
		for (i = 0; i < g->ns && !seen; i++)
			g->s[i].hidden = 0;
	}
	free(styles.s);
	return err;
}

int geo_load_kmz(Geo *g, const unsigned char *data, size_t size)
{
	Zip z;
	unsigned char *out = NULL;
	const ZipEntry *found = NULL;
	size_t i, n;
	int err = zip_open(&z, data, size);
	/* doc.kml, or else the first one of the package */
	for (i = 0; i < z.n && err == GEO_OK; i++)
	{
		const ZipEntry *e = &z.e[i];
		if (e->len < 4 || e->name[e->len - 4] != '.' || lower(e->name[e->len - 3]) != 'k' || lower(e->name[e->len - 2]) != 'm' || lower(e->name[e->len - 1]) != 'l')
			continue;
		if (!found || (e->len == 7 && memcmp(e->name, "doc", 3) == 0))
			found = e;
	}
	if (err == GEO_OK && !found)
		err = GEO_ERR_EMPTY;
	if (err == GEO_OK)
		err = zip_read(&z, found, &out, &n);
	if (err == GEO_OK)
		err = geo_load_kml(g, (const char *)out, n);
	free(out);
	free(z.e);
	return err;
}

/* ------------------------------------------------------------------------- */
/* GPX                                                                       */
/* ------------------------------------------------------------------------- */

int geo_load_gpx(Geo *g, const char *data, size_t size)
{
	const int latin1 = is_latin1(data, size);
	int err = GEO_OK, open = 0, inside = 0;
	unsigned int group = 0;
	size_t name = 0;
	Xml x = {0};

	if (size >= 2 && ((unsigned char)data[0] >= 0xFE || !data[0] || !data[1]))
		return GEO_ERR_VARIANT; /* UTF-16 */
	g->geographic = 1;
	x.p = data;
	x.end = data + size;
	while (err == GEO_OK && xml_next(&x))
	{
		const int track = is(&x, "trk"), route = is(&x, "rte"), way = is(&x, "wpt");
		const int stop = is(&x, "trkpt") || is(&x, "rtept");
		if (!x.closing && (track || route || way))
		{
			if (open)
				geo_end(g);
			err = geo_begin(g, way ? GEO_POINTS : GEO_LINES);
			if (err == GEO_OK && !track)
				err = geo_ring(g);
			if (err != GEO_OK)
				break;
			open = 1;
			inside = 0;
			g->s[g->ns - 1].group = way ? 0 : group++;
		}
		if (!open)
			continue;
		if (!x.closing && is(&x, "trkseg"))
			err = geo_ring(g);
		else if (!x.closing && (way || stop))
		{
			double lon, lat;
			/* (a track without segments is not one, and seen) */
			if (g->nr == g->s[g->ns - 1].ring)
				err = geo_ring(g);
			if (err == GEO_OK && attr_number(&x, "lon", &lon) && attr_number(&x, "lat", &lat))
				err = geo_point(g, lon, lat);
			inside = stop && !x.empty;
		}
		else if (x.closing && stop)
			inside = 0;
		else if (!x.closing && !inside && is(&x, "name") && !g->s[g->ns - 1].name)
		{
			err = name_of(g, &x, latin1, &name);
			g->s[g->ns - 1].name = name;
		}
		if ((x.closing || x.empty) && (track || route || way))
		{
			geo_end(g);
			open = 0;
		}
	}
	if (err == GEO_OK && open)
		geo_end(g);
	return err;
}
