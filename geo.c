/*
 *  What the readers share - see geo.h.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "geo.h"
#include "webp/decode.h"

/* for its inflate, and the pictures of tiles */
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#define STBI_NO_THREAD_LOCALS
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

unsigned char *geo_picture(const unsigned char *data, size_t size, int *width, int *height)
{
	int n;
	if (size > 0x7fffffff)
		return NULL;
	if (size > 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0)
	{
		unsigned char *out;
		if (!WebPGetInfo(data, size, width, height) || *width > 8192 || *height > 8192 || !(out = malloc((size_t)*width * (size_t)*height * 4)))
			return NULL;
		if (!WebPDecodeRGBAInto(data, size, out, (size_t)*width * (size_t)*height * 4, *width * 4))
		{
			free(out);
			return NULL;
		}
		return out;
	}
	if (!stbi_info_from_memory(data, (int)size, width, height, &n) || *width > 8192 || *height > 8192)
		return NULL;
	return stbi_load_from_memory(data, (int)size, width, height, &n, 4);
}

long geo_inflate(unsigned char *out, size_t size, const unsigned char *in, size_t len)
{
	if (size > 0x7fffffff || len > 0x7fffffff)
		return -1;
	return stbi_zlib_decode_noheader_buffer((char *)out, (int)size, (const char *)in, (int)len);
}

int geo_grow(void **array, size_t *cap, size_t n, size_t more, size_t item)
{
	size_t want = *cap ? *cap : 64;
	void *p;
	if (more <= *cap && n <= *cap - more)
		return GEO_OK;
	if (more > ((size_t)1 << 30) / item || n > ((size_t)1 << 30) / item - more)
		return GEO_ERR_MEMORY;
	while (want < n + more)
		want += want / 2;
	p = realloc(*array, want * item);
	if (!p)
		return GEO_ERR_MEMORY;
	*array = p;
	*cap = want;
	return GEO_OK;
}

int geo_init(Geo *g)
{
	int err;
	memset(g, 0, sizeof(*g));
	err = geo_grow((void **)&g->text, &g->ctext, 0, 1, 1);
	if (err == GEO_OK)
		g->text[g->ntext++] = 0;
	return err;
}

void geo_free(Geo *g)
{
	free(g->p);
	free(g->r);
	free(g->s);
	free(g->text);
	free(g->under);
	memset(g, 0, sizeof(*g));
}

int geo_begin(Geo *g, GeoKind kind)
{
	int err = geo_grow((void **)&g->s, &g->cs, g->ns, 1, sizeof(GeoShape));
	if (err != GEO_OK)
		return err;
	memset(&g->s[g->ns], 0, sizeof(GeoShape));
	g->s[g->ns].kind = kind;
	g->s[g->ns].ring = g->nr;
	g->ns++;
	return GEO_OK;
}

/* A line of one point and an empty ring show nothing. */
static void close_ring(Geo *g)
{
	GeoShape *s = &g->s[g->ns - 1];
	const size_t least = s->kind == GEO_POINTS ? 1 : 2;
	if (g->nr > s->ring && g->r[g->nr - 1].count < least)
	{
		g->nr--;
		g->np = g->r[g->nr].first;
	}
}

int geo_ring(Geo *g)
{
	int err;
	close_ring(g);
	err = geo_grow((void **)&g->r, &g->cr, g->nr, 1, sizeof(GeoRing));
	if (err != GEO_OK)
		return err;
	g->r[g->nr].first = g->np;
	g->r[g->nr].count = 0;
	g->nr++;
	return GEO_OK;
}

int geo_point(Geo *g, double x, double y)
{
	int err;
	/* (NaN and "no data" values; nothing on Earth is written that large) */
	if (!(fabs(x) < 1e30 && fabs(y) < 1e30))
		return GEO_OK;
	err = geo_grow((void **)&g->p, &g->cp, g->np, 1, sizeof(GeoPoint));
	if (err != GEO_OK)
		return err;
	g->p[g->np].x = x;
	g->p[g->np].y = y;
	g->np++;
	g->r[g->nr - 1].count++;
	return GEO_OK;
}

void geo_end(Geo *g)
{
	GeoShape *s = &g->s[g->ns - 1];
	close_ring(g);
	s->nrings = g->nr - s->ring;
	if (!s->nrings)
		g->ns--;
}

int geo_text(Geo *g, const char *s, size_t len, size_t *at)
{
	size_t i;
	int err, space = 1;
	*at = 0;
	if (len > 120)
		for (len = 120; len && ((unsigned char)s[len] & 0xC0) == 0x80; len--)
			;
	err = geo_grow((void **)&g->text, &g->ctext, g->ntext, len + 1, 1);
	if (err != GEO_OK)
		return err;
	*at = g->ntext;
	for (i = 0; i < len; i++)
	{
		const int blank = (unsigned char)s[i] <= ' ';
		if (!blank || !space)
			g->text[g->ntext++] = blank ? ' ' : s[i];
		space = blank;
	}
	while (g->ntext > *at && g->text[g->ntext - 1] == ' ')
		g->ntext--;
	if (g->ntext == *at)
		*at = 0;
	else
		g->text[g->ntext++] = 0;
	return GEO_OK;
}

int geo_number(const char **s, const char *end, double *v)
{
	static const double tens[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
	                              1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
	const char *p = *s;
	double m = 0;
	int minus = 0, digits = 0, kept = 0, e = 0, x = 0, xminus = 0;
	if (p < end && (*p == '-' || *p == '+'))
		minus = *p++ == '-';
	for (; p < end && *p >= '0' && *p <= '9'; p++, digits++)
		if (kept < 17)
		{
			m = m * 10 + (*p - '0');
			kept += m > 0;
		}
		else if (e < 100000)
			e++;
	if (p < end && *p == '.')
		for (p++; p < end && *p >= '0' && *p <= '9'; p++, digits++)
			if (kept < 17)
			{
				m = m * 10 + (*p - '0');
				kept += m > 0;
				if (e > -100000)
					e--;
			}
	if (!digits)
		return 0;
	if (end - p >= 2 && (*p == 'e' || *p == 'E'))
	{
		const char *q = p + 1;
		if (*q == '-' || *q == '+')
			xminus = *q++ == '-';
		if (q < end && *q >= '0' && *q <= '9')
		{
			for (; q < end && *q >= '0' && *q <= '9'; q++)
				if (x < 100000)
					x = x * 10 + (*q - '0');
			p = q;
			e += xminus ? -x : x;
		}
	}
	if (e > 400)
		e = 400;
	for (; e > 0 && m > 0; e -= e > 22 ? 22 : e)
		m *= tens[e > 22 ? 22 : e];
	if (e < -400)
		m = 0;
	for (; e < 0; e += e < -22 ? 22 : -e)
		m /= tens[e < -22 ? 22 : -e];
	*v = minus ? -m : m;
	*s = p;
	return 1;
}

int geo_format_from_ext(const char *ext, GeoFormat *format)
{
	static const struct { const char *ext; GeoFormat format; } known[] = {
		{"geojson", GEO_JSON}, {"geojsonl", GEO_JSON}, {"kml", GEO_KML}, {"kmz", GEO_KMZ}, {"gpx", GEO_GPX}, {"shp", GEO_SHP}, {"gpkg", GEO_GPKG},
		{"pmtiles", GEO_PMTILES}, {"mbtiles", GEO_MBTILES}, {"mvt", GEO_MVT}};
	size_t i, k;
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
	{
		for (k = 0; ext[k] && (ext[k] >= 'A' && ext[k] <= 'Z' ? ext[k] + 32 : ext[k]) == known[i].ext[k]; k++)
			;
		if (!ext[k] && !known[i].ext[k])
		{
			*format = known[i].format;
			return 1;
		}
	}
	return 0;
}

int geo_load(Geo *g, GeoFormat format, const unsigned char *data, size_t size, unsigned int width, unsigned int height)
{
	int err = GEO_ERR_VARIANT;
	switch (format)
	{
	case GEO_JSON: err = geo_load_json(g, (const char *)data, size); break;
	/* (a KMZ is often renamed) */
	case GEO_KML:
	case GEO_KMZ:
		if (size > 4 && memcmp(data, "PK\3\4", 4) == 0)
			err = geo_load_kmz(g, data, size);
		else
			err = geo_load_kml(g, (const char *)data, size);
		break;
	case GEO_GPX: err = geo_load_gpx(g, (const char *)data, size); break;
	case GEO_SHP: err = geo_load_shp(g, data, size); break;
	case GEO_GPKG: err = geo_load_gpkg(g, data, size); break;
	case GEO_PMTILES: err = geo_load_pmtiles(g, data, size, width, height); break;
	case GEO_MBTILES: err = geo_load_mbtiles(g, data, size, width, height); break;
	case GEO_MVT: err = geo_load_mvt(g, data, size, width, height); break;
	}
	if (err == GEO_OK && !g->ns && !g->under)
		err = GEO_ERR_EMPTY;
	return err;
}

int geo_draw_file(GeoFormat format, const unsigned char *data, size_t size,
                  unsigned int width, unsigned int height, unsigned char *rgb)
{
	Geo g;
	int err = geo_init(&g);
	if (err == GEO_OK)
		err = geo_load(&g, format, data, size, width, height);
	if (err == GEO_OK)
		err = geo_draw(&g, width, height, rgb);
	geo_free(&g);
	return err;
}
