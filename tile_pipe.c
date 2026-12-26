/* See tile_pipe.h. */
#include <emscripten/emscripten.h>
#include <string.h>

#include "tile_pipe.h"

/* on a coded picture, and found again on its pixels: its number */
#define PCK_TILE GF_4CC('T', 'I', 'L', 'N')
/* on the pid of a codec: its place in the list, from 1 */
#define PID_TILES GF_4CC('T', 'I', 'L', 'P')
/* the decoders know this one: the pictures are pieces of a larger one, and may be
 * reduced */
#define PID_REDUCE GF_4CC('R', 'D', 'U', 'C')

/* coded pictures that may wait for their decoder */
#define MAX_WAITING 32

typedef struct
{
	u32 codec, reduce, pixfmt;
	GF_FilterPid *coded;   /* output of the source */
	GF_FilterPid *decoded; /* input of the filter */
	u32 last;              /* the last one sent */
	Bool ended;            /* nothing more goes there */
	Bool lost;             /* the decoder went away */
} Lane;

typedef struct
{
	u32 id;
	Lane *lane;
} Sent;

struct TilePipe
{
	GF_Filter *filter, *source;
	void (*send)(void *udta);
	void *udta;
	GF_List *lanes; /* Lane */
	Sent *sent;     /* in the order of their numbers */
	u32 nb_sent, first, alloc;
	u32 waiting;    /* packets that the decoders still hold */
	Lane *holds;    /* whose packet was given by tile_pipe_take() */
};

TilePipe *tile_pipe_new(GF_Filter *filter, const char *source, void (*send)(void *udta), void *udta, GF_Err *e)
{
	char name[64];
	TilePipe *p;

	*e = GF_OUT_OF_MEM;
	GF_SAFEALLOC(p, TilePipe);
	if (!p)
		return NULL;
	p->filter = filter;
	p->send = send;
	p->udta = udta;
	p->lanes = gf_list_new();
	/* RSID: its pids only go to a filter that asks for them, this one */
	snprintf(name, sizeof(name), "%s:RSID", source);
	*e = GF_OK;
	p->source = p->lanes ? gf_filter_connect_source(filter, name, NULL, GF_FALSE, e) : NULL;
	if (!p->source)
	{
		if (!*e)
			*e = GF_FILTER_NOT_FOUND;
		tile_pipe_del(p);
		return NULL;
	}
	((TileSourceCtx *)gf_filter_get_udta(p->source))->pipe = p;
	*e = gf_filter_set_source(filter, p->source, NULL);
	return p;
}

void tile_pipe_del(TilePipe *p)
{
	Lane *l;
	if (!p)
		return;
	if (p->source)
		((TileSourceCtx *)gf_filter_get_udta(p->source))->pipe = NULL;
	while ((l = gf_list_pop_back(p->lanes)))
		gf_free(l);
	gf_list_del(p->lanes);
	if (p->sent)
		gf_free(p->sent);
	gf_free(p);
}

void tile_pipe_accept(GF_Filter *filter)
{
	gf_filter_set_max_extra_input_pids(filter, 255);
}

Bool tile_pipe_configure(TilePipe *p, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *prop;
	Lane *l;
	u32 i = 0;

	if (!p)
		return GF_FALSE;
	if (is_remove)
	{
		while ((l = gf_list_enum(p->lanes, &i)))
			if (l->decoded == pid)
			{
				l->decoded = NULL;
				l->lost = GF_TRUE;
				if (p->holds == l)
					p->holds = NULL;
				gf_filter_post_process_task(p->filter);
				return GF_TRUE;
			}
		return GF_FALSE;
	}
	prop = gf_filter_pid_get_property(pid, PID_TILES);
	l = prop && prop->value.uint ? gf_list_get(p->lanes, prop->value.uint - 1) : NULL;
	if (!l)
		return GF_FALSE;
	if (!l->decoded)
		gf_filter_pid_set_framing_mode(pid, GF_TRUE);
	l->decoded = pid;
	return GF_TRUE;
}

void tile_pipe_wake(TilePipe *p)
{
	if (p && p->source)
		gf_filter_post_process_task(p->source);
}

/* The decoder is done with a picture: there is room for another. */
static void released(GF_Filter *source, GF_FilterPid *pid, GF_FilterPacket *pck)
{
	TilePipe *p = ((TileSourceCtx *)gf_filter_get_udta(source))->pipe;
	if (!p)
		return;
	if (p->waiting)
		p->waiting--;
	if (p->waiting == MAX_WAITING / 2)
		tile_pipe_wake(p);
}

static Lane *lane_for(TilePipe *p, u32 codec, u32 reduce, u32 pixfmt)
{
	Lane *l;
	u32 i = 0;

	while ((l = gf_list_enum(p->lanes, &i)))
		if (!l->ended && !l->lost && l->codec == codec && l->reduce == reduce && l->pixfmt == pixfmt)
			return l;
	GF_SAFEALLOC(l, Lane);
	if (!l)
		return NULL;
	l->codec = codec;
	l->reduce = reduce;
	l->pixfmt = pixfmt;
	gf_list_add(p->lanes, l);
	l->coded = gf_filter_pid_new(p->source);
	gf_filter_pid_set_property(l->coded, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(l->coded, GF_PROP_PID_CODECID, &PROP_UINT(codec));
	gf_filter_pid_set_property(l->coded, GF_PROP_PID_TIMESCALE, &PROP_UINT(1000));
	gf_filter_pid_set_property(l->coded, GF_PROP_PID_ID, &PROP_UINT(gf_list_count(p->lanes)));
	if (pixfmt)
		gf_filter_pid_set_property(l->coded, GF_PROP_PID_PIXFMT, &PROP_UINT(pixfmt));
	gf_filter_pid_set_property(l->coded, PID_REDUCE, &PROP_UINT(reduce));
	gf_filter_pid_set_property(l->coded, PID_TILES, &PROP_UINT(gf_list_count(p->lanes)));
	return l;
}

Bool tile_pipe_send(TilePipe *p, u32 codec, u32 reduce, u32 pixfmt, u32 id, const u8 *data, u32 size)
{
	Lane *l = lane_for(p, codec, reduce, pixfmt);
	GF_FilterPacket *pck;
	u8 *output;

	if (p->nb_sent == p->alloc)
	{
		u32 n = p->alloc ? p->alloc * 2 : 64;
		Sent *grown;
		if (p->first > p->alloc / 2)
		{
			p->nb_sent -= p->first;
			memmove(p->sent, p->sent + p->first, p->nb_sent * sizeof(Sent));
			p->first = 0;
		}
		else
		{
			grown = gf_realloc(p->sent, n * sizeof(Sent));
			if (!grown)
				return GF_FALSE; /* never answered: lost */
			p->sent = grown;
			p->alloc = n;
		}
	}
	pck = l ? gf_filter_pck_new_alloc_destructor(l->coded, size, &output, released) : NULL;
	if (!pck)
		return GF_FALSE;
	memcpy(output, data, size);
	p->sent[p->nb_sent].id = id;
	p->sent[p->nb_sent++].lane = l;
	l->last = id;
	gf_filter_pck_set_framing(pck, GF_TRUE, GF_TRUE);
	gf_filter_pck_set_cts(pck, id);
	gf_filter_pck_set_sap(pck, GF_FILTER_SAP_1);
	gf_filter_pck_set_property(pck, PCK_TILE, &PROP_UINT(id));
	p->waiting++;
	gf_filter_pck_send(pck);
	return p->waiting < MAX_WAITING;
}

void tile_pipe_end(TilePipe *p)
{
	Lane *l;
	u32 i = 0;
	while ((l = gf_list_enum(p->lanes, &i)))
		if (!l->ended)
		{
			l->ended = GF_TRUE;
			gf_filter_pid_set_eos(l->coded);
		}
}

TileState tile_pipe_take(TilePipe *p, u32 id, TilePixels *t)
{
	Lane *l;

	while (p->first < p->nb_sent && p->sent[p->first].id < id)
		p->first++;
	if (p->first == p->nb_sent || p->sent[p->first].id != id)
		return TILE_LOST;
	l = p->sent[p->first].lane;
	if (l->lost)
		return TILE_LOST;
	while (l->decoded)
	{
		const GF_PropertyValue *prop;
		GF_FilterPacket *pck = gf_filter_pid_get_packet(l->decoded);
		u32 n;

		if (!pck)
			return l->ended && gf_filter_pid_is_eos(l->decoded) ? TILE_LOST : TILE_WAIT;
		prop = gf_filter_pck_get_property(pck, PCK_TILE);
		n = prop ? prop->value.uint : 0;
		if (n > id)
			return TILE_LOST;
		if (n == id)
		{
			t->data = gf_filter_pck_get_data(pck, &t->size);
#define GET(field, code) prop = gf_filter_pid_get_property(l->decoded, code); t->field = prop ? prop->value.uint : 0
			GET(width, GF_PROP_PID_WIDTH);
			GET(height, GF_PROP_PID_HEIGHT);
			GET(stride, GF_PROP_PID_STRIDE);
			GET(pixfmt, GF_PROP_PID_PIXFMT);
			if (!t->data || !t->width || !t->height || !t->stride || (u64)t->stride * t->height > t->size)
			{
				gf_filter_pid_drop_packet(l->decoded);
				return TILE_LOST;
			}
			p->holds = l;
			return TILE_HERE;
		}
		gf_filter_pid_drop_packet(l->decoded);
	}
	return TILE_WAIT;
}

void tile_pipe_drop(TilePipe *p)
{
	if (p->holds && p->holds->decoded)
		gf_filter_pid_drop_packet(p->holds->decoded);
	p->holds = NULL;
}

GF_Err tile_source_process(GF_Filter *filter)
{
	TilePipe *p = ((TileSourceCtx *)gf_filter_get_udta(filter))->pipe;
	if (p)
	{
		p->send(p->udta);
		/* it may have something to do: pictures that need no decoder, the end */
		gf_filter_post_process_task(p->filter);
	}
	return GF_EOS; /* called again by tile_pipe_wake() */
}

void tile_source_finalize(GF_Filter *filter)
{
	TilePipe *p = ((TileSourceCtx *)gf_filter_get_udta(filter))->pipe;
	if (p)
		p->source = NULL;
}
