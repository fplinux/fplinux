/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_CLOCK_CBOR_H
#define FPLINUX_CLOCK_CBOR_H

#include "fplinux-clock-wire.h"

#define CLOCK_REQUEST_CAPACITY 160
#define CLOCK_RING_CAPACITY 192
#define CLOCK_PREFERENCES_CAPACITY 1536

struct CborEncoder;
struct CborValue;

enum clock_status clock_cbor_request_encode(const struct clock_request *request,
					    uint8_t *bytes, size_t capacity,
					    size_t *length);
enum clock_status clock_cbor_request_decode(const uint8_t *bytes, size_t length,
					    struct clock_request *request);
enum clock_status clock_cbor_snapshot_encode(const struct clock_model *model,
					     const struct clock_result *result,
					     uint8_t *bytes, size_t capacity,
					     size_t *length);
enum clock_status clock_cbor_snapshot_decode(const uint8_t *bytes,
					     size_t length,
					     struct clock_model *model,
					     struct clock_result *result);
enum clock_status clock_cbor_ring_encode(const struct clock_ring *ring,
					 uint8_t *bytes, size_t capacity,
					 size_t *length);
enum clock_status clock_cbor_ring_decode(const uint8_t *bytes, size_t length,
					 struct clock_ring *ring);

enum clock_status clock_cbor_request_apply(struct clock_model *model,
					   const struct clock_request *request);
bool clock_cbor_request_equal(const struct clock_request *left,
			      const struct clock_request *right);
void clock_cbor_ring_from_model(const struct clock_model *model,
				struct clock_ring *ring);

bool clock_cbor_request_encode_item(struct CborEncoder *parent,
				    const struct clock_request *request);
bool clock_cbor_request_decode_item(struct CborValue *item,
				    struct clock_request *request);
bool clock_cbor_snapshot_encode_item(struct CborEncoder *parent,
				     const struct clock_model *model,
				     const struct clock_result *result);
bool clock_cbor_snapshot_decode_item(struct CborValue *item,
				     struct clock_model *model,
				     struct clock_result *result);
bool clock_cbor_ring_encode_item(struct CborEncoder *parent,
				 const struct clock_ring *ring);
bool clock_cbor_ring_decode_item(struct CborValue *item,
				 struct clock_ring *ring);
bool clock_cbor_preferences_equal(const struct clock_model *left,
				  const struct clock_model *right);
enum clock_status clock_cbor_preferences_encode(const struct clock_model *model,
						uint8_t *bytes, size_t capacity,
						size_t *length);
enum clock_status clock_cbor_preferences_decode(const uint8_t *bytes,
						size_t length,
						struct clock_model *model);

#endif
