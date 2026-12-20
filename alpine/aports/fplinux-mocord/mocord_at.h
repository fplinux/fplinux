/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Who gets stock's AT answers. Included by mocord.c (serve_entry, h_mux_write);
 * pure logic, no I/O, so os/linux/rootfs/src/mocord_at_test.c checks it on the PC
 * (scripts/test-mocord-at.sh).
 *
 * Stock has one AT channel here, so one command is in flight at a time. Its
 * answer goes to the client that sent it until the final result code. Two
 * cases need more than "owner or nobody":
 *
 *  - The owner disconnects mid-command (atc -t 10 gave up). The slot becomes
 *    an orphan: the rest of that answer is dropped, and no other command goes
 *    to stock until its final result arrives (or the give-up time passes).
 *    Freeing the channel at once let the next client's command run while
 *    stock still answered the old one, so the late answer ended that command
 *    (a stray OK) or went to every client.
 *  - The SMS text prompt "> " (AT+CMGS, AT+CMGW) is not the end: the owner
 *    keeps the channel, its next line is the message text, and only the
 *    result after the text frees it. A client that leaves (or times out) at
 *    the prompt gets the input cancelled with ESC, so stock does not take
 *    another client's command for SMS text.
 */
#define AT_FREE (-1) /* no command in flight */
#define AT_ORPHAN (-2) /* the sender is gone: drop the rest of the answer */
#define AT_GIVE_UP_MS 60000 /* no final result by then: free the channel */
#define AT_ESC_MS 2000 /* after an ESC: swallow its answer this long */

struct at_route {
	int owner; /* client index, AT_FREE or AT_ORPHAN */
	int prompt; /* stock sent "> ": the owner's next line is SMS text */
	long until; /* give-up time (ms, the caller's clock) */
	char tail[96]; /* current incomplete line (NUL-terminated) */
	size_t tlen; /* bytes accumulated in tail */
	int trunc; /* current line exceeded sizeof(tail) - 1 */
};

#define AT_ROUTE_INIT { AT_FREE, 0, 0, "", 0, 0 }

static void at_route_reset_line(struct at_route *r)
{
	r->tail[0] = 0;
	r->tlen = 0;
	r->trunc = 0;
}

/* Match one complete AT line (between line boundaries) against final result codes. */
static int at_result_line(const char *s, size_t len, int trunc)
{
	if (len >= 11 &&
	    (!memcmp(s, "+CME ERROR:", 11) || !memcmp(s, "+CMS ERROR:", 11)))
		return 1;
	if (len >= 9 && !memcmp(s, "CONNECT ", 8) && s[8] >= '0' && s[8] <= '9')
		return 1;
	if (trunc)
		return 0;
	if ((len == 2 && !memcmp(s, "OK", 2)) ||
	    (len == 5 && !memcmp(s, "ERROR", 5)) ||
	    (len == 4 && !memcmp(s, "BUSY", 4)) ||
	    (len == 10 && !memcmp(s, "NO CARRIER", 10)) ||
	    (len == 9 && !memcmp(s, "NO ANSWER", 9)) ||
	    (len == 11 && !memcmp(s, "NO DIALTONE", 11)) ||
	    (len == 7 && !memcmp(s, "CONNECT", 7)))
		return 1;
	return 0;
}

/* final result code anchored to line boundaries (the SMS prompt is not one) */
static inline int at_result(const char *t)
{
	const char *p = t;

	while (*p) {
		const char *start;

		while (*p == '\r' || *p == '\n')
			p++;
		if (!*p)
			break;
		start = p;
		while (*p && *p != '\r' && *p != '\n')
			p++;
		if ((*p == '\r' || *p == '\n') &&
		    at_result_line(start, (size_t)(p - start), 0))
			return 1;
	}
	return 0;
}

/* the SMS text prompt, "> " as the entire current incomplete line */
static inline int at_is_prompt(const char *t)
{
	const char *p = t;

	while (*p) {
		const char *start;

		while (*p == '\r' || *p == '\n')
			p++;
		if (!*p)
			break;
		start = p;
		while (*p && *p != '\r' && *p != '\n')
			p++;
		if (!*p && (size_t)(p - start) == 2 && start[0] == '>' &&
		    start[1] == ' ')
			return 1;
	}
	return 0;
}

/* a command line from client i goes to stock now */
static void at_route_send(struct at_route *r, int i, long now)
{
	r->owner = i;
	r->prompt = 0;
	at_route_reset_line(r);
	r->until = now + AT_GIVE_UP_MS;
}

/* the owner's line after the prompt (the SMS text) goes to stock now */
static void at_route_text(struct at_route *r, long now)
{
	r->prompt = 0;
	at_route_reset_line(r);
	r->until = now + AT_GIVE_UP_MS;
}

/* is the owner's next line the SMS text? */
static int at_route_wants_text(const struct at_route *r)
{
	return r->owner >= 0 && r->prompt;
}

/* may the next waiting command go to stock? */
static int at_route_free(const struct at_route *r)
{
	return r->owner == AT_FREE;
}

/*
 * An answer chunk on the AT link. Returns the client it belongs to (>= 0),
 * AT_ORPHAN (drop it) or AT_FREE (nobody waits: send it to every client).
 */
static int at_route_answer(struct at_route *r, const void *p, size_t len)
{
	const char *s = (const char *)p;
	int to = r->owner;
	int got_result = 0;

	if (to == AT_FREE)
		return AT_FREE;
	for (size_t i = 0; i < len; i++) {
		char c = s[i];

		if (c == '\r' || c == '\n') {
			if (r->tlen > 0 &&
			    at_result_line(r->tail, r->tlen, r->trunc))
				got_result = 1;
			at_route_reset_line(r);
		} else if (r->tlen + 1 < sizeof(r->tail)) {
			r->tail[r->tlen++] = c;
			r->tail[r->tlen] = 0;
		} else {
			r->trunc = 1;
		}
	}
	if (got_result) {
		r->owner = AT_FREE;
		r->prompt = 0;
		at_route_reset_line(r);
	} else if (!r->trunc && r->tlen == 2 && r->tail[0] == '>' &&
		   r->tail[1] == ' ') {
		r->prompt = 1;
	}
	return to;
}

/* stock wants SMS text that will never come: cancel it (the caller sends ESC) */
static void at_route_cancel(struct at_route *r, long now)
{
	r->owner = AT_ORPHAN;
	r->prompt = 0;
	at_route_reset_line(r);
	r->until = now + AT_ESC_MS;
}

/* client i closed. Returns 1 when the caller must send ESC (it left at the prompt). */
static int at_route_gone(struct at_route *r, int i, long now)
{
	if (r->owner != i)
		return 0;
	if (r->prompt) {
		at_route_cancel(r, now);
		return 1;
	}
	r->owner = AT_ORPHAN;
	return 0;
}

/*
 * Called every pass: no final result by the give-up time frees the channel.
 * Returns 1 when the caller must send ESC (stock still waits for SMS text);
 * the channel then stays closed for AT_ESC_MS while the cancel is answered.
 */
static int at_route_expire(struct at_route *r, long now)
{
	if (r->owner == AT_FREE || now < r->until)
		return 0;
	if (r->prompt) {
		at_route_cancel(r, now);
		return 1;
	}
	r->owner = AT_FREE;
	return 0;
}
