/* SPDX-License-Identifier: 0BSD */
#include "mre-ipc.h"
#include "text-codec.h"
#include <string.h>
#include <tinycbor/cbor.h>

struct record_writer {
	CborEncoder root, fields;
	uint8_t *slot;
};

struct record_reader {
	CborParser parser;
	CborValue root, fields;
	const uint8_t *end;
};

static bool begin_write(struct record_writer *writer, uint8_t *slot,
			size_t capacity, size_t items)
{
	writer->slot = slot;
	cbor_encoder_init(&writer->root, slot + 2, capacity - 2, 0);
	return !cbor_encoder_create_array(&writer->root, &writer->fields,
					  items);
}

static bool end_write(struct record_writer *writer)
{
	if (cbor_encoder_close_container_checked(&writer->root,
						 &writer->fields))
		return false;
	size_t bytes =
		cbor_encoder_get_buffer_size(&writer->root, writer->slot + 2);

	writer->slot[0] = (uint8_t)bytes;
	writer->slot[1] = (uint8_t)(bytes >> 8);
	return true;
}

static bool begin_read(struct record_reader *reader, const uint8_t *slot,
		       size_t capacity, size_t items)
{
	size_t bytes = slot[0] | ((size_t)slot[1] << 8);
	size_t count;

	if (!bytes || bytes > capacity - 2)
		return false;
	reader->end = slot + 2 + bytes;
	return !cbor_parser_init(slot + 2, bytes, 0, &reader->parser,
				 &reader->root) &&
	       cbor_value_is_array(&reader->root) &&
	       !cbor_value_get_array_length(&reader->root, &count) &&
	       (!items || items == count) &&
	       !cbor_value_enter_container(&reader->root, &reader->fields);
}

static bool end_read(struct record_reader *reader)
{
	return cbor_value_at_end(&reader->fields) &&
	       !cbor_value_leave_container(&reader->root, &reader->fields) &&
	       cbor_value_get_next_byte(&reader->root) == reader->end;
}

static bool read_uint(CborValue *field, uint32_t max, uint32_t *out)
{
	uint64_t value;

	if (!cbor_value_is_unsigned_integer(field) ||
	    cbor_value_get_uint64(field, &value) || value > max ||
	    cbor_value_advance_fixed(field))
		return false;
	*out = (uint32_t)value;
	return true;
}

static bool read_int(CborValue *field, int32_t *out)
{
	int64_t value;

	if (!cbor_value_is_integer(field) ||
	    cbor_value_get_int64_checked(field, &value) || value < INT32_MIN ||
	    value > INT32_MAX || cbor_value_advance_fixed(field))
		return false;
	*out = (int32_t)value;
	return true;
}

static bool write_string(CborEncoder *fields, const char *value,
			 size_t capacity, bool text)
{
	const char *end = memchr(value, 0, capacity);

	if (!end)
		return false;
	size_t bytes = (size_t)(end - value);

	if (text)
		return !cbor_encode_text_string(fields, value, bytes);
	return !cbor_encode_byte_string(fields, (const uint8_t *)value, bytes);
}

static bool read_string(CborValue *field, char *out, size_t capacity, bool text)
{
	size_t bytes;

	if ((text ? !cbor_value_is_text_string(field) :
		    !cbor_value_is_byte_string(field)) ||
	    cbor_value_get_string_length(field, &bytes) || bytes >= capacity ||
	    (text ? cbor_value_copy_text_string(field, out, &capacity, field) :
		    cbor_value_copy_byte_string(field, (uint8_t *)out,
						&capacity, field)) ||
	    memchr(out, 0, bytes))
		return false;
	out[bytes] = 0;
	return true;
}

bool mre_vfs_request_write(struct mre_shared *shared,
			   const struct mre_vfs_request *r, uint32_t sequence)
{
	struct record_writer w;

	if (r->bytes > MRE_VFS_TRANSFER_BYTES ||
	    !begin_write(&w, shared->vfs_request_meta,
			 sizeof(shared->vfs_request_meta), 10) ||
	    cbor_encode_uint(&w.fields, sequence) ||
	    cbor_encode_uint(&w.fields, r->operation) ||
	    cbor_encode_int(&w.fields, r->handle) ||
	    cbor_encode_uint(&w.fields, r->mode) ||
	    cbor_encode_int(&w.fields, r->offset) ||
	    cbor_encode_int(&w.fields, r->base) ||
	    cbor_encode_uint(&w.fields, r->bytes) ||
	    cbor_encode_uint(&w.fields, r->attributes) ||
	    !write_string(&w.fields, r->path, sizeof(r->path), false) ||
	    !write_string(&w.fields, r->path2, sizeof(r->path2), false) ||
	    !end_write(&w))
		return false;
	memcpy(shared->vfs_request_data, r->data, sizeof(r->data));
	return true;
}

bool mre_vfs_request_read(const struct mre_shared *shared,
			  struct mre_vfs_request *r)
{
	uint8_t slot[sizeof(shared->vfs_request_meta)];
	struct record_reader reader;
	CborValue *f = &reader.fields;

	memcpy(slot, shared->vfs_request_meta, sizeof(slot));
	memset(r, 0, offsetof(struct mre_vfs_request, data));
	if (!begin_read(&reader, slot, sizeof(slot), 10) ||
	    !read_uint(f, UINT32_MAX, &r->sequence) ||
	    !read_uint(f, UINT32_MAX, &r->operation) ||
	    !read_int(f, &r->handle) || !read_uint(f, UINT32_MAX, &r->mode) ||
	    !read_int(f, &r->offset) || !read_int(f, &r->base) ||
	    !read_uint(f, MRE_VFS_TRANSFER_BYTES, &r->bytes) ||
	    !read_uint(f, UINT32_MAX, &r->attributes) ||
	    !read_string(f, r->path, sizeof(r->path), false) ||
	    !read_string(f, r->path2, sizeof(r->path2), false) ||
	    !end_read(&reader))
		return false;
	memcpy(r->data, shared->vfs_request_data, sizeof(r->data));
	return true;
}

static bool write_time(CborEncoder *fields, const int32_t values[6])
{
	CborEncoder items;

	if (cbor_encoder_create_array(fields, &items, 6))
		return false;
	for (size_t i = 0; i < 6; ++i)
		if (cbor_encode_int(&items, values[i]))
			return false;
	return !cbor_encoder_close_container_checked(fields, &items);
}

static bool read_time(CborValue *fields, int32_t values[6])
{
	CborValue items;
	size_t count;

	if (!cbor_value_is_array(fields) ||
	    cbor_value_get_array_length(fields, &count) || count != 6 ||
	    cbor_value_enter_container(fields, &items))
		return false;
	for (size_t i = 0; i < 6; ++i)
		if (!read_int(&items, &values[i]))
			return false;
	return cbor_value_at_end(&items) &&
	       !cbor_value_leave_container(fields, &items);
}

bool mre_vfs_response_write(struct mre_shared *shared,
			    const struct mre_vfs_response *r)
{
	struct record_writer w;

	if (!begin_write(&w, shared->vfs_response_meta,
			 sizeof(shared->vfs_response_meta), 11) ||
	    cbor_encode_uint(&w.fields, r->sequence) ||
	    cbor_encode_uint(&w.fields, r->error) ||
	    cbor_encode_int(&w.fields, r->result) ||
	    cbor_encode_uint(&w.fields, r->count) ||
	    cbor_encode_int(&w.fields, r->position) ||
	    cbor_encode_uint(&w.fields, r->size) ||
	    !write_string(&w.fields, r->entry.name, sizeof(r->entry.name),
			  false) ||
	    cbor_encode_uint(&w.fields, r->entry.size) ||
	    cbor_encode_uint(&w.fields, r->entry.attributes) ||
	    !write_time(&w.fields, r->entry.create_time) ||
	    !write_time(&w.fields, r->entry.modify_time) || !end_write(&w))
		return false;
	memcpy(shared->vfs_response_data, r->data, sizeof(r->data));
	return true;
}

bool mre_vfs_response_read(const struct mre_shared *shared,
			   struct mre_vfs_response *r)
{
	uint8_t slot[sizeof(shared->vfs_response_meta)];
	struct record_reader reader;
	CborValue *f = &reader.fields;

	memcpy(slot, shared->vfs_response_meta, sizeof(slot));
	memset(r, 0, offsetof(struct mre_vfs_response, data));
	if (!begin_read(&reader, slot, sizeof(slot), 11) ||
	    !read_uint(f, UINT32_MAX, &r->sequence) ||
	    !read_uint(f, UINT32_MAX, &r->error) || !read_int(f, &r->result) ||
	    !read_uint(f, UINT32_MAX, &r->count) ||
	    !read_int(f, &r->position) || !read_uint(f, UINT32_MAX, &r->size) ||
	    !read_string(f, r->entry.name, sizeof(r->entry.name), false) ||
	    !read_uint(f, UINT32_MAX, &r->entry.size) ||
	    !read_uint(f, UINT32_MAX, &r->entry.attributes) ||
	    !read_time(f, r->entry.create_time) ||
	    !read_time(f, r->entry.modify_time) || !end_read(&reader))
		return false;
	memcpy(r->data, shared->vfs_response_data, sizeof(r->data));
	return true;
}

bool mre_audio_request_write(struct mre_shared *shared,
			     const struct mre_audio_request *r)
{
	struct record_writer w;

	if (r->bytes > MRE_AUDIO_CHUNK_BYTES ||
	    !begin_write(&w, shared->audio_request_meta,
			 sizeof(shared->audio_request_meta), 11) ||
	    cbor_encode_uint(&w.fields, r->sequence) ||
	    cbor_encode_uint(&w.fields, r->operation) ||
	    cbor_encode_uint(&w.fields, r->handle) ||
	    cbor_encode_uint(&w.fields, r->kind) ||
	    cbor_encode_uint(&w.fields, r->format) ||
	    cbor_encode_uint(&w.fields, r->total_bytes) ||
	    cbor_encode_uint(&w.fields, r->offset) ||
	    cbor_encode_uint(&w.fields, r->bytes) ||
	    cbor_encode_uint(&w.fields, r->start_ms) ||
	    cbor_encode_int(&w.fields, r->repeat) ||
	    cbor_encode_int(&w.fields, r->volume) || !end_write(&w))
		return false;
	memcpy(shared->audio_request_data, r->data, sizeof(r->data));
	return true;
}

bool mre_audio_request_read(const struct mre_shared *shared,
			    struct mre_audio_request *r)
{
	uint8_t slot[sizeof(shared->audio_request_meta)];
	struct record_reader reader;
	CborValue *f = &reader.fields;

	memcpy(slot, shared->audio_request_meta, sizeof(slot));
	memset(r, 0, offsetof(struct mre_audio_request, data));
	if (!begin_read(&reader, slot, sizeof(slot), 11) ||
	    !read_uint(f, UINT32_MAX, &r->sequence) ||
	    !read_uint(f, UINT32_MAX, &r->operation) ||
	    !read_uint(f, UINT32_MAX, &r->handle) ||
	    !read_uint(f, UINT32_MAX, &r->kind) ||
	    !read_uint(f, UINT32_MAX, &r->format) ||
	    !read_uint(f, UINT32_MAX, &r->total_bytes) ||
	    !read_uint(f, UINT32_MAX, &r->offset) ||
	    !read_uint(f, MRE_AUDIO_CHUNK_BYTES, &r->bytes) ||
	    !read_uint(f, UINT32_MAX, &r->start_ms) ||
	    !read_int(f, &r->repeat) || !read_int(f, &r->volume) ||
	    !end_read(&reader))
		return false;
	memcpy(r->data, shared->audio_request_data, sizeof(r->data));
	return true;
}

bool mre_audio_response_write(struct mre_shared *shared,
			      const struct mre_audio_response *r)
{
	struct record_writer w;

	return begin_write(&w, shared->audio_response_meta,
			   sizeof(shared->audio_response_meta), 2) &&
	       !cbor_encode_uint(&w.fields, r->sequence) &&
	       !cbor_encode_int(&w.fields, r->result) && end_write(&w);
}

bool mre_audio_response_read(const struct mre_shared *shared,
			     struct mre_audio_response *r)
{
	uint8_t slot[sizeof(shared->audio_response_meta)];
	struct record_reader reader;

	memcpy(slot, shared->audio_response_meta, sizeof(slot));
	return begin_read(&reader, slot, sizeof(slot), 2) &&
	       read_uint(&reader.fields, UINT32_MAX, &r->sequence) &&
	       read_int(&reader.fields, &r->result) && end_read(&reader);
}

bool mre_startup_write(struct mre_shared *shared, const struct mre_startup *s)
{
	struct record_writer w;

	return begin_write(&w, shared->startup_meta,
			   sizeof(shared->startup_meta), 7) &&
	       write_string(&w.fields, s->exec_path, sizeof(s->exec_path),
			    false) &&
	       write_string(&w.fields, s->input_locale, sizeof(s->input_locale),
			    false) &&
	       !cbor_encode_uint(&w.fields, s->width) &&
	       !cbor_encode_uint(&w.fields, s->height) &&
	       s->http_available <=
		       (MRE_HTTP_AVAILABLE | MRE_HTTPS_AVAILABLE) &&
	       !cbor_encode_uint(&w.fields, s->http_available) &&
	       !cbor_encode_boolean(&w.fields, s->camera_available) &&
	       s->media_bytes <= MRE_MEDIA_BYTES && !(s->media_bytes & 1U) &&
	       !cbor_encode_uint(&w.fields, s->media_bytes) && end_write(&w);
}

bool mre_startup_read(const struct mre_shared *shared, struct mre_startup *s)
{
	uint8_t slot[sizeof(shared->startup_meta)];
	struct record_reader r;

	memcpy(slot, shared->startup_meta, sizeof(slot));
	return begin_read(&r, slot, sizeof(slot), 7) &&
	       read_string(&r.fields, s->exec_path, sizeof(s->exec_path),
			   false) &&
	       read_string(&r.fields, s->input_locale, sizeof(s->input_locale),
			   false) &&
	       read_uint(&r.fields, UINT32_MAX, &s->width) &&
	       read_uint(&r.fields, UINT32_MAX, &s->height) &&
	       read_uint(&r.fields, MRE_HTTP_AVAILABLE | MRE_HTTPS_AVAILABLE,
			 &s->http_available) &&
	       cbor_value_is_boolean(&r.fields) &&
	       !cbor_value_get_boolean(&r.fields, &s->camera_available) &&
	       !cbor_value_advance_fixed(&r.fields) &&
	       read_uint(&r.fields, MRE_MEDIA_BYTES, &s->media_bytes) &&
	       !(s->media_bytes & 1U) && end_read(&r);
}

bool mre_editor_request_write(struct mre_shared *shared,
			      const struct mre_editor_request *s)
{
	struct record_writer w;
	const char *end = memchr(s->title, 0, sizeof(s->title));

	return end &&
	       mre_utf8_decode((const unsigned char *)s->title,
			       (size_t)(end - s->title), NULL, 0, NULL) &&
	       begin_write(&w, shared->editor_request_meta,
			   sizeof(shared->editor_request_meta), 4) &&
	       !cbor_encode_uint(&w.fields, s->bytes) &&
	       !cbor_encode_int(&w.fields, s->max_shorts) &&
	       !cbor_encode_int(&w.fields, s->method) &&
	       write_string(&w.fields, s->title, sizeof(s->title), true) &&
	       end_write(&w);
}

bool mre_editor_request_read(const struct mre_shared *shared,
			     struct mre_editor_request *s)
{
	uint8_t slot[sizeof(shared->editor_request_meta)];
	struct record_reader r;

	memcpy(slot, shared->editor_request_meta, sizeof(slot));
	return begin_read(&r, slot, sizeof(slot), 4) &&
	       read_uint(&r.fields, MRE_EDITOR_BYTES, &s->bytes) &&
	       read_int(&r.fields, &s->max_shorts) &&
	       read_int(&r.fields, &s->method) &&
	       read_string(&r.fields, s->title, sizeof(s->title), true) &&
	       mre_utf8_decode((const unsigned char *)s->title,
			       strlen(s->title), NULL, 0, NULL) &&
	       end_read(&r);
}

bool mre_editor_reply_write(struct mre_shared *shared, uint32_t bytes)
{
	struct record_writer w;

	return bytes <= MRE_EDITOR_BYTES &&
	       begin_write(&w, shared->editor_reply_meta,
			   sizeof(shared->editor_reply_meta), 1) &&
	       !cbor_encode_uint(&w.fields, bytes) && end_write(&w);
}

bool mre_editor_reply_read(const struct mre_shared *shared, uint32_t *bytes)
{
	uint8_t slot[sizeof(shared->editor_reply_meta)];
	struct record_reader r;

	memcpy(slot, shared->editor_reply_meta, sizeof(slot));
	return begin_read(&r, slot, sizeof(slot), 1) &&
	       read_uint(&r.fields, MRE_EDITOR_BYTES, bytes) && end_read(&r);
}

bool mre_editor_text_copy(const struct mre_shared *shared, uint32_t bytes,
			  uint32_t max_shorts, unsigned char *out,
			  size_t capacity)
{
	size_t units;

	if (bytes > MRE_EDITOR_BYTES || max_shorts > MRE_EDITOR_UNITS || !out ||
	    capacity <= bytes)
		return false;
	memcpy(out, shared->editor_data, (size_t)bytes + 1);
	return !out[bytes] &&
	       mre_utf8_decode(out, bytes, NULL, MRE_EDITOR_UNITS + 1U,
			       &units) &&
	       units <= max_shorts;
}

bool mre_selector_write(struct mre_shared *shared,
			const struct mre_selector_request *s)
{
	struct record_writer w;

	return begin_write(&w, shared->selector_meta,
			   sizeof(shared->selector_meta), 2) &&
	       !cbor_encode_int(&w.fields, s->type) &&
	       write_string(&w.fields, s->folder, sizeof(s->folder), false) &&
	       end_write(&w);
}

bool mre_selector_read(const struct mre_shared *shared,
		       struct mre_selector_request *s)
{
	uint8_t slot[sizeof(shared->selector_meta)];
	struct record_reader r;

	memcpy(slot, shared->selector_meta, sizeof(slot));
	return begin_read(&r, slot, sizeof(slot), 2) &&
	       read_int(&r.fields, &s->type) &&
	       read_string(&r.fields, s->folder, sizeof(s->folder), false) &&
	       end_read(&r);
}

bool mre_document_write(struct mre_shared *shared,
			const struct mre_document_metadata *s)
{
	struct record_writer w;

	return s->bytes <= MRE_FILE_BYTES &&
	       begin_write(&w, shared->document_meta,
			   sizeof(shared->document_meta), 2) &&
	       !cbor_encode_uint(&w.fields, s->bytes) &&
	       write_string(&w.fields, s->path, sizeof(s->path), false) &&
	       end_write(&w);
}

bool mre_document_read(const struct mre_shared *shared,
		       struct mre_document_metadata *s)
{
	uint8_t slot[sizeof(shared->document_meta)];
	struct record_reader r;

	memcpy(slot, shared->document_meta, sizeof(slot));
	return begin_read(&r, slot, sizeof(slot), 2) &&
	       read_uint(&r.fields, MRE_FILE_BYTES, &s->bytes) &&
	       read_string(&r.fields, s->path, sizeof(s->path), false) &&
	       end_read(&r);
}
