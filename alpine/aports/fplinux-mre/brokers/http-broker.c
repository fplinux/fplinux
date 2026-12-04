/* SPDX-License-Identifier: 0BSD */
#include "http-broker.h"
#include "network-interface.h"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <limits.h>
#include <net/if.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct transfer {
	uint32_t id;
	CURL *easy;
	struct curl_slist *request_headers;
	struct mre_http_response response;
	unsigned char upload[MRE_HTTP_CHUNK_BYTES];
	uint32_t upload_bytes, upload_offset;
	uint8_t progress_ready, progress_sent, percent;
	bool more_upload, need_upload, asked_upload;
	bool headers_complete, awaiting_continue, recv_paused, done;
};

struct mre_http_broker {
	CURLM *multi;
	struct transfer transfers[MRE_HTTP_TRANSFERS];
	uint32_t next_poll;
	bool tls;
};

static const char *const methods[] = {
	NULL, "GET", "POST", "HEAD", "PUT", "DELETE", "TRACE", "CONNECT",
};

static bool valid_url(const char *url)
{
	if (!memchr(url, 0, MRE_HTTP_URL_BYTES) ||
	    (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)))
		return false;
	for (size_t i = 0; url[i]; ++i) {
		unsigned char byte = (unsigned char)url[i];
		if (byte < 33 || byte > 126)
			return false;
	}
	CURLU *parsed = curl_url();
	if (!parsed)
		return false;
	CURLUcode result = curl_url_set(parsed, CURLUPART_URL, url,
					CURLU_PATH_AS_IS | CURLU_DISALLOW_USER);
	curl_url_cleanup(parsed);
	return result == CURLUE_OK;
}

static bool add_headers(struct transfer *transfer, const char *data,
			size_t bytes)
{
	size_t offset = 0;
	while (offset < bytes) {
		const char *start = data + offset;
		const char *line_end = memchr(start, '\n', bytes - offset);
		size_t span = line_end ? (size_t)(line_end - start) :
					 bytes - offset;
		size_t length = span;
		if (length && start[length - 1] == '\r')
			--length;
		offset += span + (line_end != NULL);
		if (!length && offset == bytes)
			return true;
		const char *colon = memchr(start, ':', length);
		if (!colon || colon == start)
			return false;
		for (const char *p = start; p < colon; ++p) {
			unsigned char byte = (unsigned char)*p;
			if (!((byte >= 'A' && byte <= 'Z') ||
			      (byte >= 'a' && byte <= 'z') ||
			      (byte >= '0' && byte <= '9') ||
			      (byte && strchr("!#$%&'*+-.^_`|~", byte))))
				return false;
		}
		for (size_t i = (size_t)(colon - start) + 1; i < length; ++i) {
			unsigned char byte = (unsigned char)start[i];
			if ((byte < 32 && byte != '\t') || byte == 127)
				return false;
		}
		char line[MRE_HTTP_REQUEST_HEADERS + 1];
		memcpy(line, start, length);
		line[length] = 0;
		/* curl uses "Name;" to send an explicitly empty field. */
		size_t value_offset = (size_t)(colon - start) + 1;
		if (strspn(line + value_offset, " \t") ==
		    length - value_offset) {
			line[value_offset - 1] = ';';
			line[value_offset] = 0;
		}
		struct curl_slist *next =
			curl_slist_append(transfer->request_headers, line);
		if (!next)
			return false;
		transfer->request_headers = next;
	}
	return true;
}

static size_t receive_headers(char *data, size_t size, size_t count,
			      void *context)
{
	struct transfer *transfer = context;
	struct mre_http_response *response = &transfer->response;
	size_t bytes = size * count;
	/* Skip trailers and keep only the most recent initial header block. */
	if (bytes >= 5 && !memcmp(data, "HTTP/", 5)) {
		response->header_bytes = 0;
		transfer->headers_complete = false;
	} else if (transfer->headers_complete) {
		return bytes;
	}
	if (bytes > sizeof(response->headers) - response->header_bytes)
		return 0;
	memcpy(response->headers + response->header_bytes, data, bytes);
	response->header_bytes += (uint32_t)bytes;
	if ((bytes == 2 && !memcmp(data, "\r\n", 2)) ||
	    (bytes == 1 && data[0] == '\n'))
		transfer->headers_complete = true;
	return bytes;
}

static size_t receive_body(char *data, size_t size, size_t count, void *context)
{
	struct transfer *transfer = context;
	struct mre_http_response *response = &transfer->response;
	size_t bytes = size * count;
	if (bytes > sizeof(response->body))
		return CURL_WRITEFUNC_ERROR;
	if (transfer->awaiting_continue ||
	    bytes > sizeof(response->body) - response->body_bytes) {
		transfer->recv_paused = true;
		return CURL_WRITEFUNC_PAUSE;
	}
	memcpy(response->body + response->body_bytes, data, bytes);
	response->body_bytes += (uint32_t)bytes;
	return bytes;
}

static size_t send_body(char *out, size_t size, size_t count, void *context)
{
	struct transfer *transfer = context;
	size_t bytes = transfer->upload_bytes - transfer->upload_offset;
	if (!bytes) {
		if (!transfer->more_upload)
			return 0;
		transfer->need_upload = true;
		return CURL_READFUNC_PAUSE;
	}
	if (bytes > size * count)
		bytes = size * count;
	memcpy(out, transfer->upload + transfer->upload_offset, bytes);
	transfer->upload_offset += (uint32_t)bytes;
	return bytes;
}

static int start_connect(void *context, curl_socket_t socket,
			 curlsocktype purpose)
{
	struct transfer *transfer = context;
	(void)socket;
	if (purpose == CURLSOCKTYPE_IPCXN)
		transfer->progress_ready |= 1U << 2;
	return CURL_SOCKOPT_OK;
}

static int request_progress(void *context, curl_off_t download_total,
			    curl_off_t downloaded, curl_off_t upload_total,
			    curl_off_t uploaded)
{
	struct transfer *transfer = context;
	curl_off_t before_request = 0;
	(void)download_total;
	(void)downloaded;
	curl_easy_getinfo(transfer->easy, CURLINFO_PRETRANSFER_TIME_T,
			  &before_request);
	if (before_request > 0) {
		transfer->progress_ready |= 1U << 3;
		if (upload_total > 0 && uploaded >= 0 &&
		    uploaded < upload_total)
			transfer->percent =
				(uint8_t)(uploaded * 100 / upload_total);
		else
			transfer->percent = 100;
	}
	return 0;
}

static CURLcode configure_transfer(struct transfer *transfer,
				   const struct mre_http_request *request)
{
	CURL *easy = transfer->easy;
	bool encrypted = !strncmp(request->url, "https://", 8);
	const char *authority = request->url + (encrypted ? 8 : 7);
	const char *path = strpbrk(authority, "/?#");
	char target[MRE_HTTP_URL_BYTES + 1];
	if (path && *path == '/') {
		size_t bytes = strcspn(path, "#");
		memcpy(target, path, bytes);
		target[bytes] = 0;
	} else if (path && *path == '?') {
		size_t bytes = strcspn(path, "#");
		target[0] = '/';
		memcpy(target + 1, path, bytes);
		target[bytes + 1] = 0;
	} else {
		strcpy(target, "/");
	}
	CURLcode result;
#define SET(option, value)                                                \
	do {                                                              \
		result = curl_easy_setopt(easy, CURLOPT_##option, value); \
		if (result != CURLE_OK)                                   \
			return result;                                    \
	} while (0)

	SET(URL, request->url);
	/* Preserve original dot segments and percent case for direct requests. */
	if (!request->follow_redirect && !request->proxy[0])
		SET(REQUEST_TARGET, target);
	SET(HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
	SET(PROTOCOLS_STR, "http,https");
	SET(REDIR_PROTOCOLS_STR, encrypted ? "https" : "http,https");
	/* Upload callbacks cannot rewind. Return redirects to the caller rather
	 * than replaying a body or retaining POST on a redirected GET. */
	SET(FOLLOWLOCATION,
	    (long)(request->follow_redirect && request->method != 2 &&
		   request->method != 4 && !request->body_bytes &&
		   !request->more_upload));
	SET(MAXREDIRS, 10L);
	SET(PATH_AS_IS, 1L);
	SET(PROXY, request->proxy);
	SET(NOPROXY, "");
	SET(SUPPRESS_CONNECT_HEADERS, 1L);
	if (request->proxy_user[0]) {
		SET(PROXYUSERNAME, request->proxy_user);
		SET(PROXYPASSWORD, request->proxy_password);
		SET(PROXYAUTH, (long)CURLAUTH_BASIC);
	}
	if (request->server_user[0]) {
		SET(USERNAME, request->server_user);
		SET(PASSWORD, request->server_password);
		SET(HTTPAUTH, (long)CURLAUTH_BASIC);
	}
	if (request->wifi) {
		char name[IF_NAMESIZE];
		char interface[IF_NAMESIZE + 3];

		if (!mre_wifi_interface(name, true))
			return CURLE_INTERFACE_FAILED;
		snprintf(interface, sizeof(interface), "if!%s", name);
		SET(INTERFACE, interface);
		SET(DNS_INTERFACE, name);
	}
	SET(NOSIGNAL, 1L);
	SET(CONNECTTIMEOUT_MS, request->async_compat ? 5000L : 10000L);
	if (request->async_compat)
		SET(TIMEOUT_MS, 15000L);
	SET(HTTP09_ALLOWED, 0L);
	SET(HTTP_CONTENT_DECODING, 0L);
	SET(USERAGENT, "HTTP4MRE/1.3.0(MRE)");
	SET(SSL_VERIFYPEER, 1L);
	SET(SSL_VERIFYHOST, 2L);
	SET(SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
	SET(HEADERFUNCTION, receive_headers);
	SET(HEADERDATA, transfer);
	SET(WRITEFUNCTION, receive_body);
	SET(WRITEDATA, transfer);
	SET(HTTPHEADER, transfer->request_headers);
	SET(PRIVATE, transfer);
	if (request->report_progress) {
		SET(SOCKOPTFUNCTION, start_connect);
		SET(SOCKOPTDATA, transfer);
		SET(XFERINFOFUNCTION, request_progress);
		SET(XFERINFODATA, transfer);
		SET(NOPROGRESS, 0L);
		transfer->progress_ready = 1U << 1;
	}

	if (request->method == 3) {
		SET(NOBODY, 1L);
	} else if (request->method == 2 || request->method == 4 ||
		   request->body_bytes || request->more_upload) {
		SET(UPLOAD, 1L);
		SET(READFUNCTION, send_body);
		SET(READDATA, transfer);
		SET(INFILESIZE_LARGE, request->unknown_upload_size ?
					      (curl_off_t)-1 :
					      (curl_off_t)request->upload_size);
	}
	if (request->method != 1 || request->body_bytes || request->more_upload)
		SET(CUSTOMREQUEST, methods[request->method]);
	if (request->method == 7) {
		/* CONNECT uses authority form, including the port. */
		size_t bytes = strcspn(authority, "/?#");
		memcpy(target, authority, bytes);
		target[bytes] = 0;
		const char *after_host = target;
		if (*after_host == '[') {
			const char *bracket = strchr(target, ']');
			if (!bracket)
				return CURLE_URL_MALFORMAT;
			after_host = bracket + 1;
		}
		if (!strchr(after_host, ':')) {
			unsigned default_port = encrypted ? 443 : 80;
			int suffix = snprintf(target + bytes,
					      sizeof(target) - bytes, ":%u",
					      default_port);
			if (suffix < 0 ||
			    (size_t)suffix >= sizeof(target) - bytes)
				return CURLE_URL_MALFORMAT;
		}
		SET(REQUEST_TARGET, target);
		SET(NOBODY, 1L);
	}
#undef SET
	return CURLE_OK;
}

static void release_transfer(struct mre_http_broker *broker,
			     struct transfer *transfer)
{
	if (transfer->easy) {
		curl_multi_remove_handle(broker->multi, transfer->easy);
		curl_easy_cleanup(transfer->easy);
	}
	curl_slist_free_all(transfer->request_headers);
	memset(transfer, 0, sizeof(*transfer));
}

struct mre_http_broker *mre_http_broker_create(void)
{
	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
		return NULL;
	const curl_version_info_data *version =
		curl_version_info(CURLVERSION_NOW);
	struct mre_http_broker *broker = NULL;
	if (version && (version->features & CURL_VERSION_ASYNCHDNS))
		broker = calloc(1, sizeof(*broker));
	if (broker) {
		broker->multi = curl_multi_init();
		broker->tls = (version->features & CURL_VERSION_SSL) != 0;
		if (broker->multi &&
		    curl_multi_setopt(broker->multi, CURLMOPT_MAXCONNECTS,
				      (long)MRE_HTTP_TRANSFERS) == CURLM_OK)
			return broker;
		if (broker->multi)
			curl_multi_cleanup(broker->multi);
	}
	free(broker);
	curl_global_cleanup();
	return NULL;
}

void mre_http_broker_destroy(struct mre_http_broker *broker)
{
	if (!broker)
		return;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		release_transfer(broker, &broker->transfers[i]);
	curl_multi_cleanup(broker->multi);
	free(broker);
	curl_global_cleanup();
}

int mre_http_broker_has_tls(const struct mre_http_broker *broker)
{
	return broker && broker->tls;
}

static struct transfer *find_transfer(struct mre_http_broker *broker,
				      uint32_t id)
{
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (broker->transfers[i].id == id)
			return &broker->transfers[i];
	return NULL;
}

static void copy_upload(struct transfer *transfer,
			const struct mre_http_request *request)
{
	memcpy(transfer->upload, request->body, request->body_bytes);
	transfer->upload_bytes = request->body_bytes;
	transfer->upload_offset = 0;
	transfer->more_upload = request->more_upload;
}

static int start_transfer(struct mre_http_broker *broker,
			  const struct mre_http_request *request)
{
	if (find_transfer(broker, request->id) || !valid_url(request->url) ||
	    !request->method ||
	    request->method >= sizeof(methods) / sizeof(methods[0]) ||
	    request->header_bytes > sizeof(request->headers) ||
	    !memchr(request->proxy, 0, sizeof(request->proxy)) ||
	    !memchr(request->proxy_user, 0, sizeof(request->proxy_user)) ||
	    !memchr(request->proxy_password, 0,
		    sizeof(request->proxy_password)) ||
	    !memchr(request->server_user, 0, sizeof(request->server_user)) ||
	    !memchr(request->server_password, 0,
		    sizeof(request->server_password)) ||
	    (!request->unknown_upload_size &&
	     (request->body_bytes > request->upload_size ||
	      (request->body_bytes < request->upload_size &&
	       !request->more_upload))))
		return -1;
	struct transfer *transfer = find_transfer(broker, 0);
	if (!transfer)
		return -2;
	if (!add_headers(transfer, request->headers, request->header_bytes)) {
		release_transfer(broker, transfer);
		return -1;
	}
	transfer->easy = curl_easy_init();
	if (!transfer->easy) {
		release_transfer(broker, transfer);
		return -4;
	}
	transfer->id = request->id;
	transfer->response.id = request->id;
	copy_upload(transfer, request);
	CURLcode result = configure_transfer(transfer, request);
	if (result != CURLE_OK) {
		transfer->done = true;
		transfer->response.transport = (int32_t)result;
	} else if (curl_multi_add_handle(broker->multi, transfer->easy) !=
		   CURLM_OK) {
		release_transfer(broker, transfer);
		return -4;
	}
	return 0;
}

int mre_http_broker_request(struct mre_http_broker *broker,
			    const struct mre_http_request *request)
{
	if (!broker || !request || !request->id || request->id > INT32_MAX ||
	    request->body_bytes > sizeof(request->body))
		return -1;
	if (request->operation == MRE_HTTP_START)
		return start_transfer(broker, request);
	struct transfer *transfer = find_transfer(broker, request->id);
	if (!transfer)
		return -1;
	switch (request->operation) {
	case MRE_HTTP_CONTINUE:
		if (!transfer->awaiting_continue)
			return -1;
		transfer->awaiting_continue = false;
		transfer->recv_paused = false;
		break;
	case MRE_HTTP_UPLOAD:
		if (!transfer->asked_upload)
			return -1;
		copy_upload(transfer, request);
		transfer->need_upload = transfer->asked_upload = false;
		break;
	default:
		return -1;
	}
	if (transfer->done)
		return 0;
	int pause = (transfer->recv_paused ? CURLPAUSE_RECV : 0) |
		    (transfer->need_upload ? CURLPAUSE_SEND : 0);
	CURLcode result = curl_easy_pause(transfer->easy, pause);
	if (result != CURLE_OK) {
		transfer->done = true;
		transfer->response.transport = (int32_t)result;
	}
	return 0;
}

int mre_http_broker_cancel(struct mre_http_broker *broker, uint32_t id)
{
	struct transfer *transfer = broker && id ? find_transfer(broker, id) :
						   NULL;
	if (!transfer)
		return -1;
	release_transfer(broker, transfer);
	return 0;
}

static void response_details(struct transfer *transfer)
{
	struct mre_http_response *response = &transfer->response;
	long status = 0;
	curl_easy_getinfo(transfer->easy, CURLINFO_RESPONSE_CODE, &status);
	response->status = (int32_t)status;
	curl_off_t length = -1;
	curl_easy_getinfo(transfer->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
			  &length);
	if (length >= 0 && length <= UINT32_MAX)
		response->content_length = (uint32_t)length;
	char *effective = NULL;
	curl_easy_getinfo(transfer->easy, CURLINFO_EFFECTIVE_URL, &effective);
	response->encrypted = effective && !strncmp(effective, "https://", 8);
	long redirects = 0;
	curl_easy_getinfo(transfer->easy, CURLINFO_REDIRECT_COUNT, &redirects);
	if (effective && redirects &&
	    strlen(effective) < sizeof(response->redirected_url))
		memcpy(response->redirected_url, effective,
		       strlen(effective) + 1);
	else
		response->redirected_url[0] = 0;
	char *address = NULL;
	curl_easy_getinfo(transfer->easy, CURLINFO_PRIMARY_IP, &address);
	if (address && inet_pton(AF_INET, address, response->address) == 1)
		response->address_bytes = 4;
}

static bool transfer_progress(struct transfer *transfer,
			      struct mre_http_response *response)
{
	uint8_t pending = transfer->progress_ready & ~transfer->progress_sent;
	for (uint32_t state = 1; state <= 3; ++state) {
		uint8_t bit = (uint8_t)(1U << state);
		if (!(pending & bit))
			continue;
		transfer->progress_sent |= bit;
		transfer->awaiting_continue = true;
		*response = (struct mre_http_response){
			.id = transfer->id,
			.event = MRE_HTTP_PROGRESS,
			.progress = state,
			.percent = state == 3 ? transfer->percent : 0,
		};
		return true;
	}
	return false;
}

int mre_http_broker_poll(struct mre_http_broker *broker,
			 struct mre_http_response *response)
{
	if (!broker || !response)
		return 0;
	int running;
	if (curl_multi_perform(broker->multi, &running) != CURLM_OK)
		return -1;
	int remaining;
	CURLMsg *message;
	while ((message = curl_multi_info_read(broker->multi, &remaining))) {
		if (message->msg != CURLMSG_DONE)
			continue;
		struct transfer *transfer = NULL;
		curl_easy_getinfo(message->easy_handle, CURLINFO_PRIVATE,
				  &transfer);
		if (transfer) {
			transfer->done = true;
			transfer->response.transport =
				(int32_t)message->data.result;
		}
	}
	for (uint32_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		uint32_t index = (broker->next_poll + i) % MRE_HTTP_TRANSFERS;
		struct transfer *transfer = &broker->transfers[index];
		if (!transfer->id || transfer->awaiting_continue ||
		    (transfer->asked_upload && !transfer->done))
			continue;
		if (!transfer->asked_upload &&
		    transfer_progress(transfer, response)) {
			broker->next_poll = (index + 1) % MRE_HTTP_TRANSFERS;
			return 1;
		}
		struct mre_http_response *pending = &transfer->response;
		if (transfer->done || pending->body_bytes) {
			pending->event = transfer->done ? MRE_HTTP_DONE :
							  MRE_HTTP_DATA;
			response_details(transfer);
			*response = *pending;
			if (transfer->done) {
				release_transfer(broker, transfer);
			} else {
				transfer->awaiting_continue = true;
				pending->body_bytes = 0;
				pending->header_bytes = 0;
				pending->redirected_url[0] = 0;
			}
		} else if (transfer->need_upload && !transfer->asked_upload) {
			*response = (struct mre_http_response){
				.id = transfer->id,
				.event = MRE_HTTP_NEED_UPLOAD,
			};
			transfer->asked_upload = true;
		} else {
			continue;
		}
		broker->next_poll = (index + 1) % MRE_HTTP_TRANSFERS;
		return 1;
	}
	return 0;
}
