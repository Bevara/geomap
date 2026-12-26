/*
 *  GeoPackage (OGC 12-128): layers of shapes in an SQLite database - see geo.h.
 *  The tables are walked through directly, without SQLite: a page of a table is
 *  either a list of pages or a list of rows. The tiles of a GeoPackage are not
 *  drawn; those of an MBTiles, which is such a database too, are.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "geo.h"

#define MAX_COLUMNS 2000
#define MAX_DEPTH 20

typedef struct
{
	const unsigned char *data;
	size_t size, page, usable, visited;
} Db;

typedef enum { SQL_NULL, SQL_INT, SQL_REAL, SQL_TEXT, SQL_BLOB } SqlType;

typedef struct
{
	SqlType type;
	const unsigned char *p;
	size_t len;
	double number;
} Value;

/* Called for each row, with its number: the column that is the INTEGER PRIMARY
 * KEY of a table is null in the row, and has that number. */
typedef int (*RowFn)(void *to, double id, const Value *v, size_t n);

static unsigned long be(const unsigned char *p, int n)
{
	unsigned long v = 0;
	while (n--)
		v = (v << 8) | *p++;
	return v;
}

/* A number of 1 to 9 bytes, at most len; how many it took, or 0. */
static size_t varint(const unsigned char *p, size_t len, unsigned long long *v)
{
	size_t i;
	*v = 0;
	for (i = 0; i < 9 && i < len; i++)
	{
		if (i == 8)
		{
			*v = (*v << 8) | p[i];
			return 9;
		}
		*v = (*v << 7) | (p[i] & 0x7F);
		if (!(p[i] & 0x80))
			return i + 1;
	}
	return 0;
}

static int read_row(const unsigned char *p, size_t size, double id, Value *v, RowFn row, void *to)
{
	unsigned long long head, type;
	size_t at = varint(p, size, &head), body, n = 0, k;
	if (!at || head > size)
		return GEO_OK;
	body = (size_t)head;
	while (at < head && n < MAX_COLUMNS)
	{
		Value *o = &v[n];
		const size_t took = varint(p + at, (size_t)head - at, &type);
		static const unsigned char sizes[] = {0, 1, 2, 3, 4, 6, 8, 8};
		if (!took)
			break;
		at += took;
		memset(o, 0, sizeof(*o));
		o->p = p + body;
		if (type >= 12)
		{
			o->type = type & 1 ? SQL_TEXT : SQL_BLOB;
			if ((type - 12) / 2 > size - body)
				break;
			o->len = (size_t)((type - 12) / 2);
		}
		else if (type >= 1 && type <= 7)
		{
			o->type = type == 7 ? SQL_REAL : SQL_INT;
			o->len = sizes[type];
			if (o->len > size - body)
				break;
			if (type == 7)
			{
				const unsigned long long u = ((unsigned long long)be(o->p, 4) << 32) | be(o->p + 4, 4);
				memcpy(&o->number, &u, 8);
			}
			else
			{
				o->number = o->p[0] & 0x80 ? -1 : 0;
				for (k = 0; k < o->len; k++)
					o->number = o->number * 256 + o->p[k];
			}
		}
		else if (type == 8 || type == 9)
		{
			o->type = SQL_INT;
			o->number = type == 9;
		}
		body += o->len;
		n++;
	}
	return row(to, id, v, n);
}

static int walk(Db *db, unsigned long page, int depth, Value *v, RowFn row, void *to)
{
	const unsigned char *p;
	size_t head, cells, i;
	int err = GEO_OK, above;

	/* (a page read twice is a circle) */
	if (!page || page > db->size / db->page || depth > MAX_DEPTH || db->visited++ > db->size / db->page)
		return GEO_OK;
	p = db->data + (size_t)(page - 1) * db->page;
	head = page == 1 ? 100 : 0;
	cells = be(p + head + 3, 2);
	/* (2 and 10: a table WITHOUT ROWID, whose pages above have rows too) */
	if (p[head] != 5 && p[head] != 13 && p[head] != 2 && p[head] != 10)
		return GEO_OK;
	above = p[head] == 5 || p[head] == 2;
	for (i = 0; i < cells && err == GEO_OK; i++)
	{
		const size_t list = head + (above ? 12 : 8) + i * 2;
		size_t at, took, local, most, least;
		unsigned long long size, id;
		double number;
		unsigned long next;
		unsigned char *whole;
		if (list + 2 > db->usable)
			break;
		at = be(p + list, 2);
		if (at < head || at + 4 > db->usable)
			continue;
		if (p[head] == 5)
		{
			err = walk(db, be(p + at, 4), depth + 1, v, row, to);
			continue;
		}
		if (p[head] == 2)
		{
			err = walk(db, be(p + at, 4), depth + 1, v, row, to);
			if (err != GEO_OK)
				break;
			at += 4;
		}
		took = varint(p + at, db->usable - at, &size);
		at += took;
		id = 0;
		if (!took || (p[head] == 13 && !(took = varint(p + at, db->usable - at, &id))))
			continue;
		if (p[head] == 13)
			at += took;
		/* (negative numbers are written on 64 bits) */
		number = id >> 63 ? -(double)(~id + 1) : (double)id;
		if (size > db->size)
			continue;
		/* a large row goes on in pages of its own */
		most = p[head] == 13 ? db->usable - 35 : (db->usable - 12) * 64 / 255 - 23;
		least = (db->usable - 12) * 32 / 255 - 23;
		local = (size_t)size;
		if (size > most)
		{
			local = least + (size_t)((size - least) % (db->usable - 4));
			if (local > most)
				local = least;
		}
		if (local + (size > most ? 4 : 0) > db->usable - at)
			continue;
		if (size <= most)
		{
			err = read_row(p + at, local, number, v, row, to);
			continue;
		}
		whole = malloc((size_t)size);
		if (!whole)
			return GEO_ERR_MEMORY;
		memcpy(whole, p + at, local);
		next = be(p + at + local, 4);
		while (local < size && next && next <= db->size / db->page)
		{
			const unsigned char *q = db->data + (size_t)(next - 1) * db->page;
			const size_t n = size - local < db->usable - 4 ? (size_t)size - local : db->usable - 4;
			memcpy(whole + local, q + 4, n);
			local += n;
			next = be(q, 4);
		}
		if (local == size)
			err = read_row(whole, local, number, v, row, to);
		free(whole);
	}
	if (above && err == GEO_OK)
		err = walk(db, be(p + head + 8, 4), depth + 1, v, row, to);
	return err;
}

/* ------------------------------------------------------------------------- */
/* Tables                                                                    */
/* ------------------------------------------------------------------------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The names of SQL do not tell capitals. */
static int same(const char *a, size_t na, const char *b, size_t nb)
{
	size_t i;
	if (na != nb)
		return 0;
	for (i = 0; i < na; i++)
		if (lower((unsigned char)a[i]) != lower((unsigned char)b[i]))
			return 0;
	return 1;
}

typedef struct
{
	const char *name;        /* the table looked for */
	size_t len;
	unsigned long root;
	char *sql;               /* what made it */
	size_t nsql;
} Table;

static int find_row(void *to, double id, const Value *v, size_t n)
{
	Table *t = to;
	(void)id;
	if (n < 5 || t->root || v[0].len != 5 || memcmp(v[0].p, "table", 5) != 0 || v[1].type != SQL_TEXT || v[4].type != SQL_TEXT ||
	    !same((const char *)v[1].p, v[1].len, t->name, t->len))
		return GEO_OK;
	t->sql = malloc(v[4].len + 1);
	if (!t->sql)
		return GEO_ERR_MEMORY;
	memcpy(t->sql, v[4].p, v[4].len);
	t->nsql = v[4].len;
	t->sql[t->nsql] = 0;
	t->root = v[3].number > 0 && v[3].number < 4294967295.0 ? (unsigned long)v[3].number : 0;
	return GEO_OK;
}

static int find_table(Db *db, Value *v, const char *name, size_t len, Table *t)
{
	memset(t, 0, sizeof(*t));
	t->name = name;
	t->len = len;
	db->visited = 0;
	return walk(db, 1, 0, v, find_row, t);
}

static const char *skip(const char *s)
{
	for (;;)
	{
		while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
			s++;
		if (s[0] == '-' && s[1] == '-')
			while (*s && *s != '\n')
				s++;
		else if (s[0] == '/' && s[1] == '*')
		{
			for (s += 2; *s && !(s[0] == '*' && s[1] == '/'); s++)
				;
			if (*s)
				s += 2;
		}
		else
			return s;
	}
}

/* The end of a name or of a quoted text. */
static const char *word(const char *s, const char **name, size_t *len)
{
	const char close = *s == '[' ? ']' : *s == '"' || *s == '`' || *s == '\'' ? *s : 0;
	*name = s;
	if (close)
	{
		*name = ++s;
		while (*s && (*s != close || (close != ']' && s[1] == close)))
			s += *s == close ? 2 : 1;
		*len = (size_t)(s - *name);
		return *s ? s + 1 : s;
	}
	while (*s && !strchr(" \t\r\n,()", *s))
		s++;
	*len = (size_t)(s - *name);
	return s;
}

/* Where a column is in the rows, from the text that made the table; or -1. */
static int column(const Table *t, const char *want, size_t nwant)
{
	static const char *const others[] = {"CONSTRAINT", "PRIMARY", "UNIQUE", "CHECK", "FOREIGN"};
	const char *s = t->sql, *name;
	size_t len, i;
	int n = 0;
	if (!s)
		return -1;
	/* CREATE TABLE name ( */
	while (*(s = skip(s)) && *s != '(')
	{
		const char *from = s;
		s = word(s, &name, &len);
		if (s == from)
			return -1;
	}
	if (!*s)
		return -1;
	for (s++; n < MAX_COLUMNS; n++)
	{
		int depth = 0;
		int quoted;
		s = skip(s);
		quoted = *s == '"' || *s == '`' || *s == '[';
		s = word(s, &name, &len);
		if (!len)
			return -1;
		for (i = 0; !quoted && i < 5; i++)
			if (same(name, len, others[i], strlen(others[i])))
				return -1;
		if (same(name, len, want, nwant))
			return n;
		while (*(s = skip(s)) && (depth || (*s != ',' && *s != ')')))
		{
			if (*s == '(')
				depth++;
			else if (*s == ')')
				depth--;
			else if (*s == '"' || *s == '\'' || *s == '`' || *s == '[')
			{
				s = word(s, &name, &len);
				continue;
			}
			s++;
		}
		if (*s != ',')
			return -1;
		s++;
	}
	return -1;
}

static int column_z(const Table *t, const char *name) { return column(t, name, strlen(name)); }

/* ------------------------------------------------------------------------- */
/* Shapes                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const unsigned char *p, *end;
	int little, err;
	double metres;           /* of a radian on the web map, 0 if the coordinates stay */
	Geo *g;
} Wkb;

static unsigned long word32(Wkb *w)
{
	const unsigned char *p = w->p;
	if (w->end - p < 4)
	{
		w->p = w->end;
		return 0;
	}
	w->p += 4;
	return w->little ? ((unsigned long)p[3] << 24) | ((unsigned long)p[2] << 16) | ((unsigned long)p[1] << 8) | p[0] : be(p, 4);
}

static double real(Wkb *w)
{
	const unsigned long a = word32(w), b = word32(w);
	const unsigned long long u = w->little ? ((unsigned long long)b << 32) | a : ((unsigned long long)a << 32) | b;
	double d;
	memcpy(&d, &u, 8);
	return d;
}

static void put(Wkb *w, double x, double y)
{
	if (w->metres > 0)
	{
		const double k = 180 / 3.14159265358979323846;
		x = x / w->metres * k;
		y = (2 * atan(exp(y / w->metres)) - 3.14159265358979323846 / 2) * k;
	}
	if (w->err == GEO_OK)
		w->err = geo_point(w->g, x, y);
}

/* An arc by three points, but for the first. */
static void arc(Wkb *w, const double *a, const double *b, const double *c)
{
	const double full = 2 * 3.14159265358979323846;
	const double bx = b[0] - a[0], by = b[1] - a[1], cx = c[0] - a[0], cy = c[1] - a[1], d = 2 * (bx * cy - by * cx);
	double x, y, r, from, sweep;
	int i, n;
	if (a[0] == c[0] && a[1] == c[1])
	{
		/* a whole circle, the second point across from the first */
		x = (a[0] + b[0]) / 2;
		y = (a[1] + b[1]) / 2;
		sweep = full;
	}
	else
	{
		if (!(fabs(d) > 1e-12 * (bx * bx + by * by + cx * cx + cy * cy)))
		{
			put(w, b[0], b[1]);
			put(w, c[0], c[1]);
			return;
		}
		x = a[0] + (cy * (bx * bx + by * by) - by * (cx * cx + cy * cy)) / d;
		y = a[1] + (bx * (cx * cx + cy * cy) - cx * (bx * bx + by * by)) / d;
		sweep = atan2(c[1] - y, c[0] - x) - atan2(a[1] - y, a[0] - x);
		if (d > 0 && sweep < 0)
			sweep += full;
		if (d < 0 && sweep > 0)
			sweep -= full;
	}
	r = sqrt((a[0] - x) * (a[0] - x) + (a[1] - y) * (a[1] - y));
	from = atan2(a[1] - y, a[0] - x);
	n = 1 + (int)(fabs(sweep) / full * 72);
	for (i = 1; i < n; i++)
		put(w, x + r * cos(from + sweep * i / n), y + r * sin(from + sweep * i / n));
	put(w, c[0], c[1]);
}

/* The points of a line; joined, the ring is already begun. */
static void line(Wkb *w, int dims, int curved, int joined)
{
	unsigned long n = word32(w), i;
	double q[3][2] = {{0, 0}, {0, 0}, {0, 0}};
	if (n > (size_t)(w->end - w->p) / (8 * (size_t)dims))
	{
		w->err = w->err == GEO_OK ? GEO_ERR_BITSTREAM : w->err;
		return;
	}
	if (!joined && w->err == GEO_OK)
		w->err = geo_ring(w->g);
	for (i = 0; i < n && w->err == GEO_OK; i++)
	{
		int k;
		const double x = real(w), y = real(w);
		for (k = 2; k < dims; k++)
			real(w);
		if (!curved)
			put(w, x, y);
		else
		{
			q[i && i % 2 == 0 ? 2 : i % 2][0] = x;
			q[i && i % 2 == 0 ? 2 : i % 2][1] = y;
			if (!i)
				put(w, x, y);
			else if (i % 2 == 0)
			{
				arc(w, q[0], q[1], q[2]);
				q[0][0] = x;
				q[0][1] = y;
			}
		}
	}
}

enum { ALONE, IN_LINES, IN_SURFACE };

static void begin(Wkb *w, GeoKind kind)
{
	if (w->err == GEO_OK)
		w->err = geo_begin(w->g, kind);
}

static void end(Wkb *w)
{
	if (w->err == GEO_OK)
		geo_end(w->g);
}

/* in: what it is a part of; joined: a piece of the curve already begun */
static void shape(Wkb *w, int in, int joined, int depth)
{
	unsigned long type, n, i;
	int dims = 2, k;
	if (w->end - w->p < 5 || depth > 16 || w->err != GEO_OK)
	{
		if (w->err == GEO_OK)
			w->err = GEO_ERR_BITSTREAM;
		return;
	}
	w->little = *w->p++ == 1;
	type = word32(w);
	/* the heights and measures: by thousands, or by PostGIS's bits */
	if (type & 0x80000000UL)
		dims++;
	if (type & 0x40000000UL)
		dims++;
	if (type & 0x20000000UL)
		word32(w);
	type &= 0x0FFFFFFF;
	if (type >= 1000 && type < 4000)
	{
		dims = type >= 3000 ? 4 : 3;
		type %= 1000;
	}
	switch (type)
	{
	case 1:
		if (w->end - w->p < 8 * dims)
			w->err = GEO_ERR_BITSTREAM;
		begin(w, GEO_POINTS);
		if (w->err == GEO_OK)
			w->err = geo_ring(w->g);
		if (w->err == GEO_OK)
		{
			/* (an empty point is written as NaN, which geo_point leaves out) */
			const double x = real(w), y = real(w);
			for (k = 2; k < dims; k++)
				real(w);
			put(w, x, y);
		}
		end(w);
		break;
	case 2:
	case 8:
	case 13:
		if (in == ALONE)
			begin(w, GEO_LINES);
		line(w, dims, type == 8, joined);
		if (in == ALONE)
			end(w);
		break;
	case 3:
	case 17:
		begin(w, GEO_POLYGON);
		n = word32(w);
		for (i = 0; i < n && w->err == GEO_OK && w->p < w->end; i++)
			line(w, dims, 0, 0);
		end(w);
		break;
	case 9:
		if (in == ALONE)
			begin(w, GEO_LINES);
		n = word32(w);
		for (i = 0; i < n && w->err == GEO_OK && w->p < w->end; i++)
			shape(w, IN_LINES, joined || i > 0, depth + 1);
		if (in == ALONE)
			end(w);
		break;
	case 10:
		begin(w, GEO_POLYGON);
		n = word32(w);
		for (i = 0; i < n && w->err == GEO_OK && w->p < w->end; i++)
			shape(w, IN_SURFACE, 0, depth + 1);
		end(w);
		break;
	case 5:
	case 11:
		if (in == ALONE)
			begin(w, GEO_LINES);
		n = word32(w);
		for (i = 0; i < n && w->err == GEO_OK && w->p < w->end; i++)
			shape(w, IN_LINES, 0, depth + 1);
		if (in == ALONE)
			end(w);
		break;
	case 4:
	case 6:
	case 7:
	case 12:
	case 15:
	case 16:
		if (in != ALONE)
		{
			w->err = GEO_ERR_BITSTREAM;
			break;
		}
		n = word32(w);
		for (i = 0; i < n && w->err == GEO_OK && w->p < w->end; i++)
			shape(w, ALONE, 0, depth + 1);
		break;
	default:
		w->err = GEO_ERR_VARIANT;
	}
}

typedef struct
{
	Geo *g;
	int geometry, name;
	double metres;
	unsigned int group;
} Layer;

static int feature_row(void *to, double id, const Value *v, size_t n)
{
	static const unsigned char box[] = {0, 32, 48, 48, 64, 0, 0, 0};
	Layer *l = to;
	const Value *b;
	Wkb w;
	size_t head, s = l->g->ns, name = 0;
	const size_t np = l->g->np, nr = l->g->nr;
	(void)id;
	if ((size_t)l->geometry >= n)
		return GEO_OK;
	b = &v[l->geometry];
	if (b->type != SQL_BLOB || b->len < 8 || b->p[0] != 'G' || b->p[1] != 'P')
		return GEO_OK;
	head = 8 + (size_t)box[(b->p[3] >> 1) & 7];
	if (head > b->len)
		return GEO_OK;
	memset(&w, 0, sizeof(w));
	w.p = b->p + head;
	w.end = b->p + b->len;
	w.g = l->g;
	w.metres = l->metres;
	shape(&w, ALONE, 0, 0);
	if (w.err == GEO_ERR_MEMORY)
		return w.err;
	if (w.err != GEO_OK)
	{
		/* a damaged shape is left out, and the others are drawn */
		l->g->ns = s;
		l->g->np = np;
		l->g->nr = nr;
		return GEO_OK;
	}
	if (l->name >= 0 && (size_t)l->name < n && v[l->name].type == SQL_TEXT && s < l->g->ns)
	{
		const int err = geo_text(l->g, (const char *)v[l->name].p, v[l->name].len, &name);
		if (err != GEO_OK)
			return err;
	}
	for (; s < l->g->ns; s++)
	{
		l->g->s[s].name = name;
		l->g->s[s].group = l->group;
	}
	return GEO_OK;
}

/* ------------------------------------------------------------------------- */
/* The file                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct
{
	char table[256], column[256];
	size_t ntable, ncolumn;
	double srs;
	int system;              /* of the coordinates: 1 degrees, 2 the web map, 0 another */
} Entry;

typedef struct
{
	Entry *e;
	size_t n, cap;
	int table, column, srs;
} Entries;

static int entry_row(void *to, double id, const Value *v, size_t n)
{
	Entries *l = to;
	const Value *t, *c;
	Entry *e;
	int err;
	(void)id;
	if ((size_t)l->table >= n || (size_t)l->column >= n || (size_t)l->srs >= n || l->n >= 1000)
		return GEO_OK;
	t = &v[l->table];
	c = &v[l->column];
	if (t->type != SQL_TEXT || c->type != SQL_TEXT || t->len >= sizeof(e->table) || c->len >= sizeof(e->column))
		return GEO_OK;
	err = geo_grow((void **)&l->e, &l->cap, l->n, 1, sizeof(Entry));
	if (err != GEO_OK)
		return err;
	e = &l->e[l->n++];
	memset(e, 0, sizeof(*e));
	memcpy(e->table, t->p, e->ntable = t->len);
	memcpy(e->column, c->p, e->ncolumn = c->len);
	e->srs = v[l->srs].number;
	return GEO_OK;
}

typedef struct
{
	Entries *l;
	int id, code, definition;
} Systems;

static int system_row(void *to, double id, const Value *v, size_t n)
{
	const Systems *s = to;
	const Value *d;
	size_t i;
	int kind = 0;
	if ((size_t)s->id >= n || (size_t)s->code >= n || (size_t)s->definition >= n)
		return GEO_OK;
	d = &v[s->definition];
	if (v[s->id].type != SQL_NULL)
		id = v[s->id].number;
	if ((d->len > 6 && memcmp(d->p, "GEOGCS", 6) == 0) || (d->len > 7 && (memcmp(d->p, "GEOGCRS", 7) == 0 || memcmp(d->p, "GEODCRS", 7) == 0)) || v[s->code].number == 4326)
		kind = 1;
	if (v[s->code].number == 3857 || v[s->code].number == 900913)
		kind = 2;
	for (i = 0; i < s->l->n; i++)
		if (s->l->e[i].srs == id)
			s->l->e[i].system = kind;
	return GEO_OK;
}

static int open_db(Db *db, const unsigned char *data, size_t size)
{
	if (size < 512 || memcmp(data, "SQLite format 3", 16) != 0)
		return GEO_ERR_BITSTREAM;
	memset(db, 0, sizeof(*db));
	db->data = data;
	db->size = size;
	db->page = be(data + 16, 2) == 1 ? 65536 : be(data + 16, 2);
	if (db->page < 512 || (db->page & (db->page - 1)) || data[20] > db->page - 480)
		return GEO_ERR_BITSTREAM;
	db->usable = db->page - data[20];
	/* (texts in UTF-16: no writer of these files does that) */
	return be(data + 56, 4) > 1 ? GEO_ERR_VARIANT : GEO_OK;
}

int geo_load_gpkg(Geo *g, const unsigned char *data, size_t size)
{
	static const char *const names[] = {"name", "title", "nom", "label", "name_en"};
	Db db;
	Table t;
	Entries l;
	Systems s;
	Value *v;
	size_t i, k;
	int err, mixed = 0;

	err = open_db(&db, data, size);
	if (err != GEO_OK)
		return err;
	v = malloc(MAX_COLUMNS * sizeof(*v));
	if (!v)
		return GEO_ERR_MEMORY;

	memset(&l, 0, sizeof(l));
	err = find_table(&db, v, "gpkg_geometry_columns", 21, &t);
	if (err == GEO_OK && t.root)
	{
		l.table = column_z(&t, "table_name");
		l.column = column_z(&t, "column_name");
		l.srs = column_z(&t, "srs_id");
		db.visited = 0;
		if (l.table >= 0 && l.column >= 0 && l.srs >= 0)
			err = walk(&db, t.root, 0, v, entry_row, &l);
	}
	free(t.sql);
	if (err == GEO_OK)
	{
		err = find_table(&db, v, "gpkg_spatial_ref_sys", 20, &t);
		s.l = &l;
		s.id = column_z(&t, "srs_id");
		s.code = column_z(&t, "organization_coordsys_id");
		s.definition = column_z(&t, "definition");
		db.visited = 0;
		if (err == GEO_OK && t.root && s.id >= 0 && s.code >= 0 && s.definition >= 0)
			err = walk(&db, t.root, 0, v, system_row, &s);
		free(t.sql);
	}

	/* The layers go together when all can be put in degrees; otherwise, those
	 * that have the coordinates of the first one. */
	for (i = 0; i < l.n; i++)
		mixed |= !l.e[i].system;
	g->geographic = l.n && !mixed;
	for (i = 0; i < l.n && err == GEO_OK; i++)
	{
		const Entry *e = &l.e[i];
		Layer to;
		if (mixed && e->srs != l.e[0].srs)
			continue;
		err = find_table(&db, v, e->table, e->ntable, &t);
		memset(&to, 0, sizeof(to));
		to.g = g;
		to.group = (unsigned int)i;
		to.metres = e->system == 2 && !mixed ? 6378137.0 : 0;
		to.geometry = column(&t, e->column, e->ncolumn);
		to.name = -1;
		for (k = 0; k < sizeof(names) / sizeof(names[0]) && to.name < 0; k++)
			to.name = column_z(&t, names[k]);
		db.visited = 0;
		if (err == GEO_OK && t.root && to.geometry >= 0)
			err = walk(&db, t.root, 0, v, feature_row, &to);
		free(t.sql);
	}
	free(l.e);
	free(v);
	return err;
}

/* ------------------------------------------------------------------------- */
/* MBTiles                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct
{
	unsigned long x, y;
	unsigned long long key;   /* what its picture is known by, when it is in another table */
	unsigned char *data;
	size_t size;
} Kept;

typedef struct
{
	Db db;
	Value *v;
	GeoTiles *t;
	unsigned long tiles, pictures;                    /* their first pages */
	int z, x, y, data, id, pid, pdata;                /* their columns */
	int zoom;
	double x0, y0, x1, y1;
	Kept *kept;
	size_t n, cap, total;
	char *text;                                       /* the metadata that are kept */
	size_t ntext;
} Mb;

static unsigned long long hash(const unsigned char *p, size_t n)
{
	unsigned long long h = 14695981039346656037ull;
	while (n--)
		h = (h ^ *p++) * 1099511628211ull;
	return h;
}

/* What names a picture is a text, or a number. */
static unsigned long long key_of(const Value *v, double id)
{
	if (v->type == SQL_TEXT || v->type == SQL_BLOB)
		return hash(v->p, v->len);
	if (v->type != SQL_NULL)
		id = v->number;
	return id >= 0 && id < 1e18 ? (unsigned long long)id : 0;
}

static int where(const Mb *m, const Value *v, size_t n, int *z, double *x, double *y)
{
	double side;
	if ((size_t)m->z >= n || (size_t)m->x >= n || (size_t)m->y >= n || !(v[m->z].number >= 0 && v[m->z].number <= GEO_MAX_ZOOM))
		return 0;
	*z = (int)v[m->z].number;
	side = (double)(1ul << *z);
	*x = v[m->x].number;
	/* rows are counted from the south */
	*y = side - 1 - v[m->y].number;
	return *x >= 0 && *y >= 0 && *x < side && *y < side;
}

static int level_row(void *to, double id, const Value *v, size_t n)
{
	Mb *m = to;
	GeoLevel *l;
	int z;
	double x, y;
	(void)id;
	if (!where(m, v, n, &z, &x, &y))
		return GEO_OK;
	l = &m->t->level[z];
	if (!l->n++)
	{
		l->x0 = l->x1 = x;
		l->y0 = l->y1 = y;
	}
	l->x0 = x < l->x0 ? x : l->x0;
	l->x1 = x > l->x1 ? x : l->x1;
	l->y0 = y < l->y0 ? y : l->y0;
	l->y1 = y > l->y1 ? y : l->y1;
	return GEO_OK;
}

static int keep(Mb *m, Kept *k, const Value *v)
{
	if (k->data || (v->type != SQL_BLOB && v->type != SQL_TEXT) || !v->len || v->len > (64u << 20) || m->total + v->len > (400u << 20))
		return GEO_OK;
	k->data = malloc(v->len);
	if (!k->data)
		return GEO_ERR_MEMORY;
	memcpy(k->data, v->p, v->len);
	k->size = v->len;
	m->total += v->len;
	return GEO_OK;
}

static int tile_row(void *to, double id, const Value *v, size_t n)
{
	Mb *m = to;
	Kept *k;
	int z, err;
	double x, y;
	(void)id;
	if (!where(m, v, n, &z, &x, &y) || z != m->zoom || x < m->x0 || x > m->x1 || y < m->y0 || y > m->y1 || m->n >= 4096)
		return GEO_OK;
	err = geo_grow((void **)&m->kept, &m->cap, m->n, 1, sizeof(Kept));
	if (err != GEO_OK)
		return err;
	k = &m->kept[m->n++];
	memset(k, 0, sizeof(*k));
	k->x = (unsigned long)x;
	k->y = (unsigned long)y;
	if (m->data >= 0)
		return (size_t)m->data < n ? keep(m, k, &v[m->data]) : GEO_OK;
	if ((size_t)m->id < n)
		k->key = key_of(&v[m->id], 0);
	return GEO_OK;
}

static int picture_row(void *to, double id, const Value *v, size_t n)
{
	Mb *m = to;
	unsigned long long key;
	size_t i;
	int err = GEO_OK;
	if ((size_t)m->pid >= n || (size_t)m->pdata >= n)
		return GEO_OK;
	key = key_of(&v[m->pid], id);
	for (i = 0; i < m->n && err == GEO_OK; i++)
		if (m->kept[i].key == key)
			err = keep(m, &m->kept[i], &v[m->pdata]);
	return err;
}

static int mb_open(GeoTiles *t, int z, double x0, double y0, double x1, double y1)
{
	Mb *m = t->from;
	int err;
	m->zoom = z;
	m->x0 = x0;
	m->y0 = y0;
	m->x1 = x1;
	m->y1 = y1;
	m->db.visited = 0;
	err = walk(&m->db, m->tiles, 0, m->v, tile_row, m);
	m->db.visited = 0;
	if (err == GEO_OK && m->data < 0)
		err = walk(&m->db, m->pictures, 0, m->v, picture_row, m);
	return err;
}

static int mb_tile(GeoTiles *t, int z, unsigned long x, unsigned long y, const unsigned char **data, size_t *size)
{
	const Mb *m = t->from;
	size_t i;
	(void)z;
	*size = 0;
	for (i = 0; i < m->n; i++)
		if (m->kept[i].x == x && m->kept[i].y == y && m->kept[i].data)
		{
			*data = m->kept[i].data;
			*size = m->kept[i].size;
			break;
		}
	return GEO_OK;
}

static int metadata_row(void *to, double id, const Value *v, size_t n)
{
	Mb *m = to;
	(void)id;
	if (n < 2 || v[0].type != SQL_TEXT || v[1].type != SQL_TEXT)
		return GEO_OK;
	if (same((const char *)v[0].p, v[0].len, "bounds", 6))
	{
		const char *s = (const char *)v[1].p, *end = s + v[1].len;
		double b[4];
		int i;
		for (i = 0; i < 4; i++)
		{
			while (s < end && (*s == ' ' || *s == ','))
				s++;
			if (!geo_number(&s, end, &b[i]))
				return GEO_OK;
		}
		m->t->west = b[0];
		m->t->south = b[1];
		m->t->east = b[2];
		m->t->north = b[3];
	}
	if (same((const char *)v[0].p, v[0].len, "format", 6))
		m->t->raster = !same((const char *)v[1].p, v[1].len, "pbf", 3) && !same((const char *)v[1].p, v[1].len, "mvt", 3);
	if (same((const char *)v[0].p, v[0].len, "attribution", 11) && !m->text && v[1].len)
	{
		m->text = malloc(v[1].len);
		if (!m->text)
			return GEO_ERR_MEMORY;
		memcpy(m->text, v[1].p, v[1].len);
		m->t->credit = m->text;
		m->t->ncredit = v[1].len;
	}
	return GEO_OK;
}

int geo_load_mbtiles(Geo *g, const unsigned char *data, size_t size, unsigned int width, unsigned int height)
{
	/* the table of tiles; or that of where they are, and that of what they are,
	 * so that the sea is written once */
	static const char *const known[][4] = {{"tiles", NULL, NULL, NULL}, {"tiles_with_hash", NULL, NULL, NULL}, {"map", "images", "tile_id", "tile_id"}, {"tiles_shallow", "tiles_data", "tile_data_id", "tile_data_id"}};
	GeoTiles t;
	Mb m;
	Table a, b;
	size_t i;
	int err;

	memset(&t, 0, sizeof(t));
	memset(&m, 0, sizeof(m));
	err = open_db(&m.db, data, size);
	if (err != GEO_OK)
		return err;
	m.v = malloc(MAX_COLUMNS * sizeof(Value));
	if (!m.v)
		return GEO_ERR_MEMORY;
	m.t = &t;
	t.from = &m;
	t.open = mb_open;
	t.tile = mb_tile;
	for (i = 0; i < sizeof(known) / sizeof(known[0]) && err == GEO_OK && !m.tiles; i++)
	{
		err = find_table(&m.db, m.v, known[i][0], strlen(known[i][0]), &a);
		if (err == GEO_OK && a.root)
		{
			m.z = column_z(&a, "zoom_level");
			m.x = column_z(&a, "tile_column");
			m.y = column_z(&a, "tile_row");
			m.data = known[i][1] ? -1 : column_z(&a, "tile_data");
			memset(&b, 0, sizeof(b));
			if (known[i][1])
			{
				m.id = column_z(&a, known[i][2]);
				err = find_table(&m.db, m.v, known[i][1], strlen(known[i][1]), &b);
				if (err == GEO_OK)
				{
					m.pictures = b.root;
					m.pid = column_z(&b, known[i][3]);
					m.pdata = column_z(&b, "tile_data");
				}
				free(b.sql);
			}
			if (m.z >= 0 && m.x >= 0 && m.y >= 0 && (known[i][1] ? m.id >= 0 && m.pictures && m.pid >= 0 && m.pdata >= 0 : m.data >= 0))
				m.tiles = a.root;
		}
		free(a.sql);
	}
	if (err == GEO_OK && !m.tiles)
		err = GEO_ERR_VARIANT;
	if (err == GEO_OK)
	{
		err = find_table(&m.db, m.v, "metadata", 8, &a);
		m.db.visited = 0;
		if (err == GEO_OK && a.root)
			err = walk(&m.db, a.root, 0, m.v, metadata_row, &m);
		free(a.sql);
	}
	m.db.visited = 0;
	if (err == GEO_OK)
		err = walk(&m.db, m.tiles, 0, m.v, level_row, &m);
	if (err == GEO_OK)
		err = geo_draw_tiles(g, &t, width, height);
	for (i = 0; i < m.n; i++)
		free(m.kept[i].data);
	free(m.kept);
	free(m.text);
	free(m.v);
	return err;
}
