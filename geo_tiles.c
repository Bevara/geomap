/*
 *  Tiles of web maps - see geo.h. A map is cut in squares, once per zoom: here,
 *  the zoom that suits the picture is chosen and its tiles are put together.
 *  They are pictures, or shapes with tags (Mapbox Vector Tile 2.1) that have no
 *  colours of their own: those of the usual schemas (OpenMapTiles, Protomaps,
 *  Shortbread, Mapbox Streets) are drawn as a street map, others with a colour
 *  per layer.
 *
 *  Archives: PMTiles version 3 here, MBTiles in geo_gpkg.c.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "geo.h"

#define WORLD 360.0

/* (the solvers lack fmin and fmax) */
static double least(double a, double b) { return a < b ? a : b; }
static double most(double a, double b) { return a > b ? a : b; }

static int is(const char *s, size_t n, const char *z) { return strlen(z) == n && memcmp(s, z, n) == 0; }

/* One of the words of a list, separated by spaces. */
static int among(const char *s, size_t n, const char *list)
{
	const char *p = list;
	while (n && *p)
	{
		const char *q = strchr(p, ' ');
		const size_t k = q ? (size_t)(q - p) : strlen(p);
		if (k == n && memcmp(p, s, n) == 0)
			return 1;
		p += k + (q != NULL);
	}
	return 0;
}

/* The content of a gzip file, to be freed; NULL if it is damaged. */
static unsigned char *gunzip(const unsigned char *p, size_t n, size_t *size)
{
	size_t at = 10, want;
	unsigned char *out;
	if (n < 18 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8)
		return NULL;
	if (p[3] & 4)
		at += 2 + (size_t)p[10] + ((size_t)p[11] << 8);
	if (p[3] & 8)
	{
		while (at < n && p[at])
			at++;
		at++;
	}
	if (p[3] & 16)
	{
		while (at < n && p[at])
			at++;
		at++;
	}
	if (p[3] & 2)
		at += 2;
	want = (size_t)p[n - 4] | (size_t)p[n - 3] << 8 | (size_t)p[n - 2] << 16 | (size_t)p[n - 1] << 24;
	/* (deflate does not go beyond 1032 to 1) */
	if (at + 8 >= n || want > (128u << 20) || want / 1040 > n)
		return NULL;
	out = malloc(want + 1);
	if (out && geo_inflate(out, want, p + at, n - 8 - at) != (long)want)
	{
		free(out);
		return NULL;
	}
	*size = want;
	return out;
}

/* ------------------------------------------------------------------------- */
/* Vector tiles                                                              */
/* ------------------------------------------------------------------------- */

typedef struct { const unsigned char *p, *end; } Pb;

static unsigned long long number(Pb *b)
{
	unsigned long long v = 0;
	int k = 0;
	while (b->p < b->end)
	{
		const unsigned char c = *b->p++;
		if (k < 64)
			v |= (unsigned long long)(c & 0x7F) << k;
		k += 7;
		if (!(c & 0x80))
			break;
	}
	return v;
}

/* The next field: its number, 0 at the end; a text or a message in s, else v. */
static unsigned int field(Pb *b, Pb *s, unsigned long long *v)
{
	unsigned long long tag;
	int i;
	if (b->p >= b->end)
		return 0;
	tag = number(b);
	*v = 0;
	s->p = s->end = b->end;
	switch (tag & 7)
	{
	case 0: *v = number(b); break;
	case 1:
	case 5:
		for (i = 0; i < ((tag & 7) == 1 ? 8 : 4) && b->p < b->end; i++)
			*v |= (unsigned long long)*b->p++ << (8 * i);
		break;
	case 2:
	{
		const unsigned long long n = number(b);
		s->p = b->p;
		b->p += n < (unsigned long long)(b->end - b->p) ? (size_t)n : (size_t)(b->end - b->p);
		s->end = b->p;
		break;
	}
	default: b->p = b->end; return 0;
	}
	return tag >> 3 > 0xFFFFFFF ? 0xFFFFFFF : (unsigned int)(tag >> 3);
}

typedef struct
{
	const char *s;
	size_t n;                /* of a text */
	double v;                /* of a number */
	int number;
} Tag;

enum { K_NONE, K_CLASS, K_DETAIL, K_NAME, K_OTHER, K_ADMIN, K_RANK, K_PEOPLE, K_ZOOM, K_SEA, KEYS };

typedef enum { L_OTHER, L_SKIP, L_LAND, L_COVER, L_USE, L_PARK, L_WATER, L_STREAM, L_ROAD, L_RAIL, L_BUILDING, L_BORDER, L_PLACE, L_SEA, L_AIRPORT } Layer;

typedef struct
{
	Geo *g;
	double x, y, side;       /* its corner and its size, in degrees */
	double zoom;             /* what it is seen at, for the width of roads */
	unsigned int palette;
	GeoPoint *ring, *clip;
	size_t cring, cclip;
	int known;               /* it has been one of a street map */
	size_t budget;
} Tile;

static Layer layer_of(const char *s, size_t n)
{
	static const struct { Layer l; const char *names; } known[] = {
		{L_LAND, "earth land_polygons"},
		{L_COVER, "landcover land natural globallandcover landcover_glaciated"},
		{L_USE, "landuse sites landuse_overlay landuse_urban"},
		{L_PARK, "park national_park"},
		{L_WATER, "water ocean water_polygons"},
		{L_STREAM, "waterway water_lines physical_line"},
		{L_ROAD, "transportation roads road streets"},
		{L_RAIL, "transit"},
		{L_BUILDING, "building buildings"},
		{L_BORDER, "boundary boundaries admin"},
		{L_PLACE, "place places place_label place_labels"},
		{L_SEA, "water_name physical_point natural_label water_polygons_labels"},
		{L_AIRPORT, "aeroway"},
		{L_SKIP, "poi pois poi_label housenumber addresses housenum_label transportation_name road_name streets_polygons_labels street_labels street_labels_points "
		         "boundary_labels public_transport aerodrome_label mountain_peak airport_label transit_stop_label motorway_junction water_lines_labels "
		         "street_polygons bridges aerialways ferries dam_lines dam_polygons pier_lines pier_polygons structure"}};
	size_t i;
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (among(s, n, known[i].names))
			return known[i].l;
	return L_OTHER;
}

static int key_of(const char *s, size_t n)
{
	if (n > 5 && memcmp(s, "pmap:", 5) == 0)
	{
		s += 5;
		n -= 5;
	}
	return among(s, n, "class kind")                                             ? K_CLASS
	       : among(s, n, "kind_detail subclass")                                 ? K_DETAIL
	       : is(s, n, "name")                                                    ? K_NAME
	       : among(s, n, "name:latin name:en name_en name_int name:fr name:de")   ? K_OTHER
	       : among(s, n, "admin_level min_admin_level")                          ? K_ADMIN
	       : among(s, n, "rank scalerank symbolrank")                            ? K_RANK
	       : among(s, n, "population_rank")                                      ? K_PEOPLE
	       : among(s, n, "min_zoom")                                             ? K_ZOOM
	       : among(s, n, "maritime")                                             ? K_SEA
	                                                                             : K_NONE;
}

typedef struct
{
	int draw;
	unsigned char color[4], edge[4];  /* edge: of a road, or of the surfaces of an unknown layer */
	double width;
	unsigned int rank;
	int no_dot, wet;
} Look;

static void paint_with(unsigned char *c, unsigned long rgb)
{
	c[0] = (unsigned char)(rgb >> 16);
	c[1] = (unsigned char)(rgb >> 8);
	c[2] = (unsigned char)rgb;
	c[3] = 255;
}

/* What covers the ground, by any of the words that schemas have for it. */
static int ground(const char *s, size_t n, unsigned long *rgb)
{
	static const struct { unsigned long rgb; const char *names; } known[] = {
		{0xCFE0BF, "wood forest"},
		{0xDDE9CB, "grass park grassland meadow garden scrub heath golf_course recreation_ground village_green pitch playground nature_reserve protected_area allotments "
		           "national_park shrubland tundra zoo dog_park common fell shrub stadium track"},
		{0xF0ECD8, "farmland farm orchard vineyard crop greenhouse_horticulture plant_nursery"},
		{0xEBE7E0, "residential urban_area neighbourhood suburb quarter"},
		{0xE9E4E6, "industrial commercial retail railway garages quarry landfill parking"},
		{0xF1E6E1, "hospital school university college kindergarten library"},
		{0xF4E9C8, "sand beach desert barren bare_rock rock scree dune"},
		{0xF3F9FC, "ice glacier ice_shelf snow"},
		{0xD6E6DD, "wetland swamp marsh mud bog"},
		{0xD5E0CC, "cemetery grave_yard"},
		{0xE8E6EE, "aerodrome airfield airport apron runway taxiway military"},
		{0xF0EEEA, "pedestrian plaza"}};
	size_t i;
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (among(s, n, known[i].names))
		{
			*rgb = known[i].rgb;
			return 1;
		}
	return 0;
}

static int road_class(const Tag *t)
{
	if (among(t->s, t->n, "motorway motorway_link highway freeway"))
		return 6;
	if (among(t->s, t->n, "trunk trunk_link"))
		return 5;
	if (among(t->s, t->n, "primary primary_link major_road main"))
		return 4;
	if (among(t->s, t->n, "secondary secondary_link"))
		return 3;
	if (among(t->s, t->n, "tertiary tertiary_link medium_road"))
		return 2;
	if (among(t->s, t->n, "minor minor_road residential unclassified living_street street service driveway street_limited pedestrian busway bus_guideway raceway"))
		return 1;
	if (among(t->s, t->n, "path footway track cycleway steps bridleway corridor sidewalk crossing"))
		return 0;
	if (among(t->s, t->n, "rail major_rail minor_rail light_rail subway tram narrow_gauge monorail transit funicular"))
		return -1;
	return -2;
}

/* How a shape of a street map is drawn; kind: 1 points, 2 lines, 3 surfaces. */
static void look_of(const Tile *t, Layer l, int kind, const Tag *k, Look *o)
{
	const Tag *c = &k[K_CLASS], *d = &k[K_DETAIL];
	unsigned long rgb = 0;
	memset(o, 0, sizeof(*o));
	switch (l)
	{
	case L_LAND: o->draw = kind == 3; rgb = 0xF4F1EB; o->rank = 1; break;
	case L_COVER:
	case L_USE:
	case L_PARK:
	case L_AIRPORT:
		o->draw = kind == 3;
		o->rank = l == L_COVER ? 10 : l == L_USE ? 20 : 30;
		if (!ground(c->s, c->n, &rgb) && !ground(d->s, d->n, &rgb))
		{
			if (l == L_PARK)
				rgb = 0xDDE9CB;
			else if (l == L_AIRPORT)
				rgb = 0xE8E6EE;
			else
				o->draw = 0;
		}
		if (kind == 2 && l == L_AIRPORT && t->zoom >= 10)
		{
			o->draw = 1;
			o->width = 0.5 * pow(1.4, t->zoom - 8);
		}
		break;
	case L_WATER:
		/* (rivers are lines in it, in Protomaps's fourth version) */
		o->draw = kind >= 2;
		rgb = 0xA9CFE5;
		o->rank = 40;
		o->width = 1;
		if (kind == 1 && k[K_NAME].n)
		{
			o->draw = o->no_dot = o->wet = 1;
			o->width = 12;
			o->rank = 50;
		}
		if (kind == 2)
			l = L_STREAM;
		if (kind != 2)
			break;
		/* fall through */
	case L_STREAM:
		o->draw = kind == 2 && (!c->n || among(c->s, c->n, "river canal stream drain ditch water"));
		rgb = 0xA9CFE5;
		o->rank = 10;
		o->width = among(c->s, c->n, "stream drain ditch") ? 0.7 : 1.1;
		if (t->zoom > 11)
			o->width *= pow(1.25, t->zoom - 11);
		break;
	case L_BUILDING:
		o->draw = kind == 3;
		rgb = 0xD9D1C6;
		o->rank = 90;
		break;
	case L_ROAD:
	case L_RAIL:
	{
		static const double part[] = {0.16, 0.36, 0.48, 0.6, 0.75, 0.9, 1};
		static const unsigned long fill[] = {0xC4B59F, 0xFFFFFF, 0xFFFFFF, 0xFFF6D6, 0xFBE3A1, 0xF8CB8E, 0xF2A970};
		static const unsigned long edge[] = {0, 0xCBC5BB, 0xC3BCB0, 0xCDBD8C, 0xD3B565, 0xD69D54, 0xC97F42};
		int r = road_class(d);
		if (r == -2 || (r == 6 && !is(d->s, d->n, "motorway")))
			r = road_class(c) > -2 ? road_class(c) : r;
		if (kind != 2 || r == -2)
			break;
		o->draw = 1;
		o->width = 0.8 * pow(1.32, t->zoom - 5);
		if (r == -1)
		{
			rgb = 0xA8A5A8;
			o->rank = 100;
			o->width = t->zoom < 10 ? 0.6 : 1 + (t->zoom - 10) * 0.2;
			break;
		}
		rgb = fill[r];
		o->width *= part[r];
		if (r && o->width >= 2)
			paint_with(o->edge, edge[r]);
		else
		{
			/* too thin for two colours: that of the edge is the one seen */
			rgb = r ? edge[r] : fill[0];
			o->width = o->width < 0.5 ? 0.5 : o->width;
		}
		o->rank = 200 + (unsigned int)r;
		break;
	}
	case L_BORDER:
	{
		int level = k[K_ADMIN].number ? (int)(k[K_ADMIN].v > 0 && k[K_ADMIN].v < 20 ? k[K_ADMIN].v : 20) : 20;
		if (is(c->s, c->n, "country"))
			level = 2;
		else if (among(c->s, c->n, "region macroregion state"))
			level = 4;
		o->draw = kind == 2 && level <= 4 && !(k[K_SEA].number && k[K_SEA].v != 0);
		rgb = level <= 2 ? 0x8F7C9B : 0xBBAFC4;
		o->width = level <= 2 ? 1.5 : 0.9;
		o->rank = 300;
		break;
	}
	case L_SEA:
		o->draw = kind == 1 && k[K_NAME].n && (!c->n || among(c->s, c->n, "ocean sea bay lake strait gulf water river reservoir"));
		o->no_dot = o->wet = 1;
		o->width = among(c->s, c->n, "ocean sea") ? 13 : 11;
		o->rank = among(c->s, c->n, "ocean sea") ? 50 : 400;
		break;
	case L_PLACE:
	{
		static const struct { const char *names; double size; int no_dot; unsigned int rank; double from, to; } known[] = {
			{"country", 14, 1, 100, 0, 9},
			{"city metropolis", 13, 0, 200, 0, 15},
			{"state region province", 11.5, 1, 300, 4.5, 10},
			{"locality settlement", 12, 0, 500, 0, 16},
			{"town", 12, 0, 500, 0, 16},
			{"village", 11, 0, 700, 9, 20},
			{"hamlet isolated_dwelling farm", 11, 0, 800, 12, 20},
			{"suburb borough quarter neighbourhood macrohood settlement_subdivision", 11, 1, 900, 11, 20}};
		size_t i, m;
		for (m = 0; m < 2 && !o->draw; m++)
		{
			const Tag *w = m ? c : d;
			for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
				if (among(w->s, w->n, known[i].names))
				{
					o->draw = kind == 1 && k[K_NAME].n && t->zoom >= known[i].from && t->zoom <= known[i].to;
					o->width = known[i].size;
					o->no_dot = known[i].no_dot;
					o->rank = known[i].rank;
					break;
				}
			if (i < sizeof(known) / sizeof(known[0]))
				break;
		}
		if (k[K_PEOPLE].number)
			o->rank += (unsigned int)(k[K_PEOPLE].v >= 0 && k[K_PEOPLE].v < 20 ? 20 - k[K_PEOPLE].v : 20) * 4;
		else if (k[K_RANK].number)
			o->rank += (unsigned int)(k[K_RANK].v >= 0 && k[K_RANK].v < 90 ? k[K_RANK].v : 90);
		else if (k[K_ZOOM].number)
			o->rank += (unsigned int)(k[K_ZOOM].v >= 0 && k[K_ZOOM].v < 20 ? k[K_ZOOM].v : 20) * 4;
		break;
	}
	default: break;
	}
	paint_with(o->color, rgb);
}

/* The part of a ring that is in the tile, cut along its four sides in turn. */
static int cut(Tile *t, size_t *n, double side)
{
	size_t i, m;
	int e, err;
	double lo = 0, hi = side;
	for (i = 0; i < *n && lo >= 0 && hi <= side; i++)
	{
		lo = least(lo, least(t->ring[i].x, t->ring[i].y));
		hi = most(hi, most(t->ring[i].x, t->ring[i].y));
	}
	if (lo >= 0 && hi <= side)
		return GEO_OK;
	for (e = 0; e < 4 && *n; e++)
	{
		GeoPoint *swap;
		size_t c;
		err = geo_grow((void **)&t->clip, &t->cclip, 0, *n * 2 + 2, sizeof(GeoPoint));
		if (err != GEO_OK)
			return err;
		for (i = 0, m = 0; i < *n; i++)
		{
			const GeoPoint a = t->ring[i], b = t->ring[i + 1 < *n ? i + 1 : 0];
			const double da = e == 0 ? a.x : e == 1 ? side - a.x : e == 2 ? a.y : side - a.y;
			const double db = e == 0 ? b.x : e == 1 ? side - b.x : e == 2 ? b.y : side - b.y;
			if (da >= 0)
				t->clip[m++] = a;
			if ((da > 0 && db < 0) || (da < 0 && db > 0))
			{
				GeoPoint q;
				const double f = da / (da - db);
				q.x = e == 0 ? 0 : e == 1 ? side : a.x + (b.x - a.x) * f;
				q.y = e == 2 ? 0 : e == 3 ? side : a.y + (b.y - a.y) * f;
				t->clip[m++] = q;
			}
		}
		swap = t->ring;
		t->ring = t->clip;
		t->clip = swap;
		c = t->cring;
		t->cring = t->cclip;
		t->cclip = c;
		*n = m;
	}
	return GEO_OK;
}

static int put(Tile *t, GeoPoint p, double side)
{
	return geo_point(t->g, t->x + p.x / side * t->side, t->y - p.y / side * t->side);
}

typedef struct { int kind; const Look *look; size_t name; double side; int outline; } Draw;

static void dress(Tile *t, const Draw *d)
{
	GeoShape *s;
	if (!t->g->ns)
		return;
	s = &t->g->s[t->g->ns - 1];
	s->group = d->look->rank;
	s->name = d->name;
	memcpy(s->style.line, d->look->color, 4);
	memcpy(s->style.fill, d->look->color, 4);
	memcpy(s->style.mark, d->look->color, 4);
	s->style.width = (float)d->look->width;
	s->style.has = GEO_HAS_LINE | GEO_HAS_WIDTH | GEO_HAS_MARK | GEO_HAS_DRAWN | (d->kind == 3 || d->look->wet ? GEO_HAS_FILL : 0);
	s->style.no_line = d->kind == 3 || d->look->no_dot;
}

/* The commands of a shape: each ring or line is put in t->ring, then drawn. */
static int geometry(Tile *t, Pb b, const Draw *d, int border)
{
	long long x = 0, y = 0;
	size_t n = 0, i;
	int err = GEO_OK, end = 0;
	const GeoKind kind = d->kind == 1 ? GEO_POINTS : d->kind == 3 && !border ? GEO_POLYGON : GEO_LINES;
	err = geo_begin(t->g, kind);
	if (err != GEO_OK)
		return err;
	if (d->kind == 1)
		err = geo_ring(t->g);
	while (err == GEO_OK && !end)
	{
		const unsigned long long c = b.p < b.end ? number(&b) : 0;
		unsigned long long count = c >> 3;
		const int what = (int)(c & 7);
		end = b.p >= b.end;
		/* a line ends where another starts, and at the end */
		if ((what == 1 || what == 7 || end) && what != 2 && n && d->kind != 1)
		{
			if (d->kind == 2)
			{
				err = n > 1 ? geo_ring(t->g) : GEO_OK;
				for (i = 0; n > 1 && i < n && err == GEO_OK; i++)
					err = put(t, t->ring[i], d->side);
			}
			else
			{
				err = cut(t, &n, d->side);
				if (err == GEO_OK && n > 2 && !border)
				{
					err = geo_ring(t->g);
					for (i = 0; i < n && err == GEO_OK; i++)
						err = put(t, t->ring[i], d->side);
				}
				else if (err == GEO_OK && n > 2)
				{
					/* the edges along the side of the tile are only where it was cut */
					int on = 0;
					for (i = 0; i < n && err == GEO_OK; i++)
					{
						const GeoPoint p = t->ring[i], q = t->ring[i + 1 < n ? i + 1 : 0];
						const int along = (p.x == q.x && (p.x <= 0 || p.x >= d->side)) || (p.y == q.y && (p.y <= 0 || p.y >= d->side));
						if (!along)
						{
							if (!on && (err = geo_ring(t->g)) == GEO_OK)
								err = put(t, p, d->side);
							if (err == GEO_OK)
								err = put(t, q, d->side);
						}
						on = !along;
					}
				}
			}
			n = 0;
		}
		if (what == 1 || what == 2)
		{
			for (; count && b.p < b.end && err == GEO_OK; count--)
			{
				const unsigned long long u = number(&b), v = number(&b);
				GeoPoint p;
				x += (long long)(u >> 1) ^ -(long long)(u & 1);
				y += (long long)(v >> 1) ^ -(long long)(v & 1);
				if (x > 64 * d->side || x < -64 * d->side || y > 64 * d->side || y < -64 * d->side)
					return GEO_ERR_BITSTREAM;
				if (!t->budget)
					return GEO_ERR_MEMORY;
				t->budget--;
				p.x = (double)x;
				p.y = (double)y;
				if (d->kind == 1)
				{
					/* one near a side is in the tile next to it too */
					if (p.x >= 0 && p.y >= 0 && p.x < d->side && p.y < d->side)
						err = put(t, p, d->side);
					continue;
				}
				err = geo_grow((void **)&t->ring, &t->cring, n, 1, sizeof(GeoPoint));
				if (err == GEO_OK)
					t->ring[n++] = p;
			}
			/* a line that goes to the end of the message */
			if (b.p >= b.end && n)
			{
				end = 0;
				b.p = b.end;
			}
		}
		else if (what != 7 && c)
			return GEO_ERR_BITSTREAM;
	}
	if (err == GEO_OK)
	{
		const size_t ns = t->g->ns;
		geo_end(t->g);
		if (t->g->ns == ns)
			dress(t, d);
	}
	return err;
}

static int writable(const char *s, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
	{
		const unsigned char c = (unsigned char)s[i];
		/* up to Cyrillic, and the marks and accents of Latin letters */
		if (c >= 0xD5 && c != 0xE1 && c != 0xE2)
			return 0;
		if (c == 0xE1 && i + 1 < n && (unsigned char)s[i + 1] < 0xB8)
			return 0;
	}
	return n > 0;
}

static const unsigned long colors[8] = {0x2B6CB0, 0xCC3333, 0x2E8B57, 0xDD7711, 0x8046B0, 0x008B96, 0xBE3C82, 0x786428};

static int feature(Tile *t, Pb b, Layer l, double side, const unsigned char *role, size_t nkeys, const Tag *values, size_t nvalues, unsigned int index)
{
	Tag k[KEYS];
	Pb s, geo = {NULL, NULL};
	unsigned long long v;
	unsigned int f;
	int kind = 0, err, i;
	Look look;
	Draw d;

	memset(k, 0, sizeof(k));
	for (i = 0; i < KEYS; i++)
		k[i].s = "";
	while ((f = field(&b, &s, &v)))
	{
		if (f == 2)
			while (s.p < s.end)
			{
				const unsigned long long a = number(&s), c = number(&s);
				if (a < nkeys && c < nvalues && role[a] && !(role[a] == K_OTHER && k[K_OTHER].n))
					k[role[a]] = values[c];
			}
		else if (f == 3)
			kind = v <= 3 ? (int)v : 0;
		else if (f == 4)
			geo = s;
	}
	if (!kind || !geo.p)
		return GEO_OK;
	memset(&d, 0, sizeof(d));
	d.kind = kind;
	d.look = &look;
	d.side = side;
	if (l == L_OTHER)
	{
		memset(&look, 0, sizeof(look));
		paint_with(look.color, colors[index % 8]);
		look.rank = 60 + index;
		look.width = kind == 2 ? 1.5 : 0;
		if (kind == 3)
		{
			look.color[3] = 64;
			err = geometry(t, geo, &d, 0);
			if (err != GEO_OK)
				return err;
			look.color[3] = 255;
			look.width = 1;
			d.kind = 3;
			err = geometry(t, geo, &d, 1);
			if (err == GEO_OK && t->g->ns)
				t->g->s[t->g->ns - 1].style.no_line = 0;
			return err;
		}
		if (kind == 1 && k[K_NAME].n)
		{
			look.width = 11;
			look.rank += 1000;
		}
	}
	else
		look_of(t, l, kind, k, &look);
	if (!look.draw && l != L_OTHER)
		return GEO_OK;
	if (kind == 1 && k[K_NAME].n)
	{
		const Tag *w = !writable(k[K_NAME].s, k[K_NAME].n) && k[K_OTHER].n ? &k[K_OTHER] : &k[K_NAME];
		err = geo_text(t->g, w->s, w->n, &d.name);
		if (err != GEO_OK)
			return err;
	}
	if (kind == 2 && look.edge[3])
	{
		Look under = look;
		Draw e = d;
		memcpy(under.color, look.edge, 4);
		under.width += 1.6;
		under.rank -= 90;
		e.look = &under;
		err = geometry(t, geo, &e, 0);
		if (err != GEO_OK)
			return err;
	}
	return geometry(t, geo, &d, 0);
}

static int tile_layer(Tile *t, Pb b)
{
	Pb all = b, s;
	const char *name = "";
	size_t nname = 0, nkeys = 0, nvalues = 0, i;
	unsigned long long v;
	unsigned int f, index;
	double side = 4096;
	unsigned char *role;
	Tag *values;
	Layer l;
	int err = GEO_OK;
	while ((f = field(&b, &s, &v)))
	{
		if (f == 1)
		{
			name = (const char *)s.p;
			nname = (size_t)(s.end - s.p);
		}
		else if (f == 3)
			nkeys++;
		else if (f == 4)
			nvalues++;
		else if (f == 5 && v && v < 1000000000)
			side = (double)v;
	}
	l = layer_of(name, nname);
	if (l == L_SKIP)
		return GEO_OK;
	if (l != L_OTHER)
		t->known = 1;
	/* the colour of a layer goes by its name, the same in every tile */
	for (i = 0, index = 0; i < nname; i++)
		index = index * 31 + (unsigned char)name[i];
	index = (index ^ (index >> 7)) % 64;
	role = calloc(nkeys + 1, 1);
	values = calloc(nvalues + 1, sizeof(*values));
	if (!role || !values)
	{
		free(role);
		free(values);
		return GEO_ERR_MEMORY;
	}
	nkeys = nvalues = 0;
	b = all;
	while ((f = field(&b, &s, &v)))
	{
		if (f == 3)
			role[nkeys++] = (unsigned char)key_of((const char *)s.p, (size_t)(s.end - s.p));
		else if (f == 4)
		{
			Tag *o = &values[nvalues++];
			Pb in = s, text;
			o->s = "";
			while ((f = field(&in, &text, &v)))
			{
				if (f == 1)
				{
					o->s = (const char *)text.p;
					o->n = (size_t)(text.end - text.p);
					continue;
				}
				o->number = 1;
				if (f == 2)
				{
					const unsigned int u = (unsigned int)v;
					float q;
					memcpy(&q, &u, 4);
					o->v = q;
				}
				else if (f == 3)
					memcpy(&o->v, &v, 8);
				else if (f == 4)
					o->v = (double)(long long)v;
				else if (f == 6)
					o->v = (double)((long long)(v >> 1) ^ -(long long)(v & 1));
				else
					o->v = (double)v;
			}
		}
	}
	b = all;
	while (err == GEO_OK && (f = field(&b, &s, &v)))
		if (f == 2)
		{
			const size_t ns = t->g->ns, np = t->g->np, nr = t->g->nr;
			err = feature(t, s, l, side, role, nkeys, values, nvalues, index);
			if (err == GEO_ERR_BITSTREAM)
			{
				/* a damaged shape is left out, and the others are drawn */
				t->g->ns = ns;
				t->g->np = np;
				t->g->nr = nr;
				err = GEO_OK;
			}
		}
	free(role);
	free(values);
	return err;
}

/* ------------------------------------------------------------------------- */
/* Pictures                                                                  */
/* ------------------------------------------------------------------------- */

/* Lays a picture on a square of side pixels, whose corner is at x0, y0. */
static void picture(unsigned char *under, int width, int height, const unsigned char *in, int iw, int ih, long x0, long y0, long side)
{
	long x, y;
	for (y = y0 < 0 ? 0 : y0; y < y0 + side && y < height; y++)
		for (x = x0 < 0 ? 0 : x0; x < x0 + side && x < width; x++)
		{
			unsigned char *o = under + ((size_t)y * (size_t)width + (size_t)x) * 4;
			double u = (x - x0 + 0.5) * iw / side, v = (y - y0 + 0.5) * ih / side, sum[4] = {0, 0, 0, 0}, all = 0;
			/* over the size of a pixel of the map, or of the picture if larger */
			const double ru = iw > side ? 0.5 * iw / side : 0.5, rv = ih > side ? 0.5 * ih / side : 0.5;
			int i, k, c;
			const int i0 = (int)floor(u - ru), i1 = (int)ceil(u + ru), k0 = (int)floor(v - rv), k1 = (int)ceil(v + rv);
			for (k = k0; k < k1; k++)
				for (i = i0; i < i1; i++)
				{
					const double w = (least(i + 1, u + ru) - most(i, u - ru)) * (least(k + 1, v + rv) - most(k, v - rv));
					const unsigned char *p = in + ((size_t)(k < 0 ? 0 : k >= ih ? ih - 1 : k) * (size_t)iw + (size_t)(i < 0 ? 0 : i >= iw ? iw - 1 : i)) * 4;
					if (!(w > 0))
						continue;
					for (c = 0; c < 3; c++)
						sum[c] += w * p[c] * p[3];
					sum[3] += w * p[3];
					all += w;
				}
			if (sum[3] > 0)
			{
				for (c = 0; c < 3; c++)
					o[c] = (unsigned char)(sum[c] / sum[3] + 0.5);
				o[3] = (unsigned char)(sum[3] / all + 0.5);
			}
		}
}

/* ------------------------------------------------------------------------- */
/* The map                                                                   */
/* ------------------------------------------------------------------------- */

static double north_of(double lat)
{
	const double y = log(tan(3.14159265358979323846 * (0.25 + lat / 360))) * 180 / 3.14159265358979323846;
	return lat >= 85.0511 ? 180 : lat <= -85.0511 ? -180 : y;
}

/* Whose map it is: the text of a small page. */
static int credit(Geo *g, const char *s, size_t n)
{
	char out[161];
	size_t k = 0, i;
	int in = 0;
	for (i = 0; i < n && k < sizeof(out) - 5; i++)
	{
		if (s[i] == '<')
			in = 1;
		else if (s[i] == '>' && in)
			in = 0;
		else if (in)
			continue;
		else if (n - i >= 6 && memcmp(s + i, "&copy;", 6) == 0)
		{
			out[k++] = '\xC2';
			out[k++] = '\xA9';
			i += 5;
		}
		else if (n - i >= 5 && memcmp(s + i, "&amp;", 5) == 0)
		{
			out[k++] = '&';
			i += 4;
		}
		else
			out[k++] = s[i];
	}
	return geo_text(g, out, k, &g->credit);
}

/* A text of the metadata, out of its JSON. */
static int json_credit(Geo *g, const char *s, size_t n)
{
	static const char key[] = "\"attribution\"";
	char out[1024];
	size_t i, k = 0;
	for (i = 0; i + sizeof(key) < n && memcmp(s + i, key, sizeof(key) - 1); i++)
		;
	if (i + sizeof(key) >= n)
		return GEO_OK;
	for (i += sizeof(key) - 1; i < n && (s[i] == ' ' || s[i] == ':' || s[i] == '\n' || s[i] == '\t'); i++)
		;
	if (i >= n || s[i] != '"')
		return GEO_OK;
	for (i++; i < n && s[i] != '"' && k < sizeof(out) - 4; i++)
	{
		if (s[i] != '\\' || i + 1 >= n)
		{
			out[k++] = s[i];
			continue;
		}
		i++;
		if (s[i] == 'u' && n - i > 4)
		{
			unsigned int c = 0;
			int j;
			for (j = 1; j < 5; j++)
			{
				const char h = s[i + (size_t)j];
				c = c * 16 + (unsigned int)(h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : 0);
			}
			i += 4;
			if (c < 0x80)
				out[k++] = (char)c;
			else if (c < 0x800)
			{
				out[k++] = (char)(0xC0 | c >> 6);
				out[k++] = (char)(0x80 | (c & 63));
			}
			else
			{
				out[k++] = (char)(0xE0 | c >> 12);
				out[k++] = (char)(0x80 | (c >> 6 & 63));
				out[k++] = (char)(0x80 | (c & 63));
			}
		}
		else
			out[k++] = s[i] == 'n' || s[i] == 't' ? ' ' : s[i];
	}
	return credit(g, out, k);
}

static int by_rank(const void *a, const void *b)
{
	const GeoShape *s = a, *t = b;
	if (s->group != t->group)
		return s->group < t->group ? -1 : 1;
	return s->ring < t->ring ? -1 : s->ring > t->ring;
}

/* The ground of a tile that has shapes. */
static int ground_of(Tile *t)
{
	const Look look = {1, {0xF4, 0xF1, 0xEB, 255}, {0, 0, 0, 0}, 0, 0, 0, 0};
	const GeoPoint c[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	Draw d;
	int i, err;
	memset(&d, 0, sizeof(d));
	d.kind = 3;
	d.look = &look;
	d.side = 1;
	err = geo_begin(t->g, GEO_POLYGON);
	if (err == GEO_OK)
		err = geo_ring(t->g);
	for (i = 0; i < 4 && err == GEO_OK; i++)
		err = put(t, c[i], 1);
	if (err == GEO_OK)
	{
		geo_end(t->g);
		dress(t, &d);
	}
	return err;
}

int geo_draw_tiles(Geo *g, GeoTiles *t, unsigned int width, unsigned int height)
{
	double x0 = -180, x1 = 180, y0 = -180, y1 = 180, k, side, px, py, c0, c1, r0, r1, x, y;
	int z, first = -1, last = -1, err = GEO_OK, drawn = 0, compressed = 0;
	Tile tile;

	for (z = 0; z <= GEO_MAX_ZOOM; z++)
		if (t->level[z].n)
		{
			first = first < 0 ? z : first;
			last = z;
		}
	if (first < 0)
		return GEO_ERR_EMPTY;
	if (t->west < t->east && t->south < t->north)
	{
		x0 = most(x0, t->west);
		x1 = least(x1, t->east);
		y0 = most(y0, north_of(t->south));
		y1 = least(y1, north_of(t->north));
	}
	/* What is said is often the whole world: where the tiles are is surer. The
	 * first zooms say it roughly, and the last may have less. */
	for (z = first; z <= last; z++)
	{
		const GeoLevel *l = &t->level[z];
		const double s = WORLD / (double)(1ul << z), a = most(x0, l->x0 * s - 180), b = least(x1, (l->x1 + 1) * s - 180);
		const double c = most(y0, 180 - (l->y1 + 1) * s), d = least(y1, 180 - l->y0 * s);
		if (!l->n)
			continue;
		if (a < b && c < d)
		{
			x0 = a;
			x1 = b;
			y0 = c;
			y1 = d;
		}
		else if (z == first)
		{
			/* (said to be where no tile is) */
			x0 = l->x0 * s - 180;
			x1 = (l->x1 + 1) * s - 180;
			y0 = 180 - (l->y1 + 1) * s;
			y1 = 180 - l->y0 * s;
		}
		if (l->x1 - l->x0 >= 7 || l->y1 - l->y0 >= 7)
			break;
	}
	if (!(x1 > x0) || !(y1 > y0))
		return GEO_ERR_EMPTY;

	k = least(width / (x1 - x0), height / (y1 - y0));
	for (z = 0; z < GEO_MAX_ZOOM && k * WORLD / (double)(1ul << z) > (t->raster ? 300 : 640); z++)
		;
	if (z > last)
		z = last;
	while (z > first && !t->level[z].n)
		z--;
	while (z < last && !t->level[z].n)
		z++;
	/* a whole number of pixels, so that the tiles join */
	side = floor(k * WORLD / (double)(1ul << z) + 1e-6);
	side = side < 64 ? 64 : side > 4096 ? 4096 : side;
	k = side * (double)(1ul << z) / WORLD;
	px = floor(((x0 + x1) / 2 + 180) * k - width / 2.0 + 0.5);
	py = floor((180 - (y0 + y1) / 2) * k - height / 2.0 + 0.5);
	g->tiles = t->alone ? 2 : 1;
	g->geographic = 1;
	g->vk = k;
	g->vx = px / k - 180;
	g->vy = 180 - py / k;
	c0 = most(floor(px / side), 0);
	c1 = least(floor((px + width - 1) / side), (double)(1ul << z) - 1);
	r0 = most(floor(py / side), 0);
	r1 = least(floor((py + height - 1) / side), (double)(1ul << z) - 1);

	if (t->ncredit)
		err = credit(g, t->credit, t->ncredit);
	else if (t->nmetadata)
		err = json_credit(g, t->metadata, t->nmetadata);
	if (err == GEO_OK && t->open)
		err = t->open(t, z, c0, r0, c1, r1);
	memset(&tile, 0, sizeof(tile));
	tile.g = g;
	tile.budget = 12000000;
	tile.side = WORLD / (double)(1ul << z);
	tile.zoom = t->alone ? 14 : z + log(side / 512) / log(2);
	for (y = r0; y <= r1 && err == GEO_OK; y++)
		for (x = c0; x <= c1 && err == GEO_OK; x++)
		{
			const unsigned char *p = NULL;
			unsigned char *open = NULL, *rgba;
			size_t n = 0;
			int w, h;
			err = t->tile(t, z, (unsigned long)x, (unsigned long)y, &p, &n);
			if (err != GEO_OK || !n)
				continue;
			if (n > 2 && p[0] == 0x1F && p[1] == 0x8B)
			{
				size_t m = 0;
				open = gunzip(p, n, &m);
				p = open;
				n = m;
				if (!open)
					continue;
			}
			rgba = geo_picture(p, n, &w, &h);
			if (rgba)
			{
				if (!g->under)
					g->under = calloc((size_t)width * height, 4);
				if (g->under)
					picture(g->under, (int)width, (int)height, rgba, w, h, (long)(x * side - px), (long)(y * side - py), (long)side);
				else
					err = GEO_ERR_MEMORY;
				free(rgba);
				drawn = 1;
			}
			else if (n > 1 && p[0] == 0x1A)
			{
				Pb b, s;
				unsigned long long v;
				unsigned int f;
				b.p = p;
				b.end = p + n;
				tile.x = x * tile.side - 180;
				tile.y = 180 - y * tile.side;
				tile.known = 0;
				while (err == GEO_OK && (f = field(&b, &s, &v)))
					if (f == 3)
						err = tile_layer(&tile, s);
				if (err == GEO_OK && tile.known)
					err = ground_of(&tile);
				drawn = 1;
			}
			else if (n > 2)
				compressed = 1;
			free(open);
		}
	free(tile.ring);
	free(tile.clip);
	if (err == GEO_OK && !drawn)
		err = compressed ? GEO_ERR_VARIANT : GEO_ERR_EMPTY;
	if (err == GEO_OK && g->ns)
		qsort(g->s, g->ns, sizeof(GeoShape), by_rank);
	return err;
}

/* ------------------------------------------------------------------------- */
/* PMTiles                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct
{
	unsigned long long id, offset;
	unsigned long length, run;
} Entry;

typedef struct
{
	const unsigned char *data;
	size_t size;
	unsigned long long leaves, nleaves, tiles, ntiles;
	int gzip;                /* of the directories */
	Entry *e;
	size_t n, cap;
} Pm;

static unsigned long long le(const unsigned char *p, int n)
{
	unsigned long long v = 0;
	while (n--)
		v = v << 8 | p[n];
	return v;
}

/* Tiles are numbered along the curve of Hilbert, after those of the zooms before. */
static int where(unsigned long long id, int *z, unsigned long *x, unsigned long *y)
{
	unsigned long long before = 0, count = 1, d, s;
	for (*z = 0; *z <= GEO_MAX_ZOOM && id - before >= count; (*z)++)
	{
		before += count;
		count *= 4;
	}
	if (*z > GEO_MAX_ZOOM)
		return 0;
	d = id - before;
	*x = *y = 0;
	for (s = 1; s < 1ull << *z; s *= 2)
	{
		const unsigned long rx = 1 & (unsigned long)(d / 2), ry = 1 & (unsigned long)(d ^ rx);
		if (!ry)
		{
			const unsigned long swap = *x;
			if (rx)
			{
				*x = (unsigned long)s - 1 - *x;
				*y = (unsigned long)s - 1 - *y;
				*x = *x ^ *y;
				*y = *x ^ *y;
				*x = *x ^ *y;
			}
			else
			{
				*x = *y;
				*y = swap;
			}
		}
		*x += (unsigned long)s * rx;
		*y += (unsigned long)s * ry;
		d /= 4;
	}
	return 1;
}

static unsigned long long id_of(int z, unsigned long x, unsigned long y)
{
	unsigned long long id = 0;
	unsigned long s;
	int i;
	for (i = 0; i < z; i++)
		id += 1ull << (2 * i);
	for (s = (1ul << z) / 2; s; s /= 2)
	{
		const unsigned long rx = (x & s) != 0, ry = (y & s) != 0;
		id += (unsigned long long)s * s * ((3 * rx) ^ ry);
		if (!ry)
		{
			const unsigned long swap = x;
			if (rx)
			{
				x = s - 1 - (x & (s - 1));
				y = s - 1 - (y & (s - 1));
				{
					const unsigned long w = x;
					x = y;
					y = w;
				}
			}
			else
			{
				x = y;
				y = swap;
			}
		}
		x &= s - 1;
		y &= s - 1;
	}
	return id;
}

static int directory(Pm *m, unsigned long long offset, unsigned long long length, int depth)
{
	unsigned char *open = NULL;
	size_t n, i, from;
	unsigned long long id = 0;
	Entry *e;
	Pb b;
	int err;
	if (offset > m->size || length > m->size - offset || depth > 4)
		return GEO_ERR_BITSTREAM;
	b.p = m->data + offset;
	b.end = b.p + length;
	if (m->gzip)
	{
		open = gunzip(b.p, (size_t)length, &n);
		if (!open)
			return GEO_ERR_BITSTREAM;
		b.p = open;
		b.end = open + n;
	}
	n = (size_t)number(&b);
	/* (each has four numbers of a byte or more) */
	if (n > (size_t)(b.end - b.p) / 4 || !(e = malloc((n + 1) * sizeof(*e))))
	{
		free(open);
		return GEO_ERR_BITSTREAM;
	}
	for (i = 0; i < n; i++)
		e[i].id = id += number(&b);
	for (i = 0; i < n; i++)
	{
		const unsigned long long v = number(&b);
		e[i].run = v < 0xFFFFFFFF ? (unsigned long)v : 0xFFFFFFFF;
	}
	for (i = 0; i < n; i++)
	{
		const unsigned long long v = number(&b);
		e[i].length = v < 0xFFFFFFFF ? (unsigned long)v : 0xFFFFFFFF;
	}
	for (i = 0; i < n; i++)
	{
		const unsigned long long v = number(&b);
		e[i].offset = v || !i ? v - 1 : e[i - 1].offset + e[i - 1].length;
	}
	free(open);
	err = GEO_OK;
	for (i = 0; i < n && err == GEO_OK; i = from)
	{
		for (from = i; from < n && e[from].run; from++)
			;
		if (from > i)
		{
			err = geo_grow((void **)&m->e, &m->cap, m->n, from - i, sizeof(Entry));
			if (err == GEO_OK)
			{
				memcpy(m->e + m->n, e + i, (from - i) * sizeof(Entry));
				m->n += from - i;
			}
		}
		if (from < n && err == GEO_OK)
		{
			if (e[from].offset > m->nleaves || e[from].length > m->nleaves - e[from].offset)
				err = GEO_ERR_BITSTREAM;
			else
				err = directory(m, m->leaves + e[from].offset, e[from].length, depth + 1);
			from++;
		}
	}
	free(e);
	return err;
}

static int pm_tile(GeoTiles *t, int z, unsigned long x, unsigned long y, const unsigned char **data, size_t *size)
{
	const Pm *m = t->from;
	const unsigned long long id = id_of(z, x, y);
	size_t lo = 0, hi = m->n;
	*size = 0;
	/* the last one that is not after */
	while (lo < hi)
	{
		const size_t mid = (lo + hi) / 2;
		if (m->e[mid].id <= id)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo && id - m->e[lo - 1].id < m->e[lo - 1].run)
	{
		const Entry *e = &m->e[lo - 1];
		if (e->offset <= m->ntiles && e->length <= m->ntiles - e->offset)
		{
			*data = m->data + m->tiles + e->offset;
			*size = e->length;
		}
	}
	return GEO_OK;
}

int geo_load_pmtiles(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height)
{
	GeoTiles t;
	Pm m;
	unsigned long long at, n;
	unsigned char *text = NULL;
	size_t i, work = 0;
	int err;
	if (size < 127 || memcmp(data, "PM", 2) != 0)
		return GEO_ERR_BITSTREAM;
	if (memcmp(data, "PMTiles\3", 8) != 0)
		return GEO_ERR_VARIANT;
	memset(&t, 0, sizeof(t));
	memset(&m, 0, sizeof(m));
	m.data = data;
	m.size = size;
	m.leaves = le(data + 40, 8);
	m.nleaves = le(data + 48, 8);
	m.tiles = le(data + 56, 8);
	if (m.tiles > size)
		return GEO_ERR_BITSTREAM;
	/* (a file cut short still has its first tiles) */
	m.ntiles = le(data + 64, 8) < size - m.tiles ? le(data + 64, 8) : size - m.tiles;
	if (data[97] > 2 || data[98] > 2)
		return GEO_ERR_VARIANT;
	m.gzip = data[97] == 2;
	t.from = &m;
	t.tile = pm_tile;
	t.raster = data[99] >= 2 && data[99] <= 5;
	t.west = (double)(int)le(data + 102, 4) / 1e7;
	t.south = (double)(int)le(data + 106, 4) / 1e7;
	t.east = (double)(int)le(data + 110, 4) / 1e7;
	t.north = (double)(int)le(data + 114, 4) / 1e7;
	at = le(data + 24, 8);
	n = le(data + 32, 8);
	if (at <= size && n <= size - at && n)
	{
		size_t k = (size_t)n;
		if (m.gzip)
			text = gunzip(data + at, k, &k);
		if (!m.gzip || text)
		{
			t.metadata = text ? (const char *)text : (const char *)data + at;
			t.nmetadata = k;
		}
	}
	err = directory(&m, le(data + 8, 8), le(data + 16, 8), 0);
	for (i = 0; i < m.n && err == GEO_OK; i++)
	{
		unsigned long k = 0;
		/* the sea is a long run of the same tile */
		while (k < m.e[i].run)
		{
			unsigned long x, y;
			int z;
			GeoLevel *l;
			if (where(m.e[i].id + k, &z, &x, &y))
			{
				l = &t.level[z];
				if (!l->n++)
				{
					l->x0 = l->x1 = (double)x;
					l->y0 = l->y1 = (double)y;
				}
				l->x0 = least(l->x0, (double)x);
				l->x1 = most(l->x1, (double)x);
				l->y0 = least(l->y0, (double)y);
				l->y1 = most(l->y1, (double)y);
			}
			k = ++work < 5000000 && k < 65536 ? k + 1 : k + 1 < m.e[i].run - 1 ? m.e[i].run - 1 : k + 1;
		}
	}
	if (err == GEO_OK)
		err = geo_draw_tiles(g, &t, width, height);
	free(text);
	free(m.e);
	return err;
}

/* ------------------------------------------------------------------------- */
/* One tile                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct { const unsigned char *data; size_t size; } One;

static int one_tile(GeoTiles *t, int z, unsigned long x, unsigned long y, const unsigned char **data, size_t *size)
{
	const One *o = t->from;
	(void)z;
	(void)x;
	(void)y;
	*data = o->data;
	*size = o->size;
	return GEO_OK;
}

int geo_load_mvt(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height)
{
	GeoTiles t;
	One o;
	memset(&t, 0, sizeof(t));
	o.data = data;
	o.size = size;
	t.from = &o;
	t.level[0].n = 1;
	t.alone = 1;
	t.tile = one_tile;
	return geo_draw_tiles(g, &t, width, height);
}
