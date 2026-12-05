/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-session-documents.h"

#include <assert.h>
#include <string.h>
#include <tinycbor/cbor.h>

static void check_document_path(void)
{
	/* [42, h'2f6162', 4294967295] is also the DOCUMENT payload. */
	static const uint8_t wire[] = { 0x83, 0x18, 42,	  0x43, '/',  'a',
					'b',  0x1a, 0xff, 0xff, 0xff, 0xff };
	static const char path[] = "/ab";
	static const uint8_t rejected[][7] = {
		{ 0x83, 1, 0x63, '/', 'a', 'b', 0 }, /* CBOR text */
		{ 0x83, 1, 0x43, '/', 0, 'b', 0 }, /* embedded NUL */
		{ 0x83, 1, 0x43, 'a', '/', 'b', 0 }, /* relative path */
		{ 0x83, 0, 0x43, '/', 'a', 'b', 0 }, /* missing correlation */
		{ 0x83, 1, 0x44, '/', 'a', 'b', 0 }, /* truncated */
		{ 0x83, 1, 0x43, '/', 0xff, 'b', 0 }, /* invalid UTF-8 */
		{ 0x83, 1, 0x43, '/', 'a', 'b', 0x20 }, /* negative origin */
	};
	static const uint8_t large_origin[] = { 0x83, 1, 0x41, '/', 0x1b, 0, 0,
						0,    1, 0,    0,   0,	  0 };
	char decoded[FPLINUX_UI_SESSION_PATH_BYTES];
	uint8_t output[sizeof(wire)];
	CborEncoder encoder;
	CborParser parser;
	CborValue item;
	uint32_t serial, origin;

	cbor_encoder_init(&encoder, output, sizeof(output), 0);
	assert(fplinux_ui_session_document_path_encode(&encoder, 42, UINT32_MAX,
						       path));
	assert(cbor_encoder_get_buffer_size(&encoder, output) == sizeof(wire));
	assert(memcmp(output, wire, sizeof(wire)) == 0);
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_document_path_decode(&item, &serial, &origin,
						       decoded));
	assert(cbor_value_at_end(&item) && serial == 42 &&
	       origin == UINT32_MAX);
	assert(memcmp(decoded, path, sizeof(path)) == 0);

	for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
		assert(cbor_parser_init(rejected[i], sizeof(rejected[i]), 0,
					&parser, &item) == CborNoError);
		assert(!fplinux_ui_session_document_path_decode(
			&item, &serial, &origin, decoded));
		assert(serial == 42 && origin == UINT32_MAX &&
		       memcmp(decoded, path, sizeof(path)) == 0);
	}
	assert(cbor_parser_init(large_origin, sizeof(large_origin), 0, &parser,
				&item) == CborNoError);
	assert(!fplinux_ui_session_document_path_decode(&item, &serial, &origin,
							decoded));
	assert(serial == 42 && origin == UINT32_MAX &&
	       memcmp(decoded, path, sizeof(path)) == 0);
}

static void check_document_path_capacity(void)
{
	/* A bstr of 4095 bytes, followed by the case one byte beyond the limit. */
	uint8_t wire[5 + 4096 + 1] = { 0x83, 1, 0x59, 0x0f, 0xff };
	char path[FPLINUX_UI_SESSION_PATH_BYTES];
	CborParser parser;
	CborValue item;
	uint32_t serial, origin;

	memset(wire + 5, 'a', sizeof(wire) - 5);
	wire[5] = '/';
	wire[5 + 4095] = 0;
	assert(cbor_parser_init(wire, sizeof(wire) - 1, 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_document_path_decode(&item, &serial, &origin,
						       path));
	assert(serial == 1 && origin == 0 && strlen(path) == 4095);

	wire[3] = 0x10;
	wire[4] = 0;
	wire[5 + 4095] = 'a';
	wire[5 + 4096] = 0;
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(!fplinux_ui_session_document_path_decode(&item, &serial, &origin,
							path));
}

static void check_document_choices(void)
{
	/* [1, [["app", "é", ""]]] */
	static const uint8_t wire[] = { 0x82, 1,   0x81, 0x83, 0x63, 'a',
					'p',  'p', 0x62, 0xc3, 0xa9, 0x60 };
	struct fplinux_ui_session_document_choices choices = {
		.request_id = 1,
		.count = 1,
		.choices = { { "app", "\xc3\xa9", "" } },
	};
	uint8_t output[sizeof(wire)];
	CborEncoder encoder;
	CborParser parser;
	CborValue item;

	cbor_encoder_init(&encoder, output, sizeof(output), 0);
	assert(fplinux_ui_session_document_choices_encode(&encoder, &choices));
	assert(cbor_encoder_get_buffer_size(&encoder, output) == sizeof(wire));
	assert(memcmp(output, wire, sizeof(wire)) == 0);
	memset(&choices, 0, sizeof(choices));
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_document_choices_decode(&item, &choices));
	assert(cbor_value_at_end(&item) && choices.request_id == 1 &&
	       choices.count == 1);
	assert(strcmp(choices.choices[0].app_id, "app") == 0);
	assert(strcmp(choices.choices[0].title, "\xc3\xa9") == 0);
	assert(!choices.choices[0].icon[0]);

	/* Replace the final UTF-8 continuation with a noncontinuation byte. */
	output[sizeof(output) - 2] = 'a';
	assert(cbor_parser_init(output, sizeof(output), 0, &parser, &item) ==
	       CborNoError);
	assert(!fplinux_ui_session_document_choices_decode(&item, &choices));
	assert(strcmp(choices.choices[0].title, "\xc3\xa9") == 0);
}

static void check_document_choice_capacity(void)
{
	static const uint8_t row[] = { 0x83, 0x62, 'a', 'a', 0x61, 'X', 0x60 };
	uint8_t wire[4 + 33 * sizeof(row)] = { 0x82, 1, 0x98, 32 };
	struct fplinux_ui_session_document_choices choices;
	CborParser parser;
	CborValue item;

	for (size_t i = 0; i < 33; ++i) {
		uint8_t *entry = wire + 4 + i * sizeof(row);

		memcpy(entry, row, sizeof(row));
		entry[2] += i / 26;
		entry[3] += i % 26;
	}
	assert(cbor_parser_init(wire, sizeof(wire) - sizeof(row), 0, &parser,
				&item) == CborNoError);
	assert(fplinux_ui_session_document_choices_decode(&item, &choices));
	assert(choices.count == 32);
	wire[3] = 33;
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(!fplinux_ui_session_document_choices_decode(&item, &choices));
	assert(choices.count == 32);
}

static void check_document_choice(void)
{
	static const uint8_t cancel[] = { 0x82, 8, 0x60 };
	static const uint8_t invalid_id[] = { 0x82, 8, 0x63, '.', '.', '/' };
	char app_id[FPLINUX_UI_SESSION_ID_BYTES] = "old";
	uint8_t output[sizeof(cancel)];
	CborEncoder encoder;
	CborParser parser;
	CborValue item;
	uint32_t serial = 7;

	cbor_encoder_init(&encoder, output, sizeof(output), 0);
	assert(fplinux_ui_session_document_choice_encode(&encoder, 8, ""));
	assert(cbor_encoder_get_buffer_size(&encoder, output) ==
	       sizeof(cancel));
	assert(memcmp(output, cancel, sizeof(cancel)) == 0);
	assert(cbor_parser_init(invalid_id, sizeof(invalid_id), 0, &parser,
				&item) == CborNoError);
	assert(!fplinux_ui_session_document_choice_decode(&item, &serial,
							  app_id));
	assert(serial == 7 && strcmp(app_id, "old") == 0);
	assert(cbor_parser_init(cancel, sizeof(cancel), 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_document_choice_decode(&item, &serial,
							 app_id));
	assert(cbor_value_at_end(&item) && serial == 8 && !app_id[0]);
}

static void check_storage_request(void)
{
	static const uint8_t wire[] = {
		0x83, 4, 1, 0x1a, 0xff, 0xff, 0xff, 0xff
	};
	static const uint8_t invalid[][4] = {
		{ 0x83, 4, 0, 8 }, /* Refresh must not name a volume. */
		{ 0x83, 4, 1, 0 }, /* Connect must name a volume. */
		{ 0x83, 4, 3, 8 }, /* Unknown action. */
	};
	struct fplinux_ui_session_storage_request decoded, request = {
		.request_id = 4,
		.operation = FPLINUX_VOLUME_CONNECT,
		.volume_id = UINT32_MAX,
	};
	uint8_t output[sizeof(wire)];
	CborEncoder encoder;
	CborParser parser;
	CborValue item;

	cbor_encoder_init(&encoder, output, sizeof(output), 0);
	assert(fplinux_ui_session_storage_request_encode(&encoder, &request));
	assert(cbor_encoder_get_buffer_size(&encoder, output) == sizeof(wire));
	assert(memcmp(output, wire, sizeof(wire)) == 0);
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_storage_request_decode(&item, &decoded));
	assert(cbor_value_at_end(&item) && decoded.request_id == 4 &&
	       decoded.operation == FPLINUX_VOLUME_CONNECT &&
	       decoded.volume_id == UINT32_MAX);
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
		assert(cbor_parser_init(invalid[i], sizeof(invalid[i]), 0,
					&parser, &item) == CborNoError);
		assert(!fplinux_ui_session_storage_request_decode(&item,
								  &decoded));
		assert(decoded.request_id == 4 &&
		       decoded.volume_id == UINT32_MAX);
	}
}

static void check_storage_result(void)
{
	/* [2, 5, true, [[3, 4, Mounted, Unprotected, true, false, "SD", h'2fff']]] */
	static const uint8_t wire[] = {
		0x84, 2,    5,	  0xf5, 0x81, 0x88, 3,	  4,   1,
		0,    0xf5, 0xf4, 0x62, 'S',  'D',  0x42, '/', 0xff,
	};
	static const uint8_t negative_errno[] = { 0x84, 2, 0x20, 0xf5, 0x80 };
	struct fplinux_volume_result result = {
		.request_id = 2,
		.error = 5,
		.snapshot = { .home_persistent = true,
			      .count = 1,
			      .volumes = { { .id = 3,
					     .mount_id = 4,
					     .state = FPLINUX_VOLUME_MOUNTED,
					     .read_only = true,
					     .label = "SD",
					     .path = "/\xff" } } },
	};
	uint8_t output[sizeof(wire)];
	uint8_t duplicate[sizeof(wire) * 2 - 5];
	CborEncoder encoder;
	CborParser parser;
	CborValue item;

	cbor_encoder_init(&encoder, output, sizeof(output), 0);
	assert(fplinux_ui_session_storage_result_encode(&encoder, &result));
	assert(cbor_encoder_get_buffer_size(&encoder, output) == sizeof(wire));
	assert(memcmp(output, wire, sizeof(wire)) == 0);
	memset(&result, 0, sizeof(result));
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(fplinux_ui_session_storage_result_decode(&item, &result));
	assert(cbor_value_at_end(&item) && result.request_id == 2 &&
	       result.error == 5 && result.snapshot.home_persistent &&
	       result.snapshot.count == 1);
	assert(result.snapshot.volumes[0].id == 3 &&
	       result.snapshot.volumes[0].mount_id == 4 &&
	       result.snapshot.volumes[0].state == FPLINUX_VOLUME_MOUNTED &&
	       result.snapshot.volumes[0].protection ==
		       FPLINUX_VOLUME_UNPROTECTED &&
	       result.snapshot.volumes[0].read_only &&
	       !result.snapshot.volumes[0].shared_system_files);
	assert(strcmp(result.snapshot.volumes[0].label, "SD") == 0);
	assert(strcmp(result.snapshot.volumes[0].path, "/\xff") == 0);

	assert(cbor_parser_init(negative_errno, sizeof(negative_errno), 0,
				&parser, &item) == CborNoError);
	assert(!fplinux_ui_session_storage_result_decode(&item, &result));
	assert(result.request_id == 2 && result.snapshot.count == 1);
	/* An unavailable volume cannot claim an application-accessible mount. */
	output[8] = 0;
	assert(cbor_parser_init(output, sizeof(output), 0, &parser, &item) ==
	       CborNoError);
	assert(!fplinux_ui_session_storage_result_decode(&item, &result));

	memcpy(duplicate, wire, sizeof(wire));
	duplicate[4] = 0x82;
	memcpy(duplicate + sizeof(wire), wire + 5, sizeof(wire) - 5);
	assert(cbor_parser_init(duplicate, sizeof(duplicate), 0, &parser,
				&item) == CborNoError);
	assert(!fplinux_ui_session_storage_result_decode(&item, &result));
	assert(result.snapshot.count == 1 &&
	       result.snapshot.volumes[0].id == 3);
}

static void check_storage_result_capacity(void)
{
	/* Available shared files, without a path or mount ID. */
	static const uint8_t row[] = { 0x88, 1,	   0,	0,   0,	  0xf4,
				       0xf5, 0x62, 'S', 'D', 0x40 };
	uint8_t wire[5 + 5 * sizeof(row)] = { 0x84, 1, 0, 0xf5, 0x84 };
	struct fplinux_volume_result result;
	CborParser parser;
	CborValue item;

	for (size_t i = 0; i < 5; ++i) {
		uint8_t *entry = wire + 5 + i * sizeof(row);

		memcpy(entry, row, sizeof(row));
		entry[1] += i;
	}
	assert(cbor_parser_init(wire, sizeof(wire) - sizeof(row), 0, &parser,
				&item) == CborNoError);
	assert(fplinux_ui_session_storage_result_decode(&item, &result));
	assert(!result.error && result.snapshot.count == 4 &&
	       result.snapshot.volumes[3].id == 4 &&
	       result.snapshot.volumes[3].shared_system_files);

	wire[4] = 0x85;
	assert(cbor_parser_init(wire, sizeof(wire), 0, &parser, &item) ==
	       CborNoError);
	assert(!fplinux_ui_session_storage_result_decode(&item, &result));
	assert(result.snapshot.count == 4);
}

int main(void)
{
	check_document_path();
	check_document_path_capacity();
	check_document_choices();
	check_document_choice_capacity();
	check_document_choice();
	check_storage_request();
	check_storage_result();
	check_storage_result_capacity();
	return 0;
}
