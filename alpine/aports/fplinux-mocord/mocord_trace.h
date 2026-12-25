/* SPDX-License-Identifier: GPL-2.0-only */
/* Readable lines for stock's compressed trace calls (docs/modem.md). Included by mocord.c.
 * Tables: src/re/data/trace/ (made by src/re/trace/), copied next to code.bin.
 * MOCORD_TRACE=all|none|76,96-111,-104 selects id modules (default none);
 * MOCORD_TRACE_RATE = lines per module per second (default 100). */
#define TR_NMOD 512 /* stock asserts (id >> 20) <= 0x200 */
struct tr_rec {
	uint32_t id;
	uint16_t file, kinds;
};

static struct {
	int loaded;
	uint8_t on[TR_NMOD]; /* module filter */
	char *modname[TR_NMOD]; /* from trace_mods.txt */
	char **files;
	int nfiles;
	char *filebuf;
	const struct tr_rec *recs;
	size_t nrecs;
	uint32_t rate; /* lines per module per second */
	uint32_t sec[TR_NMOD], used[TR_NMOD], dropped[TR_NMOD];
} tr;

static void tr_parse_filter(const char *s)
{
	int def = 1;

	if (!s || !*s || !strcmp(s, "none")) {
		memset(tr.on, 0, sizeof(tr.on));
		return;
	}
	if (!strcmp(s, "all")) {
		memset(tr.on, 1, sizeof(tr.on));
		return;
	}
	def = (*s == '-'); /* list of removals starts from "all" */
	memset(tr.on, def, sizeof(tr.on));
	while (*s) {
		int neg = 0, a, b;
		char *e;

		if (*s == '-') {
			neg = 1;
			s++;
		}
		a = (int)strtol(s, &e, 0);
		if (e == s)
			break;
		b = a;
		if (*e == '-' && e[1] >= '0' && e[1] <= '9')
			b = (int)strtol(e + 1, &e, 0);
		for (; a <= b && a < TR_NMOD; a++)
			tr.on[a] = !neg;
		s = e;
		if (*s == ',')
			s++;
	}
}

static void tr_load(void)
{
	const char *tdir = getenv("MOCORD_TRACE_DIR"),
		   *r = getenv("MOCORD_TRACE_RATE");
	char p[300], line[160];
	FILE *f;
	struct stat st;
	int fd;

	tr.loaded = 1;
	tr.rate = r ? (uint32_t)atoi(r) : 100;
	tr_parse_filter(getenv("MOCORD_TRACE"));
	if (!tdir)
		tdir = dir; /* mocord's -d folder */
	snprintf(p, sizeof p, "%s/trace_mods.txt", tdir);
	if ((f = fopen(p, "r"))) {
		unsigned m;
		char cls[8], name[100];
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "%u %7s %99s", &m, cls, name) == 3 &&
			    m < TR_NMOD)
				tr.modname[m] = strdup(name);
		fclose(f);
	}
	snprintf(p, sizeof p, "%s/trace_files.txt", tdir);
	if ((fd = open(p, O_RDONLY)) >= 0 && !fstat(fd, &st)) {
		tr.filebuf = calloc(1, st.st_size + 1);
		if (tr.filebuf &&
		    read(fd, tr.filebuf, st.st_size) == st.st_size) {
			for (char *c = tr.filebuf; *c; c++)
				if (*c == '\n')
					tr.nfiles++;
			tr.files = calloc(tr.nfiles + 1, sizeof(char *));
			int n = 0;
			char *c = tr.filebuf;
			while (n < tr.nfiles) {
				tr.files[n++] = c;
				c = strchr(c, '\n');
				*c++ = 0;
			}
		}
		close(fd);
	}
	snprintf(p, sizeof p, "%s/trace_ids.bin", tdir);
	if ((fd = open(p, O_RDONLY)) >= 0 && !fstat(fd, &st) &&
	    st.st_size >= 8) {
		void *m = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (m != MAP_FAILED) {
			tr.recs = m;
			tr.nrecs = st.st_size / sizeof(struct tr_rec);
		}
		close(fd);
	}
}

static const char *tr_file(uint32_t id)
{
	size_t lo = 0, hi = tr.nrecs;

	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		if (tr.recs[mid].id < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo < tr.nrecs && tr.recs[lo].id == id &&
	    tr.recs[lo].file < tr.nfiles)
		return tr.files[tr.recs[lo].file];
	return "?";
}

/* Variadic argument slots as the stock callee sees them: slot 0 = r3, slot k>=1 = stack[k-1]
 * (stack = caller's sp = hook_caller_sp + 16). A double needs an 8-byte aligned slot pair:
 * r3 sits at 4 mod 8, stack slot 0 at 0 mod 8, so a double starts at an odd slot k. */
struct tr_va {
	const uint32_t *stack;
	uint32_t r3;
	int k;
};
static uint32_t va_u32(struct tr_va *v)
{
	int k = v->k++;
	return k == 0 ? v->r3 : v->stack[k - 1];
}
static double va_dbl(struct tr_va *v)
{
	union {
		uint32_t w[2];
		double d;
	} u;

	if (!(v->k & 1))
		v->k++;
	u.w[0] = va_u32(v);
	u.w[1] = va_u32(v);
	return u.d;
}

/* rate limit + module filter; returns 0 to drop. Called with the id's module. */
static int tr_admit(uint32_t mod)
{
	struct timespec ts;

	if (!tr.loaded)
		tr_load();
	if (mod >= TR_NMOD || !tr.on[mod])
		return 0;
	if (!tr.rate)
		return 1;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	if (tr.sec[mod] != (uint32_t)ts.tv_sec) {
		if (tr.dropped[mod])
			printf("  tr: mod %u: %u lines suppressed\n", mod,
			       tr.dropped[mod]);
		tr.sec[mod] = (uint32_t)ts.tv_sec;
		tr.used[mod] = 0;
		tr.dropped[mod] = 0;
	}
	if (tr.used[mod]++ >= tr.rate) {
		tr.dropped[mod]++;
		return 0;
	}
	return 1;
}

static void tr_head(char *out, size_t cap, const char *kind, uint32_t cls,
		    uint32_t id)
{
	uint32_t mod = id >> 20;

	snprintf(out, cap, "%s c%u id=%#x m%u(%s) %s", kind, cls, id, mod,
		 mod < TR_NMOD && tr.modname[mod] ? tr.modname[mod] : "?",
		 tr_file(id));
}

/* T_D 0x81523192(level, id, "dd..", args...): letters d i n u o = 32-bit, c C = 32-bit slot,
 * s S = C string pointer, f g e E G = double. */
static uint32_t h_tr_d(uint32_t lvl, uint32_t id, uint32_t desc, uint32_t v1)
{
	struct tr_va v = { (const uint32_t *)(uintptr_t)(hook_caller_sp + 16),
			   v1, 0 };
	char line[300];
	size_t n;
	const char *d = desc ? str(desc) : "";

	if (!tr_admit(id >> 20))
		return 0;
	tr_head(line, sizeof line, "D", lvl, id);
	n = strlen(line);
	for (; *d && n + 48 < sizeof line; d++) {
		switch (*d) {
		case 'd':
		case 'i':
		case 'n':
		case 'c':
		case 'C':
			n += snprintf(line + n, sizeof line - n, " %d",
				      (int)va_u32(&v));
			break;
		case 'u':
		case 'o':
			n += snprintf(line + n, sizeof line - n, " %#x",
				      va_u32(&v));
			break;
		case 's':
		case 'S':
			n += snprintf(line + n, sizeof line - n, " \"%.40s\"",
				      str(va_u32(&v)));
			break;
		case 'f':
		case 'g':
		case 'e':
		case 'E':
		case 'G':
			n += snprintf(line + n, sizeof line - n, " %g",
				      va_dbl(&v));
			break;
		default:
			break; /* stock skips unknown letters, consuming nothing */
		}
	}
	printf("  tr: %s\n", line);
	return 0;
}

/* T_F 0x81519B5C(class, id, fmt, args...): fmt is a real printf format (stock vsnprintf's it,
 * fields separated by \x01 in the format). stock_format() from mocord.c does the work. */
static uint32_t h_tr_f(uint32_t cls, uint32_t id, uint32_t fmt, uint32_t v1)
{
	uint32_t regs[1] = { v1 };
	char head[160], body[260];

	if (!fmt || !tr_admit(id >> 20))
		return 0;
	tr_head(head, sizeof head, "F", cls, id);
	stock_format(body, sizeof body, str(fmt), regs, 1);
	for (char *c = body; *c; c++)
		if (*c == 1)
			*c = ' ';
	printf("  tr: %s | %s\n", head, body);
	return 0;
}

/* T_0 0x81519AE4(class, id): id only (a marker: "function X reached") */
static uint32_t h_tr_0(uint32_t cls, uint32_t id)
{
	char head[160];

	if (!tr_admit(id >> 20))
		return 0;
	tr_head(head, sizeof head, "0", cls, id);
	printf("  tr: %s\n", head);
	return 0;
}

/* T_W 0x81519C9E(class, id, n, w1..wn): n raw 32-bit words (no descriptor), r3 then stack */
static uint32_t h_tr_w(uint32_t cls, uint32_t id, uint32_t n, uint32_t v1)
{
	struct tr_va v = { (const uint32_t *)(uintptr_t)(hook_caller_sp + 16),
			   v1, 0 };
	char line[300];
	size_t o;

	if (!tr_admit(id >> 20))
		return 0;
	tr_head(line, sizeof line, "W", cls, id);
	o = strlen(line);
	for (uint32_t i = 0; i < n && i < 16 && o + 12 < sizeof line; i++)
		o += snprintf(line + o, sizeof line - o, " %x", va_u32(&v));
	printf("  tr: %s\n", line);
	return 0;
}

/* T_E 0x812C87F4(code, value): kernel event ring (thread switches, ISR entry/exit, L1 ISR 0x80fde2ce
 * posts 0x6000..); no id table; code is the event number. Filter key: code >> 12 (0xB..=L1c). */
static uint32_t h_tr_e(uint32_t code, uint32_t val)
{
	if (!tr.loaded)
		tr_load();
	if (tr.rate && !tr_admit(TR_NMOD - 1))
		return code; /* shared bucket "events" */
	if (tr.on[TR_NMOD - 1])
		printf("  tr: E code=%u (%#x) val=%#x\n", code, code, val);
	return code; /* stock returns its first argument */
}

/* T_R 0x816FEBE0(code, value): 2000-entry ring {timestamp, code, value}; sci_log / mailbox_hal:
 * 0xFE20AB = mailbox send target, 0xFE20AC = mailbox clear (value = core 0..3, core 2 = GSM DSP) */
static uint32_t h_tr_r(uint32_t code, uint32_t val)
{
	if (!tr.loaded)
		tr_load();
	if (tr_admit(15)) /* id module 15 = 0xFExxxx codes */
		printf("  tr: R code=%#x val=%u\n", code, val);
	return 0;
}
