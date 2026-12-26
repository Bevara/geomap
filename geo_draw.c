/*
 *  The map - see geo.h.
 *
 *  Longitudes and latitudes are drawn in the projection of web maps (spherical
 *  Mercator), anything else as it is. There is no map underneath: a grid with
 *  its coordinates, and a scale, say where and how large it is.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "geo.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STBTT_assert(x) ((void)0)
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb/stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

extern const unsigned char geo_font[];

#define PI 3.14159265358979323846
#define MAX_LAT 85.0511287798066
#define MARGIN 40.0
/* pixels a picture may touch: beyond, the rest of the shapes is left out
 * rather than the page kept waiting */
#define MAX_WORK 1e9

typedef struct
{
	unsigned int w, h;
	unsigned char *rgb;
	float *a;            /* (w + 2) x h: a coverage, or what it is the sum of */
	int *lo, *hi;        /* the part of each row in use, lo > hi if none */
	int top, bottom;
	double work;
	stbtt_fontinfo font;
	unsigned char *taken; /* by a text or a mark, in cells of 2 x 2 pixels */
} Canvas;

static double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static void touch(Canvas *c, int y, int x0, int x1)
{
	if (x0 < c->lo[y])
		c->lo[y] = x0;
	if (x1 > c->hi[y])
		c->hi[y] = x1;
	if (y < c->top)
		c->top = y;
	if (y > c->bottom)
		c->bottom = y;
}

static void blend(unsigned char *p, const unsigned char *color, float a)
{
	int k;
	a *= color[3] / 255.0f;
	for (k = 0; k < 3; k++)
		p[k] = (unsigned char)(p[k] + (color[k] - p[k]) * a + 0.5f);
}

/* Paints the coverage and clears it. A sum is one of signed areas along the
 * row; folded, it is the even-odd rule. */
static void paint(Canvas *c, const unsigned char *color, int sum)
{
	int x, y;
	for (y = c->top; y <= c->bottom; y++)
	{
		float *a = c->a + (size_t)y * (c->w + 2), s = 0;
		unsigned char *p = c->rgb + (size_t)y * c->w * 3;
		for (x = c->lo[y]; x <= c->hi[y]; x++)
		{
			float v = a[x];
			a[x] = 0;
			if (sum)
			{
				s += v;
				v = fabsf(s);
				v = fmodf(v, 2);
				if (v > 1)
					v = 2 - v;
			}
			if (v > 0.002f && x < (int)c->w && color[3])
				blend(p + x * 3, color, v);
		}
		if (c->lo[y] <= c->hi[y])
			c->work += c->hi[y] - c->lo[y] + 1;
		c->lo[y] = (int)c->w + 2;
		c->hi[y] = -1;
	}
	c->top = (int)c->h;
	c->bottom = -1;
}

/* The signed area at the right of an edge, pixel by pixel. */
static void edge(Canvas *c, GeoPoint p, GeoPoint q)
{
	double dir = 1, slope, x;
	int y, last;
	if (p.y == q.y)
		return;
	if (p.y > q.y)
	{
		const GeoPoint t = p;
		p = q;
		q = t;
		dir = -1;
	}
	slope = (q.x - p.x) / (q.y - p.y);
	x = p.x;
	last = (int)ceil(q.y);
	c->work += fabs(q.x - p.x) + (q.y - p.y);
	for (y = (int)p.y; y < last && y < (int)c->h; y++)
	{
		float *a = c->a + (size_t)y * (c->w + 2);
		const double y0 = p.y > y ? p.y : y, y1 = q.y < y + 1 ? q.y : y + 1;
		const double dy = y1 - y0, d = dy * dir;
		const double next = clamp(p.x + (y1 - p.y) * slope, p.x < q.x ? p.x : q.x, p.x < q.x ? q.x : p.x);
		const double l = x < next ? x : next, r = x < next ? next : x;
		const int i0 = (int)l, i1 = (int)ceil(r);
		if (i1 <= i0 + 1)
		{
			const double m = (l + r) * 0.5 - i0;
			a[i0] += (float)(d - d * m);
			a[i0 + 1] += (float)(d * m);
			touch(c, y, i0, i0 + 1);
		}
		else
		{
			const double s = 1 / (r - l), f0 = l - i0, a0 = 0.5 * s * (1 - f0) * (1 - f0);
			const double f1 = r - i1 + 1, am = 0.5 * s * f1 * f1;
			int i;
			a[i0] += (float)(d * a0);
			if (i1 == i0 + 2)
				a[i0 + 1] += (float)(d * (1 - a0 - am));
			else
			{
				const double a1 = s * (1.5 - f0), a2 = a1 + (i1 - i0 - 3) * s;
				a[i0 + 1] += (float)(d * (a1 - a0));
				for (i = i0 + 2; i < i1 - 1; i++)
					a[i] += (float)(d * s);
				a[i1 - 1] += (float)(d * (1 - a2 - am));
			}
			a[i1] += (float)(d * am);
			touch(c, y, i0, i1);
		}
		x = next;
	}
}

/* An edge that may leave the picture: beyond the left side it counts as if along
 * it, and beyond the others it does not. */
static void edge_in(Canvas *c, GeoPoint p, GeoPoint q)
{
	const double w = c->w, h = c->h;
	GeoPoint m;
	int i;
	if ((p.y <= 0 && q.y <= 0) || (p.y >= h && q.y >= h) || p.y == q.y)
		return;
	if (p.y < 0 || q.y < 0 || p.y > h || q.y > h)
	{
		GeoPoint *o = p.y < 0 || p.y > h ? &p : &q;
		const double y = o->y < 0 ? 0 : h;
		o->x = p.x + (q.x - p.x) * ((y - p.y) / (q.y - p.y));
		o->y = y;
		edge_in(c, p, q);
		return;
	}
	for (i = 0; i < 2; i++)
	{
		const double x = i ? w : 0;
		if ((p.x < x && q.x > x) || (p.x > x && q.x < x))
		{
			m.x = x;
			m.y = clamp(p.y + (q.y - p.y) * ((x - p.x) / (q.x - p.x)), p.y < q.y ? p.y : q.y, p.y < q.y ? q.y : p.y);
			edge_in(c, p, m);
			edge_in(c, m, q);
			return;
		}
	}
	p.x = clamp(p.x, 0, w);
	q.x = clamp(q.x, 0, w);
	edge(c, p, q);
}

/* A segment with round ends: the largest coverage is kept, so that the segments
 * of a line join without showing. */
static void segment(Canvas *c, GeoPoint p, GeoPoint q, double width)
{
	const double r = width / 2, reach = r + 1, dx = q.x - p.x, dy = q.y - p.y, l2 = dx * dx + dy * dy;
	const double most = width < 1 ? width : 1;
	int x, y, y0 = (int)floor((p.y < q.y ? p.y : q.y) - reach), y1 = (int)ceil((p.y < q.y ? q.y : p.y) + reach);
	if (y0 < 0)
		y0 = 0;
	if (y1 >= (int)c->h)
		y1 = (int)c->h - 1;
	for (y = y0; y <= y1; y++)
	{
		const double cy = y + 0.5;
		double t0 = 0, t1 = 1, xa, xb;
		float *a = c->a + (size_t)y * (c->w + 2);
		int x0, x1;
		if (fabs(dy) > 1e-9)
		{
			t0 = clamp((cy - reach - p.y) / dy, 0, 1);
			t1 = clamp((cy + reach - p.y) / dy, 0, 1);
		}
		xa = p.x + dx * t0;
		xb = p.x + dx * t1;
		x0 = (int)floor((xa < xb ? xa : xb) - reach);
		x1 = (int)ceil((xa < xb ? xb : xa) + reach);
		if (x0 < 0)
			x0 = 0;
		if (x1 >= (int)c->w)
			x1 = (int)c->w - 1;
		if (x0 > x1)
			continue;
		c->work += x1 - x0 + 1;
		for (x = x0; x <= x1; x++)
		{
			const double ex = x + 0.5 - p.x, ey = cy - p.y, t = l2 > 0 ? clamp((ex * dx + ey * dy) / l2, 0, 1) : 0;
			const double ux = ex - t * dx, uy = ey - t * dy;
			const float v = (float)clamp(r + 0.5 - sqrt(ux * ux + uy * uy), 0, most);
			if (v > a[x])
				a[x] = v;
		}
		touch(c, y, x0, x1);
	}
}

/* ------------------------------------------------------------------------- */
/* Texts                                                                     */
/* ------------------------------------------------------------------------- */

static int next_char(const char **s)
{
	const unsigned char *p = (const unsigned char *)*s;
	int c = *p++, n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
	if (n)
		c &= 0x3F >> n;
	for (; n && (*p & 0xC0) == 0x80; n--)
		c = c << 6 | (*p++ & 0x3F);
	*s = (const char *)p;
	return n ? 0xFFFD : c;
}

/* Its width, or 0 when the font lacks one of its characters. */
static double text_width(const Canvas *c, const char *s, double size)
{
	const double k = stbtt_ScaleForMappingEmToPixels(&c->font, (float)size);
	double w = 0;
	while (*s)
	{
		int adv, lsb;
		const int g = stbtt_FindGlyphIndex(&c->font, next_char(&s));
		if (!g)
			return 0;
		stbtt_GetGlyphHMetrics(&c->font, g, &adv, &lsb);
		w += adv * k;
	}
	return w;
}

/* x, y: the left end of the base line. A light edge keeps it readable. */
static void text(Canvas *c, const char *s, double x, double y, double size, const unsigned char *color)
{
	static const unsigned char light[4] = {255, 255, 255, 215};
	const float k = stbtt_ScaleForMappingEmToPixels(&c->font, (float)size);
	const int w = (int)text_width(c, s, size) + 8, h = (int)(size * 1.6) + 6, x0 = (int)floor(x) - 3, y0 = (int)floor(y) - (int)(size * 1.1) - 3;
	unsigned char *m = calloc((size_t)w * (size_t)h, 1);
	double at = x - x0;
	int i, j, u, v;
	if (!m)
		return;
	while (*s)
	{
		int adv, lsb, gw, gh, gx, gy;
		const int g = stbtt_FindGlyphIndex(&c->font, next_char(&s));
		const float fx = (float)(at - floor(at)), fy = (float)(y - floor(y));
		unsigned char *b = stbtt_GetGlyphBitmapSubpixel(&c->font, k, k, fx, fy, g, &gw, &gh, &gx, &gy);
		for (j = 0; b && j < gh; j++)
			for (i = 0; i < gw; i++)
			{
				const int px = (int)floor(at) + gx + i, py = (int)floor(y) - y0 + gy + j;
				if (px >= 0 && py >= 0 && px < w && py < h && b[j * gw + i] > m[py * w + px])
					m[py * w + px] = b[j * gw + i];
			}
		stbtt_FreeBitmap(b, NULL);
		stbtt_GetGlyphHMetrics(&c->font, g, &adv, &lsb);
		at += adv * k;
	}
	for (j = 0; j < h; j++)
		for (i = 0; i < w; i++)
		{
			const int px = x0 + i, py = y0 + j;
			int near = 0;
			unsigned char *p;
			if (px < 0 || py < 0 || px >= (int)c->w || py >= (int)c->h)
				continue;
			for (v = -2; v <= 2; v++)
				for (u = -2; u <= 2; u++)
					if (u * u + v * v < 7 && i + u >= 0 && i + u < w && j + v >= 0 && j + v < h && m[(j + v) * w + i + u] > near)
						near = m[(j + v) * w + i + u];
			p = c->rgb + ((size_t)py * c->w + (size_t)px) * 3;
			if (near)
				blend(p, light, near / 255.0f);
			if (m[j * w + i])
				blend(p, color, m[j * w + i] / 255.0f);
		}
	free(m);
}

/* Marks a rectangle as taken; with a check, only if it is free and whole. */
static int reserve(Canvas *c, double x0, double y0, double x1, double y1, int check)
{
	const int w = (int)c->w / 2, h = (int)c->h / 2;
	int x, y, a, b, d, e;
	if (check && (x0 < 2 || y0 < 2 || x1 > c->w - 2.0 || y1 > c->h - 2.0))
		return 0;
	a = (int)clamp(floor(x0 / 2), 0, w);
	b = (int)clamp(floor(y0 / 2), 0, h);
	d = (int)clamp(ceil(x1 / 2), 0, w);
	e = (int)clamp(ceil(y1 / 2), 0, h);
	for (y = b; y < e && check; y++)
		for (x = a; x < d; x++)
			if (c->taken[y * w + x])
				return 0;
	for (y = b; y < e; y++)
		for (x = a; x < d; x++)
			c->taken[y * w + x] = 1;
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Where it is                                                               */
/* ------------------------------------------------------------------------- */

/* A line that crosses the 180th meridian goes on past it, instead of crossing
 * the whole map back. A polygon around a pole cannot: it stays as it is. */
static void unwrap(Geo *g, const GeoRing *r, GeoKind kind)
{
	GeoPoint *p = g->p + r->first;
	double shift = 0;
	size_t i;
	const int closed = kind == GEO_POLYGON || (p[0].x == p[r->count - 1].x && p[0].y == p[r->count - 1].y);
	if (kind == GEO_POINTS)
		return;
	for (i = 1; i < r->count; i++)
	{
		const double d = p[i].x - p[i - 1].x;
		if (d > 180)
			shift -= 360;
		else if (d < -180)
			shift += 360;
	}
	if (shift != 0 && closed)
		return;
	shift = 0;
	for (i = 1; i < r->count; i++)
	{
		const double d = p[i].x + shift - p[i - 1].x;
		if (d > 180)
			shift -= 360;
		else if (d < -180)
			shift += 360;
		p[i].x += shift;
	}
}

typedef struct { double lo, hi; } Span;

static int by_lo(const void *a, const void *b)
{
	const double x = ((const Span *)a)->lo, y = ((const Span *)b)->lo;
	return x < y ? -1 : x > y;
}

/* Shapes on both sides of the 180th meridian (Fiji, or Russia) are brought
 * together: the map is cut where the widest empty strip is. */
static int recentre(Geo *g)
{
	Span *s, *t;
	size_t n = 0, i, k, pts;
	double lo = 1e300, hi = -1e300, reach, gap = 0, cut = 0;
	for (i = 0, pts = 0; i < g->ns; i++)
		pts += g->s[i].kind == GEO_POINTS ? g->r[g->s[i].ring].count : g->s[i].nrings;
	s = malloc((pts + 1) * sizeof(*s));
	if (!s)
		return GEO_ERR_MEMORY;
	for (i = 0; i < g->ns; i++)
		for (k = 0; k < g->s[i].nrings; k++)
		{
			const GeoRing *r = &g->r[g->s[i].ring + k];
			const GeoPoint *p = g->p + r->first;
			size_t j;
			t = NULL;
			for (j = 0; j < r->count; j++)
			{
				if (!t || g->s[i].kind == GEO_POINTS)
				{
					if (n == pts)
						break;
					t = &s[n++];
					t->lo = t->hi = p[j].x;
				}
				if (p[j].x < t->lo)
					t->lo = p[j].x;
				if (p[j].x > t->hi)
					t->hi = p[j].x;
			}
			if (t && t->lo < lo)
				lo = t->lo;
		}
	for (i = 0; i < n; i++)
	{
		if (s[i].lo < lo)
			lo = s[i].lo;
		if (s[i].hi > hi)
			hi = s[i].hi;
	}
	if (hi - lo > 180)
	{
		for (i = 0; i < n; i++)
		{
			const double turn = 360 * floor((s[i].lo + 180) / 360);
			s[i].lo -= turn;
			s[i].hi -= turn;
		}
		qsort(s, n, sizeof(*s), by_lo);
		reach = s[0].hi;
		for (i = 1; i < n; i++)
		{
			if (s[i].lo - reach > gap)
			{
				gap = s[i].lo - reach;
				cut = s[i].lo;
			}
			if (s[i].hi > reach)
				reach = s[i].hi;
		}
		/* (a map of the whole world stays as it is known) */
		if (gap > 90 && gap > s[0].lo + 360 - reach)
			for (i = 0; i < g->ns; i++)
				for (k = 0; k < g->s[i].nrings; k++)
				{
					const GeoRing *r = &g->r[g->s[i].ring + k];
					GeoPoint *p = g->p + r->first;
					double least = 1e300, turn;
					size_t j;
					for (j = 0; j < r->count; j++)
					{
						if (g->s[i].kind == GEO_POINTS)
							p[j].x -= 360 * floor((p[j].x - cut + 1e-9) / 360);
						else if (p[j].x < least)
							least = p[j].x;
					}
					if (g->s[i].kind == GEO_POINTS)
						continue;
					turn = 360 * floor((least - cut + 1e-9) / 360);
					for (j = 0; j < r->count; j++)
						p[j].x -= turn;
				}
	}
	free(s);
	return GEO_OK;
}

static double mercator(double lat)
{
	return log(tan(PI / 4 + clamp(lat, -MAX_LAT, MAX_LAT) * PI / 360)) * 180 / PI;
}

static double latitude(double y) { return atan(exp(y * PI / 180)) * 360 / PI - 90; }

/* 1, 2 or 5 times a power of ten, at least v */
static double nice(double v)
{
	const double e = pow(10, floor(log10(v)));
	return v <= e ? e : v <= 2 * e ? 2 * e : v <= 5 * e ? 5 * e : 10 * e;
}

/* ------------------------------------------------------------------------- */
/* The map                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct { double x, y, k; int geographic; } View; /* top left corner, pixels per unit */

static GeoPoint place(const View *v, GeoPoint p)
{
	GeoPoint q;
	q.x = (p.x - v->x) * v->k;
	q.y = (v->y - p.y) * v->k;
	return q;
}

static void label(char *out, size_t size, double v, double step, const View *view, int north)
{
	int digits = step < 1 ? (int)ceil(-log10(step) - 1e-9) : 0;
	double a = v;
	const char *side = "";
	if (digits > 9)
		digits = 9;
	if (view->geographic)
	{
		if (!north)
			a -= 360 * floor((a + 180) / 360);
		if (!north && a == -180)
			a = 180;
		side = fabs(a) < step / 2 || (!north && fabs(a) == 180) ? "" : north ? (a > 0 ? "N" : "S") : a > 0 ? "E" : "W";
		a = fabs(a);
	}
	if (fabs(a) < step / 2)
		a = 0;
	snprintf(out, size, "%.*f%s%s", digits, a, view->geographic ? "\xC2\xB0" : "", side);
}

static void grid(Canvas *c, const View *v, int faint)
{
	const unsigned char line[4] = {120, 130, 140, faint ? 34 : 70};
	static const unsigned char ink[4] = {95, 102, 110, 255};
	const double across = c->w / v->k, step = v->geographic && across > 100 ? (across > 200 ? 30 : 20) : nice(across / 8);
	const double left = v->geographic && across > 360 ? v->x + (across - 360) / 2 : v->x, right = v->geographic && across > 360 ? left + 360 : v->x + across;
	char s[64];
	double at;
	int i;
	GeoPoint p, q;
	const double first = ceil(left / step - 1e-9);
	for (i = 0; i < 40 && (at = (first + i) * step) <= right + step * 1e-9; i++)
	{
		p.x = q.x = (at - v->x) * v->k;
		p.y = 0;
		q.y = c->h;
		if (v->geographic)
		{
			p.y = clamp((v->y - mercator(90)) * v->k, 0, c->h);
			q.y = clamp((v->y - mercator(-90)) * v->k, 0, c->h);
		}
		segment(c, p, q, 1);
		paint(c, line, 0);
		label(s, sizeof(s), at, step, v, 0);
		{
			const double w = text_width(c, s, 11), x = p.x - w / 2;
			if (reserve(c, x - 3, c->h - 18.0, x + w + 3, c->h - 3.0, 1))
				text(c, s, x, c->h - 7.0, 11, ink);
		}
	}
	at = v->y - c->h / v->k; /* the bottom */
	for (i = 0; i < 60; i++)
	{
		double y;
		if (v->geographic)
		{
			const double from = ceil(latitude(at) / step - 1e-9), lat = (from + i) * step;
			if (lat > latitude(v->y) || lat > MAX_LAT)
				break;
			y = lat;
			p.y = (v->y - mercator(lat)) * v->k;
		}
		else
		{
			y = (ceil(at / step - 1e-9) + i) * step;
			if (y > v->y)
				break;
			p.y = (v->y - y) * v->k;
		}
		q.y = p.y;
		p.x = (left - v->x) * v->k;
		q.x = (right - v->x) * v->k;
		segment(c, p, q, 1);
		paint(c, line, 0);
		label(s, sizeof(s), y, step, v, 1);
		if (reserve(c, 4, p.y - 9, 8 + text_width(c, s, 11), p.y + 6, 1))
			text(c, s, 6, p.y + 4, 11, ink);
	}
}

static void scale_bar(Canvas *c, const View *v)
{
	static const unsigned char ink[4] = {60, 64, 70, 255}, light[4] = {255, 255, 255, 215};
	const double lat = latitude(v->y - c->h / v->k / 2), metres = 111319.49079327358 * cos(lat * PI / 180) / v->k;
	double len, w;
	char s[32];
	GeoPoint p[4];
	int i, pass;
	if (!v->geographic || c->w / v->k > 60 || !(metres > 0))
		return;
	len = nice(metres * 70);
	if (len >= 1000)
		snprintf(s, sizeof(s), "%.0f km", len / 1000);
	else if (len >= 1)
		snprintf(s, sizeof(s), "%.0f m", len);
	else
		return;
	w = len / metres;
	p[1].x = c->w - 14 - w;
	p[2].x = c->w - 14;
	p[0].x = p[1].x;
	p[3].x = p[2].x;
	p[1].y = p[2].y = c->h - 28.0;
	p[0].y = p[3].y = c->h - 34.0;
	for (pass = 0; pass < 2; pass++)
	{
		for (i = 0; i < 3; i++)
			segment(c, p[i], p[i + 1], pass ? 1.6 : 4.5);
		paint(c, pass ? ink : light, 0);
	}
	reserve(c, p[1].x - 4, c->h - 52.0, p[2].x + 4, c->h - 22.0, 0);
	text(c, s, p[1].x + (w - text_width(c, s, 12)) / 2, c->h - 38.0, 12, ink);
}

/* The points of a ring in pixels, without those too close to be seen. */
static size_t outline(const Geo *g, const View *v, const GeoRing *r, GeoPoint *out)
{
	const GeoPoint *p = g->p + r->first;
	size_t i, n = 0;
	for (i = 0; i < r->count; i++)
	{
		const GeoPoint q = place(v, p[i]);
		if (n && i + 1 < r->count && fabs(q.x - out[n - 1].x) < 0.3 && fabs(q.y - out[n - 1].y) < 0.3)
			continue;
		out[n++] = q;
	}
	return n;
}

static int is_light(const unsigned char *c) { return c[0] * 0.299 + c[1] * 0.587 + c[2] * 0.114 > 200; }

static void lines(Canvas *c, const Geo *g, const View *v, const GeoShape *s, GeoPoint *tmp, double width, const unsigned char *color)
{
	size_t k, i, n;
	for (k = 0; k < s->nrings && c->work < MAX_WORK; k++)
	{
		n = outline(g, v, &g->r[s->ring + k], tmp);
		for (i = 1; i < n; i++)
			segment(c, tmp[i - 1], tmp[i], width);
		if (s->kind == GEO_POLYGON && n > 2)
			segment(c, tmp[n - 1], tmp[0], width);
	}
	paint(c, color, 0);
}

static void draw_lines(Canvas *c, const Geo *g, const View *v, const GeoShape *s, GeoPoint *tmp, double width, const unsigned char *color)
{
	if (!color[3] || !(width > 0))
		return;
	if (width > 60)
		width = 60;
	/* what is meant for a satellite picture: white, yellow */
	if (!g->tiles && is_light(color))
	{
		const unsigned char edge[4] = {90, 96, 104, (unsigned char)(color[3] * 0.8)};
		lines(c, g, v, s, tmp, width + 1.6, edge);
	}
	lines(c, g, v, s, tmp, width, color);
}

static const unsigned char blue[4] = {43, 108, 176, 255}, red[4] = {204, 51, 51, 255};
static const unsigned char palette[8][4] = {{43, 108, 176, 255}, {204, 51, 51, 255}, {46, 139, 87, 255}, {221, 119, 17, 255},
                                            {128, 70, 176, 255}, {0, 139, 150, 255}, {190, 60, 130, 255}, {120, 100, 40, 255}};

static void draw_polygon(Canvas *c, const Geo *g, const View *v, const GeoShape *s, GeoPoint *tmp)
{
	unsigned char fill[4], line[4];
	size_t k, i, n;
	memcpy(line, s->style.has & GEO_HAS_LINE ? s->style.line : s->style.has & GEO_HAS_FILL ? s->style.fill : blue, 4);
	memcpy(fill, s->style.has & GEO_HAS_FILL ? s->style.fill : line, 4);
	if (!(s->style.has & GEO_HAS_FILL))
		fill[3] = 64;
	if (!(s->style.has & GEO_HAS_LINE))
		line[3] = 255;
	if (!s->style.no_fill && fill[3])
	{
		for (k = 0; k < s->nrings && c->work < MAX_WORK; k++)
		{
			n = outline(g, v, &g->r[s->ring + k], tmp);
			for (i = 0; i < n; i++)
				(g->tiles ? edge_in : edge)(c, tmp[i], tmp[i + 1 < n ? i + 1 : 0]);
		}
		paint(c, fill, 1);
	}
	if (!s->style.no_line)
		draw_lines(c, g, v, s, tmp, s->style.has & GEO_HAS_WIDTH ? s->style.width : 1, line);
}

static void dot(Canvas *c, GeoPoint p, double radius, const unsigned char *color)
{
	static const unsigned char white[4] = {255, 255, 255, 255};
	if (radius > 2)
	{
		segment(c, p, p, radius * 2 + 3);
		paint(c, white, 0);
	}
	segment(c, p, p, radius * 2);
	paint(c, color, 0);
	reserve(c, p.x - radius, p.y - radius, p.x + radius, p.y + radius, 0);
}

static void draw_points(Canvas *c, const Geo *g, const View *v, const GeoShape *s, double radius)
{
	const GeoRing *r = &g->r[s->ring];
	const unsigned char *m = s->style.mark;
	size_t i;
	/* in KML, white leaves the colours of the icon as they are */
	const unsigned char *color = s->style.has & GEO_HAS_MARK && m[3] && (m[0] < 250 || m[1] < 250 || m[2] < 250) ? m : red;
	for (i = 0; i < r->count && c->work < MAX_WORK; i++)
		dot(c, place(v, g->p[r->first + i]), radius, color);
}

/* Among a few shapes, one too small to be seen is marked by a dot. */
static int too_small(const Geo *g, const View *v, const GeoShape *s, GeoPoint *at)
{
	const GeoRing *r = &g->r[s->ring], *last = &g->r[s->ring + s->nrings - 1];
	GeoPoint lo = g->p[r->first], hi = lo;
	size_t i;
	if (g->tiles || g->ns > 200)
		return 0;
	for (i = r->first; i < last->first + last->count; i++)
	{
		lo.x = g->p[i].x < lo.x ? g->p[i].x : lo.x;
		lo.y = g->p[i].y < lo.y ? g->p[i].y : lo.y;
		hi.x = g->p[i].x > hi.x ? g->p[i].x : hi.x;
		hi.y = g->p[i].y > hi.y ? g->p[i].y : hi.y;
	}
	if ((hi.x - lo.x) * v->k > 4 || (hi.y - lo.y) * v->k > 4)
		return 0;
	lo.x = (lo.x + hi.x) / 2;
	lo.y = (lo.y + hi.y) / 2;
	*at = place(v, lo);
	return 1;
}

/* Beside a point: on one side or the other, above or below. */
static void name_point(Canvas *c, const char *s, GeoPoint p, double radius)
{
	static const unsigned char ink[4] = {35, 38, 42, 255};
	const double w = text_width(c, s, 12), d = radius + 4;
	const double at[4][2] = {{p.x + d, p.y + 4}, {p.x - d - w, p.y + 4}, {p.x - w / 2, p.y - d - 1}, {p.x - w / 2, p.y + d + 9}};
	int i;
	if (!(w > 0))
		return;
	for (i = 0; i < 4; i++)
		if (reserve(c, at[i][0] - 2, at[i][1] - 11, at[i][0] + w + 2, at[i][1] + 4, 1))
		{
			text(c, s, at[i][0], at[i][1], 12, ink);
			return;
		}
}

/* The area of a ring in pixels, its middle and its size. */
static double measure(const GeoPoint *p, size_t n, GeoPoint *middle, double *w, double *h)
{
	double a = 0, x = 0, y = 0, x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
	size_t i;
	for (i = 0; i < n; i++)
	{
		const GeoPoint *q = &p[i + 1 < n ? i + 1 : 0];
		const double t = (p[i].x - p[0].x) * (q->y - p[0].y) - (q->x - p[0].x) * (p[i].y - p[0].y);
		a += t;
		x += t * (p[i].x + q->x - 2 * p[0].x);
		y += t * (p[i].y + q->y - 2 * p[0].y);
		x0 = p[i].x < x0 ? p[i].x : x0;
		x1 = p[i].x > x1 ? p[i].x : x1;
		y0 = p[i].y < y0 ? p[i].y : y0;
		y1 = p[i].y > y1 ? p[i].y : y1;
	}
	*w = x1 - x0;
	*h = y1 - y0;
	middle->x = fabs(a) > 1e-9 ? p[0].x + x / (3 * a) : (x0 + x1) / 2;
	middle->y = fabs(a) > 1e-9 ? p[0].y + y / (3 * a) : (y0 + y1) / 2;
	return fabs(a) / 2;
}

/* The points of tiles come with the size of their name, those that matter most
 * first; one without a mark has its name on it. */
static void name_places(Canvas *c, const Geo *g, const View *v)
{
	static const unsigned char ink[4] = {48, 52, 58, 255}, soft[4] = {92, 98, 106, 255}, wet[4] = {60, 98, 140, 255};
	static const unsigned char dark[4] = {70, 74, 80, 255}, white[4] = {255, 255, 255, 255};
	size_t i, k, tried = 0, kept = 0;
	size_t *seen = malloc(400 * sizeof(*seen));
	for (i = 0; seen && i < g->ns && tried < 4000 && kept < 400; i++)
	{
		const GeoShape *s = &g->s[i];
		const unsigned char *color = s->style.has & GEO_HAS_FILL ? wet : s->style.width >= 12 ? ink : soft;
		const char *t = g->text + s->name;
		GeoPoint p;
		double w;
		int free_ = 0;
		if (s->kind != GEO_POINTS || !s->name)
			continue;
		p = place(v, g->p[g->r[s->ring].first]);
		w = text_width(c, t, s->style.width);
		if (!(w > 0) || p.x < 0 || p.y < 0 || p.x > c->w || p.y > c->h)
			continue;
		tried++;
		/* what is in two tiles is named once */
		for (k = 0; k < kept && strcmp(g->text + seen[k], t); k++)
			;
		if (k < kept)
			continue;
		if (s->style.no_line)
		{
			p.x -= w / 2;
			free_ = reserve(c, p.x - 4, p.y - s->style.width, p.x + w + 4, p.y + 5, 1);
		}
		else if ((free_ = reserve(c, p.x - 5, p.y - s->style.width, p.x + w + 9, p.y + 6, 1)))
		{
			segment(c, p, p, 6);
			paint(c, white, 0);
			segment(c, p, p, 4);
			paint(c, dark, 0);
			p.x += 5;
		}
		if (!free_)
			continue;
		text(c, t, p.x, p.y + s->style.width * 0.35, s->style.width, color);
		seen[kept++] = s->name;
	}
	free(seen);
}

static void lay(Canvas *c, const unsigned char *under)
{
	size_t i;
	for (i = 0; i < (size_t)c->w * c->h; i++)
		if (under[i * 4 + 3])
			blend(c->rgb + i * 3, under + i * 4, 1);
}

static void names(Canvas *c, const Geo *g, const View *v, GeoPoint *tmp, double radius)
{
	static const unsigned char ink[4] = {35, 38, 42, 255};
	size_t i, j, k, n, tried = 0;
	/* points first: a surface or a line has room elsewhere */
	for (i = 0; i < g->ns && tried < 3000; i++)
		if (g->s[i].name && !g->s[i].hidden && g->s[i].kind == GEO_POINTS)
		{
			tried++;
			name_point(c, g->text + g->s[i].name, place(v, g->p[g->r[g->s[i].ring].first]), radius);
		}
	for (i = 0; i < g->ns && tried < 6000; i++)
	{
		GeoPoint at;
		if (g->s[i].name && !g->s[i].hidden && g->s[i].kind != GEO_POINTS && too_small(g, v, &g->s[i], &at))
		{
			tried++;
			name_point(c, g->text + g->s[i].name, at, 3);
		}
	}
	for (i = 0; i < g->ns && tried < 6000; i = j)
	{
		/* the shapes of one feature have one name: on the largest of them */
		double best = 0, bw = 0, bh = 0;
		GeoPoint at = {0, 0};
		const size_t name = g->s[i].name;
		for (j = i; j < g->ns && (j == i || (name && g->s[j].name == name)); j++)
		{
			const GeoShape *s = &g->s[j];
			if (!name || s->hidden || s->kind == GEO_POINTS)
				continue;
			for (k = 0; k < (s->kind == GEO_POLYGON ? 1 : s->nrings); k++)
			{
				GeoPoint m;
				double a, w, h;
				n = outline(g, v, &g->r[s->ring + k], tmp);
				a = measure(tmp, n, &m, &w, &h);
				if (s->kind == GEO_LINES)
				{
					m = tmp[n / 2];
					a = w + h;
				}
				if (a > best)
				{
					best = a;
					at = m;
					bw = w;
					bh = h;
				}
			}
		}
		if (best > 0)
		{
			const char *s = g->text + name;
			tried++;
			if (g->s[i].kind == GEO_POLYGON)
			{
				const double w = text_width(c, s, 12);
				if (w > 0 && w < bw * 0.95 && bh > 14 && reserve(c, at.x - w / 2 - 2, at.y - 8, at.x + w / 2 + 2, at.y + 8, 1))
					text(c, s, at.x - w / 2, at.y + 4, 12, ink);
			}
			else if (bw + bh > 60)
				name_point(c, s, at, 3);
		}
	}
}

int geo_draw(Geo *g, unsigned int width, unsigned int height, unsigned char *rgb)
{
	Canvas *c;
	View v;
	GeoPoint lo = {1e300, 1e300}, hi = {-1e300, -1e300}, *tmp = NULL;
	size_t i, k, most = 1, marks = 0;
	double least, radius;
	int err = GEO_OK, pass;

	if (width < 100 || height < 100 || (!g->ns && !g->under))
		return GEO_ERR_EMPTY;
	v.geographic = 1;
	for (i = 0; !g->tiles && i < g->np && v.geographic; i++)
		v.geographic = fabs(g->p[i].x) <= 360.001 && fabs(g->p[i].y) <= 90.001;
	if (!v.geographic && g->geographic)
	{
		/* one wrong point of a track does not change what the others are */
		for (i = 0; i < g->np; i++)
		{
			g->p[i].x = clamp(g->p[i].x, -360, 360);
			g->p[i].y = clamp(g->p[i].y, -90, 90);
		}
		v.geographic = 1;
	}
	if (v.geographic && !g->tiles)
	{
		for (i = 0; i < g->ns; i++)
			for (k = 0; k < g->s[i].nrings; k++)
				unwrap(g, &g->r[g->s[i].ring + k], g->s[i].kind);
		err = recentre(g);
		if (err != GEO_OK)
			return err;
		for (i = 0; i < g->np; i++)
			g->p[i].y = mercator(g->p[i].y);
	}
	for (i = 0; i < g->ns; i++)
		for (k = 0; k < g->s[i].nrings; k++)
		{
			const GeoRing *r = &g->r[g->s[i].ring + k];
			size_t j;
			if (r->count > most)
				most = r->count;
			if (g->s[i].hidden)
				continue;
			if (g->s[i].kind == GEO_POINTS)
				marks += r->count;
			for (j = r->first; j < r->first + r->count; j++)
			{
				lo.x = g->p[j].x < lo.x ? g->p[j].x : lo.x;
				lo.y = g->p[j].y < lo.y ? g->p[j].y : lo.y;
				hi.x = g->p[j].x > hi.x ? g->p[j].x : hi.x;
				hi.y = g->p[j].y > hi.y ? g->p[j].y : hi.y;
			}
		}
	if (g->tiles)
		lo.x = lo.y = hi.x = hi.y = 0;
	if (!(lo.x <= hi.x))
		return GEO_ERR_EMPTY;
	/* a single place is shown with some hundred metres around it; and what is
	 * smaller than numbers can tell apart, larger */
	least = v.geographic ? 0.005 : 0;
	if (least < (fabs(lo.x) + fabs(hi.x) + fabs(lo.y) + fabs(hi.y)) * 1e-12)
		least = (fabs(lo.x) + fabs(hi.x) + fabs(lo.y) + fabs(hi.y)) * 1e-12;
	if (!(least > 0) && hi.x - lo.x <= 0 && hi.y - lo.y <= 0)
		least = 1;
	v.k = (width - 2 * MARGIN) / (hi.x - lo.x > least ? hi.x - lo.x : least);
	if (v.k > (height - 2 * MARGIN) / (hi.y - lo.y > least ? hi.y - lo.y : least))
		v.k = (height - 2 * MARGIN) / (hi.y - lo.y > least ? hi.y - lo.y : least);
	v.x = (lo.x + hi.x) / 2 - width / v.k / 2;
	v.y = (lo.y + hi.y) / 2 + height / v.k / 2;

	if (g->tiles)
	{
		v.x = g->vx;
		v.y = g->vy;
		v.k = g->vk;
	}

	c = calloc(1, sizeof(*c));
	tmp = malloc((most + 1) * sizeof(*tmp));
	if (c)
	{
		c->a = calloc((size_t)(width + 2) * height, sizeof(float));
		c->taken = calloc((size_t)(width / 2) * (height / 2), 1);
		c->lo = malloc(height * sizeof(int));
		c->hi = malloc(height * sizeof(int));
	}
	if (!c || !tmp || !c->a || !c->taken || !c->lo || !c->hi || !stbtt_InitFont(&c->font, geo_font, 0))
		err = GEO_ERR_MEMORY;
	if (err == GEO_OK)
	{
		c->w = width;
		c->h = height;
		c->rgb = rgb;
		c->top = (int)height;
		c->bottom = -1;
		for (i = 0; i < height; i++)
		{
			c->lo[i] = (int)width + 2;
			c->hi[i] = -1;
		}
		for (i = 0; i < (size_t)width * height; i++)
		{
			rgb[i * 3] = 247;
			rgb[i * 3 + 1] = 247;
			rgb[i * 3 + 2] = 244;
		}
		if (g->under)
			lay(c, g->under);
		if (!g->tiles)
		{
			grid(c, &v, 0);
			scale_bar(c, &v);
		}
		radius = marks <= 100 ? 4.5 : marks <= 1000 ? 3 : marks <= 10000 ? 2 : 1;
		for (pass = 0; pass < 3; pass++)
			for (i = 0; i < g->ns && c->work < MAX_WORK; i++)
			{
				const GeoShape *s = &g->s[i];
				GeoPoint at;
				if (s->hidden)
					continue;
				if (s->kind != GEO_POINTS && too_small(g, &v, s, &at))
				{
					if (pass == 2)
						dot(c, at, 3, s->style.has & GEO_HAS_LINE && !is_light(s->style.line) ? s->style.line : palette[s->group % 8]);
				}
				else if (pass == 0 && s->kind == GEO_POLYGON)
					draw_polygon(c, g, &v, s, tmp);
				else if (pass == 1 && s->kind == GEO_LINES)
					draw_lines(c, g, &v, s, tmp, s->style.has & GEO_HAS_WIDTH ? s->style.width : 2, s->style.has & GEO_HAS_LINE ? s->style.line : palette[s->group % 8]);
				else if (pass == 2 && s->kind == GEO_POINTS && (!g->tiles || !s->style.width))
					draw_points(c, g, &v, s, radius);
			}
		if (g->tiles)
		{
			static const unsigned char ink[4] = {80, 86, 94, 255};
			if (g->tiles == 1)
			{
				grid(c, &v, 1);
				scale_bar(c, &v);
			}
			if (g->credit)
			{
				const double w = text_width(c, g->text + g->credit, 10);
				if (w > 0 && reserve(c, 5, height - 34.0, 9 + w, height - 20.0, 1))
					text(c, g->text + g->credit, 7, height - 24.0, 10, ink);
			}
			name_places(c, g, &v);
		}
		else
			names(c, g, &v, tmp, radius);
	}
	if (c)
	{
		free(c->a);
		free(c->taken);
		free(c->lo);
		free(c->hi);
	}
	free(c);
	free(tmp);
	return err;
}
