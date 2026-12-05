/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-clock-cbor.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <tinycbor/cbor.h>

static const size_t request_elements[] = {
	[CLOCK_REQUEST_SNAPSHOT] = 1,
	[CLOCK_REQUEST_ALARM_ADD] = 2,
	[CLOCK_REQUEST_ALARM_EDIT] = 4,
	[CLOCK_REQUEST_ALARM_ENABLE] = 4,
	[CLOCK_REQUEST_ALARM_DELETE] = 3,
	[CLOCK_REQUEST_DISMISS] = 2,
	[CLOCK_REQUEST_SNOOZE] = 3,
	[CLOCK_REQUEST_TIMER_SET] = 2,
	[CLOCK_REQUEST_TIMER_START] = 1,
	[CLOCK_REQUEST_TIMER_PAUSE] = 1,
	[CLOCK_REQUEST_TIMER_RESUME] = 1,
	[CLOCK_REQUEST_TIMER_STOP] = 1,
	[CLOCK_REQUEST_TIMER_RESTART] = 1,
	[CLOCK_REQUEST_STOPWATCH_START] = 1,
	[CLOCK_REQUEST_STOPWATCH_PAUSE] = 1,
	[CLOCK_REQUEST_STOPWATCH_RESET] = 1,
	[CLOCK_REQUEST_STOPWATCH_LAP] = 1,
	[CLOCK_REQUEST_WORLD_ADD] = 2,
	[CLOCK_REQUEST_WORLD_EDIT] = 3,
	[CLOCK_REQUEST_WORLD_DELETE] = 2,
	[CLOCK_REQUEST_SET_VIEW] = 2,
	[CLOCK_REQUEST_SET_SNOOZE] = 2,
	[CLOCK_REQUEST_CLEAR_MISSED] = 1,
	[CLOCK_REQUEST_SAVE] = 1,
	[CLOCK_REQUEST_ALARM_CANCEL_SNOOZE] = 2,
};

static bool read_array(CborValue *parent, CborValue *items, size_t *length)
{
	return cbor_value_is_array(parent) &&
	       cbor_value_is_length_known(parent) &&
	       cbor_value_get_array_length(parent, length) == CborNoError &&
	       cbor_value_enter_container(parent, items) == CborNoError;
}

static bool read_tuple(CborValue *parent, CborValue *items, size_t expected)
{
	size_t length;

	return read_array(parent, items, &length) && length == expected;
}

static bool finish_array(CborValue *parent, const CborValue *items)
{
	return cbor_value_at_end(items) &&
	       cbor_value_leave_container(parent, items) == CborNoError;
}

static bool read_uint(CborValue *item, uint64_t maximum, uint64_t *value)
{
	return cbor_value_is_unsigned_integer(item) &&
	       cbor_value_get_uint64(item, value) == CborNoError &&
	       *value <= maximum &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool read_unsigned(CborValue *item, unsigned int maximum,
			  unsigned int *value)
{
	uint64_t number;

	if (!read_uint(item, maximum, &number))
		return false;
	*value = (unsigned int)number;
	return true;
}

static bool read_uint32(CborValue *item, uint32_t *value)
{
	uint64_t number;

	if (!read_uint(item, UINT32_MAX, &number))
		return false;
	*value = (uint32_t)number;
	return true;
}

static bool read_boolean(CborValue *item, bool *value)
{
	return cbor_value_is_boolean(item) &&
	       cbor_value_get_boolean(item, value) == CborNoError &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool read_offset(CborValue *item, int *offset)
{
	return cbor_value_is_integer(item) &&
	       cbor_value_get_int_checked(item, offset) == CborNoError &&
	       clock_model_world_offset_valid(*offset) &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool valid_wall(int64_t wall, bool allow_zero)
{
	return (allow_zero && !wall) ||
	       (wall >= CLOCK_WALL_MIN && wall <= CLOCK_WALL_MAX);
}

static bool read_wall(CborValue *item, bool allow_zero, int64_t *wall)
{
	uint64_t value;

	if (!read_uint(item, CLOCK_WALL_MAX, &value))
		return false;
	*wall = (int64_t)value;
	return valid_wall(*wall, allow_zero);
}

static bool valid_text(const char *text)
{
	const char *end = memchr(text, '\0', CLOCK_TEXT_BYTES + 1);

	return end &&
	       clock_model_validate_text(text, end - text, true) == CLOCK_OK;
}

static bool read_text(CborValue *item, char *text)
{
	CborValue next;
	size_t length = CLOCK_TEXT_BYTES + 1;

	if (!cbor_value_is_text_string(item) ||
	    !cbor_value_is_length_known(item) ||
	    cbor_value_copy_text_string(item, text, &length, &next) !=
		    CborNoError ||
	    length > CLOCK_TEXT_BYTES ||
	    clock_model_validate_text(text, length, true) != CLOCK_OK)
		return false;
	text[length] = '\0';
	*item = next;
	return true;
}

static bool valid_alarm_spec(const struct clock_alarm_spec *spec)
{
	if (!valid_text(spec->label))
		return false;
	if (spec->schedule == CLOCK_ALARM_ONCE)
		return valid_wall(spec->once_utc, false) &&
		       spec->once_utc % 60 == 0 && !spec->hour &&
		       !spec->minute && !spec->repeat_days;
	return spec->schedule == CLOCK_ALARM_WEEKLY && !spec->once_utc &&
	       spec->hour <= 23 && spec->minute <= 59 && spec->repeat_days &&
	       spec->repeat_days <= 127;
}

static bool read_alarm_spec(CborValue *parent, struct clock_alarm_spec *spec)
{
	CborValue items;
	unsigned int schedule;

	if (!read_tuple(parent, &items, 7) || !read_text(&items, spec->label) ||
	    !read_unsigned(&items, CLOCK_ALARM_WEEKLY, &schedule) ||
	    !read_wall(&items, true, &spec->once_utc) ||
	    !read_unsigned(&items, 23, &spec->hour) ||
	    !read_unsigned(&items, 59, &spec->minute) ||
	    !read_unsigned(&items, 127, &spec->repeat_days) ||
	    !read_boolean(&items, &spec->enabled))
		return false;
	spec->schedule = (enum clock_alarm_schedule)schedule;
	return finish_array(parent, &items) && valid_alarm_spec(spec);
}

static bool write_alarm_spec(CborEncoder *parent,
			     const struct clock_alarm_spec *spec)
{
	CborEncoder items;

	return cbor_encoder_create_array(parent, &items, 7) == CborNoError &&
	       cbor_encode_text_stringz(&items, spec->label) == CborNoError &&
	       cbor_encode_uint(&items, spec->schedule) == CborNoError &&
	       cbor_encode_int(&items, spec->once_utc) == CborNoError &&
	       cbor_encode_uint(&items, spec->hour) == CborNoError &&
	       cbor_encode_uint(&items, spec->minute) == CborNoError &&
	       cbor_encode_uint(&items, spec->repeat_days) == CborNoError &&
	       cbor_encode_boolean(&items, spec->enabled) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool valid_request(const struct clock_request *request)
{
	if (!request ||
	    (unsigned int)request->op > CLOCK_REQUEST_ALARM_CANCEL_SNOOZE)
		return false;

	switch (request->op) {
	case CLOCK_REQUEST_ALARM_ADD:
		return valid_alarm_spec(&request->alarm);
	case CLOCK_REQUEST_ALARM_EDIT:
		return request->id && valid_alarm_spec(&request->alarm);
	case CLOCK_REQUEST_ALARM_ENABLE:
	case CLOCK_REQUEST_ALARM_DELETE:
	case CLOCK_REQUEST_ALARM_CANCEL_SNOOZE:
	case CLOCK_REQUEST_WORLD_DELETE:
		return request->id != 0;
	case CLOCK_REQUEST_DISMISS:
		return request->event_id != 0;
	case CLOCK_REQUEST_SNOOZE:
		return request->event_id && request->minutes <= 30;
	case CLOCK_REQUEST_TIMER_SET:
		return request->seconds <= CLOCK_TIMER_MAX_SECONDS;
	case CLOCK_REQUEST_WORLD_ADD:
		return clock_model_world_offset_valid(request->offset_minutes);
	case CLOCK_REQUEST_WORLD_EDIT:
		return request->id &&
		       clock_model_world_offset_valid(request->offset_minutes);
	case CLOCK_REQUEST_SET_VIEW:
		return (unsigned int)request->view <= CLOCK_VIEW_ANALOG;
	case CLOCK_REQUEST_SET_SNOOZE:
		return request->minutes && request->minutes <= 30;
	default:
		return true;
	}
}

static bool read_request_fields(CborValue *item, struct clock_request *request)
{
	unsigned int view;

	switch (request->op) {
	case CLOCK_REQUEST_ALARM_ADD:
		return read_alarm_spec(item, &request->alarm);
	case CLOCK_REQUEST_ALARM_EDIT:
		return read_uint32(item, &request->id) &&
		       read_boolean(item, &request->cancel_active) &&
		       read_alarm_spec(item, &request->alarm);
	case CLOCK_REQUEST_ALARM_ENABLE:
		return read_uint32(item, &request->id) &&
		       read_boolean(item, &request->cancel_active) &&
		       read_boolean(item, &request->enabled);
	case CLOCK_REQUEST_ALARM_DELETE:
		return read_uint32(item, &request->id) &&
		       read_boolean(item, &request->cancel_active);
	case CLOCK_REQUEST_ALARM_CANCEL_SNOOZE:
	case CLOCK_REQUEST_WORLD_DELETE:
		return read_uint32(item, &request->id);
	case CLOCK_REQUEST_DISMISS:
		return read_uint(item, UINT64_MAX, &request->event_id);
	case CLOCK_REQUEST_SNOOZE:
		return read_uint(item, UINT64_MAX, &request->event_id) &&
		       read_unsigned(item, 30, &request->minutes);
	case CLOCK_REQUEST_TIMER_SET:
		return read_unsigned(item, CLOCK_TIMER_MAX_SECONDS,
				     &request->seconds);
	case CLOCK_REQUEST_WORLD_ADD:
		return read_offset(item, &request->offset_minutes);
	case CLOCK_REQUEST_WORLD_EDIT:
		return read_uint32(item, &request->id) &&
		       read_offset(item, &request->offset_minutes);
	case CLOCK_REQUEST_SET_VIEW:
		if (!read_unsigned(item, CLOCK_VIEW_ANALOG, &view))
			return false;
		request->view = (enum clock_view)view;
		return true;
	case CLOCK_REQUEST_SET_SNOOZE:
		return read_unsigned(item, 30, &request->minutes);
	default:
		return true;
	}
}

static bool read_request(CborValue *parent, struct clock_request *request)
{
	CborValue items;
	size_t length;
	unsigned int op;

	if (!read_array(parent, &items, &length) ||
	    !read_unsigned(&items, CLOCK_REQUEST_ALARM_CANCEL_SNOOZE, &op) ||
	    length != request_elements[op])
		return false;
	request->op = (enum clock_request_op)op;
	return read_request_fields(&items, request) &&
	       finish_array(parent, &items) && valid_request(request);
}

static bool write_request_fields(CborEncoder *item,
				 const struct clock_request *request)
{
	switch (request->op) {
	case CLOCK_REQUEST_ALARM_ADD:
		return write_alarm_spec(item, &request->alarm);
	case CLOCK_REQUEST_ALARM_EDIT:
		return cbor_encode_uint(item, request->id) == CborNoError &&
		       cbor_encode_boolean(item, request->cancel_active) ==
			       CborNoError &&
		       write_alarm_spec(item, &request->alarm);
	case CLOCK_REQUEST_ALARM_ENABLE:
		return cbor_encode_uint(item, request->id) == CborNoError &&
		       cbor_encode_boolean(item, request->cancel_active) ==
			       CborNoError &&
		       cbor_encode_boolean(item, request->enabled) ==
			       CborNoError;
	case CLOCK_REQUEST_ALARM_DELETE:
		return cbor_encode_uint(item, request->id) == CborNoError &&
		       cbor_encode_boolean(item, request->cancel_active) ==
			       CborNoError;
	case CLOCK_REQUEST_ALARM_CANCEL_SNOOZE:
	case CLOCK_REQUEST_WORLD_DELETE:
		return cbor_encode_uint(item, request->id) == CborNoError;
	case CLOCK_REQUEST_DISMISS:
		return cbor_encode_uint(item, request->event_id) == CborNoError;
	case CLOCK_REQUEST_SNOOZE:
		return cbor_encode_uint(item, request->event_id) ==
			       CborNoError &&
		       cbor_encode_uint(item, request->minutes) == CborNoError;
	case CLOCK_REQUEST_TIMER_SET:
		return cbor_encode_uint(item, request->seconds) == CborNoError;
	case CLOCK_REQUEST_WORLD_ADD:
		return cbor_encode_int(item, request->offset_minutes) ==
		       CborNoError;
	case CLOCK_REQUEST_WORLD_EDIT:
		return cbor_encode_uint(item, request->id) == CborNoError &&
		       cbor_encode_int(item, request->offset_minutes) ==
			       CborNoError;
	case CLOCK_REQUEST_SET_VIEW:
		return cbor_encode_uint(item, request->view) == CborNoError;
	case CLOCK_REQUEST_SET_SNOOZE:
		return cbor_encode_uint(item, request->minutes) == CborNoError;
	default:
		return true;
	}
}

bool clock_cbor_request_encode_item(CborEncoder *parent,
				    const struct clock_request *request)
{
	CborEncoder items;

	return parent && valid_request(request) &&
	       cbor_encoder_create_array(parent, &items,
					 request_elements[request->op]) ==
		       CborNoError &&
	       cbor_encode_uint(&items, request->op) == CborNoError &&
	       write_request_fields(&items, request) &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

bool clock_cbor_request_decode_item(CborValue *item,
				    struct clock_request *request)
{
	struct clock_request decoded = { 0 };

	if (!item || !request)
		return false;
	CborValue next = *item;

	if (!read_request(&next, &decoded))
		return false;
	*item = next;
	*request = decoded;
	return true;
}

enum clock_status clock_cbor_request_apply(struct clock_model *model,
					   const struct clock_request *request)
{
	if (!model || !valid_request(request))
		return CLOCK_INVALID;
	if ((request->op == CLOCK_REQUEST_ALARM_ADD ||
	     request->op == CLOCK_REQUEST_ALARM_EDIT) &&
	    request->alarm.enabled &&
	    request->alarm.schedule == CLOCK_ALARM_ONCE) {
		int64_t due;

		if (clock_model_alarm_next_due(&request->alarm, model->wall_utc,
					       &due) != CLOCK_OK)
			return CLOCK_INVALID;
	}
	switch (request->op) {
	case CLOCK_REQUEST_SNAPSHOT:
	case CLOCK_REQUEST_SAVE:
		return CLOCK_OK;
	case CLOCK_REQUEST_ALARM_ADD:
		return clock_model_alarm_add(model, &request->alarm, NULL);
	case CLOCK_REQUEST_ALARM_EDIT:
		return clock_model_alarm_edit(model, request->id,
					      &request->alarm,
					      request->cancel_active);
	case CLOCK_REQUEST_ALARM_ENABLE:
		return clock_model_alarm_enable(model, request->id,
						request->enabled,
						request->cancel_active);
	case CLOCK_REQUEST_ALARM_DELETE:
		return clock_model_alarm_delete(model, request->id,
						request->cancel_active);
	case CLOCK_REQUEST_ALARM_CANCEL_SNOOZE:
		return clock_model_alarm_cancel_snooze(model, request->id);
	case CLOCK_REQUEST_DISMISS:
		return clock_model_dismiss(model, request->event_id);
	case CLOCK_REQUEST_SNOOZE:
		return clock_model_snooze(model, request->event_id,
					  request->minutes);
	case CLOCK_REQUEST_TIMER_SET:
		return clock_model_timer_set(model, request->seconds);
	case CLOCK_REQUEST_TIMER_START:
		return clock_model_timer_start(model);
	case CLOCK_REQUEST_TIMER_PAUSE:
		return clock_model_timer_pause(model);
	case CLOCK_REQUEST_TIMER_RESUME:
		return clock_model_timer_resume(model);
	case CLOCK_REQUEST_TIMER_STOP:
		return clock_model_timer_stop(model);
	case CLOCK_REQUEST_TIMER_RESTART:
		return clock_model_timer_restart(model);
	case CLOCK_REQUEST_STOPWATCH_START:
		return clock_model_stopwatch_start(model);
	case CLOCK_REQUEST_STOPWATCH_PAUSE:
		return clock_model_stopwatch_pause(model);
	case CLOCK_REQUEST_STOPWATCH_RESET:
		return clock_model_stopwatch_reset(model);
	case CLOCK_REQUEST_STOPWATCH_LAP:
		return clock_model_stopwatch_lap(model);
	case CLOCK_REQUEST_WORLD_ADD:
		return clock_model_world_add(model, request->offset_minutes,
					     NULL);
	case CLOCK_REQUEST_WORLD_EDIT:
		return clock_model_world_edit(model, request->id,
					      request->offset_minutes);
	case CLOCK_REQUEST_WORLD_DELETE:
		return clock_model_world_delete(model, request->id);
	case CLOCK_REQUEST_SET_VIEW:
		return clock_model_set_view(model, request->view);
	case CLOCK_REQUEST_SET_SNOOZE:
		return clock_model_set_snooze(model, request->minutes);
	case CLOCK_REQUEST_CLEAR_MISSED:
		clock_model_clear_missed(model);
		return CLOCK_OK;
	}
	return CLOCK_INVALID;
}

static bool same_alarm(const struct clock_alarm_spec *left,
		       const struct clock_alarm_spec *right)
{
	return !strcmp(left->label, right->label) &&
	       left->schedule == right->schedule &&
	       left->once_utc == right->once_utc && left->hour == right->hour &&
	       left->minute == right->minute &&
	       left->repeat_days == right->repeat_days &&
	       left->enabled == right->enabled;
}

bool clock_cbor_request_equal(const struct clock_request *left,
			      const struct clock_request *right)
{
	if (!left || !right || left->op != right->op ||
	    (unsigned int)left->op > CLOCK_REQUEST_ALARM_CANCEL_SNOOZE)
		return false;

	switch (left->op) {
	case CLOCK_REQUEST_ALARM_ADD:
		return same_alarm(&left->alarm, &right->alarm);
	case CLOCK_REQUEST_ALARM_EDIT:
		return left->id == right->id &&
		       left->cancel_active == right->cancel_active &&
		       same_alarm(&left->alarm, &right->alarm);
	case CLOCK_REQUEST_ALARM_ENABLE:
		return left->id == right->id &&
		       left->cancel_active == right->cancel_active &&
		       left->enabled == right->enabled;
	case CLOCK_REQUEST_ALARM_DELETE:
		return left->id == right->id &&
		       left->cancel_active == right->cancel_active;
	case CLOCK_REQUEST_ALARM_CANCEL_SNOOZE:
	case CLOCK_REQUEST_WORLD_DELETE:
		return left->id == right->id;
	case CLOCK_REQUEST_DISMISS:
		return left->event_id == right->event_id;
	case CLOCK_REQUEST_SNOOZE:
		return left->event_id == right->event_id &&
		       left->minutes == right->minutes;
	case CLOCK_REQUEST_TIMER_SET:
		return left->seconds == right->seconds;
	case CLOCK_REQUEST_WORLD_ADD:
		return left->offset_minutes == right->offset_minutes;
	case CLOCK_REQUEST_WORLD_EDIT:
		return left->id == right->id &&
		       left->offset_minutes == right->offset_minutes;
	case CLOCK_REQUEST_SET_VIEW:
		return left->view == right->view;
	case CLOCK_REQUEST_SET_SNOOZE:
		return left->minutes == right->minutes;
	default:
		return true;
	}
}

static bool valid_event(const struct clock_event *event)
{
	if ((unsigned int)event->kind > CLOCK_EVENT_TIMER ||
	    (unsigned int)event->missed_reason > CLOCK_MISSED_EXPIRED)
		return false;
	if (event->kind == CLOCK_EVENT_NONE)
		return !event->id && !event->source_id && !event->generation &&
		       !event->label[0] && !event->due_wall_utc &&
		       !event->due_monotonic_ms && !event->ring_started_ms &&
		       !event->snoozed && !event->missed_reason;
	return event->id && event->generation &&
	       valid_wall(event->due_wall_utc, false) &&
	       (event->kind == CLOCK_EVENT_ALARM ? event->source_id != 0 :
						   event->source_id == 0) &&
	       (event->kind == CLOCK_EVENT_ALARM || !event->snoozed);
}

static bool read_event(CborValue *parent, struct clock_event *event)
{
	CborValue items;
	unsigned int kind, reason;

	if (!read_tuple(parent, &items, 10) ||
	    !read_uint(&items, UINT64_MAX, &event->id) ||
	    !read_unsigned(&items, CLOCK_EVENT_TIMER, &kind) ||
	    !read_uint32(&items, &event->source_id) ||
	    !read_uint32(&items, &event->generation) ||
	    !read_text(&items, event->label) ||
	    !read_wall(&items, true, &event->due_wall_utc) ||
	    !read_uint(&items, UINT64_MAX, &event->due_monotonic_ms) ||
	    !read_uint(&items, UINT64_MAX, &event->ring_started_ms) ||
	    !read_boolean(&items, &event->snoozed) ||
	    !read_unsigned(&items, CLOCK_MISSED_EXPIRED, &reason))
		return false;
	event->kind = (enum clock_event_kind)kind;
	event->missed_reason = (enum clock_missed_reason)reason;
	return finish_array(parent, &items) && valid_event(event);
}

static bool write_event(CborEncoder *parent, const struct clock_event *event)
{
	CborEncoder items;

	return valid_event(event) && valid_text(event->label) &&
	       cbor_encoder_create_array(parent, &items, 10) == CborNoError &&
	       cbor_encode_uint(&items, event->id) == CborNoError &&
	       cbor_encode_uint(&items, event->kind) == CborNoError &&
	       cbor_encode_uint(&items, event->source_id) == CborNoError &&
	       cbor_encode_uint(&items, event->generation) == CborNoError &&
	       cbor_encode_text_stringz(&items, event->label) == CborNoError &&
	       cbor_encode_int(&items, event->due_wall_utc) == CborNoError &&
	       cbor_encode_uint(&items, event->due_monotonic_ms) ==
		       CborNoError &&
	       cbor_encode_uint(&items, event->ring_started_ms) ==
		       CborNoError &&
	       cbor_encode_boolean(&items, event->snoozed) == CborNoError &&
	       cbor_encode_uint(&items, event->missed_reason) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_alarm_configuration(CborValue *parent,
				     struct clock_alarm *alarm)
{
	CborValue items;

	return read_tuple(parent, &items, 4) &&
	       read_uint32(&items, &alarm->id) && alarm->id &&
	       read_uint32(&items, &alarm->generation) && alarm->generation &&
	       read_alarm_spec(&items, &alarm->spec) &&
	       read_wall(&items, true, &alarm->last_due_utc) &&
	       finish_array(parent, &items);
}

static bool write_alarm_configuration(CborEncoder *parent,
				      const struct clock_alarm *alarm)
{
	CborEncoder items;

	return alarm->id && alarm->generation &&
	       valid_alarm_spec(&alarm->spec) &&
	       valid_wall(alarm->last_due_utc, true) &&
	       cbor_encoder_create_array(parent, &items, 4) == CborNoError &&
	       cbor_encode_uint(&items, alarm->id) == CborNoError &&
	       cbor_encode_uint(&items, alarm->generation) == CborNoError &&
	       write_alarm_spec(&items, &alarm->spec) &&
	       cbor_encode_int(&items, alarm->last_due_utc) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_alarm(CborValue *parent, struct clock_alarm *alarm)
{
	CborValue items;

	return read_tuple(parent, &items, 4) &&
	       read_alarm_configuration(&items, alarm) &&
	       read_wall(&items, true, &alarm->next_due_utc) &&
	       read_boolean(&items, &alarm->snoozed) &&
	       read_uint(&items, UINT64_MAX, &alarm->snooze_deadline_ms) &&
	       finish_array(parent, &items);
}

static bool write_alarm(CborEncoder *parent, const struct clock_alarm *alarm)
{
	CborEncoder items;

	return valid_wall(alarm->next_due_utc, true) &&
	       cbor_encoder_create_array(parent, &items, 4) == CborNoError &&
	       write_alarm_configuration(&items, alarm) &&
	       cbor_encode_int(&items, alarm->next_due_utc) == CborNoError &&
	       cbor_encode_boolean(&items, alarm->snoozed) == CborNoError &&
	       cbor_encode_uint(&items, alarm->snooze_deadline_ms) ==
		       CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_timer(CborValue *parent, struct clock_timer *timer)
{
	CborValue items;
	unsigned int state;

	if (!read_tuple(parent, &items, 5) ||
	    !read_unsigned(&items, CLOCK_TIMER_FINISHED, &state) ||
	    !read_uint32(&items, &timer->generation) || !timer->generation ||
	    !read_unsigned(&items, CLOCK_TIMER_MAX_SECONDS,
			   &timer->duration_seconds) ||
	    !read_uint(&items, CLOCK_TIMER_MAX_SECONDS * UINT64_C(1000),
		       &timer->remaining_ms) ||
	    !read_uint(&items, UINT64_MAX, &timer->deadline_ms))
		return false;
	timer->state = (enum clock_timer_state)state;
	return finish_array(parent, &items);
}

static bool write_timer(CborEncoder *parent, const struct clock_timer *timer)
{
	CborEncoder items;

	return (unsigned int)timer->state <= CLOCK_TIMER_FINISHED &&
	       timer->generation &&
	       timer->duration_seconds <= CLOCK_TIMER_MAX_SECONDS &&
	       timer->remaining_ms <=
		       CLOCK_TIMER_MAX_SECONDS * UINT64_C(1000) &&
	       cbor_encoder_create_array(parent, &items, 5) == CborNoError &&
	       cbor_encode_uint(&items, timer->state) == CborNoError &&
	       cbor_encode_uint(&items, timer->generation) == CborNoError &&
	       cbor_encode_uint(&items, timer->duration_seconds) ==
		       CborNoError &&
	       cbor_encode_uint(&items, timer->remaining_ms) == CborNoError &&
	       cbor_encode_uint(&items, timer->deadline_ms) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_stopwatch(CborValue *parent, struct clock_stopwatch *stopwatch)
{
	CborValue items, laps;

	if (!read_tuple(parent, &items, 3) ||
	    !read_boolean(&items, &stopwatch->running) ||
	    !read_uint(&items, UINT64_MAX, &stopwatch->elapsed_ms) ||
	    !read_array(&items, &laps, &stopwatch->lap_count) ||
	    stopwatch->lap_count > CLOCK_LAP_LIMIT)
		return false;
	for (size_t index = 0; index < stopwatch->lap_count; ++index) {
		struct clock_lap *value = &stopwatch->laps[index];
		CborValue lap;

		if (!read_tuple(&laps, &lap, 2) ||
		    !read_uint(&lap, UINT64_MAX, &value->elapsed_ms) ||
		    !read_uint(&lap, UINT64_MAX, &value->difference_ms) ||
		    !finish_array(&laps, &lap))
			return false;
	}
	return finish_array(&items, &laps) && finish_array(parent, &items);
}

static bool write_stopwatch(CborEncoder *parent,
			    const struct clock_stopwatch *stopwatch)
{
	CborEncoder items, laps;

	if (stopwatch->lap_count > CLOCK_LAP_LIMIT ||
	    cbor_encoder_create_array(parent, &items, 3) != CborNoError ||
	    cbor_encode_boolean(&items, stopwatch->running) != CborNoError ||
	    cbor_encode_uint(&items, stopwatch->elapsed_ms) != CborNoError ||
	    cbor_encoder_create_array(&items, &laps, stopwatch->lap_count) !=
		    CborNoError)
		return false;
	for (size_t index = 0; index < stopwatch->lap_count; ++index) {
		const struct clock_lap *value = &stopwatch->laps[index];
		CborEncoder lap;

		if (cbor_encoder_create_array(&laps, &lap, 2) != CborNoError ||
		    cbor_encode_uint(&lap, value->elapsed_ms) != CborNoError ||
		    cbor_encode_uint(&lap, value->difference_ms) !=
			    CborNoError ||
		    cbor_encoder_close_container(&laps, &lap) != CborNoError)
			return false;
	}
	return cbor_encoder_close_container(&items, &laps) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool alarms_have_unique_ids(const struct clock_alarm *alarms,
				   size_t count)
{
	for (size_t index = 0; index < count; ++index)
		for (size_t previous = 0; previous < index; ++previous)
			if (alarms[index].id == alarms[previous].id)
				return false;
	return true;
}

static bool world_entries_are_unique(const struct clock_world_entry *world,
				     size_t count)
{
	for (size_t index = 0; index < count; ++index)
		for (size_t previous = 0; previous < index; ++previous)
			if (world[index].id == world[previous].id ||
			    world[index].offset_minutes ==
				    world[previous].offset_minutes)
				return false;
	return true;
}

static bool read_world(CborValue *parent, struct clock_model *model)
{
	CborValue entries;

	if (!read_array(parent, &entries, &model->world_count) ||
	    model->world_count > CLOCK_WORLD_LIMIT)
		return false;
	for (size_t index = 0; index < model->world_count; ++index) {
		struct clock_world_entry *entry = &model->world[index];
		CborValue items;

		if (!read_tuple(&entries, &items, 2) ||
		    !read_uint32(&items, &entry->id) || !entry->id ||
		    !read_offset(&items, &entry->offset_minutes) ||
		    !finish_array(&entries, &items))
			return false;
	}
	return finish_array(parent, &entries) &&
	       world_entries_are_unique(model->world, model->world_count);
}

static bool write_world(CborEncoder *parent, const struct clock_model *model)
{
	CborEncoder entries;

	if (model->world_count > CLOCK_WORLD_LIMIT ||
	    !world_entries_are_unique(model->world, model->world_count) ||
	    cbor_encoder_create_array(parent, &entries, model->world_count) !=
		    CborNoError)
		return false;
	for (size_t index = 0; index < model->world_count; ++index) {
		const struct clock_world_entry *entry = &model->world[index];
		CborEncoder items;

		if (!entry->id ||
		    !clock_model_world_offset_valid(entry->offset_minutes) ||
		    cbor_encoder_create_array(&entries, &items, 2) !=
			    CborNoError ||
		    cbor_encode_uint(&items, entry->id) != CborNoError ||
		    cbor_encode_int(&items, entry->offset_minutes) !=
			    CborNoError ||
		    cbor_encoder_close_container(&entries, &items) !=
			    CborNoError)
			return false;
	}
	return cbor_encoder_close_container(parent, &entries) == CborNoError;
}

static bool read_events(CborValue *parent, struct clock_event *events,
			size_t *count, size_t limit, bool missed)
{
	CborValue entries;

	if (!read_array(parent, &entries, count) || *count > limit)
		return false;
	for (size_t index = 0; index < *count; ++index) {
		struct clock_event *event = &events[index];

		if (!read_event(&entries, event) ||
		    event->kind == CLOCK_EVENT_NONE ||
		    (event->missed_reason != CLOCK_MISSED_NONE) != missed)
			return false;
	}
	return finish_array(parent, &entries);
}

static bool write_events(CborEncoder *parent, const struct clock_event *events,
			 size_t count, size_t limit, bool missed)
{
	CborEncoder entries;

	if (count > limit ||
	    cbor_encoder_create_array(parent, &entries, count) != CborNoError)
		return false;
	for (size_t index = 0; index < count; ++index) {
		const struct clock_event *event = &events[index];

		if (event->kind == CLOCK_EVENT_NONE ||
		    (event->missed_reason != CLOCK_MISSED_NONE) != missed ||
		    !write_event(&entries, event))
			return false;
	}
	return cbor_encoder_close_container(parent, &entries) == CborNoError;
}

static bool read_display_settings(CborValue *item, struct clock_model *model)
{
	unsigned int view;

	if (!read_unsigned(item, CLOCK_VIEW_ANALOG, &view) ||
	    !read_unsigned(item, 30, &model->snooze_minutes) ||
	    !model->snooze_minutes ||
	    !read_unsigned(item, 23, &model->last_alarm_hour) ||
	    !read_unsigned(item, 59, &model->last_alarm_minute))
		return false;
	model->view = (enum clock_view)view;
	return true;
}

static bool write_display_settings(CborEncoder *item,
				   const struct clock_model *model)
{
	return (unsigned int)model->view <= CLOCK_VIEW_ANALOG &&
	       model->snooze_minutes && model->snooze_minutes <= 30 &&
	       model->last_alarm_hour <= 23 && model->last_alarm_minute <= 59 &&
	       cbor_encode_uint(item, model->view) == CborNoError &&
	       cbor_encode_uint(item, model->snooze_minutes) == CborNoError &&
	       cbor_encode_uint(item, model->last_alarm_hour) == CborNoError &&
	       cbor_encode_uint(item, model->last_alarm_minute) == CborNoError;
}

static bool read_model(CborValue *parent, struct clock_model *model)
{
	CborValue items, alarms;

	if (!read_tuple(parent, &items, 17) ||
	    !read_wall(&items, false, &model->wall_utc) ||
	    !read_uint(&items, UINT64_MAX, &model->monotonic_ms) ||
	    !read_display_settings(&items, model) ||
	    !read_array(&items, &alarms, &model->alarm_count) ||
	    model->alarm_count > CLOCK_ALARM_LIMIT)
		return false;
	for (size_t index = 0; index < model->alarm_count; ++index)
		if (!read_alarm(&alarms, &model->alarms[index]))
			return false;
	return finish_array(&items, &alarms) &&
	       alarms_have_unique_ids(model->alarms, model->alarm_count) &&
	       read_event(&items, &model->active) &&
	       model->active.missed_reason == CLOCK_MISSED_NONE &&
	       read_events(&items, model->queue, &model->queue_count,
			   CLOCK_QUEUE_LIMIT, false) &&
	       read_events(&items, model->missed, &model->missed_count,
			   CLOCK_MISSED_LIMIT, true) &&
	       read_uint(&items, UINT64_MAX, &model->missed_total) &&
	       model->missed_total >= model->missed_count &&
	       read_timer(&items, &model->timer) &&
	       read_stopwatch(&items, &model->stopwatch) &&
	       read_world(&items, model) &&
	       read_uint32(&items, &model->next_alarm_id) &&
	       read_uint32(&items, &model->next_world_id) &&
	       read_uint(&items, UINT64_MAX, &model->next_event_id) &&
	       finish_array(parent, &items);
}

static bool write_model(CborEncoder *parent, const struct clock_model *model)
{
	CborEncoder items, alarms;

	if (!valid_wall(model->wall_utc, false) ||
	    model->alarm_count > CLOCK_ALARM_LIMIT ||
	    !alarms_have_unique_ids(model->alarms, model->alarm_count) ||
	    cbor_encoder_create_array(parent, &items, 17) != CborNoError ||
	    cbor_encode_int(&items, model->wall_utc) != CborNoError ||
	    cbor_encode_uint(&items, model->monotonic_ms) != CborNoError ||
	    !write_display_settings(&items, model) ||
	    cbor_encoder_create_array(&items, &alarms, model->alarm_count) !=
		    CborNoError)
		return false;
	for (size_t index = 0; index < model->alarm_count; ++index)
		if (!write_alarm(&alarms, &model->alarms[index]))
			return false;
	return cbor_encoder_close_container(&items, &alarms) == CborNoError &&
	       model->active.missed_reason == CLOCK_MISSED_NONE &&
	       write_event(&items, &model->active) &&
	       write_events(&items, model->queue, model->queue_count,
			    CLOCK_QUEUE_LIMIT, false) &&
	       write_events(&items, model->missed, model->missed_count,
			    CLOCK_MISSED_LIMIT, true) &&
	       model->missed_total >= model->missed_count &&
	       cbor_encode_uint(&items, model->missed_total) == CborNoError &&
	       write_timer(&items, &model->timer) &&
	       write_stopwatch(&items, &model->stopwatch) &&
	       write_world(&items, model) &&
	       cbor_encode_uint(&items, model->next_alarm_id) == CborNoError &&
	       cbor_encode_uint(&items, model->next_world_id) == CborNoError &&
	       cbor_encode_uint(&items, model->next_event_id) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

bool clock_cbor_preferences_equal(const struct clock_model *left,
				  const struct clock_model *right)
{
	if (left->view != right->view ||
	    left->snooze_minutes != right->snooze_minutes ||
	    left->last_alarm_hour != right->last_alarm_hour ||
	    left->last_alarm_minute != right->last_alarm_minute ||
	    left->timer.duration_seconds != right->timer.duration_seconds ||
	    left->next_alarm_id != right->next_alarm_id ||
	    left->next_world_id != right->next_world_id ||
	    left->alarm_count != right->alarm_count ||
	    left->world_count != right->world_count)
		return false;
	for (size_t i = 0; i < left->alarm_count; ++i) {
		const struct clock_alarm *first = &left->alarms[i];
		const struct clock_alarm *second = &right->alarms[i];

		if (first->id != second->id ||
		    first->generation != second->generation ||
		    first->last_due_utc != second->last_due_utc ||
		    !same_alarm(&first->spec, &second->spec))
			return false;
	}
	for (size_t i = 0; i < left->world_count; ++i)
		if (left->world[i].id != right->world[i].id ||
		    left->world[i].offset_minutes !=
			    right->world[i].offset_minutes)
			return false;
	return true;
}

static void restore_alarms(struct clock_model *model)
{
	for (size_t index = 0; index < model->alarm_count; ++index) {
		struct clock_alarm *alarm = &model->alarms[index];

		if (!alarm->spec.enabled)
			continue;

		int64_t after = model->wall_utc > alarm->last_due_utc ?
					model->wall_utc :
					alarm->last_due_utc;

		if (clock_model_alarm_next_due(&alarm->spec, after,
					       &alarm->next_due_utc) !=
		    CLOCK_OK)
			alarm->spec.enabled = false;
	}
}

static bool valid_alarm_checkpoint(const struct clock_alarm *alarm,
				   uint32_t next_alarm_id)
{
	return (!next_alarm_id || alarm->id < next_alarm_id) &&
	       alarm->last_due_utc % 60 == 0;
}

static bool valid_world_checkpoint(const struct clock_model *model)
{
	for (size_t index = 0; index < model->world_count; ++index)
		if (model->next_world_id &&
		    model->world[index].id >= model->next_world_id)
			return false;
	return true;
}

static bool read_preferences(CborValue *parent, struct clock_model *model)
{
	CborValue items, alarms;

	if (!read_tuple(parent, &items, 9) ||
	    !read_display_settings(&items, model) ||
	    !read_unsigned(&items, CLOCK_TIMER_MAX_SECONDS,
			   &model->timer.duration_seconds) ||
	    !read_uint32(&items, &model->next_alarm_id) ||
	    !read_uint32(&items, &model->next_world_id) ||
	    !read_array(&items, &alarms, &model->alarm_count) ||
	    model->alarm_count > CLOCK_ALARM_LIMIT)
		return false;
	model->timer.remaining_ms =
		model->timer.duration_seconds * UINT64_C(1000);
	for (size_t index = 0; index < model->alarm_count; ++index) {
		struct clock_alarm *alarm = &model->alarms[index];

		if (!read_alarm_configuration(&alarms, alarm) ||
		    !valid_alarm_checkpoint(alarm, model->next_alarm_id))
			return false;
	}
	return finish_array(&items, &alarms) &&
	       alarms_have_unique_ids(model->alarms, model->alarm_count) &&
	       read_world(&items, model) && valid_world_checkpoint(model) &&
	       finish_array(parent, &items);
}

static bool write_preferences(CborEncoder *parent,
			      const struct clock_model *model)
{
	CborEncoder items, alarms;

	if (!model || !valid_wall(model->wall_utc, false) ||
	    model->timer.duration_seconds > CLOCK_TIMER_MAX_SECONDS ||
	    model->alarm_count > CLOCK_ALARM_LIMIT ||
	    !alarms_have_unique_ids(model->alarms, model->alarm_count) ||
	    cbor_encoder_create_array(parent, &items, 9) != CborNoError ||
	    !write_display_settings(&items, model) ||
	    cbor_encode_uint(&items, model->timer.duration_seconds) !=
		    CborNoError ||
	    cbor_encode_uint(&items, model->next_alarm_id) != CborNoError ||
	    cbor_encode_uint(&items, model->next_world_id) != CborNoError ||
	    cbor_encoder_create_array(&items, &alarms, model->alarm_count) !=
		    CborNoError)
		return false;
	for (size_t index = 0; index < model->alarm_count; ++index) {
		const struct clock_alarm *alarm = &model->alarms[index];

		if (!valid_alarm_checkpoint(alarm, model->next_alarm_id) ||
		    !write_alarm_configuration(&alarms, alarm))
			return false;
	}
	return cbor_encoder_close_container(&items, &alarms) == CborNoError &&
	       write_world(&items, model) && valid_world_checkpoint(model) &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool valid_result(const struct clock_result *result)
{
	return (unsigned int)result->status <= CLOCK_STORAGE_ERROR &&
	       (unsigned int)result->storage.state <= FPLINUX_STORAGE_DURABLE &&
	       result->storage.error >= 0 &&
	       (result->storage.state == FPLINUX_STORAGE_DURABLE) ==
		       (result->storage.error == 0) &&
	       (result->status == CLOCK_OK ?
			result->applied :
			result->status == CLOCK_STORAGE_ERROR ||
				!result->applied);
}

static bool read_result(CborValue *parent, struct clock_result *result)
{
	CborValue items;
	unsigned int status, storage, error;

	if (!read_tuple(parent, &items, 4) ||
	    !read_unsigned(&items, CLOCK_STORAGE_ERROR, &status) ||
	    !read_boolean(&items, &result->applied) ||
	    !read_unsigned(&items, FPLINUX_STORAGE_DURABLE, &storage) ||
	    !read_unsigned(&items, INT_MAX, &error))
		return false;
	result->status = (enum clock_status)status;
	result->storage.state = (enum fplinux_storage_state)storage;
	result->storage.error = (int)error;
	return finish_array(parent, &items) && valid_result(result);
}

static bool write_result(CborEncoder *parent, const struct clock_result *result)
{
	CborEncoder items;

	return valid_result(result) &&
	       cbor_encoder_create_array(parent, &items, 4) == CborNoError &&
	       cbor_encode_uint(&items, result->status) == CborNoError &&
	       cbor_encode_boolean(&items, result->applied) == CborNoError &&
	       cbor_encode_uint(&items, result->storage.state) == CborNoError &&
	       cbor_encode_uint(&items, result->storage.error) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_snapshot(CborValue *parent, struct clock_model *model,
			  struct clock_result *result)
{
	CborValue items;

	return read_tuple(parent, &items, 2) && read_result(&items, result) &&
	       read_model(&items, model) && finish_array(parent, &items);
}

bool clock_cbor_snapshot_encode_item(CborEncoder *parent,
				     const struct clock_model *model,
				     const struct clock_result *result)
{
	CborEncoder items;

	return parent && model && result &&
	       cbor_encoder_create_array(parent, &items, 2) == CborNoError &&
	       write_result(&items, result) && write_model(&items, model) &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool read_ring(CborValue *parent, struct clock_ring *ring)
{
	CborValue items;

	return read_tuple(parent, &items, 3) &&
	       read_event(&items, &ring->event) &&
	       ring->event.missed_reason == CLOCK_MISSED_NONE &&
	       read_unsigned(&items, 30, &ring->snooze_minutes) &&
	       ring->snooze_minutes &&
	       read_uint(&items, UINT64_MAX, &ring->missed_total) &&
	       finish_array(parent, &items);
}

bool clock_cbor_ring_encode_item(CborEncoder *parent,
				 const struct clock_ring *ring)
{
	CborEncoder items;

	return parent && ring &&
	       ring->event.missed_reason == CLOCK_MISSED_NONE &&
	       ring->snooze_minutes && ring->snooze_minutes <= 30 &&
	       cbor_encoder_create_array(parent, &items, 3) == CborNoError &&
	       write_event(&items, &ring->event) &&
	       cbor_encode_uint(&items, ring->snooze_minutes) == CborNoError &&
	       cbor_encode_uint(&items, ring->missed_total) == CborNoError &&
	       cbor_encoder_close_container(parent, &items) == CborNoError;
}

static bool document_start(CborParser *parser, CborValue *item,
			   const uint8_t *bytes, size_t length, size_t limit)
{
	return bytes && length && length <= limit &&
	       cbor_parser_init(bytes, length, 0, parser, item) == CborNoError;
}

static bool document_end(const CborValue *item, const uint8_t *end)
{
	return cbor_value_at_end(item) && cbor_value_get_next_byte(item) == end;
}

static bool decode_snapshot(CborValue *item, struct clock_model *model,
			    struct clock_result *result, const uint8_t *end)
{
	struct clock_model decoded = { 0 };
	struct clock_result decoded_result;

	if (!item || !model || !result)
		return false;
	CborValue next = *item;

	if (!read_snapshot(&next, &decoded, &decoded_result) ||
	    (end && !document_end(&next, end)))
		return false;
	*item = next;
	*model = decoded;
	*result = decoded_result;
	return true;
}

bool clock_cbor_snapshot_decode_item(CborValue *item, struct clock_model *model,
				     struct clock_result *result)
{
	return decode_snapshot(item, model, result, NULL);
}

bool clock_cbor_ring_decode_item(CborValue *item, struct clock_ring *ring)
{
	struct clock_ring decoded = { 0 };

	if (!item || !ring)
		return false;
	CborValue next = *item;

	if (!read_ring(&next, &decoded))
		return false;
	*item = next;
	*ring = decoded;
	return true;
}

enum clock_status clock_cbor_request_decode(const uint8_t *bytes, size_t length,
					    struct clock_request *request)
{
	CborParser parser;
	CborValue item;
	struct clock_request decoded = { 0 };

	if (!request ||
	    !document_start(&parser, &item, bytes, length,
			    CLOCK_REQUEST_CAPACITY) ||
	    !read_request(&item, &decoded) ||
	    !document_end(&item, bytes + length))
		return CLOCK_INVALID;
	*request = decoded;
	return CLOCK_OK;
}

enum clock_status clock_cbor_snapshot_decode(const uint8_t *bytes,
					     size_t length,
					     struct clock_model *model,
					     struct clock_result *result)
{
	CborParser parser;
	CborValue item;

	if (!document_start(&parser, &item, bytes, length,
			    CLOCK_WIRE_CAPACITY) ||
	    !decode_snapshot(&item, model, result, bytes + length))
		return CLOCK_INVALID;
	return CLOCK_OK;
}

enum clock_status clock_cbor_ring_decode(const uint8_t *bytes, size_t length,
					 struct clock_ring *ring)
{
	CborParser parser;
	CborValue item;
	struct clock_ring decoded = { 0 };

	if (!ring ||
	    !document_start(&parser, &item, bytes, length,
			    CLOCK_RING_CAPACITY) ||
	    !read_ring(&item, &decoded) || !document_end(&item, bytes + length))
		return CLOCK_INVALID;
	*ring = decoded;
	return CLOCK_OK;
}

enum clock_status clock_cbor_preferences_decode(const uint8_t *bytes,
						size_t length,
						struct clock_model *model)
{
	CborParser parser;
	CborValue item;
	struct clock_model decoded;

	if (!model ||
	    clock_model_init(&decoded, model->wall_utc, model->monotonic_ms) !=
		    CLOCK_OK ||
	    !document_start(&parser, &item, bytes, length,
			    CLOCK_PREFERENCES_CAPACITY) ||
	    !read_preferences(&item, &decoded) ||
	    !document_end(&item, bytes + length))
		return CLOCK_INVALID;
	restore_alarms(&decoded);
	*model = decoded;
	return CLOCK_OK;
}

struct clock_output {
	CborEncoder encoder;
	uint8_t *buffer;
};

/* Callers with short buffers still get an unchanged buffer on CLOCK_FULL. */
static bool output_start(struct clock_output *output, uint8_t *bytes,
			 size_t capacity, size_t limit, const size_t *length)
{
	uint8_t *buffer;

	if (!bytes || !capacity || !length)
		return false;
	buffer = capacity < limit ? malloc(limit) : bytes;
	if (!buffer)
		return false;
	cbor_encoder_init(&output->encoder, buffer, limit, 0);
	output->buffer = buffer;
	return true;
}

static enum clock_status output_finish(struct clock_output *output,
				       uint8_t *bytes, size_t capacity,
				       size_t *length, bool written)
{
	enum clock_status status = CLOCK_INVALID;

	if (written) {
		size_t used = cbor_encoder_get_buffer_size(&output->encoder,
							   output->buffer);

		if (used > capacity)
			status = CLOCK_FULL;
		else {
			if (output->buffer != bytes)
				memcpy(bytes, output->buffer, used);
			*length = used;
			status = CLOCK_OK;
		}
	}
	if (output->buffer != bytes)
		free(output->buffer);
	return status;
}

enum clock_status clock_cbor_request_encode(const struct clock_request *request,
					    uint8_t *bytes, size_t capacity,
					    size_t *length)
{
	struct clock_output output;

	if (!output_start(&output, bytes, capacity, CLOCK_REQUEST_CAPACITY,
			  length))
		return CLOCK_INVALID;
	return output_finish(&output, bytes, capacity, length,
			     clock_cbor_request_encode_item(&output.encoder,
							    request));
}

enum clock_status clock_cbor_snapshot_encode(const struct clock_model *model,
					     const struct clock_result *result,
					     uint8_t *bytes, size_t capacity,
					     size_t *length)
{
	struct clock_output output;

	if (!output_start(&output, bytes, capacity, CLOCK_WIRE_CAPACITY,
			  length))
		return CLOCK_INVALID;
	return output_finish(&output, bytes, capacity, length,
			     clock_cbor_snapshot_encode_item(&output.encoder,
							     model, result));
}

enum clock_status clock_cbor_ring_encode(const struct clock_ring *ring,
					 uint8_t *bytes, size_t capacity,
					 size_t *length)
{
	struct clock_output output;

	if (!output_start(&output, bytes, capacity, CLOCK_RING_CAPACITY,
			  length))
		return CLOCK_INVALID;
	return output_finish(&output, bytes, capacity, length,
			     clock_cbor_ring_encode_item(&output.encoder,
							 ring));
}

enum clock_status clock_cbor_preferences_encode(const struct clock_model *model,
						uint8_t *bytes, size_t capacity,
						size_t *length)
{
	struct clock_output output;

	if (!output_start(&output, bytes, capacity, CLOCK_PREFERENCES_CAPACITY,
			  length))
		return CLOCK_INVALID;
	return output_finish(&output, bytes, capacity, length,
			     write_preferences(&output.encoder, model));
}
void clock_cbor_ring_from_model(const struct clock_model *model,
				struct clock_ring *ring)
{
	if (!model || !ring)
		return;
	memset(ring, 0, sizeof(*ring));
	ring->event = model->active;
	ring->snooze_minutes = model->snooze_minutes;
	ring->missed_total = model->missed_total;
}
