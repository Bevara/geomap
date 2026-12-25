/*
 *  ESRI Shapefile, the .shp alone - see geo.h. The names are in the .dbf and
 *  the projection in the .prj, which the page does not have.
 */

#include <string.h>

#include "geo.h"

static unsigned long be32(const unsigned char *p) { return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3]; }
static unsigned long le32(const unsigned char *p) { return ((unsigned long)p[3] << 24) | ((unsigned long)p[2] << 16) | ((unsigned long)p[1] << 8) | p[0]; }

static double le64(const unsigned char *p)
{
	unsigned long long v = ((unsigned long long)le32(p + 4) << 32) | le32(p);
	double d;
	memcpy(&d, &v, 8);
	return d;
}

/* The rings of a multipatch that are polygons; its strips and fans of triangles
 * are surfaces seen from above, drawn triangle by triangle. */
enum { PATCH_STRIP = 0, PATCH_FAN = 1 };

static int triangles(Geo *g, const unsigned char *p, size_t n, int fan)
{
	size_t i, k;
	int err = GEO_OK;
	for (i = 2; i < n && err == GEO_OK; i++)
	{
		const size_t at[4] = {fan ? 0 : i - 2, i - 1, i, fan ? 0 : i - 2};
		err = geo_begin(g, GEO_POLYGON);
		if (err == GEO_OK)
			err = geo_ring(g);
		for (k = 0; k < 4 && err == GEO_OK; k++)
			err = geo_point(g, le64(p + at[k] * 16), le64(p + at[k] * 16 + 8));
		if (err == GEO_OK)
			geo_end(g);
	}
	return err;
}

int geo_load_shp(Geo *g, const unsigned char *data, size_t size)
{
	size_t at = 100;
	int err = GEO_OK;

	if (size < 100 || be32(data) != 9994)
		return GEO_ERR_BITSTREAM;
	/* record by record, each with its own type; a damaged end is left out */
	while (err == GEO_OK && size - at >= 12)
	{
		const unsigned char *r = data + at + 8;
		size_t len = (size_t)be32(data + at + 4), n, parts, k, i;
		unsigned long type;
		if (len < 2 || len > (size - at - 8) / 2)
			break;
		len *= 2;
		at += 8 + len;
		type = le32(r);
		if (type == 0)
			continue;
		if (type == 1 || type == 11 || type == 21)
		{
			if (len < 20)
				continue;
			err = geo_begin(g, GEO_POINTS);
			if (err == GEO_OK)
				err = geo_ring(g);
			if (err == GEO_OK)
				err = geo_point(g, le64(r + 4), le64(r + 12));
			if (err == GEO_OK)
				geo_end(g);
			continue;
		}
		if (type == 8 || type == 18 || type == 28)
		{
			if (len < 40)
				continue;
			n = (size_t)le32(r + 36);
			if (n > (len - 40) / 16)
				n = (len - 40) / 16;
			err = geo_begin(g, GEO_POINTS);
			if (err == GEO_OK)
				err = geo_ring(g);
			for (i = 0; i < n && err == GEO_OK; i++)
				err = geo_point(g, le64(r + 40 + i * 16), le64(r + 48 + i * 16));
			if (err == GEO_OK)
				geo_end(g);
			continue;
		}
		if (type == 3 || type == 13 || type == 23 || type == 5 || type == 15 || type == 25 || type == 31)
		{
			const int patch = type == 31, line = type % 10 == 3;
			const unsigned char *p;
			if (len < 44)
				continue;
			parts = (size_t)le32(r + 36);
			n = (size_t)le32(r + 40);
			if (parts > (len - 44) / (patch ? 8 : 4))
				continue;
			p = r + 44 + parts * (patch ? 8 : 4);
			if (n > (len - (size_t)(p - r)) / 16)
				continue;
			if (!patch)
				err = geo_begin(g, line ? GEO_LINES : GEO_POLYGON);
			for (k = 0; k < parts && err == GEO_OK; k++)
			{
				size_t a = (size_t)le32(r + 44 + k * 4), b = k + 1 < parts ? (size_t)le32(r + 48 + k * 4) : n;
				if (a > b || b > n)
					continue;
				if (patch)
				{
					const unsigned long kind = le32(r + 44 + parts * 4 + k * 4);
					if (kind <= PATCH_FAN)
					{
						err = triangles(g, p + a * 16, b - a, kind == PATCH_FAN);
						continue;
					}
					err = geo_begin(g, GEO_POLYGON);
				}
				if (err == GEO_OK)
					err = geo_ring(g);
				for (i = a; i < b && err == GEO_OK; i++)
					err = geo_point(g, le64(p + i * 16), le64(p + i * 16 + 8));
				if (patch && err == GEO_OK)
					geo_end(g);
			}
			if (!patch && err == GEO_OK)
				geo_end(g);
		}
	}
	return err;
}
