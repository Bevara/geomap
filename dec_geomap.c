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

typedef struct
{
	GF_FilterPid *ipid, *opid;
	Bool is_playing;
	GeoFormat format;
	Bool has_format;
} GF_GeoMapDecCtx;

/* The picture has no size of its own: this one. */
#define PIC_WIDTH 1024
#define PIC_HEIGHT 768

static GF_Err geomapdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_GeoMapDecCtx *ctx = (GF_GeoMapDecCtx *)gf_filter_get_udta(filter);

	if (is_remove)
	{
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

	dst_pck = gf_filter_pck_new_alloc(ctx->opid, PIC_WIDTH * PIC_HEIGHT * 3, &output);
	if (!dst_pck)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}
	res = geo_draw_file(ctx->format, data, size, PIC_WIDTH, PIC_HEIGHT, output);
	gf_filter_pid_drop_packet(ctx->ipid);
	if (res != GEO_OK)
		gf_filter_pck_discard(dst_pck);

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

static void geomapdec_finalize(GF_Filter *filter)
{
}

static const GF_FilterCapability GeoMapDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "geojson|geojsonl|kml|kmz|gpx|shp|gpkg|pmtiles|mbtiles|mvt"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "application/geo+json|application/vnd.geo+json|application/geo+json-seq|application/vnd.google-earth.kml+xml|application/vnd.google-earth.kmz|application/gpx+xml|application/vnd.shp|application/x-esri-shape|application/geopackage+sqlite3|application/geopackage+vnd.sqlite3|application/vnd.pmtiles|application/vnd.mapbox-vector-tile"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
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
	.finalize = geomapdec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE geomapdec_register(GF_FilterSession *session)
{
	return &GeoMapDecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_geomapdec(void) {
    gf_filter_auto_register("geomapdec", geomapdec_register);
}
