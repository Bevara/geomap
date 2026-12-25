/*
 *  GeoJSON (RFC 7946, and the 2008 version) - see geo.h. Features may follow
 *  one another without a collection (one per line, with or without the RS of
 *  RFC 8142). The colours are those of Mapbox's simplestyle.
 *
 *  Nothing is built in memory: an object's members are looked for where they
 *  are, since "type" may come after what it says how to read.
 */

#include <string.h>

#include "geo.h"

/* nested collections; each level reads its text again */
#define MAX_DEPTH 24

static const char *blank(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == 0x1E))
		p++;
	return p;
}

/* After the string that starts at p. */
static const char *after_string(const char *p, const char *end)
{
	for (p++; p < end && *p != '"'; p++)
		if (*p == '\\')
			p++;
	return p < end ? p + 1 : end;
}

/* After the value that starts at p. */
static const char *after_value(const char *p, const char *end)
{
	size_t depth = 0;
	while (p < end)
	{
		if (*p == '"')
			p = after_string(p, end);
		else
		{
			if (*p == '{' || *p == '[')
				depth++;
			else if (*p == '}' || *p == ']')
			{
				if (!depth)
					return p;
				depth--;
			}
			else if (!depth && (*p == ',' || *p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
				return p;
			p++;
		}
		if (!depth)
		{
			const char c = p[-1];
			if (c == '"' || c == '}' || c == ']')
				return p;
		}
	}
	return end;
}

/* One member after another: p is after the brace, then after each value. */
static int next_member(const char **p, const char *end, const char **key, size_t *klen, const char **value, const char **vend)
{
	const char *s = blank(*p, end);
	if (s < end && *s == ',')
		s = blank(s + 1, end);
	if (s >= end || *s != '"')
		return 0;
	*key = s + 1;
	s = after_string(s, end);
	*klen = (size_t)(s - *key) - (s > *key);
	s = blank(s, end);
	if (s >= end || *s != ':')
		return 0;
	*value = blank(s + 1, end);
	*vend = *p = after_value(*value, end);
	return *vend > *value;
}

static int is(const char *s, size_t len, const char *name) { return len == strlen(name) && memcmp(s, name, len) == 0; }

static int is_string(const char *v, const char *vend, const char *name) { return vend - v >= 2 && *v == '"' && is(v + 1, (size_t)(vend - v) - 2, name); }

/* The first two numbers of a position, or none. */
static int position(const char **p, const char *end, double *x, double *y)
{
	const char *s = blank(*p, end);
	int ok = 0;
	if (s < end && *s == '[')
	{
		s = blank(s + 1, end);
		if (geo_number(&s, end, x))
		{
			s = blank(s, end);
			if (s < end && *s == ',')
			{
				s = blank(s + 1, end);
				ok = geo_number(&s, end, y);
			}
		}
	}
	*p = after_value(blank(*p, end), end);
	return ok;
}

/* The items of an array: p goes from one to the next. */
static int next_item(const char **p, const char *end)
{
	const char *s = blank(*p, end);
	if (s < end && *s == ',')
		s = blank(s + 1, end);
	*p = s;
	return s < end && *s != ']';
}

static int positions(Geo *g, const char *p, const char *end)
{
	int err = geo_ring(g);
	if (p >= end || *p != '[')
		return err;
	for (p++; err == GEO_OK && next_item(&p, end); )
	{
		const char *was = p;
		double x, y;
		if (position(&p, end, &x, &y))
			err = geo_point(g, x, y);
		if (p == was)
			break;
	}
	return err;
}

/* The arrays of positions of p: depth 0 for one, 1 for an array of them. */
static int rings(Geo *g, const char *p, const char *end, int depth)
{
	int err = GEO_OK;
	if (!depth)
		return positions(g, p, end);
	if (p >= end || *p != '[')
		return GEO_OK;
	for (p++; err == GEO_OK && next_item(&p, end); )
	{
		const char *was = p, *next = after_value(p, end);
		err = positions(g, p, next);
		p = next;
		if (p == was)
			break;
	}
	return err;
}

static int shape(Geo *g, GeoKind kind, const char *p, const char *end, int depth)
{
	int err = geo_begin(g, kind);
	if (err == GEO_OK)
		err = rings(g, p, end, depth);
	if (err == GEO_OK)
		geo_end(g);
	return err;
}

static int geometry(Geo *g, const char *p, const char *end, int depth)
{
	const char *key, *v, *ve, *type = NULL, *type_end = NULL, *in = NULL, *in_end = NULL, *all = NULL, *all_end = NULL;
	size_t klen;
	int err = GEO_OK;
	if (depth > MAX_DEPTH || p >= end || *p != '{')
		return GEO_OK;
	for (p++; next_member(&p, end, &key, &klen, &v, &ve); )
		if (is(key, klen, "type"))
		{
			type = v;
			type_end = ve;
		}
		else if (is(key, klen, "coordinates"))
		{
			in = v;
			in_end = ve;
		}
		else if (is(key, klen, "geometries"))
		{
			all = v;
			all_end = ve;
		}
	if (!type)
		return GEO_OK;
	if (is_string(type, type_end, "GeometryCollection"))
	{
		if (!all || *all != '[')
			return GEO_OK;
		for (all++; err == GEO_OK && next_item(&all, all_end); )
		{
			const char *next = after_value(all, all_end);
			err = geometry(g, all, next, depth + 1);
			if (next == all)
				break;
			all = next;
		}
		return err;
	}
	if (!in)
		return GEO_OK;
	if (is_string(type, type_end, "Point"))
	{
		double x, y;
		if (!position(&in, in_end, &x, &y))
			return GEO_OK;
		err = geo_begin(g, GEO_POINTS);
		if (err == GEO_OK)
			err = geo_ring(g);
		if (err == GEO_OK)
			err = geo_point(g, x, y);
		if (err == GEO_OK)
			geo_end(g);
		return err;
	}
	if (is_string(type, type_end, "MultiPoint"))
		return shape(g, GEO_POINTS, in, in_end, 0);
	if (is_string(type, type_end, "LineString"))
		return shape(g, GEO_LINES, in, in_end, 0);
	if (is_string(type, type_end, "MultiLineString"))
		return shape(g, GEO_LINES, in, in_end, 1);
	if (is_string(type, type_end, "Polygon"))
		return shape(g, GEO_POLYGON, in, in_end, 1);
	if (is_string(type, type_end, "MultiPolygon") && *in == '[')
		for (in++; err == GEO_OK && next_item(&in, in_end); )
		{
			const char *next = after_value(in, in_end);
			err = shape(g, GEO_POLYGON, in, next, 1);
			if (next == in)
				break;
			in = next;
		}
	return err;
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

/* "#rgb" or "#rrggbb", the number sign being optional */
static int color(const char *v, const char *ve, unsigned char *c)
{
	int d[6], i, n;
	if (ve - v < 5 || *v != '"')
		return 0;
	v += v[1] == '#' ? 2 : 1;
	n = (int)(ve - 1 - v > 7 ? 7 : ve - 1 - v);
	if (n != 3 && n != 6)
		return 0;
	for (i = 0; i < n; i++)
		if ((d[i] = hex(v[i])) < 0)
			return 0;
	for (i = 0; i < 3; i++)
		c[i] = (unsigned char)(n == 3 ? d[i] * 17 : d[2 * i] * 16 + d[2 * i + 1]);
	return 1;
}

static int utf8(char *o, unsigned long c)
{
	if (c < 0x80) { o[0] = (char)c; return 1; }
	if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
	if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
	o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
	return 4;
}

static int code(const char *p, const char *end, unsigned long *c)
{
	int i, d;
	*c = 0;
	if (end - p < 4)
		return 0;
	for (i = 0; i < 4; i++, *c = *c * 16 + (unsigned long)d)
		if ((d = hex(p[i])) < 0)
			return 0;
	return 1;
}

static int string(Geo *g, const char *v, const char *ve, size_t *at)
{
	char out[256];
	size_t n = 0;
	*at = 0;
	if (ve - v < 2 || *v != '"')
		return GEO_OK;
	for (v++, ve--; v < ve && n < sizeof(out) - 4; v++)
	{
		unsigned long c, d;
		if (*v != '\\' || v + 1 >= ve)
		{
			out[n++] = *v;
			continue;
		}
		v++;
		if (*v == 'u' && code(v + 1, ve, &c))
		{
			v += 4;
			if (c >= 0xD800 && c < 0xDC00 && ve - v >= 7 && v[1] == '\\' && v[2] == 'u' && code(v + 3, ve, &d) && d >= 0xDC00 && d < 0xE000)
			{
				c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
				v += 6;
			}
			n += (size_t)utf8(out + n, c);
		}
		else
			out[n++] = *v == 'n' || *v == 't' || *v == 'r' ? ' ' : *v;
	}
	return geo_text(g, out, n, at);
}

/* The name and the colours, for the shapes from the given one on. */
static int properties(Geo *g, const char *p, const char *end, size_t from)
{
	static const char *const names[] = {"name", "NAME", "Name", "title", "nom", "NOM", "label"};
	const char *key, *v, *ve;
	size_t klen, i, name = 0, best = sizeof(names) / sizeof(names[0]);
	double line = 1, fill = 0.6, n;
	int err = GEO_OK;
	GeoStyle s;
	if (p >= end || *p != '{')
		return GEO_OK;
	memset(&s, 0, sizeof(s));
	for (p++; err == GEO_OK && next_member(&p, end, &key, &klen, &v, &ve); )
	{
		const char *q = v;
		if (*q == '"') /* numbers are at times written as text */
			q++;
		for (i = 0; i < best; i++)
			if (is(key, klen, names[i]))
			{
				size_t at;
				err = string(g, v, ve, &at);
				if (at)
				{
					name = at;
					best = i;
				}
			}
		if (is(key, klen, "stroke") && color(v, ve, s.line))
			s.has |= GEO_HAS_LINE;
		else if (is(key, klen, "fill") && color(v, ve, s.fill))
			s.has |= GEO_HAS_FILL;
		else if (is(key, klen, "marker-color") && color(v, ve, s.mark))
		{
			s.has |= GEO_HAS_MARK;
			s.mark[3] = 255;
		}
		else if (is(key, klen, "stroke-width") && geo_number(&q, ve, &n) && n >= 0 && n < 1000)
		{
			s.width = (float)n;
			s.has |= GEO_HAS_WIDTH;
		}
		else if (is(key, klen, "stroke-opacity") && geo_number(&q, ve, &n) && n >= 0 && n <= 1)
			line = n;
		else if (is(key, klen, "fill-opacity") && geo_number(&q, ve, &n) && n >= 0 && n <= 1)
			fill = n;
	}
	s.line[3] = (unsigned char)(line * 255 + 0.5);
	s.fill[3] = (unsigned char)(fill * 255 + 0.5);
	for (i = from; i < g->ns; i++)
	{
		g->s[i].name = name;
		g->s[i].style = s;
	}
	return err;
}

static int object(Geo *g, const char *p, const char *end, int depth)
{
	const char *start = p, *key, *v, *ve, *type = NULL, *type_end = NULL, *geo = NULL, *geo_end_ = NULL, *prop = NULL, *prop_end = NULL, *all = NULL, *all_end = NULL;
	const size_t from = g->ns;
	size_t klen;
	int err = GEO_OK;
	if (depth > MAX_DEPTH || p >= end || *p != '{')
		return GEO_OK;
	for (p++; next_member(&p, end, &key, &klen, &v, &ve); )
		if (is(key, klen, "type"))
		{
			type = v;
			type_end = ve;
		}
		else if (is(key, klen, "geometry"))
		{
			geo = v;
			geo_end_ = ve;
		}
		else if (is(key, klen, "properties"))
		{
			prop = v;
			prop_end = ve;
		}
		else if (is(key, klen, "features"))
		{
			all = v;
			all_end = ve;
		}
	if (type && is_string(type, type_end, "Topology"))
		return GEO_ERR_VARIANT;
	if (all && *all == '[')
	{
		for (all++; err == GEO_OK && next_item(&all, all_end); )
		{
			const char *next = after_value(all, all_end);
			err = object(g, all, next, depth + 1);
			if (next == all)
				break;
			all = next;
		}
		return err;
	}
	if (!geo)
		return geometry(g, start, end, depth);
	err = geometry(g, geo, geo_end_, depth);
	if (err == GEO_OK && prop && g->ns > from)
		err = properties(g, prop, prop_end, from);
	return err;
}

int geo_load_json(Geo *g, const char *data, size_t size)
{
	const char *p = data, *end = data + size;
	int err = GEO_OK;
	if (size >= 3 && memcmp(p, "\xEF\xBB\xBF", 3) == 0)
		p += 3;
	p = blank(p, end);
	if (p >= end || *p != '{')
		return GEO_ERR_BITSTREAM;
	while (err == GEO_OK && p < end && *p == '{')
	{
		const char *next = after_value(p, end);
		err = object(g, p, next, 0);
		p = blank(next, end);
	}
	return err;
}
