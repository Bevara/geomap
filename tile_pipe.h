/*
 *  A filter that opens a container of pictures, but leaves each picture to the
 *  decoder of its format, and takes the pixels back to put them together.
 *
 *      file -> filter -> one picture
 *               ^   :
 *         decoders  :  (coded pictures, by memory)
 *               ^   v
 *             its source
 *
 *  A filter cannot be fed by its own outputs, so there are two: the filter itself,
 *  and a source without input that it loads, which sends the coded pictures. The
 *  session finds the decoders and puts them between the two.
 *
 *  The same file is in wsi, grib, geomap and libtiff.
 */
#ifndef TILE_PIPE_H
#define TILE_PIPE_H

#include <gpac/filters.h>
#include <gpac/constants.h>

/* Codecs that GPAC has no name for; libjxr and libwebp take them by value. */
#define TILE_CODEC_JXR GF_4CC('J', 'X', 'R', ' ')
#define TILE_CODEC_WEBP GF_4CC('W', 'E', 'B', 'P')
/* Samples that GPAC has no name for, little endian: 16-bit grey, 16-bit RGB, and
 * 32-bit signed integers. */
#define TILE_GREY16 GF_4CC('G', 'R', '1', '6')
#define TILE_RGB48 GF_4CC('R', 'G', '4', '8')
#define TILE_S32 GF_4CC('G', 'R', '3', '2')

typedef struct TilePipe TilePipe;

/* A picture that came back. The data are the decoder's, until tile_pipe_drop(). */
typedef struct
{
	const u8 *data;
	u32 size, width, height, stride, pixfmt;
} TilePixels;

/* Loads the source, a register of the same module made with TILE_SOURCE_REGISTER.
 * send is called when there is room for more: it calls tile_pipe_send() for the
 * pictures that are left, while it returns GF_TRUE, and tile_pipe_end() after the
 * last. */
TilePipe *tile_pipe_new(GF_Filter *filter, const char *source, void (*send)(void *udta), void *udta, GF_Err *e);
/* To be called by the finalize of the filter. */
void tile_pipe_del(TilePipe *p);
/* To be called in initialize: the decoded pictures are inputs beside the file. */
void tile_pipe_accept(GF_Filter *filter);

/* GF_TRUE when pid brings decoded pictures, or did when is_remove: the filter's
 * configure_pid then has nothing else to do. */
Bool tile_pipe_configure(TilePipe *p, GF_FilterPid *pid, Bool is_remove);

/* Lets the source work, to be called when there is something to send. */
void tile_pipe_wake(TilePipe *p);

/* Sends one picture; id grows from one to the next, from 1. reduce: the decoder may
 * divide its sides by 2 to this power; the size of what comes back tells. pixfmt:
 * what the container says of the samples, or 0. GF_FALSE when enough wait already:
 * the picture was then sent all the same. */
Bool tile_pipe_send(TilePipe *p, u32 codec, u32 reduce, u32 pixfmt, u32 id, const u8 *data, u32 size);
/* Nothing more will be sent, or not before the ones sent have been answered. */
void tile_pipe_end(TilePipe *p);

typedef enum
{
	TILE_WAIT, /* not back yet */
	TILE_HERE,
	TILE_LOST  /* the decoder refused it, or there is no decoder */
} TileState;

/* What became of a picture. They are asked for in the order they were sent. */
TileState tile_pipe_take(TilePipe *p, u32 id, TilePixels *pixels);
void tile_pipe_drop(TilePipe *p);

GF_Err tile_source_process(GF_Filter *filter);
void tile_source_finalize(GF_Filter *filter);

typedef struct
{
	TilePipe *pipe;
} TileSourceCtx;

/* The capabilities of the filter for what comes back: only once it is there, so
 * that no other picture is ever sent through it. */
#define TILE_CAPS_DECODED \
	CAP_UINT(GF_CAPS_INPUT_LOADED_FILTER, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL), \
	CAP_UINT(GF_CAPS_INPUT_LOADED_FILTER, GF_PROP_PID_CODECID, GF_CODECID_RAW)

#endif
