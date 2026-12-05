/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-clock-cbor.h"
#include "fplinux-ui-session.h"
#include "session-clock.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static void requests_and_validation(void)
{
	static const uint8_t dismiss[] = {
		0x82, 0x05, 0x1b, 0x80, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x09,
	};
	static const uint8_t weekly[] = {
		0x82, 0x01, 0x87, 0x60, 0x01, 0x00,
		0x07, 0x18, 0x1e, 0x18, 0x2a, 0xf5,
	};
	static const uint8_t once[] = {
		0x82, 0x01, 0x87, 0x66, 0xd0, 0xa7, 0xd0, 0xb0, 0xd0, 0xb9,
		0x00, 0x1a, 0x65, 0x92, 0x00, 0xbc, 0x00, 0x00, 0x00, 0xf5,
	};
	static const uint8_t embedded_nul[] = {
		0x82, 0x01, 0x87, 0x63, 0x61, 0x00, 0x62,
		0x01, 0x00, 0x07, 0x00, 0x01, 0xf5,
	};
	static const uint8_t invalid_utf8[] = {
		0x82, 0x01, 0x87, 0x61, 0xff, 0x01,
		0x00, 0x07, 0x00, 0x01, 0xf5,
	};
	static const uint8_t offsets[][5] = {
		{ 0x82, 0x11, 0x39, 0x02, 0xcf },
		{ 0x82, 0x11, 0x38, 0xd1, 0x00 },
		{ 0x82, 0x11, 0x19, 0x01, 0x4a },
		{ 0x82, 0x11, 0x19, 0x01, 0x59 },
		{ 0x82, 0x11, 0x19, 0x03, 0x48 },
	};
	static const size_t lengths[] = { 5, 4, 5, 5, 5 };
	static const int values[] = { -720, -210, 330, 345, 840 };
	static const uint8_t invalid[][12] = {
		{ 0x82, 0x00, 0x00 }, /* extra field */
		{ 0x81, 0x07 }, /* missing seconds */
		{ 0x82, 0x07, 0xf5 }, /* wrong type */
		{ 0x82, 0x07, 0x20 }, /* negative */
		{ 0x82, 0x07, 0x1a, 0x00, 0x05, 0x7e, 0x40 }, /* 360000 */
		{ 0x82, 0x05, 0x00 }, /* zero event */
		{ 0x82, 0x14, 0x02 }, /* invalid view */
		{ 0x82, 0x15, 0x00 }, /* zero snooze */
		{ 0x83, 0x06, 0x01, 0x18, 0x1f }, /* 31 minutes */
		{ 0x82, 0x11, 0x20 }, /* unaligned offset */
		{ 0x82, 0x11, 0x19, 0x03, 0x49 }, /* 841 */
		{ 0x81, 0x18, 0x19 }, /* invalid operation */
		{ 0x82, 0x01, 0x87, 0x60, 0x01, 0x00, 0x18, 0x18, 0x00, 0x01,
		  0xf5 }, /* hour 24 */
		{ 0x82, 0x01, 0x87, 0x60, 0x01, 0x00, 0x07, 0x00, 0x00,
		  0xf5 }, /* no repeat days */
	};
	static const size_t invalid_lengths[] = {
		3, 2, 3, 3, 7, 3, 3, 3, 5, 3, 5, 3, 11, 10,
	};
	struct clock_request request, before;
	uint8_t output[160];
	size_t length;

	assert(clock_cbor_request_decode(dismiss, sizeof(dismiss), &request) ==
	       CLOCK_OK);
	assert(request.event_id == UINT64_C(9223372036854775817));
	assert(clock_cbor_request_encode(&request, output, sizeof(output),
					 &length) == CLOCK_OK);
	assert(length == sizeof(dismiss) && !memcmp(output, dismiss, length));
	assert(clock_cbor_request_decode(weekly, sizeof(weekly), &request) ==
	       CLOCK_OK);
	assert(request.alarm.schedule == CLOCK_ALARM_WEEKLY &&
	       request.alarm.hour == 7 && request.alarm.minute == 30 &&
	       request.alarm.repeat_days == 42 && request.alarm.enabled);
	assert(clock_cbor_request_encode(&request, output, sizeof(output),
					 &length) == CLOCK_OK);
	assert(length == sizeof(weekly) && !memcmp(output, weekly, length));
	assert(clock_cbor_request_decode(once, sizeof(once), &request) ==
	       CLOCK_OK);
	assert(!strcmp(request.alarm.label, "Чай") &&
	       request.alarm.schedule == CLOCK_ALARM_ONCE &&
	       request.alarm.once_utc == 1704067260 && request.alarm.enabled);
	assert(clock_cbor_request_encode(&request, output, sizeof(output),
					 &length) == CLOCK_OK);
	assert(length == sizeof(once) && !memcmp(output, once, length));
	for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
		assert(clock_cbor_request_decode(offsets[i], lengths[i],
						 &request) == CLOCK_OK);
		assert(request.offset_minutes == values[i]);
		assert(clock_cbor_request_encode(&request, output,
						 sizeof(output),
						 &length) == CLOCK_OK);
		assert(length == lengths[i] &&
		       !memcmp(output, offsets[i], length));
	}
	memset(&before, 0xa5, sizeof(before));
	for (size_t i = 0;
	     i < sizeof(invalid_lengths) / sizeof(invalid_lengths[0]); ++i) {
		request = before;
		assert(clock_cbor_request_decode(invalid[i], invalid_lengths[i],
						 &request) == CLOCK_INVALID);
		assert(!memcmp(&request, &before, sizeof(request)));
	}
	request = before;
	assert(clock_cbor_request_decode(dismiss, sizeof(dismiss) - 1,
					 &request) == CLOCK_INVALID);
	assert(!memcmp(&request, &before, sizeof(request)));
	assert(clock_cbor_request_decode(embedded_nul, sizeof(embedded_nul),
					 &request) == CLOCK_INVALID);
	assert(clock_cbor_request_decode(invalid_utf8, sizeof(invalid_utf8),
					 &request) == CLOCK_INVALID);
	assert(!memcmp(&request, &before, sizeof(request)));
}

static void owner_actions(const char *directory)
{
	static const uint8_t timer_set[] = { 0x82, 0x07, 0x02 };
	static const uint8_t timer_start[] = { 0x81, 0x08 };
	static const uint8_t timer_pause[] = { 0x81, 0x09 };
	static const uint8_t timer_resume[] = { 0x81, 0x0a };
	static const uint8_t dismiss[] = { 0x82, 0x05, 0x01 };
	const uint8_t *packets[] = { timer_set, timer_start, timer_pause,
				     timer_resume, dismiss };
	const size_t lengths[] = { sizeof(timer_set), sizeof(timer_start),
				   sizeof(timer_pause), sizeof(timer_resume),
				   sizeof(dismiss) };
	const uint64_t times[] = { 1000, 1000, 1500, 2000, 3500 };
	struct fplinux_session_clock owner;
	struct fplinux_ui_session_clock_presentation presentation;
	struct clock_request request;

	assert(fplinux_session_clock_init(&owner, 1704067200, 1000, directory)
		       .status == CLOCK_OK);
	for (size_t i = 0; i < 5; ++i) {
		assert(clock_cbor_request_decode(packets[i], lengths[i],
						 &request) == CLOCK_OK);
		if (i == 4) {
			assert(fplinux_session_clock_tick(&owner, 1704067200,
							  3500)
				       .status == CLOCK_OK);
			assert(fplinux_session_clock_ringing(&owner));
			assert(fplinux_session_clock_deadline(&owner, 3500) ==
			       63500);
		}
		assert(fplinux_session_clock_apply(&owner, &request, 1704067200,
						   times[i])
			       .status == CLOCK_OK);
		if (i == 1)
			assert(fplinux_session_clock_deadline(&owner, 1000) ==
			       3000);
		if (i == 2) {
			fplinux_session_clock_presentation(&owner,
							   &presentation);
			assert(presentation.timer_remaining_ms == 1500);
		}
	}
	assert(!fplinux_session_clock_ringing(&owner));
	fplinux_session_clock_cleanup(&owner);
}

static void preferences_examples(void)
{
	static const uint8_t configuration[] = {
		0x89, 0x01, 0x07, 0x07, 0x18, 0x1e, 0x18, 0x5a, 0x10,
		0x18, 0x26, 0x82, 0x84, 0x09, 0x07, 0x87, 0x60, 0x00,
		0x1a, 0x65, 0x92, 0x00, 0xbc, 0x00, 0x00, 0x00, 0xf5,
		0x00, 0x84, 0x0b, 0x02, 0x87, 0x60, 0x00, 0x1a, 0x65,
		0xba, 0xdf, 0x00, 0x00, 0x00, 0x00, 0xf5, 0x00, 0x81,
		0x82, 0x18, 0x25, 0x19, 0x01, 0x59,
	};
	static const uint8_t world_configuration[] = {
		0x89, 0x00, 0x05, 0x07, 0x00, 0x00, 0x01, 0x05,
		0x80, 0x83, 0x82, 0x01, 0x38, 0xd1, 0x82, 0x03,
		0x19, 0x01, 0x59, 0x82, 0x04, 0x00,
	};
	static const uint8_t weekly_configuration[] = {
		0x89, 0x00, 0x05, 0x07, 0x00, 0x00, 0x02, 0x01, 0x81,
		0x84, 0x01, 0x01, 0x87, 0x60, 0x01, 0x00, 0x07, 0x18,
		0x1e, 0x02, 0xf5, 0x1a, 0x65, 0x93, 0xbb, 0x78, 0x80,
	};
	struct clock_model model, before;
	uint8_t output[CLOCK_PREFERENCES_CAPACITY], bad[sizeof(configuration)];
	uint8_t world_bad[sizeof(world_configuration)];
	uint8_t short_output[] = { 0xa5, 0xa5, 0xa5, 0xa5, 0xa5 };
	const uint8_t unchanged[] = { 0xa5, 0xa5, 0xa5, 0xa5, 0xa5 };
	size_t length;

	assert(clock_model_init(&model, 1704153600, 7000) == CLOCK_OK);
	assert(clock_model_timer_set(&model, 10) == CLOCK_OK);
	assert(clock_model_timer_start(&model) == CLOCK_OK);
	assert(clock_model_stopwatch_start(&model) == CLOCK_OK);
	assert(clock_model_tick(&model, 1704153600, 17000, NULL) == CLOCK_OK);
	assert(clock_cbor_preferences_decode(configuration,
					     sizeof(configuration),
					     &model) == CLOCK_OK);
	assert(model.wall_utc == 1704153600 && model.monotonic_ms == 17000);
	assert(model.view == CLOCK_VIEW_ANALOG && model.snooze_minutes == 7);
	assert(model.alarm_count == 2 && !model.alarms[0].spec.enabled);
	assert(model.alarms[0].spec.once_utc == 1704067260);
	assert(model.alarms[1].next_due_utc == 1706745600);
	assert(model.world_count == 1 && model.world[0].offset_minutes == 345);
	assert(model.timer.state == CLOCK_TIMER_STOPPED &&
	       model.timer.remaining_ms == 90000 && !model.stopwatch.running &&
	       model.active.kind == CLOCK_EVENT_NONE);
	assert(clock_cbor_preferences_encode(&model, output, sizeof(output),
					     &length) == CLOCK_OK);
	length = 123;
	assert(clock_cbor_preferences_encode(&model, short_output,
					     sizeof(short_output),
					     &length) == CLOCK_FULL);
	assert(length == 123 &&
	       !memcmp(short_output, unchanged, sizeof(short_output)));
	memcpy(bad, configuration, sizeof(bad));
	bad[1] = 2;
	before = model;
	assert(clock_cbor_preferences_decode(bad, sizeof(bad), &model) ==
	       CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	memcpy(bad, configuration, sizeof(bad));
	bad[28] = 9; /* second alarm repeats the first ID */
	assert(clock_cbor_preferences_decode(bad, sizeof(bad), &model) ==
	       CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	assert(clock_cbor_preferences_decode(world_configuration,
					     sizeof(world_configuration),
					     &model) == CLOCK_OK);
	assert(model.world_count == 3 &&
	       model.world[0].offset_minutes == -210 &&
	       model.world[1].offset_minutes == 345 &&
	       model.next_world_id == 5);
	before = model;
	memcpy(world_bad, world_configuration, sizeof(world_bad));
	world_bad[15] = 1; /* duplicate ID */
	assert(clock_cbor_preferences_decode(world_bad, sizeof(world_bad),
					     &model) == CLOCK_INVALID);
	memcpy(world_bad, world_configuration, sizeof(world_bad));
	world_bad[13] = 0xd2; /* -211 is not a supported offset */
	assert(clock_cbor_preferences_decode(world_bad, sizeof(world_bad),
					     &model) == CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	assert(clock_cbor_preferences_decode(weekly_configuration,
					     sizeof(weekly_configuration),
					     &model) == CLOCK_OK);
	assert(model.alarms[0].last_due_utc == 1704180600 &&
	       model.alarms[0].next_due_utc == 1704785400);
	assert(clock_model_init(&model, 4102444799, 0) == CLOCK_OK);
	assert(clock_cbor_preferences_decode(weekly_configuration,
					     sizeof(weekly_configuration),
					     &model) == CLOCK_OK);
	assert(!model.alarms[0].spec.enabled &&
	       model.alarms[0].next_due_utc == 0);
}

static void disabled_once_and_world_edits(void)
{
	struct clock_model model, before;
	struct clock_request request = {
		.op = CLOCK_REQUEST_ALARM_ADD,
		.alarm = {
			.schedule = CLOCK_ALARM_ONCE,
			.once_utc = 1704067260,
			.enabled = false,
		},
	};

	assert(clock_model_init(&model, 1704067320, 1000) == CLOCK_OK);
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	assert(!model.alarms[0].spec.enabled &&
	       model.alarms[0].spec.once_utc == 1704067260);
	request.op = CLOCK_REQUEST_ALARM_EDIT;
	request.id = 1;
	request.alarm.once_utc = 1704067200;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.alarm.enabled = true;
	before = model;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	request = (struct clock_request){ .op = CLOCK_REQUEST_WORLD_ADD,
					  .offset_minutes = -240 };
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.offset_minutes = 330;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.offset_minutes = 345;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.offset_minutes = 0;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.op = CLOCK_REQUEST_WORLD_DELETE;
	request.id = 2;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	request.op = CLOCK_REQUEST_WORLD_EDIT;
	request.id = 1;
	request.offset_minutes = -210;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	assert(model.world_count == 3 && model.next_world_id == 5 &&
	       model.world[0].offset_minutes == -210 &&
	       model.world[1].offset_minutes == 345 &&
	       model.world[2].offset_minutes == 0);
	before = model;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_OK);
	assert(!memcmp(&model, &before, sizeof(model)));
	request.offset_minutes = 345;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_INVALID);
	request.id = 99;
	request.offset_minutes = 330;
	assert(clock_cbor_request_apply(&model, &request) == CLOCK_NOT_FOUND);
	assert(!memcmp(&model, &before, sizeof(model)));
}

static void snapshot_and_ring_examples(void)
{
	static const uint8_t ring_bytes[] = {
		0x83, 0x8a, 0x1b, 0x80, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x09, 0x01, 0x18, 0x25, 0x02, 0x60,
		0x1a, 0x65, 0x92, 0x00, 0xbc, 0x19, 0x07, 0xd0,
		0x19, 0x07, 0xd0, 0xf5, 0x00, 0x07, 0x09,
	};
	static const uint8_t snapshot[] = {
		0x82, 0x84, 0x00, 0xf5, 0x02, 0x00, 0x91, 0x1a, 0x65, 0x92,
		0x00, 0x80, 0x19, 0x03, 0xe8, 0x00, 0x05, 0x07, 0x00, 0x80,
		0x8a, 0x00, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 0x00, 0xf4,
		0x00, 0x80, 0x80, 0x00, 0x85, 0x00, 0x01, 0x00, 0x00, 0x00,
		0x83, 0xf4, 0x00, 0x80, 0x83, 0x82, 0x01, 0x38, 0xd1, 0x82,
		0x03, 0x19, 0x01, 0x59, 0x82, 0x04, 0x00, 0x01, 0x05, 0x01,
	};
	struct clock_ring ring, ring_before;
	struct clock_model model, before;
	struct clock_result result, result_before;
	uint8_t output[CLOCK_WIRE_CAPACITY];
	uint8_t invalid_snapshot[sizeof(snapshot)];
	size_t length;

	assert(clock_cbor_ring_decode(ring_bytes, sizeof(ring_bytes), &ring) ==
	       CLOCK_OK);
	assert(ring.event.id == UINT64_C(9223372036854775817) &&
	       ring.event.source_id == 37 && ring.event.snoozed &&
	       ring.snooze_minutes == 7 && ring.missed_total == 9);
	assert(clock_cbor_ring_encode(&ring, output, sizeof(output), &length) ==
	       CLOCK_OK);
	assert(length == sizeof(ring_bytes) &&
	       !memcmp(output, ring_bytes, length));
	memset(output, 0xa5, sizeof(output));
	assert(clock_cbor_ring_encode(&ring, output, 5, &length) == CLOCK_FULL);
	assert(output[0] == 0xa5);
	ring_before = ring;
	assert(clock_cbor_ring_decode(ring_bytes, sizeof(ring_bytes) - 1,
				      &ring) == CLOCK_INVALID);
	assert(!memcmp(&ring, &ring_before, sizeof(ring)));
	assert(clock_cbor_snapshot_decode(snapshot, sizeof(snapshot), &model,
					  &result) == CLOCK_OK);
	assert(result.status == CLOCK_OK && result.applied &&
	       model.world_count == 3 &&
	       model.world[0].offset_minutes == -210 &&
	       model.world[1].offset_minutes == 345 &&
	       model.next_world_id == 5);
	assert(clock_cbor_snapshot_encode(&model, &result, output,
					  sizeof(output), &length) == CLOCK_OK);
	assert(length == sizeof(snapshot) && !memcmp(output, snapshot, length));
	before = model;
	result_before = result;
	assert(clock_cbor_snapshot_decode(snapshot, sizeof(snapshot) - 1,
					  &model, &result) == CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	assert(!memcmp(&result, &result_before, sizeof(result)));
	memcpy(invalid_snapshot, snapshot, sizeof(snapshot));
	invalid_snapshot[sizeof(snapshot) - 10] = 1;
	assert(clock_cbor_snapshot_decode(invalid_snapshot,
					  sizeof(invalid_snapshot), &model,
					  &result) == CLOCK_INVALID);
	assert(!memcmp(&model, &before, sizeof(model)));
	assert(!memcmp(&result, &result_before, sizeof(result)));
}

static void snapshot_retains_runtime_and_storage_result(void)
{
	struct clock_model model, decoded;
	struct clock_alarm_spec alarm = {
		.schedule = CLOCK_ALARM_ONCE,
		.once_utc = 1704067260,
		.enabled = true,
		.label = "Чай",
	};
	struct clock_result result = {
		.status = CLOCK_STORAGE_ERROR,
		.applied = true,
		.storage = {
			.state = FPLINUX_STORAGE_PUBLISHED_UNSYNCED,
			.error = EIO,
		},
	}, decoded_result;
	uint8_t bytes[CLOCK_WIRE_CAPACITY];
	size_t length;

	assert(clock_model_init(&model, 1704067200, 1000) == CLOCK_OK);
	assert(clock_model_set_view(&model, CLOCK_VIEW_ANALOG) == CLOCK_OK);
	assert(clock_model_world_add(&model, 345, NULL) == CLOCK_OK);
	assert(clock_model_alarm_add(&model, &alarm, NULL) == CLOCK_OK);
	assert(clock_model_timer_set(&model, 12) == CLOCK_OK);
	assert(clock_model_timer_start(&model) == CLOCK_OK);
	assert(clock_model_stopwatch_start(&model) == CLOCK_OK);
	assert(clock_model_tick(&model, 1704067260, 2500, NULL) == CLOCK_OK);
	assert(clock_model_stopwatch_lap(&model) == CLOCK_OK);
	assert(clock_cbor_snapshot_encode(&model, &result, bytes, sizeof(bytes),
					  &length) == CLOCK_OK);
	assert(clock_cbor_snapshot_decode(bytes, length, &decoded,
					  &decoded_result) == CLOCK_OK);
	assert(decoded_result.status == CLOCK_STORAGE_ERROR &&
	       decoded_result.applied &&
	       decoded_result.storage.state ==
		       FPLINUX_STORAGE_PUBLISHED_UNSYNCED &&
	       decoded_result.storage.error == EIO);
	assert(decoded.view == CLOCK_VIEW_ANALOG && decoded.world_count == 1 &&
	       decoded.world[0].offset_minutes == 345);
	assert(decoded.alarm_count == 1 && !decoded.alarms[0].spec.enabled &&
	       !strcmp(decoded.alarms[0].spec.label, "Чай"));
	assert(decoded.active.source_id == 1 &&
	       decoded.active.due_wall_utc == 1704067260);
	assert(decoded.timer.remaining_ms == 10500 &&
	       decoded.stopwatch.lap_count == 1 &&
	       decoded.stopwatch.laps[0].difference_ms == 1500);
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	requests_and_validation();
	owner_actions(argv[1]);
	preferences_examples();
	disabled_once_and_world_edits();
	snapshot_and_ring_examples();
	snapshot_retains_runtime_and_storage_result();
	puts("clock-wire: CBOR messages and owner state passed");
	return 0;
}
