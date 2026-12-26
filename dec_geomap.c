/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / map filter: GeoJSON, KML, KMZ, GPX,
 *  Shapefile, GeoPackage, PMTiles, MBTiles and MVT, drawn as one picture.
 *
 *  The readers and the drawing (geo*.c) have no GPAC dependency, see geo.h.
 *  The format is chosen from the file extension: XML and JSON have no magic
 *  number.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <stdlib.h>

#include "geo.h"
#include "tile_pipe.h"

/* A WebP tile: as it is in the file, then its pixels. */
typedef struct
{
	u8 *data;
	u32 size;
	u8 *rgba;
	int width, height;
} WebpTile;

typedef struct
{
	GF_FilterPid *ipid, *opid;
	Bool is_playing;
	GeoFormat format;
	Bool has_format;
	TilePipe *pipe;      /* to the WebP decoder and back */
	WebpTile *tiles;     /* in the order the map asks for them */
	u32 nb_tiles, alloc, sent, back, used;
	Bool waiting;        /* the map was read once, and drawn without them */
} GF_GeoMapDecCtx;

/* The picture has no size of its own: this one. */
#define PIC_WIDTH 1024
#define PIC_HEIGHT 768

static void geomapdec_reset(GF_GeoMapDecCtx *ctx)
{
	u32 i;
	for (i = 0; i < ctx->nb_tiles; i++)
	{
		if (ctx->tiles[i].data)
			gf_free(ctx->tiles[i].data);
		free(ctx->tiles[i].rgba);
	}
	if (ctx->tiles)
		gf_free(ctx->tiles);
	ctx->tiles = NULL;
	ctx->nb_tiles = ctx->alloc = ctx->sent = ctx->back = ctx->used = 0;
	ctx->waiting = GF_FALSE;
}

/* The first time the map is read: its WebP tiles are kept aside. */
static unsigned char *keep_webp(void *udta, const unsigned char *data, size_t size, int *width, int *height)
{
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)udta;
	WebpTile *t;

	if (ctx->nb_tiles == ctx->alloc)
	{
		const u32 n = ctx->alloc ? ctx->alloc * 2 : 32;
		t = (WebpTile *)gf_realloc(ctx->tiles, n * sizeof(WebpTile));
		if (!t)
			return NULL;
		ctx->tiles = t;
		ctx->alloc = n;
	}
	t = &ctx->tiles[ctx->nb_tiles];
	memset(t, 0, sizeof(*t));
	t->data = (u8 *)gf_malloc(size);
	if (t->data)
	{
		memcpy(t->data, data, size);
		t->size = (u32)size;
	}
	ctx->nb_tiles++;
	return NULL;
}

/* The second time: their pixels are there. */
static unsigned char *give_webp(void *udta, const unsigned char *data, size_t size, int *width, int *height)
{
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)udta;
	WebpTile *t = ctx->used < ctx->nb_tiles ? &ctx->tiles[ctx->used++] : NULL;
	unsigned char *rgba = t ? t->rgba : NULL;
	if (rgba)
	{
		*width = t->width;
		*height = t->height;
		t->rgba = NULL;
	}
	return rgba;
}

static void geomapdec_send(void *udta)
{
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)udta;
	Bool room = GF_TRUE;
	if (!ctx->waiting)
		return;
	while (room && ctx->sent < ctx->nb_tiles)
	{
		WebpTile *t = &ctx->tiles[ctx->sent++];
		if (!t->data)
			continue;
		room = tile_pipe_send(ctx->pipe, TILE_CODEC_WEBP, 0, 0, ctx->sent, t->data, t->size);
		gf_free(t->data);
		t->data = NULL;
	}
	if (ctx->sent == ctx->nb_tiles)
		tile_pipe_end(ctx->pipe);
}

/* GF_FALSE while a tile is still away. */
static Bool geomapdec_take(GF_GeoMapDecCtx *ctx)
{
	for (; ctx->back < ctx->sent; ctx->back++)
	{
		WebpTile *t = &ctx->tiles[ctx->back];
		TilePixels p;
		u32 x, y, bpp;
		switch (tile_pipe_take(ctx->pipe, ctx->back + 1, &p))
		{
		case TILE_WAIT:
			return GF_FALSE;
		case TILE_LOST:
			break;
		case TILE_HERE:
			bpp = p.pixfmt == GF_PIXEL_RGBA ? 4 : 3;
			if (p.width <= 8192 && p.height <= 8192 && p.stride >= p.width * bpp && (t->rgba = malloc((size_t)p.width * p.height * 4)))
			{
				u8 *to = t->rgba;
				t->width = (int)p.width;
				t->height = (int)p.height;
				for (y = 0; y < p.height; y++)
				{
					const u8 *from = p.data + (size_t)y * p.stride;
					for (x = 0; x < p.width; x++, from += bpp, to += 4)
					{
						memcpy(to, from, 3);
						to[3] = bpp == 4 ? from[3] : 255;
					}
				}
			}
			tile_pipe_drop(ctx->pipe);
			break;
		}
	}
	return ctx->back == ctx->nb_tiles;
}

static GF_Err geomapdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)gf_filter_get_udta(filter);

	if (tile_pipe_configure(ctx->pipe, pid, is_remove))
		return GF_OK;
	if (is_remove)
	{
		if (pid != ctx->ipid)
			return GF_OK;
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	if (ctx->ipid && ctx->ipid != pid)
		return GF_REQUIRES_NEW_INSTANCE;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	/* Resolve the format here rather than in process: the extension is what
	 * selects the decoder, and knowing it early keeps the failure - an
	 * extension we do not serve - out of the data path. */
	ctx->has_format = GF_FALSE;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_FILE_EXT);
	if (p && p->value.string && geo_format_from_ext(p->value.string, &ctx->format))
		ctx->has_format = GF_TRUE;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_RGB));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(PIC_WIDTH));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(PIC_HEIGHT));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(PIC_WIDTH * 3));

	if (!ctx->pipe)
	{
		GF_Err e;
		ctx->pipe = tile_pipe_new(filter, "geomaptiles", geomapdec_send, ctx, &e);
		return e;
	}
	return GF_OK;
}

static Bool geomapdec_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)gf_filter_get_udta(filter);
	switch (evt->base.type)
	{
	case GF_FEVT_PLAY:
		ctx->is_playing = GF_TRUE;
		return GF_FALSE;
	case GF_FEVT_STOP:
		ctx->is_playing = GF_FALSE;
		return GF_FALSE;
	default:
		return GF_FALSE;
	}
}

static GF_Err geomapdec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	u8 *data, *output;
	u32 size;
	int res;
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)gf_filter_get_udta(filter);

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = (u8 *)gf_filter_pck_get_data(pck, &size);
	if (!data)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}
	if (!ctx->has_format)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GeoMapDec] No file extension to select a decoder from\n"));
		return GF_NOT_SUPPORTED;
	}

	if (ctx->waiting && !geomapdec_take(ctx))
		return GF_OK;

	dst_pck = gf_filter_pck_new_alloc(ctx->opid, PIC_WIDTH * PIC_HEIGHT * 3, &output);
	if (!dst_pck)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}
	geo_set_webp(ctx->waiting ? give_webp : keep_webp, ctx);
	res = geo_draw_file(ctx->format, data, size, PIC_WIDTH, PIC_HEIGHT, output);
	geo_set_webp(NULL, NULL);
	if (!ctx->waiting && ctx->nb_tiles)
	{
		gf_filter_pck_discard(dst_pck);
		ctx->waiting = GF_TRUE;
		tile_pipe_wake(ctx->pipe);
		return GF_OK;
	}
	geomapdec_reset(ctx);
	gf_filter_pid_drop_packet(ctx->ipid);
	if (res != GEO_OK)
	{
		gf_filter_pck_discard(dst_pck);
		gf_filter_pid_set_eos(ctx->opid);
	}

	switch (res)
	{
	case GEO_OK:
		break;
	case GEO_ERR_MEMORY:
		return GF_OUT_OF_MEM;
	case GEO_ERR_VARIANT:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GeoMapDec] Unsupported variant of this format\n"));
		return GF_NOT_SUPPORTED;
	case GEO_ERR_EMPTY:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GeoMapDec] Nothing to draw in this file\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	default:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[GeoMapDec] Truncated or malformed file\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	}

	gf_filter_pck_set_cts(dst_pck, 0);
	gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
	gf_filter_pck_send(dst_pck);

	gf_filter_pid_set_eos(ctx->opid);
	return GF_EOS;
}

static GF_Err geomapdec_initialize(GF_Filter *filter)
{
	tile_pipe_accept(filter);
	return GF_OK;
}

static void geomapdec_finalize(GF_Filter *filter)
{
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)gf_filter_get_udta(filter);
	tile_pipe_del(ctx->pipe);
	geomapdec_reset(ctx);
}

static const GF_FilterCapability GeoMapDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "geojson|geojsonl|kml|kmz|gpx|shp|gpkg|pmtiles|mbtiles|mvt"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "application/geo+json|application/vnd.geo+json|application/geo+json-seq|application/vnd.google-earth.kml+xml|application/vnd.google-earth.kmz|application/gpx+xml|application/vnd.shp|application/x-esri-shape|application/geopackage+sqlite3|application/geopackage+vnd.sqlite3|application/vnd.pmtiles|application/vnd.mapbox-vector-tile"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
		{0},
		TILE_CAPS_DECODED,
};

static const GF_FilterCapability GeoMapTilesCaps[] =
	{
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, TILE_CODEC_WEBP),
};

GF_FilterRegister GeoMapTilesRegister = {
	.name = "geomaptiles",
	GF_FS_SET_DESCRIPTION("WebP tiles of a map")
		GF_FS_SET_HELP("This filter is loaded by geomapdec, and sends the WebP tiles of a map to the decoder of that format.")
			.flags = GF_FS_REG_EXPLICIT_ONLY,
	.private_size = sizeof(TileSourceCtx),
	SETCAPS(GeoMapTilesCaps),
	.process = tile_source_process,
	.finalize = tile_source_finalize,
};

GF_FilterRegister GeoMapDecoderRegister = {
	.name = "geomapdec",
	GF_FS_SET_DESCRIPTION("Map viewer (GeoJSON, KML, KMZ, GPX, Shapefile, GeoPackage, PMTiles, MBTiles)")
		GF_FS_SET_HELP("This filter draws geographic data as a picture of 1024 x 768 pixels: GeoJSON, KML, KMZ, GPX, ESRI Shapefile (.shp), GeoPackage, and the maps made of tiles, PMTiles, MBTiles and vector tiles (.mvt). Points, lines and surfaces are drawn on a grid of coordinates, with their names and colours; there is no map underneath. Of a map made of tiles, the zoom that fits the picture is drawn, as a street map when its layers are those of a usual schema.")
			.private_size = sizeof(GF_GeoMapDecCtx),
	SETCAPS(GeoMapDecCaps),
	.configure_pid = geomapdec_configure_pid,
	.process = geomapdec_process,
	.process_event = geomapdec_process_event,
	.initialize = geomapdec_initialize,
	.finalize = geomapdec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE geomapdec_register(GF_FilterSession *session)
{
	return &GeoMapDecoderRegister;
}

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE geomaptiles_register(GF_FilterSession *session)
{
	return &GeoMapTilesRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_geomapdec(void) {
	gf_filter_auto_register("geomapdec", geomapdec_register);
	gf_filter_auto_register("geomaptiles", geomaptiles_register);
}
