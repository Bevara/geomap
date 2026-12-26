/*
 *  Geographic data (GeoJSON, KML and KMZ, GPX, Shapefile, GeoPackage,
 *  and the tiles of web maps: PMTiles, MBTiles, MVT) drawn as one map.
 *
 *  This file is part of the Bevara filters, LGPL-2.1-or-later.
 *
 *  The readers (geo_json.c, geo_xml.c, geo_shp.c, geo_gpkg.c, geo_tiles.c) all fill the same Geo, which
 *  geo_draw.c projects and draws. None of it depends on GPAC: these files also
 *  build natively, which is how they are checked.
 */
#ifndef GEO_H
#define GEO_H

#include <stddef.h>

typedef enum
{
	GEO_OK = 0,
	GEO_ERR_MEMORY = -1,
	GEO_ERR_BITSTREAM = -2,
	GEO_ERR_VARIANT = -3,
	GEO_ERR_EMPTY = -4
} GeoError;

typedef enum { GEO_JSON, GEO_KML, GEO_KMZ, GEO_GPX, GEO_SHP, GEO_GPKG, GEO_PMTILES, GEO_MBTILES, GEO_MVT } GeoFormat;

typedef enum { GEO_POINTS, GEO_LINES, GEO_POLYGON } GeoKind;

/* What a style sets: the rest is left to the drawing. */
enum
{
	GEO_HAS_LINE = 1,    /* line[] */
	GEO_HAS_WIDTH = 2,
	GEO_HAS_FILL = 4,    /* fill[] */
	GEO_HAS_MARK = 8,    /* mark[] */
	GEO_HAS_DRAWN = 16   /* no_line and no_fill */
};

typedef struct
{
	unsigned char line[4], fill[4], mark[4]; /* RGBA, not premultiplied */
	float width;                             /* pixels */
	unsigned char no_line, no_fill;
	unsigned int has;
} GeoStyle;

typedef struct { double x, y; } GeoPoint;            /* longitude and latitude, or a plane's */
typedef struct { size_t first, count; } GeoRing;     /* points */

typedef struct
{
	GeoKind kind;
	size_t ring, nrings;
	size_t name;                                     /* in text, 0 for none */
	size_t url;                                      /* KML: the style it shares, 0 for none */
	unsigned int group;                              /* those that go together, for the colour; of tiles, the order */
	int hidden;
	GeoStyle style;
} GeoShape;

typedef struct
{
	GeoPoint *p;
	GeoRing *r;
	GeoShape *s;
	char *text;                                      /* names, each ended by a zero; starts with one */
	size_t np, nr, ns, ntext, cp, cr, cs, ctext;
	int geographic;                                  /* always longitudes and latitudes */
	/* A map made of tiles comes with its view: the points are already in the
	 * projection of web maps, in degrees of longitude both ways. */
	int tiles;                                       /* 2: a map without coordinates */
	double vx, vy, vk;                               /* top left corner, pixels per degree */
	unsigned char *under;                            /* RGBA, the size of the picture: pictures laid on it */
	size_t credit;                                   /* in text: whose map it is */
} Geo;

int geo_format_from_ext(const char *ext, GeoFormat *format);
/* Draws the whole file as width x height RGB. */
int geo_draw_file(GeoFormat format, const unsigned char *data, size_t size,
                  unsigned int width, unsigned int height, unsigned char *rgb);

/* WebP pictures are decoded elsewhere: this is called for each one, always in the
 * same order for a file, and gives its pixels as RGBA, to be freed, or NULL. */
typedef unsigned char *(*GeoWebp)(void *udta, const unsigned char *data, size_t size, int *width, int *height);
void geo_set_webp(GeoWebp reader, void *udta);

/* --- between the files of the filter --- */

int geo_init(Geo *g);
void geo_free(Geo *g);
int geo_load(Geo *g, GeoFormat format, const unsigned char *data, size_t size, unsigned int width, unsigned int height);

int geo_load_json(Geo *g, const char *data, size_t size);
int geo_load_kml(Geo *g, const char *data, size_t size);
int geo_load_kmz(Geo *g, const unsigned char *data, size_t size);
int geo_load_gpx(Geo *g, const char *data, size_t size);
int geo_load_shp(Geo *g, const unsigned char *data, size_t size);
int geo_load_gpkg(Geo *g, const unsigned char *data, size_t size);
/* The size is that of the picture, which the tiles are chosen for. */
int geo_load_pmtiles(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height);
int geo_load_mbtiles(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height);
int geo_load_mvt(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height);
int geo_draw(Geo *g, unsigned int width, unsigned int height, unsigned char *rgb);

/* Room for more items after the n in use. */
int geo_grow(void **array, size_t *cap, size_t n, size_t more, size_t item);
/* A shape is begun, its rings too, then points are added to the last ring; an
 * empty ring and an empty shape are taken back by geo_end. */
int geo_begin(Geo *g, GeoKind kind);
int geo_ring(Geo *g);
int geo_point(Geo *g, double x, double y);
void geo_end(Geo *g);
/* Copies a text, without its line breaks, cut at 120 bytes; 0 if empty. */
int geo_text(Geo *g, const char *s, size_t len, size_t *at);
/* A decimal number at *s, which moves after it. */
int geo_number(const char **s, const char *end, double *v);
/* A PNG, JPEG or WebP picture as RGBA, to be freed; NULL if it is none. */
unsigned char *geo_picture(const unsigned char *data, size_t size, int *width, int *height);

/* Where tiles are looked for. A tile stays valid until the source is closed;
 * rows are counted from the north. */
#define GEO_MAX_ZOOM 26
typedef struct
{
	long n;                                          /* tiles there are, 0 for none */
	double x0, y0, x1, y1;                           /* columns and rows, the last ones included */
} GeoLevel;

typedef struct GeoTiles GeoTiles;
struct GeoTiles
{
	void *from;
	GeoLevel level[GEO_MAX_ZOOM + 1];
	double west, south, east, north;                 /* degrees; west >= east if not said */
	const char *metadata;                            /* JSON, or NULL */
	size_t nmetadata;
	int raster;                                      /* pictures rather than shapes */
	int alone;                                       /* one tile, nobody knows from where */
	const char *credit;                              /* or already found */
	size_t ncredit;
	/* called once, with the part that is drawn, before the tiles are asked for */
	int (*open)(GeoTiles *t, int z, double x0, double y0, double x1, double y1);
	/* GEO_OK, with no size for a tile that is not there */
	int (*tile)(GeoTiles *t, int z, unsigned long x, unsigned long y, const unsigned char **data, size_t *size);
};
int geo_draw_tiles(Geo *g, GeoTiles *t, unsigned int width, unsigned int height);

/* Inflates zlib-less data; the size it gave, or -1. */
long geo_inflate(unsigned char *out, size_t size, const unsigned char *in, size_t len);

#endif
