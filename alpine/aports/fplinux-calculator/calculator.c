/* SPDX-License-Identifier: GPL-2.0-only */
#include "calculator.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tinycbor/cbor.h>

static size_t count_digits(const char *text)
{
	size_t count = 0;

	for (; *text; text++)
		count += *text >= '0' && *text <= '9';
	return count;
}

static void clear(struct fplinux_calculator *calculator)
{
	*calculator = (struct fplinux_calculator){ 0 };
}

static void fail(struct fplinux_calculator *calculator,
		 enum fplinux_calculator_error error)
{
	clear(calculator);
	calculator->error = error;
}

/* Results keep 12 significant digits, so 0.1 + 0.2 - 0.3 gives 0. */
static double round_digits(double value)
{
	char text[32];

	snprintf(text, sizeof(text), "%.*g", FPLINUX_CALCULATOR_DIGIT_COUNT,
		 value);
	value = strtod(text, NULL);
	return value == 0 ? 0 : value;
}

/* Applies the pending operation to the typed number; false on an error. */
static bool calculate(struct fplinux_calculator *calculator)
{
	double operand = strtod(calculator->entry, NULL);
	double value = calculator->accumulator;

	switch (calculator->operation) {
	case '+':
		value += operand;
		break;
	case '-':
		value -= operand;
		break;
	case '*':
		value *= operand;
		break;
	default:
		if (operand == 0) {
			fail(calculator, FPLINUX_CALCULATOR_DIVIDE_BY_ZERO);
			return false;
		}
		value /= operand;
	}
	value = round_digits(value);
	if (!isfinite(value)) {
		fail(calculator, FPLINUX_CALCULATOR_OVERFLOW);
		return false;
	}
	calculator->accumulator = value;
	calculator->entry[0] = '\0';
	return true;
}

static enum fplinux_calculator_input_result
type_digit(struct fplinux_calculator *calculator, char digit)
{
	char *entry = calculator->entry;
	size_t length;

	if (calculator->result)
		clear(calculator);
	length = strlen(entry);
	if (!strcmp(entry, "0") || !strcmp(entry, "-0")) {
		if (digit == '0')
			return FPLINUX_CALCULATOR_IGNORED;
		entry[length - 1] = digit;
		return FPLINUX_CALCULATOR_CHANGED;
	}
	if (count_digits(entry) >= FPLINUX_CALCULATOR_DIGIT_COUNT)
		return FPLINUX_CALCULATOR_DIGIT_LIMIT;
	entry[length] = digit;
	entry[length + 1] = '\0';
	return FPLINUX_CALCULATOR_CHANGED;
}

static enum fplinux_calculator_input_result
type_separator(struct fplinux_calculator *calculator)
{
	char *entry = calculator->entry;
	size_t digits;

	if (calculator->result)
		clear(calculator);
	digits = count_digits(entry);
	if (strchr(entry, '.'))
		return FPLINUX_CALCULATOR_IGNORED;
	if (digits >= FPLINUX_CALCULATOR_DIGIT_COUNT)
		return FPLINUX_CALCULATOR_DIGIT_LIMIT;
	strcat(entry, digits ? "." : "0.");
	return FPLINUX_CALCULATOR_CHANGED;
}

static bool change_sign(struct fplinux_calculator *calculator)
{
	char *entry = calculator->entry;

	if (calculator->result) {
		if (calculator->accumulator == 0)
			return false;
		calculator->accumulator = -calculator->accumulator;
		return true;
	}
	if (entry[0] == '-') {
		memmove(entry, entry + 1, strlen(entry));
	} else {
		memmove(entry + 1, entry, strlen(entry) + 1);
		entry[0] = '-';
	}
	return true;
}

static bool choose_operation(struct fplinux_calculator *calculator,
			     char operation)
{
	if (count_digits(calculator->entry)) {
		if (!calculator->operation)
			calculator->accumulator =
				round_digits(strtod(calculator->entry, NULL));
		else if (!calculate(calculator))
			return true;
	} else if (!calculator->operation && !calculator->result) {
		calculator->accumulator = 0;
	} else if (calculator->operation == operation &&
		   !calculator->entry[0]) {
		return false;
	}
	/* A lone '-' without digits is dropped with the replaced operator. */
	calculator->entry[0] = '\0';
	calculator->result = false;
	calculator->operation = operation;
	return true;
}

static bool evaluate(struct fplinux_calculator *calculator)
{
	if (!fplinux_calculator_can_evaluate(calculator))
		return false;
	if (calculate(calculator)) {
		calculator->operation = '\0';
		calculator->result = true;
	}
	return true;
}

/* Without its operator the first number becomes editable again. */
static void edit_accumulator(struct fplinux_calculator *calculator)
{
	char text[32];
	size_t length;

	calculator->operation = '\0';
	if (calculator->accumulator == 0)
		return;
	snprintf(text, sizeof(text), "%.*g", FPLINUX_CALCULATOR_DIGIT_COUNT,
		 calculator->accumulator);
	if (strstr(text, "e-")) {
		/* The leading zero uses one of the editable digits. */
		snprintf(text, sizeof(text), "%.*f",
			 FPLINUX_CALCULATOR_DIGIT_COUNT - 1,
			 calculator->accumulator);
		if (strtod(text, NULL) != calculator->accumulator) {
			calculator->result = true;
			return;
		}
		length = strlen(text);
		while (text[length - 1] == '0')
			text[--length] = '\0';
	}
	length = strlen(text);
	if (strchr(text, 'e') ||
	    count_digits(text) > FPLINUX_CALCULATOR_DIGIT_COUNT ||
	    length >= sizeof(calculator->entry)) {
		calculator->result = true;
		return;
	}
	memcpy(calculator->entry, text, length + 1);
	calculator->accumulator = 0;
}

static bool delete_character(struct fplinux_calculator *calculator)
{
	size_t length = strlen(calculator->entry);

	if (calculator->result) {
		clear(calculator);
		return true;
	}
	if (length) {
		calculator->entry[length - 1] = '\0';
		return true;
	}
	if (!calculator->operation)
		return false;
	edit_accumulator(calculator);
	return true;
}

enum fplinux_calculator_input_result
fplinux_calculator_input(struct fplinux_calculator *calculator, char key)
{
	bool starts_number = (key >= '0' && key <= '9') || key == '.';
	bool changed;

	if (!key || !strchr("0123456789.#+-*/=<C", key))
		return FPLINUX_CALCULATOR_IGNORED;
	if ((calculator->error && !starts_number) || key == 'C') {
		changed = fplinux_calculator_get_state(calculator) !=
			  FPLINUX_CALCULATOR_EMPTY;

		clear(calculator);
		return changed ? FPLINUX_CALCULATOR_CHANGED :
				 FPLINUX_CALCULATOR_IGNORED;
	}
	/* After an error a digit or separator starts a new number. */
	if (calculator->error)
		clear(calculator);
	if (key >= '0' && key <= '9')
		return type_digit(calculator, key);
	switch (key) {
	case '.':
		return type_separator(calculator);
	case '#':
		changed = change_sign(calculator);
		break;
	case '=':
		changed = evaluate(calculator);
		break;
	case '<':
		changed = delete_character(calculator);
		break;
	default:
		changed = choose_operation(calculator, key);
		break;
	}
	return changed ? FPLINUX_CALCULATOR_CHANGED :
			 FPLINUX_CALCULATOR_IGNORED;
}

enum fplinux_calculator_state
fplinux_calculator_get_state(const struct fplinux_calculator *calculator)
{
	if (calculator->error)
		return FPLINUX_CALCULATOR_ERROR;
	if (calculator->result)
		return FPLINUX_CALCULATOR_RESULT;
	if (calculator->operation)
		return FPLINUX_CALCULATOR_OPERATION;
	if (calculator->entry[0])
		return FPLINUX_CALCULATOR_FIRST_NUMBER;
	return FPLINUX_CALCULATOR_EMPTY;
}

bool fplinux_calculator_can_evaluate(const struct fplinux_calculator *calculator)
{
	return !calculator->error && calculator->operation &&
	       count_digits(calculator->entry);
}

static void use_separator(char *text, char separator)
{
	char *point = strchr(text, '.');

	if (point)
		*point = separator;
}

void fplinux_calculator_display(const struct fplinux_calculator *calculator,
				char separator, char *text, size_t capacity)
{
	if (calculator->error) {
		snprintf(text, capacity, "%s", "");
	} else if (calculator->entry[0]) {
		snprintf(text, capacity, "%s", calculator->entry);
		use_separator(text, separator);
	} else if (calculator->result || calculator->operation) {
		fplinux_calculator_format(calculator->accumulator, separator,
					  text, capacity);
	} else {
		snprintf(text, capacity, "%s", "0");
	}
}

/* "e+15" becomes "e15" and "e-07" becomes "e-7". */
static void shorten_exponent(char *text)
{
	char *digits = strchr(text, 'e');

	if (!digits)
		return;
	digits++;
	if (*digits == '+')
		memmove(digits, digits + 1, strlen(digits));
	else if (*digits == '-')
		digits++;
	while (digits[0] == '0' && digits[1])
		memmove(digits, digits + 1, strlen(digits));
}

void fplinux_calculator_format(double value, char separator, char *text,
			       size_t capacity)
{
	char buffer[32];
	int precision = FPLINUX_CALCULATOR_DIGIT_COUNT;

	/* Negative zero is shown as 0. */
	if (value == 0)
		value = 0;
	for (;;) {
		snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
		shorten_exponent(buffer);
		if (strlen(buffer) <= FPLINUX_CALCULATOR_TEXT_CHARS ||
		    precision == 1)
			break;
		precision--;
	}
	use_separator(buffer, separator);
	snprintf(text, capacity, "%s", buffer);
}

enum calculator_saved_mode {
	CALCULATOR_SAVED_ENTRY = 0,
	CALCULATOR_SAVED_OPERATION = 1,
	CALCULATOR_SAVED_RESULT = 2,
	CALCULATOR_SAVED_DIVIDE_BY_ZERO = 3,
	CALCULATOR_SAVED_OVERFLOW = 4,
};

static bool encode_state(CborEncoder *encoder,
			 const struct fplinux_calculator *calculator)
{
	CborEncoder array;

	switch (fplinux_calculator_get_state(calculator)) {
	case FPLINUX_CALCULATOR_OPERATION:
		if (cbor_encoder_create_array(encoder, &array, 4) ||
		    cbor_encode_uint(&array, CALCULATOR_SAVED_OPERATION) ||
		    cbor_encode_text_string(&array, &calculator->operation,
					    1) ||
		    cbor_encode_double(&array, calculator->accumulator) ||
		    cbor_encode_text_stringz(&array, calculator->entry))
			return false;
		break;
	case FPLINUX_CALCULATOR_RESULT:
		if (cbor_encoder_create_array(encoder, &array, 2) ||
		    cbor_encode_uint(&array, CALCULATOR_SAVED_RESULT) ||
		    cbor_encode_double(&array, calculator->accumulator))
			return false;
		break;
	case FPLINUX_CALCULATOR_ERROR:
		if (cbor_encoder_create_array(encoder, &array, 1) ||
		    cbor_encode_uint(
			    &array,
			    calculator->error ==
					    FPLINUX_CALCULATOR_DIVIDE_BY_ZERO ?
				    CALCULATOR_SAVED_DIVIDE_BY_ZERO :
				    CALCULATOR_SAVED_OVERFLOW))
			return false;
		break;
	default:
		if (cbor_encoder_create_array(encoder, &array, 2) ||
		    cbor_encode_uint(&array, CALCULATOR_SAVED_ENTRY) ||
		    cbor_encode_text_stringz(&array, calculator->entry))
			return false;
		break;
	}
	return !cbor_encoder_close_container(encoder, &array);
}

size_t fplinux_calculator_save(const struct fplinux_calculator *calculator,
			       uint8_t *data, size_t capacity)
{
	CborEncoder encoder;

	cbor_encoder_init(&encoder, data, capacity, 0);
	if (!encode_state(&encoder, calculator)) {
		errno = ENOBUFS;
		return 0;
	}
	return cbor_encoder_get_buffer_size(&encoder, data);
}

static bool read_text(CborValue *value, const char **text, size_t *length)
{
	return cbor_value_is_text_string(value) &&
	       cbor_value_is_length_known(value) &&
	       !cbor_value_begin_string_iteration(value) &&
	       !cbor_value_get_text_string_chunk(value, text, length, value) &&
	       !cbor_value_finish_string_iteration(value);
}

static bool read_accumulator(CborValue *value, double *number)
{
	return cbor_value_is_double(value) &&
	       !cbor_value_get_double(value, number) && isfinite(*number) &&
	       !cbor_value_advance_fixed(value);
}

static bool read_operation(CborValue *value, char *operation)
{
	const char *text;
	size_t length;

	if (!read_text(value, &text, &length) || length != 1 || !text[0] ||
	    !strchr("+-*/", text[0]))
		return false;
	*operation = text[0];
	return true;
}

static bool read_entry(CborValue *value, struct fplinux_calculator *calculator)
{
	const char *text;
	size_t length;

	if (!read_text(value, &text, &length) ||
	    length > FPLINUX_CALCULATOR_TEXT_CHARS)
		return false;

	/* Typing the saved number again accepts only a valid entry. */
	for (size_t index = 0; index < length; ++index) {
		char key = text[index];

		if (!key || !strchr("0123456789.-", key))
			return false;
		fplinux_calculator_input(calculator, key == '-' ? '#' : key);
	}
	return calculator->entry[length] == '\0' &&
	       (length == 0 || !memcmp(calculator->entry, text, length));
}

static bool decode_state(CborValue *fields,
			 struct fplinux_calculator *calculator)
{
	uint64_t mode;

	if (!cbor_value_is_unsigned_integer(fields) ||
	    cbor_value_get_uint64(fields, &mode) ||
	    cbor_value_advance_fixed(fields))
		return false;
	switch (mode) {
	case CALCULATOR_SAVED_ENTRY:
		return read_entry(fields, calculator);
	case CALCULATOR_SAVED_OPERATION:
		return read_operation(fields, &calculator->operation) &&
		       read_accumulator(fields, &calculator->accumulator) &&
		       read_entry(fields, calculator);
	case CALCULATOR_SAVED_RESULT:
		calculator->result = true;
		return read_accumulator(fields, &calculator->accumulator);
	case CALCULATOR_SAVED_DIVIDE_BY_ZERO:
		calculator->error = FPLINUX_CALCULATOR_DIVIDE_BY_ZERO;
		return true;
	case CALCULATOR_SAVED_OVERFLOW:
		calculator->error = FPLINUX_CALCULATOR_OVERFLOW;
		return true;
	default:
		return false;
	}
}

bool fplinux_calculator_restore(struct fplinux_calculator *calculator,
				const uint8_t *data, size_t length)
{
	struct fplinux_calculator restored = { 0 };
	CborParser parser;
	CborValue array, fields;

	if (cbor_parser_init(data, length, 0, &parser, &array) ||
	    !cbor_value_is_array(&array) ||
	    !cbor_value_is_length_known(&array) ||
	    cbor_value_enter_container(&array, &fields) ||
	    !decode_state(&fields, &restored) || !cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(&array, &fields) ||
	    cbor_value_get_next_byte(&array) != data + length) {
		clear(calculator);
		errno = EINVAL;
		return false;
	}
	*calculator = restored;
	return true;
}
